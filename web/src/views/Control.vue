<script lang="ts" setup>
import BoostStatus from "@/enums/BoostStatus";
import TemperatureScale from "@/enums/TemperatureScale";
import WebConn from "@/helpers/webConn";
import { IDataPacket } from "@/interfaces/IDataPacket";
import { IExecutionStep } from "@/interfaces/IExecutionStep";
import { IMashSchedule } from "@/interfaces/IMashSchedule";
import { ITempLog } from "@/interfaces/ITempLog";
import { ITempSensor } from "@/interfaces/ITempSensor";
import { useAppStore } from "@/store/app";
import { CategoryScale, Chart as ChartJS, Filler, Legend, LineElement, LinearScale, PointElement, TimeScale, Title, Tooltip } from "chart.js";
import "chartjs-adapter-dayjs-4";
import { INotification } from "@/interfaces/INotification";
import { useClientStore } from "@/store/client";
import annotationPlugin from "chartjs-plugin-annotation";
import debounce from "lodash.debounce";
import { computed, inject, onBeforeUnmount, onMounted, ref, watch } from "vue";
import { Line } from "vue-chartjs";
import { useI18n } from "vue-i18n";
const { t } = useI18n({ useScope: "global" });

const webConn = inject<WebConn>("webConn");

const appStore = useAppStore();
const clientStore = useClientStore();

interface IHeaterOutput {
  pin: number;
  name: string;
  duty: number;
  on: boolean;
  wattage: number;
  powerWattage: number;
}

interface IBoilAdditionStatus {
  scheduleStepIndex: number;
  name: string;
  timeRemainingMinutes: number;
  alerted: boolean;
  acknowledged: boolean;
  secondsUntil: number;
}

const status = ref<string>();
const stirStatus = ref<string>();
const pumpConfigured = ref(false);
const canAdvanceStep = ref(false);
const pumpOn = ref(false);
const pumpRestInterlock = ref(false);
const probeDifferentialInterlock = ref(false);
const levelSensorEnabled = ref(false);
const levelSensorDebounced = ref(false);
const levelSensorLiquidPresent = ref(true);
const doughInPending = ref(false);
const delayedStartArmed = ref(false);
const scheduledStartAt = ref<number | null>(null);
const startMode = ref<"now" | "startAt" | "readyAt">("now");
const startTime = ref("");
const actionError = ref("");
const pauseTogglePending = ref(false);
const temperature = ref<number>();
const outputPercent = ref<number>();
const heaterOutputs = ref<Array<IHeaterOutput>>([]);
const combinedWattage = ref(0);
const boilMode = ref(false);
const boilPowerPercent = ref(85);
const boilPowerDirty = ref(false);
const boilPowerManualOverride = ref(false);
const boilSecondElementEnabled = ref(false);
const safetyTrip = ref(false);
const safetyTripReason = ref("");
const controlProbesHealthy = ref(false);
const safetyAcknowledgePending = ref(false);
const boilAdditionAlertActive = ref(false);
const boilAdditionAcknowledgePending = ref(false);
const boilStepActive = ref(false);
const currentBoilStepIndex = ref(0);
const remainingBoilSeconds = ref(0);
const boilAdditions = ref<Array<IBoilAdditionStatus>>([]);
const targetTemperature = ref<number>();
const manualOverrideTemperature = ref<number>();
const manualOverrideOutput = ref<number | null>(null);
const inOverTime = ref<boolean>(false);
const boostStatus = ref<BoostStatus>(BoostStatus.Off);

const intervalId = ref<any>();

const notificationDialog = ref<boolean>(false);
const notificationDialogTitle = ref<string>("");
const notificationDialogText = ref<string>("");

const notificationTimeouts = ref<Array<number>>([]);
const notificationsShown = ref<Array<number>>([]);

const chartInitDone = ref(false);

const lastGoodDataDate = ref<number | null>(null);
const lastRunningVersion = ref<number>(0);

const rawData = ref<Array<IDataPacket>>([]);

const tempSensors = ref<Array<ITempSensor>>([]);
const executionSteps = ref<Array<IExecutionStep>>([]);
const notifications = ref<Array<INotification>>([]);

const selectedMashSchedule = ref<IMashSchedule | null>(null);

const currentTemps = ref<Array<ITempLog>>([]);

const startDateTime = ref<number>();
const speechVoice = ref<SpeechSynthesisVoice | null>(null);

const stirInterval = ref<Array<number>>([0, 3]);
const stirMax = ref<number>(6);

const focussedField = ref<string>("");
const scheduleIsActive = computed(() => status.value === "Running" || status.value === "PAUSED");
const levelSensorReady = computed(
  () => !levelSensorEnabled.value || (levelSensorDebounced.value && levelSensorLiquidPresent.value),
);
const stirToggleDisabled = computed(() => !pumpConfigured.value);
const stirIsRunning = computed(() => pumpOn.value);
const boilControlDisabled = computed(() => !boilMode.value || status.value !== "Running" || safetyTrip.value);
const currentBoilAdditions = computed(() => boilAdditions.value.filter((addition) => addition.scheduleStepIndex === currentBoilStepIndex.value));
const activeBoilAdditionAlerts = computed(() => boilAdditions.value.filter((addition) => addition.alerted && !addition.acknowledged));
const nextBoilAddition = computed(() => currentBoilAdditions.value.filter((addition) => !addition.alerted).sort((a, b) => a.secondsUntil - b.secondsUntil)[0]);

