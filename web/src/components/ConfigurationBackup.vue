<script lang="ts" setup>
import type WebConn from "@/helpers/webConn";
import type { IApiResult } from "@/interfaces/IApiResult";
import type { IBoilAddition } from "@/interfaces/IBoilAddition";
import type { IClientSettings } from "@/interfaces/IClientSettings";
import type { IHeater } from "@/interfaces/IHeater";
import type { IMashSchedule } from "@/interfaces/IMashSchedule";
import type { INotification } from "@/interfaces/INotification";
import type { IPidSettings } from "@/interfaces/IPidSettings";
import type { ISystemSettings } from "@/interfaces/ISystemSettings";
import type { ITempSensor } from "@/interfaces/ITempSensor";
import type { IWifiSettings } from "@/interfaces/IWifiSettings";
import { useAppStore } from "@/store/app";
import { useClientStore } from "@/store/client";
import { computed, inject, ref } from "vue";
import { useI18n } from "vue-i18n";

const { t } = useI18n({ useScope: "global" });
const webConn = inject<WebConn>("webConn");
const appStore = useAppStore();
const clientStore = useClientStore();

interface ILegacyPidSettings {
	kP: number;
	kI: number;
	kD: number;
	boilkP: number;
	boilkI: number;
	boilkD: number;
	pidLoopTime: number;
	stepInterval: number;
	boostModeUntil: number;
}

type IBackupSystemSettings = Omit<
	ISystemSettings,
	| "notifyProvider"
	| "ntfyServer"
	| "ntfyToken"
	| "telegramBotToken"
	| "telegramChatId"
	| "notifyStrikeReady"
	| "notifyHopAlert"
	| "notifyStepComplete"
	| "notifyBrewComplete"
	| "notifySafetyTrip"
	| "brewfatherUserId"
	| "brewfatherApiKey"
	| "levelSensorPin"
	| "levelSensorActiveLow"
> &
	Partial<
		Pick<
			ISystemSettings,
			| "notifyProvider"
			| "ntfyServer"
			| "ntfyToken"
			| "telegramBotToken"
			| "telegramChatId"
			| "notifyStrikeReady"
			| "notifyHopAlert"
			| "notifyStepComplete"
			| "notifyBrewComplete"
			| "notifySafetyTrip"
			| "brewfatherUserId"
			| "brewfatherApiKey"
			| "levelSensorPin"
			| "levelSensorActiveLow"
		>
	>;

interface IConfigurationBackup {
	application: "ESP Brew Engine";
	schemaVersion: 1 | 2 | 3 | 4;
	createdAt: string;
	configuration: {
		systemSettings: IBackupSystemSettings;
		wifiSettings: IWifiSettings;
		pidSettings: IPidSettings | ILegacyPidSettings;
		heaters: Array<IHeater>;
		temperatureSensors: Array<ITempSensor>;
		schedules: Array<IMashSchedule>;
		clientSettings: IClientSettings;
	};
}

const busy = ref(false);
const alert = ref("");
const alertType = ref<"error" | "success" | "warning" | "info">("info");
const selectedFileName = ref("");
const selectedBackup = ref<IConfigurationBackup | null>(null);
const fileInput = ref<HTMLInputElement | null>(null);

const request = async (
	command: string,
	data: unknown = null,
): Promise<IApiResult> => {
	if (webConn == null) {
		throw new Error(t("configurationBackup.connection_unavailable"));
	}

	let result: IApiResult;
	try {
		result = await webConn.doPostRequest({ command, data });
	} catch (error) {
		if (error instanceof Error) {
			throw error;
		}
		if (isRecord(error) && isString(error.message)) {
			throw new Error(error.message);
		}
		throw new Error(String(error));
	}
	if (!result.success) {
		throw new Error(
			result.message ||
				t("configurationBackup.request_failed").replace("{0}", command),
		);
	}
	return result;
};

const isRecord = (value: unknown): value is Record<string, unknown> =>
	typeof value === "object" && value !== null && !Array.isArray(value);
