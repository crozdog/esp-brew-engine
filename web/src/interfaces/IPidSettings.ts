export interface IPidProfile {
  kp: number;
  ki: number;
  kd: number;
}

export interface IPidSettings {
  mashPid: IPidProfile;
  boilPid: IPidProfile;
  kP?: number;
  kI?: number;
  kD?: number;
  boilkP?: number;
  boilkI?: number;
  boilkD?: number;
  pidLoopTime: number;
  stepInterval: number;
  boostModeUntil: number;
  pidAutoTuneActive?: boolean;
  pidAutoTuneComplete?: boolean;
  pidAutoTuneCycles?: number;
  pidAutoTuneSetpointC?: number;
  pidAutoTuneProfile?: "mash" | "boil";
  pidAutoTuneKp?: number;
  pidAutoTuneKi?: number;
  pidAutoTuneKd?: number;
  pidAutoTuneMessage?: string;
  controlProbesHealthy?: boolean;
  controlIdle?: boolean;
}