const formatCountdown = (seconds: number) => {
  const minutes = Math.floor(Math.max(0, seconds) / 60);
  const remainingSeconds = Math.floor(Math.max(0, seconds) % 60);
  return `${minutes}:${remainingSeconds.toString().padStart(2, "0")}`;
};

const dynamicColor = () => {
  const r = Math.floor(Math.random() * 255);
  const g = Math.floor(Math.random() * 255);
  const b = Math.floor(Math.random() * 255);
  return `rgb(${r},${g},${b})`;
};

const beep = async () => {
  // create web audio api context
  const audioCtx = new AudioContext();

  // create Oscillator node
  const oscillator = audioCtx.createOscillator();

  const gainNode = audioCtx.createGain();
  gainNode.gain.value = clientStore.clientSettings.beepVolume; // volume
  gainNode.connect(audioCtx.destination);

  oscillator.type = "square";
  oscillator.frequency.setValueAtTime(2000, audioCtx.currentTime); // value in hertz

  oscillator.connect(gainNode);

  oscillator.start(audioCtx.currentTime);
  oscillator.stop(audioCtx.currentTime + 0.1); // 100ms beep
};

const speakMessage = async (message: string) => {
  if (clientStore.clientSettings.voiceUri == null) {
    return;
  }

  const synth = window.speechSynthesis;
  // the first time we get the voice and store it in a ref
  if (speechVoice.value == null) {
    const foundVoice = synth.getVoices().find((v) => v.voiceURI === clientStore.clientSettings.voiceUri);
    if (foundVoice !== undefined) {
      speechVoice.value = foundVoice;
    }
  }

  // unable to get a valid voice
  if (speechVoice.value == null) {
    return;
  }

  const ssu = new SpeechSynthesisUtterance(message);
  ssu.voice = speechVoice.value;
  ssu.pitch = 1;
  ssu.rate = clientStore.clientSettings.speechRate;
  ssu.volume = clientStore.clientSettings.speechVolume;
  synth.speak(ssu);
};

const showNotificaton = async (notification: INotification, alert: boolean) => {
  if (status.value === "PAUSED") {
    return;
  }

  // Currently in overtime don't need to show, updated notifications will come after overtime
  if (inOverTime.value) {
    return;
  }

  // Overtime status comes to slow so we get incorrect messages when notifications are right on the step time, we skip them id temp not reached
  if (targetTemperature.value != null && temperature.value != null) {
    if (targetTemperature.value - temperature.value > 0.5) {
      return;
    }
  }

  notificationsShown.value.push(notification.timePoint);

  notificationDialogTitle.value = notification.name;
  notificationDialogText.value = notification.message.replaceAll("\n", "<br/>");
  notificationDialog.value = true;

  if (alert && clientStore.clientSettings.beepEnabled) {
    beep();
  }

  if (alert && clientStore.clientSettings.speechEnabled) {
    // when beep and speech add a small pauze
    if (clientStore.clientSettings.beepEnabled) {
      setTimeout(() => {
        speakMessage(notification.message);
      }, 1500);
    } else {
      speakMessage(notification.message);
    }
  }
};

const chartAnnotations = computed(() => {
  // wait for chartjs init
  if (!chartInitDone.value) {
    return null;
  }

  let currentNotifications: Array<INotification> = [];

  // when we are running notifications that come from schedule api call
  if (executionSteps.value != null && executionSteps.value.length > 0) {
    currentNotifications = [...notifications.value];
  } else if (selectedMashSchedule.value !== null && selectedMashSchedule.value.steps !== null && startDateTime.value != null) {
    // when we have no steps and we are idle we can compute notifications from the schedule settings
    if (status.value === "Idle") {
      const scheduleNotifications = [...selectedMashSchedule.value.notifications];

      currentNotifications = scheduleNotifications.map((notification) => {
        let notificationTime = startDateTime.value!;
        notificationTime += notification.timeFromStart * 60;

        const newNotification = { ...notification };
        newNotification.timePoint = notificationTime;
        return newNotification;
      });
    }
  }

  const annotationData: Array<any> = [];

  currentNotifications.forEach((notification) => {
    const notificationTime = notification.timePoint * 1000;
    const notificationPoint = {
      type: "line",
      xMin: notificationTime,
      xMax: notificationTime,
      borderColor: "rgb(255, 99, 132)",
      borderWidth: 2,
      label: {
        content: notification.name,
        drawTime: "afterDatasetsDraw",
        display: true,
        yAdjust: -110,
        position: "top",
      },
      click(context: any, event: any) {
        showNotificaton(notification, false);
      },
    };
    annotationData.push(notificationPoint);
  });

  return annotationData;
});