const isNumber = (value: unknown): value is number =>
	typeof value === "number" && Number.isFinite(value);
const isBoolean = (value: unknown): value is boolean =>
	typeof value === "boolean";
const isString = (value: unknown): value is string => typeof value === "string";
const isOptionalNumber = (record: Record<string, unknown>, key: string) =>
	record[key] === undefined || isNumber(record[key]);
const isPidProfile = (value: unknown) =>
	isRecord(value) &&
	isNumber(value.kp) &&
	isNumber(value.ki) &&
	isNumber(value.kd);
const isNotificationSettings = (value: Record<string, unknown>) =>
	(value.notifyProvider === "none" ||
		value.notifyProvider === "ntfy" ||
		value.notifyProvider === "telegram" ||
		value.notifyProvider === "both") &&
	isString(value.ntfyServer) &&
	isString(value.ntfyTopic) &&
	isString(value.ntfyToken) &&
	isString(value.telegramBotToken) &&
	isString(value.telegramChatId) &&
	isBoolean(value.notifyStrikeReady) &&
	isBoolean(value.notifyHopAlert) &&
	isBoolean(value.notifyStepComplete) &&
	isBoolean(value.notifyBrewComplete) &&
	isBoolean(value.notifySafetyTrip);

const isBoilAddition = (value: unknown): value is IBoilAddition =>
	isRecord(value) &&
	isString(value.name) &&
	value.name.trim().length > 0 &&
	isNumber(value.timeRemainingMinutes) &&
	Number.isInteger(value.timeRemainingMinutes) &&
	value.timeRemainingMinutes >= 0 &&
	value.timeRemainingMinutes <= 1440 &&
	isBoolean(value.alerted) &&
	isBoolean(value.acknowledged);

const isMashStep = (value: unknown) =>
	isRecord(value) &&
	isNumber(value.index) &&
	isString(value.name) &&
	isNumber(value.temperature) &&
	isNumber(value.stepTime) &&
	isNumber(value.time) &&
	isBoolean(value.extendStepTimeIfNeeded) &&
	(value.allowBoost === undefined || isBoolean(value.allowBoost)) &&
	(value.boil === undefined || isBoolean(value.boil)) &&
	(value.additions === undefined ||
		(Array.isArray(value.additions) && value.additions.every(isBoilAddition))) &&
	(value.pumpMode === undefined ||
		value.pumpMode === "manual" ||
		value.pumpMode === "continuous" ||
		value.pumpMode === "interval") &&
	isOptionalNumber(value, "pumpOnSeconds") &&
	isOptionalNumber(value, "pumpOffSeconds") &&
	(value.holdForConfirmation === undefined || isBoolean(value.holdForConfirmation)) &&
	(value.heatingProfile === undefined ||
		value.heatingProfile === "auto" ||
		value.heatingProfile === "gentle" ||
		value.heatingProfile === "boil") &&
	(value.timerStartMode === undefined ||
		value.timerStartMode === "onTarget" ||
		value.timerStartMode === "immediate");

const isNotification = (value: unknown) =>
	isRecord(value) &&
	isString(value.name) &&
	isString(value.message) &&
	isNumber(value.timeFromStart) &&
	isBoolean(value.buzzer);

const isSchedule = (value: unknown) =>
	isRecord(value) &&
	isString(value.name) &&
	isBoolean(value.boil) &&
	(value.temporary === undefined || isBoolean(value.temporary)) &&
	Array.isArray(value.steps) &&
	value.steps.every(isMashStep) &&
	Array.isArray(value.notifications) &&
	value.notifications.every(isNotification);

