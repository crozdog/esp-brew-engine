import type { IBoilAddition } from "./IBoilAddition";

export interface IMashStep {
  index: number;
  name: string;
  temperature: number;
  stepTime: number;
  time: number;
  extendStepTimeIfNeeded: boolean;
  allowBoost: boolean;
  boil: boolean;
  additions: Array<IBoilAddition>;
  pumpMode: "manual" | "continuous" | "interval";
  pumpOnSeconds: number;
  pumpOffSeconds: number;
  holdForConfirmation: boolean;
  heatingProfile: "auto" | "gentle" | "boil";
  timerStartMode: "onTarget" | "immediate";
}

export const defaultMashStep: IMashStep = {
  index: 0,
  name: "New Step",
  temperature: 0,
  stepTime: 0,
  time: 0,
  extendStepTimeIfNeeded: true,
  allowBoost: false,
  boil: false,
  additions: [],
  pumpMode: "manual",
  pumpOnSeconds: 300,
  pumpOffSeconds: 45,
  holdForConfirmation: false,
  heatingProfile: "auto",
  timerStartMode: "onTarget",
};
