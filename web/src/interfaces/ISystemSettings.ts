import type TemperatureScale from "@/enums/TemperatureScale";

export interface ISystemSettings {
  onewirePin: number;
  displaySclPin: number;
  displaySdaPin: number;
  displayAddress: number;
  stirPin: number;
  stirButtonPin: number;
  scheduleButtonPin: number;
  nextScheduleButtonPin: number;
  advanceStepButtonPin: number;
  buzzerPin: number;
  buzzerTime: number;
  invertOutputs: boolean;
  mqttUri: string;
  temperatureScale: TemperatureScale;
  rampThresholdC: number;
  boilTriggerC: number;
  boilSoftStartPowerPercent: number;
  boilSoftStartDurationMin: number;
  boilSteadyPowerPercent: number;
  sensorFaultTimeoutSec: number;
  probeMinC: number;
  probeMaxC: number;
  dryRunDutyThresholdPercent: number;
  dryRunActiveTimeSec: number;
  dryRunDualRiseCPerMin: number;
  dryRunSingleRiseCPerMin: number;
  dryRunNoRiseMinC: number;
  dryRunNoRiseTimeSec: number;
  dryRunNoRiseMaxTempC: number;
  probeDifferentialLimitC: number;
  batchVolumeLitres: number;
  timezone: string;
  ntfyTopic: string;
}