const isBackup = (value: unknown): value is IConfigurationBackup => {
	if (
		!isRecord(value) ||
		value.application !== "ESP Brew Engine" ||
		(value.schemaVersion !== 1 && value.schemaVersion !== 2 && value.schemaVersion !== 3 && value.schemaVersion !== 4) ||
		!isString(value.createdAt)
	) {
		return false;
	}
	const config = value.configuration;
	if (!isRecord(config)) {
		return false;
	}
	const {
		systemSettings,
		wifiSettings,
		pidSettings,
		heaters,
		temperatureSensors,
		schedules,
		clientSettings,
	} = config;

	return (
		isRecord(systemSettings) &&
		isNumber(systemSettings.onewirePin) &&
		isNumber(systemSettings.displaySclPin) &&
		isNumber(systemSettings.displaySdaPin) &&
		isNumber(systemSettings.displayAddress) &&
		isNumber(systemSettings.stirPin) &&
		isNumber(systemSettings.stirButtonPin) &&
		isNumber(systemSettings.scheduleButtonPin) &&
		isNumber(systemSettings.nextScheduleButtonPin) &&
		(systemSettings.advanceStepButtonPin === undefined ||
			isNumber(systemSettings.advanceStepButtonPin)) &&
		isOptionalNumber(systemSettings, "rampThresholdC") &&
		isOptionalNumber(systemSettings, "boilTriggerC") &&
		isOptionalNumber(systemSettings, "boilSoftStartPowerPercent") &&
		isOptionalNumber(systemSettings, "boilSoftStartDurationMin") &&
		isOptionalNumber(systemSettings, "boilSteadyPowerPercent") &&
		isOptionalNumber(systemSettings, "sensorFaultTimeoutSec") &&
		isOptionalNumber(systemSettings, "probeMinC") &&
		isOptionalNumber(systemSettings, "probeMaxC") &&
		isOptionalNumber(systemSettings, "dryRunDutyThresholdPercent") &&
		isOptionalNumber(systemSettings, "dryRunActiveTimeSec") &&
		isOptionalNumber(systemSettings, "dryRunDualRiseCPerMin") &&
		isOptionalNumber(systemSettings, "dryRunSingleRiseCPerMin") &&
		isOptionalNumber(systemSettings, "dryRunNoRiseMinC") &&
		isOptionalNumber(systemSettings, "dryRunNoRiseTimeSec") &&
		isOptionalNumber(systemSettings, "dryRunNoRiseMaxTempC") &&
		isOptionalNumber(systemSettings, "probeDifferentialLimitC") &&
		isOptionalNumber(systemSettings, "batchVolumeLitres") &&
		(systemSettings.timezone === undefined || isString(systemSettings.timezone)) &&
		(value.schemaVersion === 4
			? isString(systemSettings.brewfatherUserId) &&
				isString(systemSettings.brewfatherApiKey) &&
				isNumber(systemSettings.levelSensorPin) &&
				isBoolean(systemSettings.levelSensorActiveLow)
			: (systemSettings.brewfatherUserId === undefined || isString(systemSettings.brewfatherUserId)) &&
				(systemSettings.brewfatherApiKey === undefined || isString(systemSettings.brewfatherApiKey)) &&
				(systemSettings.levelSensorPin === undefined || isNumber(systemSettings.levelSensorPin)) &&
				(systemSettings.levelSensorActiveLow === undefined || isBoolean(systemSettings.levelSensorActiveLow))) &&
		(systemSettings.ntfyTopic === undefined || isString(systemSettings.ntfyTopic)) &&
		(value.schemaVersion === 3 || value.schemaVersion === 4
			? isNotificationSettings(systemSettings)
			: (systemSettings.notifyProvider === undefined ||
					(systemSettings.notifyProvider === "none" ||
						systemSettings.notifyProvider === "ntfy" ||
						systemSettings.notifyProvider === "telegram" ||
						systemSettings.notifyProvider === "both")) &&
				(systemSettings.ntfyServer === undefined || isString(systemSettings.ntfyServer)) &&
				(systemSettings.ntfyToken === undefined || isString(systemSettings.ntfyToken)) &&
				(systemSettings.telegramBotToken === undefined || isString(systemSettings.telegramBotToken)) &&
				(systemSettings.telegramChatId === undefined || isString(systemSettings.telegramChatId)) &&
				(systemSettings.notifyStrikeReady === undefined || isBoolean(systemSettings.notifyStrikeReady)) &&
				(systemSettings.notifyHopAlert === undefined || isBoolean(systemSettings.notifyHopAlert)) &&
				(systemSettings.notifyStepComplete === undefined || isBoolean(systemSettings.notifyStepComplete)) &&
				(systemSettings.notifyBrewComplete === undefined || isBoolean(systemSettings.notifyBrewComplete)) &&
				(systemSettings.notifySafetyTrip === undefined || isBoolean(systemSettings.notifySafetyTrip))) &&
		isNumber(systemSettings.buzzerPin) &&
		isNumber(systemSettings.buzzerTime) &&
		isBoolean(systemSettings.invertOutputs) &&
		isString(systemSettings.mqttUri) &&
		isNumber(systemSettings.temperatureScale) &&
		isRecord(wifiSettings) &&
		isString(wifiSettings.ssid) &&
		isString(wifiSettings.password) &&
		isBoolean(wifiSettings.enableAP) &&
		isNumber(wifiSettings.maxPower) &&
		(wifiSettings.hostname === undefined || isString(wifiSettings.hostname)) &&
		isRecord(pidSettings) &&
		(value.schemaVersion === 1
			? (isPidProfile(pidSettings.mashPid) && isPidProfile(pidSettings.boilPid)) ||
				(isNumber(pidSettings.kP) && isNumber(pidSettings.kI) &&
					isNumber(pidSettings.kD) && isNumber(pidSettings.boilkP) &&
					isNumber(pidSettings.boilkI) && isNumber(pidSettings.boilkD))
			: isPidProfile(pidSettings.mashPid) && isPidProfile(pidSettings.boilPid)) &&
		isNumber(pidSettings.pidLoopTime) &&
		isNumber(pidSettings.stepInterval) &&
		isNumber(pidSettings.boostModeUntil) &&
		Array.isArray(heaters) &&
		heaters.length <= 10 &&
		heaters.every(
			(heater) =>
				isRecord(heater) &&
				isString(heater.name) &&
				isNumber(heater.preference) &&
				isNumber(heater.pinNr) &&
				isNumber(heater.watt) &&
				isBoolean(heater.useForMash) &&
				isBoolean(heater.useForBoil),
		) &&
		Array.isArray(temperatureSensors) &&
		temperatureSensors.every(
			(sensor) =>
				isRecord(sensor) &&
				isString(sensor.id) &&
				/^\d{1,20}$/.test(sensor.id) &&
				isString(sensor.name) &&
				isString(sensor.color) &&
				isBoolean(sensor.show) &&
				isBoolean(sensor.useForControl) &&
				isNumber(sensor.compensateAbsolute) &&
				isNumber(sensor.compensateRelative),
		) &&
		Array.isArray(schedules) &&
		schedules.every(isSchedule) &&
		isRecord(clientSettings) &&
		isBoolean(clientSettings.beepEnabled) &&
		isNumber(clientSettings.beepVolume) &&
		isBoolean(clientSettings.speechEnabled) &&
		isNumber(clientSettings.speechVolume) &&
		isNumber(clientSettings.speechRate) &&
		(clientSettings.voiceUri === null || isString(clientSettings.voiceUri)) &&
		isBoolean(clientSettings.darkMode)
	);
};