const chartData = computed(() => {
  // wait for chartjs init
  if (!chartInitDone.value) {
    return null;
  }
  let scheduleData: Array<any> = [];

  if (executionSteps.value != null && executionSteps.value.length > 0) {
    scheduleData = executionSteps.value.map((step: any) => ({
      x: step.time * 1000,
      y: step.temperature,
    }));
  } else if (selectedMashSchedule.value !== null && selectedMashSchedule.value.steps !== null && startDateTime.value != null) {
    // when we have no steps and we are idle we can show the slected mash schedule
    // if the status is idle we can just project the selectes mash shedule
    if (status.value === "Idle") {
      // sort data on index
      const steps = [...selectedMashSchedule.value.steps];
      steps.sort((a, b) => a.index - b.index);

      let lastTimePoint = startDateTime.value;

      const startPoint = {
        x: lastTimePoint * 1000,
        y: temperature.value,
      };
      scheduleData.push(startPoint);

      steps.forEach((step) => {
        lastTimePoint += step.stepTime * 60;
        const startStepPoint = {
          x: lastTimePoint * 1000,
          y: step.temperature,
        };
        scheduleData.push(startStepPoint);

        lastTimePoint += step.time * 60;
        const endStepPoint = {
          x: lastTimePoint * 1000,
          y: step.temperature,
        };
        scheduleData.push(endStepPoint);
      });
    }
  }

  const realData = rawData.value.map((item) => ({
    x: item.time * 1000,
    y: item.temp,
  }));

  // also add the current value, out controller doesn't send identical temp point for performance reasons
  if (lastGoodDataDate.value != null && temperature.value != null) {
    realData.push({
      x: Date.now(),
      y: temperature.value,
    });
  }

  let datasets = [
    {
      label: `${t("control.avg")} ${appStore.tempUnit}`,
      backgroundColor: "rgba(255, 255, 255, 0.7)",
      borderColor: "rgba(255, 255, 255, 0.9)",
      lineTension: 0,
      fill: false,
      xAxisID: "xAxis",
      yAxisID: "yAxis",
      data: realData,
    },
    {
      label: `${t("control.target")} ${appStore.tempUnit}`,
      backgroundColor: "rgba(0, 158, 85, 0.3)",
      borderColor: "rgba(0, 158, 85, 0.9)",
      lineTension: 0,
      xAxisID: "xAxis",
      yAxisID: "yAxis",
      fill: true,
      data: scheduleData,
    },
  ];

  const extraDataSets = currentTemps.value.map((extraSet) => {
    const setData = extraSet.temps.map((temp) => ({
      x: temp.time * 1000,
      y: temp.temp,
    }));

    let label = extraSet.sensor;
    let { color } = extraSet;
    const sensor = tempSensors.value.find((s) => s.id === extraSet.sensor);

    if (sensor !== undefined) {
      label = sensor.name;
      color = sensor.color;
    }

    const dataset = {
      label,
      backgroundColor: color,
      borderColor: color,
      lineWidth: 0.2,
      lineTension: 0,
      xAxisID: "xAxis",
      yAxisID: "yAxis",
      fill: false,
      pointRadius: 0,
      data: setData,
    };

    return dataset;
  });

  datasets = [...datasets, ...extraDataSets];

  return {
    labels: [],
    datasets,
  };
});

const clearAllNotificationTimeouts = () => {
  notificationTimeouts.value.forEach((timeOutId) => {
    window.clearTimeout(timeOutId);
  });

  notificationTimeouts.value = [];
};

const setNotifications = (newNotifications: Array<INotification>) => {
  clearAllNotificationTimeouts();

  const timeoutIds: Array<number> = [];

  // Notifications we have not show yet
  newNotifications
    .filter((n) => notificationsShown.value.includes(n.timePoint) === false)
    .forEach((notification) => {
      const timeTill = notification.timePoint * 1000 - Date.now();
      // We do want past notification due to overtime, but these are verry short in the past! max 10 seconds
      if (timeTill > -10000) {
        const timeoutId = window.setTimeout(() => {
          showNotificaton(notification, true);
        }, timeTill);
        timeoutIds.push(timeoutId);
      }
    });

  notificationTimeouts.value = timeoutIds;

  notifications.value = newNotifications;
};

const getRunningSchedule = async () => {
  const requestData = {
    command: "GetRunningSchedule",
    data: null,
  };

  const apiResult = await webConn?.doPostRequest(requestData);

  if (apiResult === undefined || apiResult.success === false) {
    return;
  }

  executionSteps.value = apiResult.data.steps;
  setNotifications(apiResult.data.notifications as Array<INotification>);

  lastRunningVersion.value = apiResult.data.version;
};

