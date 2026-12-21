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
};