const createBackup = async () => {
	busy.value = true;
	alert.value = "";
	try {
		const systemSettings = (await request("GetSystemSettings"))
			.data as ISystemSettings;
		const wifiSettings = (await request("GetWifiSettings"))
			.data as IWifiSettings;
		const pidSettings = (await request("GetPIDSettings")).data as IPidSettings;
		const heaters = (await request("GetHeaterSettings")).data as Array<IHeater>;
		const temperatureSensors = (await request("GetTempSettings"))
			.data as Array<ITempSensor>;
		const schedules = (
			(await request("GetMashSchedules")).data as Array<IMashSchedule>
		).filter((schedule) => !schedule.temporary);

		const backup: IConfigurationBackup = {
			application: "ESP Brew Engine",
			schemaVersion: 4,
			createdAt: new Date().toISOString(),
			configuration: {
				systemSettings,
				wifiSettings,
				pidSettings,
				heaters,
				temperatureSensors,
				schedules,
				clientSettings: { ...clientStore.clientSettings },
			},
		};

		const file = new Blob([JSON.stringify(backup, null, 2)], {
			type: "application/json",
		});
		const url = URL.createObjectURL(file);
		const link = document.createElement("a");
		link.href = url;
		link.download = `esp-brew-engine-backup-${new Date().toISOString().slice(0, 10)}.json`;
		link.click();
		URL.revokeObjectURL(url);

		alertType.value = "success";
		alert.value = t("configurationBackup.backup_created");
	} catch (error) {
		alertType.value = "error";
		alert.value = error instanceof Error ? error.message : String(error);
	} finally {
		busy.value = false;
	}
};