const getData = async () => {
  const requestData = {
    command: "Data",
    data: {
      LastDate: lastGoodDataDate.value,
    },
  };

  const apiResult = await webConn?.doPostRequest(requestData);

  if (apiResult === undefined || apiResult.success === false) {
    return;
  }

  status.value = apiResult.data.status;
  stirStatus.value = apiResult.data.stirStatus;
  pumpConfigured.value = apiResult.data.pumpConfigured === true;
  pumpOn.value = apiResult.data.pumpOn === true;
  pumpRestInterlock.value = apiResult.data.pumpRestInterlock === true;
  probeDifferentialInterlock.value = apiResult.data.probeDifferentialInterlock === true;
  levelSensorEnabled.value = apiResult.data.levelSensorEnabled === true;
  levelSensorDebounced.value = apiResult.data.levelSensorDebounced === true;
  levelSensorLiquidPresent.value = apiResult.data.levelSensorLiquidPresent === true;
  doughInPending.value = apiResult.data.doughInPending === true;
  delayedStartArmed.value = apiResult.data.delayedStartArmed === true;
  scheduledStartAt.value = delayedStartArmed.value && apiResult.data.scheduledStartAt ? apiResult.data.scheduledStartAt : null;
  canAdvanceStep.value = apiResult.data.canAdvanceScheduleStep === true;
  temperature.value = apiResult.data.temp;
  outputPercent.value = apiResult.data.output;
  heaterOutputs.value = apiResult.data.heaterOutputs ?? [];
  combinedWattage.value = apiResult.data.combinedWattage ?? 0;
  boilMode.value = apiResult.data.boilMode === true;
  if (!boilPowerDirty.value) {
    boilPowerPercent.value = apiResult.data.boilPowerPercent ?? 85;
  }
  boilPowerManualOverride.value = apiResult.data.boilPowerManualOverride === true;
  boilSecondElementEnabled.value = apiResult.data.boilSecondElementEnabled === true;
  safetyTrip.value = apiResult.data.safetyTrip === true;
  safetyTripReason.value = apiResult.data.safetyTripReason ?? "";
  controlProbesHealthy.value = apiResult.data.controlProbesHealthy === true;
  const boilAdditionStatus = apiResult.data.boilAdditions;
  boilAdditions.value = Array.isArray(boilAdditionStatus?.additions) ? boilAdditionStatus.additions : [];
  boilAdditionAlertActive.value = boilAdditionStatus?.active === true;
  boilStepActive.value = boilAdditionStatus?.boilStepActive === true;
  currentBoilStepIndex.value = boilAdditionStatus?.scheduleStepIndex ?? 0;
  remainingBoilSeconds.value = boilAdditionStatus?.remainingSeconds ?? 0;
  manualOverrideOutput.value = apiResult.data.manualOverrideOutput;

  if (focussedField.value !== "manualOverrideTemperature") {
    manualOverrideTemperature.value = apiResult.data.manualOverrideTargetTemp;
  }

  targetTemperature.value = apiResult.data.targetTemp;
  lastGoodDataDate.value = apiResult.data.lastLogDateTime;
  inOverTime.value = apiResult.data.inOverTime;
  boostStatus.value = apiResult.data.boostStatus;
  const serverRunningVersion = apiResult.data.runningVersion;

  // notifications move with overtime and will be re-added when it is done
  if (inOverTime.value) {
    clearAllNotificationTimeouts();
  }

  if ((status.value === "Running" || status.value === "PAUSED") && lastRunningVersion.value !== serverRunningVersion) {
    // the schedule has changed, we need to update
    getRunningSchedule();
  }

  const tempData = [...rawData.value, ...apiResult.data.tempLog];

  // sort data, chartjs seems todo weird things otherwise
  tempData.sort((a, b) => a.time - b.time);

  rawData.value = tempData;

  // if there are more then 1 sensor we also get the raw data per sensor (whitout history)
  const timestampSeconds = Math.floor(Date.now() / 1000);

  if (apiResult.data.temps !== null) {
    apiResult.data.temps.forEach((te: any) => {
      // find record in templog and add
      const foundRecord = currentTemps.value.find((ct: any) => ct.sensor === te.sensor);
      if (foundRecord === undefined) {
        const newRecord: ITempLog = {
          sensor: te.sensor,
          color: dynamicColor(),
          temps: [
            {
              time: timestampSeconds,
              temp: te.temp,
            },
          ],
        };

        currentTemps.value.push(newRecord);
      } else {
        foundRecord.temps.push({
          time: timestampSeconds,
          temp: te.temp,
        });
      }
    });
  }

  // we only need to get the tempsensort once
  if (tempSensors.value == null || tempSensors.value.length === 0) {
    const requestData3 = {
      command: "GetTempSettings",
      data: null,
    };
    const apiResult3 = await webConn?.doPostRequest(requestData3);

    if (apiResult3 === undefined || apiResult3.success === false) {
      return;
    }

    tempSensors.value = apiResult3.data;
  }
};

const changeTargetTemp = async () => {
  if (manualOverrideTemperature.value === undefined) {
    return;
  }

  // for some reason value is still a string while ref defined as number, bug in vue?
  const forceInt = Number.parseInt(manualOverrideTemperature.value?.toString(), 10);

  const requestData = {
    command: "SetTemp",
    data: {
      targetTemp: forceInt,
    },
  };

  webConn?.doPostRequest(requestData);
  // todo capture error
};

const changeOverrideOutput = (event: any) => {
  if (event.target.value === undefined) {
    return;
  }

  const forceInt = Number.parseInt(event.target.value.toString(), 10);

  const requestData = {
    command: "SetOverrideOutput",
    data: {
      output: forceInt,
    },
  };

  webConn?.doPostRequest(requestData);
  // todo capture error
};

const setStartDateNow = () => {
  const now = new Date();
  startDateTime.value = Math.floor(now.getTime() / 1000);
};

