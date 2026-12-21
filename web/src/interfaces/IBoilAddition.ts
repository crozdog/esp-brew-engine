export interface IBoilAddition {
  name: string;
  timeRemainingMinutes: number;
  alerted: boolean;
  acknowledged: boolean;
}

export const defaultBoilAddition: IBoilAddition = {
  name: "",
  timeRemainingMinutes: 0,
  alerted: false,
  acknowledged: false,
};