const selectBackup = () => fileInput.value?.click();

const readBackup = async (event: Event) => {
	const input = event.target as HTMLInputElement;
	const file = input.files?.[0];
	input.value = "";
	selectedBackup.value = null;
	selectedFileName.value = "";
	alert.value = "";
	if (file == null) {
		return;
	}

	try {
		const parsed: unknown = JSON.parse(await file.text());
		if (!isBackup(parsed)) {
			throw new Error(t("configurationBackup.invalid_backup"));
		}
		selectedBackup.value = parsed;
		selectedFileName.value = file.name;
	} catch (error) {
		alertType.value = "error";
		alert.value = error instanceof Error ? error.message : String(error);
	}
};

const restoreEnabled = computed(
	() => selectedBackup.value !== null && !busy.value,
);

const restoreBackup = async () => {
	const backup = selectedBackup.value;
	if (
		backup == null ||
		!window.confirm(t("configurationBackup.confirm_restore"))
	) {
		return;
	}

	busy.value = true;
	alert.value = "";
	let currentSection = t("configurationBackup.preparing");
	try {
		const status = (await request("Data")).data.status;
		if (status !== "Idle") {
			throw new Error(t("configurationBackup.device_must_be_idle"));
		}

		const config = backup.configuration;
		currentSection = t("configurationBackup.system_settings");
		await request("SaveSystemSettings", {
			...config.systemSettings,
			brewfatherUserId: config.systemSettings.brewfatherUserId ?? "",
			brewfatherApiKey: config.systemSettings.brewfatherApiKey ?? "",
			levelSensorPin: config.systemSettings.levelSensorPin ?? 0,
			levelSensorActiveLow: config.systemSettings.levelSensorActiveLow ?? true,
			notifyProvider: config.systemSettings.notifyProvider ?? "ntfy",
			ntfyServer: config.systemSettings.ntfyServer ?? "https://ntfy.sh",
			ntfyTopic: config.systemSettings.ntfyTopic ?? "",
			ntfyToken: config.systemSettings.ntfyToken ?? "",
			telegramBotToken: config.systemSettings.telegramBotToken ?? "",
			telegramChatId: config.systemSettings.telegramChatId ?? "",
			notifyStrikeReady: config.systemSettings.notifyStrikeReady ?? true,
			notifyHopAlert: config.systemSettings.notifyHopAlert ?? true,
			notifyStepComplete: config.systemSettings.notifyStepComplete ?? true,
			notifyBrewComplete: config.systemSettings.notifyBrewComplete ?? true,
			notifySafetyTrip: config.systemSettings.notifySafetyTrip ?? true,
			advanceStepButtonPin: config.systemSettings.advanceStepButtonPin ?? 27,
			rampThresholdC: config.systemSettings.rampThresholdC ?? 3,
			boilTriggerC: config.systemSettings.boilTriggerC ?? 98.5,
			boilSoftStartPowerPercent:
				config.systemSettings.boilSoftStartPowerPercent ?? 65,
			boilSoftStartDurationMin:
				config.systemSettings.boilSoftStartDurationMin ?? 5,
			boilSteadyPowerPercent:
				config.systemSettings.boilSteadyPowerPercent ?? 85,
			sensorFaultTimeoutSec: config.systemSettings.sensorFaultTimeoutSec ?? 3,
			probeMinC: config.systemSettings.probeMinC ?? -5,
			probeMaxC: config.systemSettings.probeMaxC ?? 115,
			dryRunDutyThresholdPercent:
				config.systemSettings.dryRunDutyThresholdPercent ?? 50,
			dryRunActiveTimeSec: config.systemSettings.dryRunActiveTimeSec ?? 60,
			dryRunDualRiseCPerMin:
				config.systemSettings.dryRunDualRiseCPerMin ?? 15,
			dryRunSingleRiseCPerMin:
				config.systemSettings.dryRunSingleRiseCPerMin ?? 8,
			dryRunNoRiseMinC: config.systemSettings.dryRunNoRiseMinC ?? 0.2,
			dryRunNoRiseTimeSec: config.systemSettings.dryRunNoRiseTimeSec ?? 180,
			dryRunNoRiseMaxTempC:
				config.systemSettings.dryRunNoRiseMaxTempC ?? 95,
		});
		currentSection = t("configurationBackup.wifi_settings");
		await request("SaveWifiSettings", config.wifiSettings);
		currentSection = t("configurationBackup.pid_settings");
		await request("SavePIDSettings", config.pidSettings);
		currentSection = t("configurationBackup.heaters");
		await request("SaveHeaterSettings", config.heaters);
		currentSection = t("configurationBackup.temperature_sensors");
		await request("SaveTempSettings", config.temperatureSensors);

		currentSection = t("configurationBackup.schedules");
		const existingSchedules = (await request("GetMashSchedules"))
			.data as Array<IMashSchedule>;
		for (const schedule of existingSchedules) {
			await request("DeleteMashSchedule", { name: schedule.name });
		}
		for (const schedule of config.schedules) {
			await request("SaveMashSchedule", { ...schedule, temporary: false });
		}

		currentSection = t("configurationBackup.client_settings");
		clientStore.clientSettings = { ...config.clientSettings };
		await clientStore.saveLocalSettings();
		await appStore.getMashSchedules();

		alertType.value = "success";
		alert.value = t("configurationBackup.restore_complete");
		selectedBackup.value = null;
		selectedFileName.value = "";
	} catch (error) {
		alertType.value = "error";
		const detail = error instanceof Error ? error.message : String(error);
		alert.value = `${t("configurationBackup.restore_failed").replace("{0}", currentSection)} ${detail}`;
	} finally {
		busy.value = false;
	}
};
</script>