const start = async () => {
  actionError.value = "";
  const requestData = {
    command: "Start",
    data: {
      selectedMashSchedule: null as string | null,
      startMode: startMode.value,
      startTime: startTime.value,
    },
  };

  // reset all our data so we can start over
  currentTemps.value = [];
  executionSteps.value = [];
  rawData.value = [];
  notificationsShown.value = [];
  setStartDateNow();

  if (selectedMashSchedule.value != null) {
    requestData.data.selectedMashSchedule = selectedMashSchedule.value?.name;
  }

  const result = await webConn?.doPostRequest(requestData);
  if (result?.success === false) {
    actionError.value = result.message || t("control.action_failed");
    return;
  }
  await getData();
  // reset out running version so we can definitly get the new schedule
  lastRunningVersion.value = 0;
};

const stop = async () => {
  const requestData = {
    command: "Stop",
    data: null,
  };

  clearAllNotificationTimeouts();

  webConn?.doPostRequest(requestData);
  // todo capture error
};

const togglePauseResume = async () => {
  actionError.value = "";
  if (webConn == null || !scheduleIsActive.value || pauseTogglePending.value) {
    return;
  }

  pauseTogglePending.value = true;
  try {
    const result = await webConn.doPostRequest({
      command: "TogglePause",
      data: null,
    });
    if (!result.success) {
      actionError.value = result.message || t("control.action_failed");
      return;
    }
    await getData();
  } catch (error) {
    actionError.value = error instanceof Error ? error.message : String(error);
  } finally {
    pauseTogglePending.value = false;
  }
};

const toggleStir = async () => {
  if (webConn == null) {
    return;
  }
  actionError.value = "";
  try {
    const result = await webConn.doPostRequest({ command: "TogglePump", data: null });
    if (!result.success) {
      actionError.value = result.message || t("control.action_failed");
      return;
    }
    await getData();
  } catch (error) {
    actionError.value = error instanceof Error ? error.message : String(error);
  }
};

const advanceScheduleStep = async () => {
  actionError.value = "";
  if (webConn == null || !canAdvanceStep.value || !window.confirm(t("control.confirm_advance_step"))) {
    return;
  }

  try {
    const result = await webConn.doPostRequest({
      command: "AdvanceScheduleStep",
      data: null,
    });
    if (!result.success) {
      actionError.value = result.message || t("control.action_failed");
      return;
    }
    await getData();
  } catch (error) {
    actionError.value = error instanceof Error ? error.message : String(error);
  }
};

const saveBoilPower = async () => {
  if (webConn == null || !boilPowerDirty.value) {
    return;
  }
  actionError.value = "";
  try {
    const result = await webConn.doPostRequest({
      command: "SetBoilPowerPercent",
      data: { powerPercent: boilPowerPercent.value },
    });
    if (!result.success) {
      actionError.value = result.message || t("control.action_failed");
      return;
    }
    boilPowerDirty.value = false;
    await getData();
  } catch (error) {
    actionError.value = error instanceof Error ? error.message : String(error);
  }
};

const setBoilPowerMode = async (manualOverride: boolean | null) => {
  if (webConn == null || boilControlDisabled.value || manualOverride === null) {
    return;
  }
  actionError.value = "";
  try {
    const result = await webConn.doPostRequest({
      command: "SetBoilPowerMode",
      data: { manualOverride },
    });
    if (!result.success) {
      actionError.value = result.message || t("control.action_failed");
      return;
    }
    await getData();
  } catch (error) {
    actionError.value = error instanceof Error ? error.message : String(error);
  }
};

const toggleBoilSecondElement = async () => {
  if (webConn == null || boilControlDisabled.value) {
    return;
  }
  actionError.value = "";
  try {
    const result = await webConn.doPostRequest({
      command: "SetBoilSecondElement",
      data: { enabled: !boilSecondElementEnabled.value },
    });
    if (!result.success) {
      actionError.value = result.message || t("control.action_failed");
      return;
    }
    await getData();
  } catch (error) {
    actionError.value = error instanceof Error ? error.message : String(error);
  }
};

const acknowledgeSafetyTrip = async () => {
  if (webConn == null || !safetyTrip.value || !controlProbesHealthy.value || !levelSensorReady.value || safetyAcknowledgePending.value || !window.confirm(t("control.confirm_safety_acknowledge"))) {
    return;
  }
  actionError.value = "";
  safetyAcknowledgePending.value = true;
  try {
    const result = await webConn.doPostRequest({
      command: "AcknowledgeSafetyTrip",
      data: null,
    });
    if (!result.success) {
      actionError.value = result.message || t("control.action_failed");
      return;
    }
    await getData();
  } catch (error) {
    actionError.value = error instanceof Error ? error.message : String(error);
  } finally {
    safetyAcknowledgePending.value = false;
  }
};

const acknowledgeBoilAddition = async () => {
  if (webConn == null || !boilAdditionAlertActive.value || boilAdditionAcknowledgePending.value) {
    return;
  }
  actionError.value = "";
  boilAdditionAcknowledgePending.value = true;
  try {
    const result = await webConn.doPostRequest({
      command: "AcknowledgeBoilAddition",
      data: null,
    });
    if (!result.success) {
      actionError.value = result.message || t("control.action_failed");
      return;
    }
    await getData();
  } catch (error) {
    actionError.value = error instanceof Error ? error.message : String(error);
  } finally {
    boilAdditionAcknowledgePending.value = false;
  }
};

