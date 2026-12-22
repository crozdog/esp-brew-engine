<script lang="ts" setup>
import ConfigurationBackup from "@/components/ConfigurationBackup.vue";
import WebConn from "@/helpers/webConn";
import { ISystemSettings } from "@/interfaces/ISystemSettings";
import { mdiHelp } from "@mdi/js";
import { inject, onBeforeUnmount, onMounted, ref } from "vue";
import { useI18n } from "vue-i18n";
const { t } = useI18n({ useScope: "global" });

const webConn = inject<WebConn>("webConn");

const systemSettings = ref<ISystemSettings>({
  // add default value, vue has issues with null values atm
  onewirePin: 0,
  displaySclPin: 0,
  displaySdaPin: 0,
  displayAddress: 39,
  stirPin: 0,
  stirButtonPin: 13,
  scheduleButtonPin: 14,
  nextScheduleButtonPin: 26,
  advanceStepButtonPin: 27,
  buzzerPin: 0,
  buzzerTime: 2,
  invertOutputs: false,
  mqttUri: "",
  temperatureScale: 0,
  rampThresholdC: 3,
  boilTriggerC: 98.5,
  boilSoftStartPowerPercent: 65,
  boilSoftStartDurationMin: 5,
  boilSteadyPowerPercent: 85,
  sensorFaultTimeoutSec: 3,
  probeMinC: -5,
  probeMaxC: 115,
  dryRunDutyThresholdPercent: 50,
  dryRunActiveTimeSec: 60,
  dryRunDualRiseCPerMin: 15,
  dryRunSingleRiseCPerMin: 8,
  dryRunNoRiseMinC: 0.2,
  dryRunNoRiseTimeSec: 180,
  dryRunNoRiseMaxTempC: 95,
  probeDifferentialLimitC: 3.5,
  batchVolumeLitres: 40,
  timezone: "AEST-10",
  brewfatherUserId: "",
  brewfatherApiKey: "",
  levelSensorPin: 0,
  levelSensorActiveLow: true,
  notifyProvider: "ntfy",
  ntfyServer: "https://ntfy.sh",
  ntfyTopic: "",
  ntfyToken: "",
  telegramBotToken: "",
  telegramChatId: "",
  notifyStrikeReady: true,
  notifyHopAlert: true,
  notifyStepComplete: true,
  notifyBrewComplete: true,
  notifySafetyTrip: true,
});

// is same as enum TemperatureScale, but this wel never change, converting enum to options would be wastefull
const temperatureScales = [
  { title: t("systemSettings.celsius"), value: 0 },
  { title: t("systemSettings.fahrenheit"), value: 1 },
];

const alert = ref<string>("");
const alertType = ref<"error" | "success" | "warning" | "info">("info");

const dialogFactoryReset = ref<boolean>(false);
const notificationTestBusy = ref(false);
const notificationTestMessage = ref("");
const notificationTestSuccess = ref<boolean | null>(null);

const getData = async () => {
  const requestData = {
    command: "GetSystemSettings",
    data: null,
  };

  const apiResult = await webConn?.doPostRequest(requestData);

  if (apiResult === undefined || apiResult.success === false) {
    return;
  }
  systemSettings.value = apiResult.data;
};

onMounted(() => {
  getData();
});

onBeforeUnmount(() => {});

const sendTestNotification = async () => {
  notificationTestBusy.value = true;
  notificationTestMessage.value = "";
  notificationTestSuccess.value = null;
  try {
    const response = await fetch(`${webConn?.rootUrl ?? "/"}api/notifications/test`, {
      method: "POST",
      headers: { "Content-Type": "application/json" },
      body: JSON.stringify({
        notifyProvider: systemSettings.value.notifyProvider,
        ntfyServer: systemSettings.value.ntfyServer,
        ntfyTopic: systemSettings.value.ntfyTopic,
        ntfyToken: systemSettings.value.ntfyToken,
        telegramBotToken: systemSettings.value.telegramBotToken,
        telegramChatId: systemSettings.value.telegramChatId,
      }),
    });
    const result: { ok?: boolean; message?: string } = await response.json();
    notificationTestSuccess.value = response.ok && result.ok === true;
    notificationTestMessage.value = result.message ?? t("systemSettings.notification_test_unknown");
  } catch (error) {
    notificationTestSuccess.value = false;
    notificationTestMessage.value = error instanceof Error ? error.message : String(error);
  } finally {
    notificationTestBusy.value = false;
  }
};