<template>
  <v-card variant="outlined" class="mt-8">
    <v-card-title>{{ t("configurationBackup.title") }}</v-card-title>
    <v-card-text>
      <v-alert type="warning" variant="tonal" class="mb-4">
        {{ t("configurationBackup.credentials_warning") }}
      </v-alert>
      <v-alert v-if="alert" :type="alertType" closable class="mb-4" @click:close="alert = ''">
        {{ alert }}
      </v-alert>
      <p class="mb-4">{{ t("configurationBackup.description") }}</p>
      <v-row>
        <v-col cols="12" md="4">
          <v-btn color="primary" :loading="busy" :disabled="busy" @click="createBackup">
            {{ t("configurationBackup.download") }}
          </v-btn>
        </v-col>
        <v-col cols="12" md="4">
          <input ref="fileInput" type="file" accept=".json,application/json" hidden @change="readBackup" />
          <v-btn variant="outlined" :disabled="busy" @click="selectBackup">
            {{ t("configurationBackup.choose_file") }}
          </v-btn>
        </v-col>
        <v-col cols="12" md="4">
          <v-btn color="warning" :disabled="!restoreEnabled" :loading="busy" @click="restoreBackup">
            {{ t("configurationBackup.restore") }}
          </v-btn>
        </v-col>
      </v-row>
      <p v-if="selectedFileName" class="mt-3">{{ t("configurationBackup.selected_file").replace("{0}", selectedFileName) }}</p>
    </v-card-text>
  </v-card>
</template>