const confirmDoughIn = async () => {
  if (webConn == null || !doughInPending.value) {
    return;
  }
  actionError.value = "";
  try {
    const result = await webConn.doPostRequest({ command: "ConfirmDoughIn", data: null });
    if (!result.success) {
      actionError.value = result.message || t("control.action_failed");
      return;
    }
    await getData();
  } catch (error) {
    actionError.value = error instanceof Error ? error.message : String(error);
  }
};

const debounceTargetTemp = debounce(changeTargetTemp, 1000);

watch(() => manualOverrideTemperature.value, debounceTargetTemp);

watch(selectedMashSchedule, () => {
  // reset all our data so we can start over
  currentTemps.value = [];
  executionSteps.value = [];
  rawData.value = [];
  setStartDateNow();
});

const initChart = () => {
  ChartJS.register(Title, Tooltip, Legend, PointElement, LineElement, TimeScale, LinearScale, CategoryScale, Filler, annotationPlugin);
  chartInitDone.value = true;
};

const chartOptions = computed<any>(() => {
  let suggestedMin = 60;
  let suggestedMax = 105;
  // ajust min max when farenheit
  if (appStore.temperatureScale === TemperatureScale.Fahrenheit) {
    suggestedMin = 140;
    suggestedMax = 220;
  }

  const options = {
    responsive: true,
    maintainAspectRatio: false,
    animation: false, // Disable all animations, does weird things when adding data
    scales: {
      xAxis: {
        title: {
          display: true,
          text: t("control.time"),
          color: "#ffffff",
        },
        type: "time",
        time: {
          unit: "minute",
          displayFormats: {
            millisecond: "HH:mm",
            second: "HH:mm",
            minute: "HH:mm",
            hour: "HH:mm",
            day: "HH:mm",
            week: "HH:mm",
            month: "HH:mm",
            quarter: "HH:mm",
            year: "HH:mm",
          },
        },
        ticks: {
          color: "#ffffff",
        },
      },
      yAxis: {
        title: {
          display: true,
          text: appStore.tempUnit,
          color: "#ffffff",
        },
        type: "linear",
        suggestedMin,
        suggestedMax,
        ticks: {
          color: "#ffffff",
        },
        grid: { color: "#bdbdbc" },
      },
    },
    plugins: {
      annotation: {
        annotations: chartAnnotations.value,
      },
    },
  };

  return options;
});

onMounted(() => {
  // atm only used to render te schedule at the current time
  setStartDateNow();

  intervalId.value = setInterval(() => {
    getData();
  }, 3000);

  initChart();
});

onBeforeUnmount(() => {
  clearAllNotificationTimeouts();
  clearInterval(intervalId.value);
});

const displayStatus = computed(() => {
  if (status.value === "PAUSED") {
    return "PAUSED";
  }

  let ds = status.value;

  if (inOverTime.value) {
    ds += " (Overtime)";
  }

  if (boostStatus.value === BoostStatus.Boost) {
    ds += " (Boost)";
  }

  if (boostStatus.value === BoostStatus.Rest) {
    ds += " (Boost Rest)";
  }

  return ds;
});

const labelTargetTemp = computed(() => {
  if (selectedMashSchedule.value == null) {
    return `${t("control.set_target")} (${appStore.tempUnit})`;
  }

  return `${t("control.set_target_override")} (${appStore.tempUnit})`;
});
</script>