const save = async () => {
  if (systemSettings.value == null) {
    return;
  }

  const requestData = {
    command: "SaveSystemSettings",
    data: systemSettings.value,
  };

  const result = await webConn?.doPostRequest(requestData);
  if (result?.message != null) {
    alert.value = result?.message;
    alertType.value = "warning";
    window.scrollTo(0, 0);
  }
};

const recovery = async () => {
  const requestData = {
    command: "BootIntoRecovery",
  };

  const result = await webConn?.doPostRequest(requestData);
  if (result?.message != null) {
    alertType.value = "warning";
    alert.value = result?.message;
    window.scrollTo(0, 0);
  }

  if (result?.success) {
    setTimeout(() => {
      document.location.href = "/";
    }, 10000);
  }
};

const reboot = async () => {
  const requestData = {
    command: "Reboot",
  };

  const result = await webConn?.doPostRequest(requestData);
  if (result?.message != null) {
    alertType.value = "warning";
    alert.value = result?.message;
    window.scrollTo(0, 0);
  }

  if (result?.success) {
    setTimeout(() => {
      document.location.href = "/";
    }, 10000);
  }
};

const factoryReset = async () => {
  const requestData = {
    command: "FactoryReset",
  };

  dialogFactoryReset.value = false;

  const result = await webConn?.doPostRequest(requestData);
  if (result?.message != null) {
    alertType.value = "warning";
    alert.value = result?.message;
    window.scrollTo(0, 0);
  }

  if (result?.success) {
    setTimeout(() => {
      document.location.href = "/";
    }, 10000);
  }
};

const scaleChanged = () => {
  alertType.value = "info";
  alert.value = t("systemSettings.mash_cant_be_converted");
};
</script>