<template>
  <v-dialog v-model="notificationDialog" max-width="500px">
    <v-card>
      <v-toolbar density="compact" color="dialog-header">
        <v-toolbar-title>{{ notificationDialogTitle }}</v-toolbar-title>
      </v-toolbar>

      <v-card-text v-html="notificationDialogText" />

      <v-card-actions>
        <v-spacer />
        <v-btn color="blue-darken-1" variant="text" @click="notificationDialog = false">
          Close
        </v-btn>
      </v-card-actions>
    </v-card>
  </v-dialog>

  <v-container class="spacing-playground pa-6" fluid>
    <v-alert v-if="safetyTrip" type="error" variant="tonal" prominent class="mb-4">
      <div class="d-flex align-center justify-space-between flex-wrap ga-3">
        <div>
          <div class="text-h6">{{ $t("control.safety_trip_title") }}</div>
          <div>{{ safetyTripReason || $t("control.safety_trip_default") }}</div>
          <div class="text-caption">{{ $t("control.safety_trip_paused") }}</div>
        </div>
        <v-btn
          color="error"
          variant="flat"
          :disabled="!controlProbesHealthy || !levelSensorReady || safetyAcknowledgePending"
          :loading="safetyAcknowledgePending"
          @click="acknowledgeSafetyTrip">
          {{ $t("control.acknowledge_safety_trip") }}
        </v-btn>
      </div>
    </v-alert>
    <v-alert v-if="boilAdditionAlertActive" type="warning" variant="tonal" prominent class="mb-4">
      <div class="d-flex align-center justify-space-between flex-wrap ga-3">
        <div>
          <div class="text-h6">{{ $t("control.addition_alert_title") }}</div>
          <div v-for="addition in activeBoilAdditionAlerts" :key="`${addition.scheduleStepIndex}-${addition.name}`">
            {{ addition.name }}
          </div>
        </div>
        <v-btn
          color="warning"
          variant="flat"
          :disabled="boilAdditionAcknowledgePending"
          :loading="boilAdditionAcknowledgePending"
          @click="acknowledgeBoilAddition">
          {{ $t("control.addition_alert_acknowledge") }}
        </v-btn>
      </div>
    </v-alert>
    <v-alert v-if="probeDifferentialInterlock" type="warning" variant="tonal" class="mb-4">
      {{ $t("control.probe_differential_hold") }}
    </v-alert>
    <v-alert v-if="pumpRestInterlock" type="info" variant="tonal" class="mb-4">
      {{ $t("control.pump_rest_hold") }}
    </v-alert>
    <v-alert
      v-if="levelSensorEnabled"
      :type="levelSensorReady ? 'success' : 'error'"
      variant="tonal"
      class="mb-4">
      {{ levelSensorReady ? $t("control.level_sensor_wet") : $t("control.level_sensor_dry") }}
    </v-alert>
    <v-alert v-if="delayedStartArmed && scheduledStartAt" type="info" variant="tonal" class="mb-4">
      {{ $t("control.schedule_armed", [new Date(scheduledStartAt * 1000).toLocaleString()]) }}
    </v-alert>
    <v-alert v-if="doughInPending" type="success" variant="tonal" prominent class="mb-4">
      <div class="d-flex align-center justify-space-between flex-wrap ga-3">
        <div>{{ $t("control.dough_in_prompt") }}</div>
        <v-btn color="success" variant="flat" @click="confirmDoughIn">{{ $t("control.confirm_dough_in") }}</v-btn>
      </div>
    </v-alert>
    <v-alert v-if="actionError" type="error" closable class="mb-4" @click:close="actionError = ''">
      {{ actionError }}
    </v-alert>
    <v-card v-if="boilStepActive" variant="outlined" class="mb-4">
      <v-card-title>{{ $t("control.addition_checklist") }}</v-card-title>
      <v-card-text>
        <div>{{ $t("control.boil_remaining") }}: {{ formatCountdown(remainingBoilSeconds) }}</div>
        <div v-if="nextBoilAddition">
          {{ $t("control.addition_countdown").replace("{0}", formatCountdown(nextBoilAddition.secondsUntil)) }}
        </div>
        <v-list v-if="currentBoilAdditions.length" density="compact">
          <v-list-item v-for="addition in currentBoilAdditions" :key="`${addition.scheduleStepIndex}-${addition.name}`">
            <template #prepend>
              <v-icon
                :color="addition.acknowledged ? 'success' : undefined"
                :icon="addition.acknowledged ? 'mdi-check-circle' : 'mdi-circle-outline'" />
            </template>
            <v-list-item-title>{{ addition.name }}</v-list-item-title>
            <v-list-item-subtitle>
              {{ addition.alerted && !addition.acknowledged
                ? $t("control.addition_due")
                : `${addition.timeRemainingMinutes} min remaining — ${formatCountdown(addition.secondsUntil)}` }}
            </v-list-item-subtitle>
          </v-list-item>
        </v-list>
      </v-card-text>
    </v-card>
    <v-form fast-fail @submit.prevent>
      <v-row style="height: 50vh">
        <Line v-if="chartInitDone && chartData" :options="chartOptions" :data="chartData" />
      </v-row>
      <v-row>
        <v-col cols="12" md="3">
          <v-text-field v-model="displayStatus" readonly :label="$t('control.status')" />
        </v-col>
        <v-col cols="12" md="3">
          <v-text-field v-model="temperature" readonly :label="`${$t('control.temperature')} (${appStore.tempUnit})`" />
        </v-col>
        <v-col cols="12" md="3">
          <v-text-field v-model="targetTemperature" readonly :label="`${$t('control.target')} (${appStore.tempUnit})`" />
        </v-col>
        <v-col cols="12" md="3">
          <v-text-field v-model="manualOverrideTemperature" @focus="focussedField = 'manualOverrideTemperature'" @blur="focussedField = ''" type="number" :label="labelTargetTemp" />
        </v-col>
      </v-row>
      <v-row>
        <v-col cols="12" md="6">
          <v-select
            :label="$t('control.mashSchedule')"
            :readonly="status !== 'Idle'"
            v-model="selectedMashSchedule"
            :items="appStore.mashSchedules"
            item-title="name"
            :filled="appStore.mashSchedules"
            :clearable="status === 'Idle'"
            return-object />
        </v-col>
        <v-col cols="12" md="3">
          <v-text-field
            v-model.number="outputPercent"
            type="number"
            :label="$t('control.output')"
            readonly />
        </v-col>
        <v-col cols="12" md="3">
          
        </v-col>

      </v-row>
      <v-row>
        <v-col cols="12" md="3">
          <v-select
            v-model="startMode"
            :items="[
              { title: $t('control.start_now'), value: 'now' },
              { title: $t('control.start_at'), value: 'startAt' },
              { title: $t('control.ready_at'), value: 'readyAt' },
            ]"
            item-title="title"
            item-value="value"
            :label="$t('control.schedule_start_mode')"
            :disabled="status !== 'Idle'" />
        </v-col>
        <v-col v-if="startMode !== 'now'" cols="12" md="3">
          <v-text-field v-model="startTime" type="time" :label="$t('control.start_time')" :disabled="status !== 'Idle'" />
        </v-col>
        <v-col cols="12" md="2">
          <v-btn v-if="status === 'Idle' || status === 'SAFETY TRIP'" color="success" class="mt-4" block :disabled="safetyTrip" @click="start"> {{ $t('control.start') }} </v-btn>
          <v-btn v-else color="error" class="mt-4" block @click="stop"> {{ $t('control.stop') }} </v-btn>
        </v-col>
        <v-col cols="12" md="2">
          <v-btn
            color="info"
            class="mt-4"
            block
            :disabled="!scheduleIsActive || pauseTogglePending || safetyTrip"
            @click="togglePauseResume">
            {{ status === 'PAUSED' ? $t('control.resume') : $t('control.pause') }}
          </v-btn>
        </v-col>
        <v-col cols="12" md="2">
          <v-btn color="warning" class="mt-4" block :disabled="!canAdvanceStep || safetyTrip" @click="advanceScheduleStep">
            {{ $t('control.advance_step') }}
          </v-btn>
        </v-col>
      </v-row>

      <v-row>
        <v-col cols="12" md="3">
          <v-text-field
            v-model.number="manualOverrideOutput"
            type="number"
            :label="$t('control.override_output')"
            readonly />
        </v-col>
        <v-col cols="12" md="3">
          <v-text-field type="number" :label="$t('control.set_override_output')" @change="changeOverrideOutput" />
        </v-col>

      </v-row>

      <div class="text-subtitle-2 mt-6 mb-2">{{ $t("control.heating_elements") }}</div>
      <v-divider :thickness="7" />
      <v-row class="mt-2">
        <v-col v-for="heater in heaterOutputs" :key="heater.pin" cols="12" md="4">
          <v-card variant="outlined">
            <v-card-title>{{ heater.name }} (GPIO {{ heater.pin }})</v-card-title>
            <v-card-text>
              <div>{{ $t("control.element_status") }}: {{ heater.on ? $t("control.element_on") : $t("control.element_off") }}</div>
              <div>{{ $t("control.element_duty") }}: {{ heater.duty }}%</div>
              <div>{{ $t("control.element_power") }}: {{ heater.powerWattage }} W / {{ heater.wattage }} W</div>
            </v-card-text>
          </v-card>
        </v-col>
        <v-col cols="12" md="4">
          <v-card variant="outlined">
            <v-card-title>{{ $t("control.combined_power") }}</v-card-title>
            <v-card-text class="text-h5">{{ combinedWattage }} W</v-card-text>
          </v-card>
        </v-col>
      </v-row>
      <v-row>
        <v-col cols="12" md="4">
          <v-switch
            :model-value="boilPowerManualOverride"
            :label="boilPowerManualOverride ? $t('control.boil_manual_override') : $t('control.boil_pid_auto')"
            color="primary"
            :disabled="boilControlDisabled"
            @update:model-value="setBoilPowerMode" />
        </v-col>
        <v-col cols="12" md="6">
          <v-slider
            v-model="boilPowerPercent"
            :label="$t('control.boil_power')"
            min="0"
            max="100"
            step="1"
            thumb-label="always"
            :disabled="boilControlDisabled || !boilPowerManualOverride"
            @update:model-value="boilPowerDirty = true"
            @end="saveBoilPower" />
        </v-col>
        <v-col cols="12" md="2">
          <v-btn
            class="mt-2"
            block
            :color="boilSecondElementEnabled ? 'error' : 'success'"
            :disabled="boilControlDisabled"
            @click="toggleBoilSecondElement">
            {{ boilSecondElementEnabled ? $t("control.boil_element_off") : $t("control.boil_element_on") }}
          </v-btn>
        </v-col>
      </v-row>

      <div class="text-subtitle-2 mt-4 mb-2">{{ $t('control.stir_control') }}</div>
      <v-divider :thickness="7" />

      <v-row>
        <v-col cols="12" md="3">
          <v-text-field v-model="stirStatus" readonly :label="$t('control.status')" />
        </v-col>
        <v-col cols="12" md="3">
          <v-btn
            :color="stirIsRunning ? 'error' : 'success'"
            class="mt-2"
            block
            :disabled="stirToggleDisabled"
            @click="toggleStir">
            {{ stirIsRunning ? $t('control.stir_off') : $t('control.stir_on') }}
          </v-btn>
        </v-col>
      </v-row>

      <v-row>

        <v-col cols="12" md="">

          <v-range-slider
            v-model="stirInterval"
            :label="$t('control.interval')"
            step="1"
            thumb-label="always"
            :max="stirMax">
            <template v-slot:append>
              <v-text-field
                v-model.number="stirMax"
                hide-details
                single-line
                type="number"
                variant="outlined"
                style="width: 70px"
                density="compact"
                :label="$t('control.timespan')" />
            </template>
          </v-range-slider>

        </v-col>
      </v-row>

    </v-form>
  </v-container>
</template>