<template>
  <v-container class="spacing-playground pa-6" fluid>
    <v-alert :type="alertType" v-if="alert" closable @click:close="alert = ''">{{ alert }}</v-alert>
    <v-form fast-fail @submit.prevent>

      <v-row>
        <v-col cols="12" md="3">
          <v-text-field requierd v-model.number="systemSettings.onewirePin" :label='t("systemSettings.onewire_pin")'>
            <template v-slot:append>
              <v-tooltip :text='t("systemSettings.onewire_pin_tooltip")'>
                <template v-slot:activator="{ props }">
                  <v-icon size="small" v-bind="props">{{ mdiHelp }}</v-icon>
                </template>
              </v-tooltip>
            </template>
          </v-text-field>
        </v-col>
      </v-row>

      <v-row>
        <v-col cols="12" md="3">
          <v-text-field v-model.number="systemSettings.displaySclPin" :label='t("systemSettings.display_scl_pin")'>
            <template v-slot:append>
              <v-tooltip :text='t("systemSettings.display_scl_pin_tooltip")'>
                <template v-slot:activator="{ props }">
                  <v-icon size="small" v-bind="props">{{ mdiHelp }}</v-icon>
                </template>
              </v-tooltip>
            </template>
          </v-text-field>
        </v-col>
        <v-col cols="12" md="3">
          <v-text-field v-model.number="systemSettings.displaySdaPin" :label='t("systemSettings.display_sda_pin")'>
            <template v-slot:append>
              <v-tooltip :text='t("systemSettings.display_sda_pin_tooltip")'>
                <template v-slot:activator="{ props }">
                  <v-icon size="small" v-bind="props">{{ mdiHelp }}</v-icon>
                </template>
              </v-tooltip>
            </template>
          </v-text-field>
        </v-col>
        <v-col cols="12" md="3">
          <v-text-field type="number" min="8" max="119" v-model.number="systemSettings.displayAddress"
            :label='t("systemSettings.display_address")'>
            <template v-slot:append>
              <v-tooltip :text='t("systemSettings.display_address_tooltip")'>
                <template v-slot:activator="{ props }">
                  <v-icon size="small" v-bind="props">{{ mdiHelp }}</v-icon>
                </template>
              </v-tooltip>
            </template>
          </v-text-field>
        </v-col>
      </v-row>

      <v-row>
        <v-col cols="12" md="3">
          <v-text-field v-model.number="systemSettings.stirPin" :label='t("systemSettings.stir_pin")'>
            <template v-slot:append>
              <v-tooltip :text='t("systemSettings.stir_pin_tooltip")'>
                <template v-slot:activator="{ props }">
                  <v-icon size="small" v-bind="props">{{ mdiHelp }}</v-icon>
                </template>
              </v-tooltip>
            </template>
          </v-text-field>
        </v-col>
        <v-col cols="12" md="3">
          <v-text-field type="number" min="0" max="33" v-model.number="systemSettings.stirButtonPin"
            :label='t("systemSettings.stir_button_pin")'>
            <template v-slot:append>
              <v-tooltip :text='t("systemSettings.button_pin_tooltip")'>
                <template v-slot:activator="{ props }">
                  <v-icon size="small" v-bind="props">{{ mdiHelp }}</v-icon>
                </template>
              </v-tooltip>
            </template>
          </v-text-field>
        </v-col>
      </v-row>

      <v-row>
        <v-col cols="12" md="3">
          <v-text-field
            v-model.number="systemSettings.levelSensorPin"
            type="number"
            min="0"
            max="33"
            :label='t("systemSettings.level_sensor_pin")' />
        </v-col>
        <v-col cols="12" md="3">
          <v-select
            v-model="systemSettings.levelSensorActiveLow"
            :items="[
              { title: t('systemSettings.level_active_low'), value: true },
              { title: t('systemSettings.level_active_high'), value: false },
            ]"
            :label='t("systemSettings.level_sensor_polarity")' />
        </v-col>
      </v-row>
      <v-alert type="info" density="compact" variant="tonal" class="mb-4">
        {{ t("systemSettings.level_sensor_restart_notice") }}
      </v-alert>

      <v-row>
        <v-col cols="12" md="3">
          <v-text-field type="number" min="0" max="33" v-model.number="systemSettings.scheduleButtonPin"
            :label='t("systemSettings.schedule_button_pin")'>
            <template v-slot:append>
              <v-tooltip :text='t("systemSettings.button_pin_tooltip")'>
                <template v-slot:activator="{ props }">
                  <v-icon size="small" v-bind="props">{{ mdiHelp }}</v-icon>
                </template>
              </v-tooltip>
            </template>
          </v-text-field>
        </v-col>
        <v-col cols="12" md="3">
          <v-text-field type="number" min="0" max="33" v-model.number="systemSettings.nextScheduleButtonPin"
            :label='t("systemSettings.pause_resume_button_pin")'>
            <template v-slot:append>
              <v-tooltip :text='t("systemSettings.button_pin_tooltip")'>
                <template v-slot:activator="{ props }">
                  <v-icon size="small" v-bind="props">{{ mdiHelp }}</v-icon>
                </template>
              </v-tooltip>
            </template>
          </v-text-field>
        </v-col>
        <v-col cols="12" md="3">
          <v-text-field type="number" min="0" max="33" v-model.number="systemSettings.advanceStepButtonPin"
            :label='t("systemSettings.advance_step_button_pin")'>
            <template v-slot:append>
              <v-tooltip :text='t("systemSettings.button_pin_tooltip")'>
                <template v-slot:activator="{ props }">
                  <v-icon size="small" v-bind="props">{{ mdiHelp }}</v-icon>
                </template>
              </v-tooltip>
            </template>
          </v-text-field>
        </v-col>
      </v-row>

      <v-row>
        <v-col cols="12" md="3">
          <v-text-field v-model.number="systemSettings.buzzerPin" :label='t("systemSettings.buzzer_pin")'>
            <template v-slot:append>
              <v-tooltip :text='t("systemSettings.buzzer_pin_tooltip")'>
                <template v-slot:activator="{ props }">
                  <v-icon size="small" v-bind="props">{{ mdiHelp }}</v-icon>
                </template>
              </v-tooltip>
            </template>
          </v-text-field>
        </v-col>
        <v-col cols="12" md="3">
          <v-text-field v-model.number="systemSettings.buzzerTime" :label='t("systemSettings.buzzer_time")'>
            <template v-slot:append>
              <v-tooltip :text='t("systemSettings.buzzer_time_tooltip")'>
                <template v-slot:activator="{ props }">
                  <v-icon size="small" v-bind="props">{{ mdiHelp }}</v-icon>
                </template>
              </v-tooltip>
            </template>
          </v-text-field>
        </v-col>
      </v-row>

      <v-row>
        <v-col cols="12" md="3">
          <v-checkbox v-model="systemSettings.invertOutputs" :label='t("systemSettings.invert")'>
            <template v-slot:append>
              <v-tooltip :text='t("systemSettings.invert_tooltip")'>
                <template v-slot:activator="{ props }">
                  <v-icon size="small" v-bind="props">{{ mdiHelp }}</v-icon>
                </template>
              </v-tooltip>
            </template>
          </v-checkbox>
        </v-col>
      </v-row>

      <v-row>
        <v-col cols="12" md="3">
          <v-text-field v-model="systemSettings.mqttUri" placeholder="mqtt://user:password@192.168.0.1:1883"
            :label='t("systemSettings.mqtt_uri")'>
            <template v-slot:append>
              <v-tooltip :text='t("systemSettings.mqtt_tooltip")'>
                <template v-slot:activator="{ props }">
                  <v-icon size="small" v-bind="props">{{ mdiHelp }}</v-icon>
                </template>
              </v-tooltip>
            </template>
          </v-text-field>
        </v-col>
      </v-row>

      <v-row>
        <v-col cols="12" md="3">
          <v-select :label='t("systemSettings.temperature_scale")' v-model="systemSettings.temperatureScale"
            :items="temperatureScales" @blur="scaleChanged" />
        </v-col>
      </v-row>

      <div class="text-subtitle-2 mt-6 mb-2">{{ t("systemSettings.power_safety") }}</div>
      <v-divider :thickness="4" />
      <v-row class="mt-2">
        <v-col cols="12" md="3">
          <v-text-field v-model.number="systemSettings.rampThresholdC" type="number" min="0.1" max="20" step="0.1"
            :label='t("systemSettings.ramp_threshold")' />
        </v-col>
        <v-col cols="12" md="3">
          <v-text-field v-model.number="systemSettings.boilTriggerC" type="number" min="90" max="110" step="0.1"
            :label='t("systemSettings.boil_trigger")' />
        </v-col>
        <v-col cols="12" md="3">
          <v-text-field v-model.number="systemSettings.boilSoftStartPowerPercent" type="number" min="0" max="100"
            :label='t("systemSettings.boil_soft_start_power")' />
        </v-col>
        <v-col cols="12" md="3">
          <v-text-field v-model.number="systemSettings.boilSoftStartDurationMin" type="number" min="1" max="30"
            :label='t("systemSettings.boil_soft_start_duration")' />
        </v-col>
      </v-row>
      <v-row>
        <v-col cols="12" md="3">
          <v-text-field v-model.number="systemSettings.boilSteadyPowerPercent" type="number" min="0" max="100"
            :label='t("systemSettings.boil_steady_power")' />
        </v-col>
        <v-col cols="12" md="3">
          <v-text-field v-model.number="systemSettings.sensorFaultTimeoutSec" type="number" min="1" max="30"
            :label='t("systemSettings.sensor_fault_timeout")' />
        </v-col>
        <v-col cols="12" md="3">
          <v-text-field v-model.number="systemSettings.probeMinC" type="number" min="-20" max="20"
            :label='t("systemSettings.probe_min_c")' />
        </v-col>
        <v-col cols="12" md="3">
          <v-text-field v-model.number="systemSettings.probeMaxC" type="number" min="80" max="125"
            :label='t("systemSettings.probe_max_c")' />
        </v-col>
      </v-row>
      <v-row>
        <v-col cols="12" md="3">
          <v-text-field v-model.number="systemSettings.dryRunDutyThresholdPercent" type="number" min="50" max="99"
            :label='t("systemSettings.dry_run_duty_threshold")' />
        </v-col>
        <v-col cols="12" md="3">
          <v-text-field v-model.number="systemSettings.dryRunActiveTimeSec" type="number" min="30" max="600"
            :label='t("systemSettings.dry_run_monitor_delay")' />
        </v-col>
        <v-col cols="12" md="3">
          <v-text-field v-model.number="systemSettings.dryRunDualRiseCPerMin" type="number" min="1" max="40"
            :label='t("systemSettings.dry_run_dual_rate")' />
        </v-col>
        <v-col cols="12" md="3">
          <v-text-field v-model.number="systemSettings.dryRunSingleRiseCPerMin" type="number" min="1" max="40"
            :label='t("systemSettings.dry_run_single_rate")' />
        </v-col>
      </v-row>
      <v-row>
        <v-col cols="12" md="3">
          <v-text-field v-model.number="systemSettings.dryRunNoRiseMinC" type="number" min="0.1" max="5" step="0.1"
            :label='t("systemSettings.dry_run_minimum_rise")' />
        </v-col>
        <v-col cols="12" md="3">
          <v-text-field v-model.number="systemSettings.dryRunNoRiseTimeSec" type="number" min="60" max="600"
            :label='t("systemSettings.dry_run_no_rise_window")' />
        </v-col>
        <v-col cols="12" md="3">
          <v-text-field v-model.number="systemSettings.dryRunNoRiseMaxTempC" type="number" min="80" max="110"
            :label='t("systemSettings.dry_run_no_rise_max_temp")' />
        </v-col>
        <v-col cols="12" md="3" class="d-flex align-center">
          <span class="text-caption">{{ t("systemSettings.probe_invalid_values") }}</span>
        </v-col>
      </v-row>
      <div class="text-subtitle-2 mt-6 mb-2">{{ t("systemSettings.brew_timing") }}</div>
      <v-divider :thickness="4" />
      <v-row class="mt-2">
        <v-col cols="12" md="3">
          <v-text-field
            v-model.number="systemSettings.probeDifferentialLimitC"
            type="number"
            min="0.5"
            max="15"
            step="0.1"
            :label='t("systemSettings.probe_differential_limit")' />
        </v-col>
        <v-col cols="12" md="3">
          <v-text-field
            v-model.number="systemSettings.batchVolumeLitres"
            type="number"
            min="1"
            max="1000"
            step="0.5"
            :label='t("systemSettings.batch_volume")' />
        </v-col>
        <v-col cols="12" md="3">
          <v-text-field
            v-model="systemSettings.timezone"
            :label='t("systemSettings.timezone")'
            placeholder="AEST-10" />
        </v-col>
      </v-row>

      <v-card variant="outlined" class="mt-6">
        <v-card-title>{{ t("systemSettings.brewfather_title") }}</v-card-title>
        <v-card-text>
          <v-row>
            <v-col cols="12" md="6">
              <v-text-field
                v-model="systemSettings.brewfatherUserId"
                autocomplete="username"
                :label='t("systemSettings.brewfather_user_id")' />
            </v-col>
            <v-col cols="12" md="6">
              <v-text-field
                v-model="systemSettings.brewfatherApiKey"
                type="password"
                autocomplete="new-password"
                :label='t("systemSettings.brewfather_api_key")' />
            </v-col>
          </v-row>
        </v-card-text>
      </v-card>

      <v-card variant="outlined" class="mt-6">
        <v-card-title>{{ t("systemSettings.push_notifications") }}</v-card-title>
        <v-card-text>
          <v-row>
            <v-col cols="12" md="4">
              <v-select
                v-model="systemSettings.notifyProvider"
                :items="[
                  { title: t('systemSettings.notify_provider_none'), value: 'none' },
                  { title: 'ntfy.sh', value: 'ntfy' },
                  { title: 'Telegram', value: 'telegram' },
                  { title: t('systemSettings.notify_provider_both'), value: 'both' },
                ]"
                :label='t("systemSettings.notify_provider")' />
            </v-col>
          </v-row>

          <v-row v-if="systemSettings.notifyProvider === 'ntfy' || systemSettings.notifyProvider === 'both'">
            <v-col cols="12"><div class="text-subtitle-2">{{ t("systemSettings.ntfy_settings") }}</div></v-col>
            <v-col cols="12" md="4">
              <v-text-field v-model="systemSettings.ntfyServer" :label='t("systemSettings.ntfy_server")' placeholder="https://ntfy.sh" />
            </v-col>
            <v-col cols="12" md="4">
              <v-text-field v-model="systemSettings.ntfyTopic" :label='t("systemSettings.ntfy_topic")' placeholder="my-private-brew-topic" />
            </v-col>
            <v-col cols="12" md="4">
              <v-text-field v-model="systemSettings.ntfyToken" type="password" autocomplete="new-password" :label='t("systemSettings.ntfy_token")' />
            </v-col>
          </v-row>

          <v-row v-if="systemSettings.notifyProvider === 'telegram' || systemSettings.notifyProvider === 'both'">
            <v-col cols="12"><div class="text-subtitle-2">{{ t("systemSettings.telegram_settings") }}</div></v-col>
            <v-col cols="12" md="6">
              <v-text-field v-model="systemSettings.telegramBotToken" type="password" autocomplete="new-password" :label='t("systemSettings.telegram_bot_token")' />
            </v-col>
            <v-col cols="12" md="6">
              <v-text-field v-model="systemSettings.telegramChatId" :label='t("systemSettings.telegram_chat_id")' />
            </v-col>
          </v-row>

          <div class="text-subtitle-2 mt-2 mb-2">{{ t("systemSettings.notification_triggers") }}</div>
          <v-row>
            <v-col cols="12" md="6"><v-checkbox v-model="systemSettings.notifyStrikeReady" hide-details :label='t("systemSettings.notify_strike_ready")' /></v-col>
            <v-col cols="12" md="6"><v-checkbox v-model="systemSettings.notifyHopAlert" hide-details :label='t("systemSettings.notify_hop_alert")' /></v-col>
            <v-col cols="12" md="6"><v-checkbox v-model="systemSettings.notifyStepComplete" hide-details :label='t("systemSettings.notify_step_complete")' /></v-col>
            <v-col cols="12" md="6"><v-checkbox v-model="systemSettings.notifyBrewComplete" hide-details :label='t("systemSettings.notify_brew_complete")' /></v-col>
            <v-col cols="12" md="6"><v-checkbox v-model="systemSettings.notifySafetyTrip" hide-details :label='t("systemSettings.notify_safety_trip")' /></v-col>
          </v-row>

          <v-row align="center">
            <v-col cols="12" md="4">
              <v-btn color="primary" :loading="notificationTestBusy" :disabled="systemSettings.notifyProvider === 'none'" @click="sendTestNotification">
                {{ t("systemSettings.send_test_notification") }}
              </v-btn>
            </v-col>
            <v-col cols="12" md="8">
              <v-alert v-if="notificationTestMessage" :type="notificationTestSuccess ? 'success' : 'error'" density="compact">
                {{ notificationTestMessage }}
              </v-alert>
            </v-col>
          </v-row>
        </v-card-text>
      </v-card>

      <v-row>
        <v-col cols="12" md="3">
          <v-btn color="success" class="mt-4 mr-2" @click="save">{{ t("general.save") }} </v-btn>
        </v-col>
      </v-row>

      <v-row>
        <v-col cols="12" md="12" />
      </v-row>

      <v-row>
        <v-col cols="12" md="3">
          <v-btn name="reboot" color="warning" variant="outlined" class="mt-4 mr-2" @click="reboot">
            {{ t("systemSettings.reboot") }} </v-btn>
        </v-col>
        <v-col cols="12" md="3">
          <v-btn name="factoryreset" color="error" variant="outlined" class="mt-4 mr-2"
            @click="dialogFactoryReset = true">
            {{ t("systemSettings.factory_reset") }} </v-btn>

          <v-dialog v-model="dialogFactoryReset" max-width="500px">
            <v-card>
              <v-card-title class="text-h5">{{ t("systemSettings.factory_reset_title") }}</v-card-title>
              <v-card-text>{{ t("systemSettings.factory_reset_text") }}</v-card-text>
              <v-card-actions>
                <v-spacer />
                <v-btn variant="outlined" @click="dialogFactoryReset = false">{{ t("systemSettings.factory_reset_no")
                  }}</v-btn>
                <v-btn variant="outlined" color="red" @click="factoryReset">{{ t("systemSettings.factory_reset_yes")
                  }}</v-btn>
                <v-spacer />
              </v-card-actions>
            </v-card>
          </v-dialog>
        </v-col>
      </v-row>

      <v-row>
        <v-col cols="12" md="12">
          <label for="recovery">{{ t("systemSettings.recovery_text") }}</label>
          <br />
          <v-btn name="recovery" color="warning" variant="outlined" class="mt-4 mr-2" @click="recovery">
            {{ t("systemSettings.recovery") }} </v-btn>
        </v-col>
      </v-row>
    </v-form>
    <ConfigurationBackup />
  </v-container>
</template>
