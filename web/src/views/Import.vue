<script lang="ts" setup>
import ImportedBeer from "@/classes/ImportedBeer";
import NotificationEditor from "@/components/NotificationEditor.vue";
import StepEditor from "@/components/StepEditor.vue";
import TemperatureScale from "@/enums/TemperatureScale";
import { groupBy } from "@/helpers/grouping";
import WebConn from "@/helpers/webConn";
import { IBoilAddition } from "@/interfaces/IBoilAddition";
import { IImportedBeer } from "@/interfaces/IImportedBeer";
import { IMashSchedule } from "@/interfaces/IMashSchedule";
import { IMashStep } from "@/interfaces/IMashStep";
import { INotification } from "@/interfaces/INotification";
import { ITitleValue } from "@/interfaces/ITitleValue";
import { useAppStore } from "@/store/app";
import { mdiHelp } from "@mdi/js";
import { inject, onMounted, ref } from "vue";
import { useI18n } from "vue-i18n";
const { t } = useI18n({ useScope: "global" });

const webConn = inject<WebConn>("webConn");
const appStore = useAppStore();

const alert = ref<string>("");
const alertType = ref<"error" | "success" | "warning" | "info">("info");

const chosenFiles = ref<Array<File>>([]);
const fileData = ref<any>();

const xmlDoc = ref<Document>();
const foundRecipies = ref<Array<ITitleValue>>();
const showSelection = ref(false);
const jsonRecipes = ref<Array<Record<string, unknown>>>([]);
const selectedFileType = ref<"xml" | "json">("xml");
const uploading = ref(false);
const brewfatherConfigured = ref(false);
const brewfatherFetchBusy = ref(false);
const brewfatherBatchSelection = ref(false);
const brewfatherBatches = ref<Array<Record<string, unknown>>>([]);

const temporary = ref(true);

const importedBeer = ref<IImportedBeer>({
  name: "",
  mashSteps: [],
  mashNotifications: [],
  mashNotificationsGrouped: [],
  boilSteps: [],
  boilNotifications: [],
  boilNotificationsGrouped: [],
});

const parseBeer = (beerToImport: Element) => {
  const beer = new ImportedBeer();
  beer.name = beerToImport.getElementsByTagName("NAME")[0]?.textContent?.trim() || "Imported Recipe";

  // Convert Mash Steps
  const mashElement = beerToImport.getElementsByTagName("MASH")[0];
  const mashStepsElement = mashElement?.getElementsByTagName("MASH_STEPS")[0];
  const mashSteps = mashStepsElement?.getElementsByTagName("MASH_STEP");

  const boilTime = Number.parseInt(beerToImport.getElementsByTagName("BOIL_TIME")[0]?.textContent || "0", 10);
  let totalMashTime = 0;
  let grainAddTime = 0;
  const lateBoilAdditions: Array<string> = [];

  if (mashSteps != null && mashSteps.length > 0) {
    for (let i = 0; i < mashSteps.length; i += 1) {
      const step = mashSteps[i];

      const stepType = step.getElementsByTagName("TYPE")[0]?.textContent;
      if (stepType !== "Temperature" && stepType !== "Infusion") {
        continue;
      }

      let stepName = step.getElementsByTagName("NAME")[0]?.textContent;

      if (stepName == null) {
        stepName = `Step ${i}`;
      }

      const stepTime = Number.parseInt(step.getElementsByTagName("STEP_TIME")[0]?.textContent || "0", 10);

      let stepStepTime = 0;
      if (step.getElementsByTagName("RAMP_TIME").length > 0) {
        // it seems some xml's like brewfather don't always include this
        stepStepTime = Number.parseInt(step.getElementsByTagName("RAMP_TIME")[0].textContent || "0", 10);
      }

      let stepTemperature = Number.parseInt(step.getElementsByTagName("STEP_TEMP")[0]?.textContent || "0", 10); // always in degree C

      // convert to F when device is in F mode
      if (appStore.temperatureScale === TemperatureScale.Fahrenheit) {
        // Fahrenheit = (Celsius * 1.8) + 32
        const tempF = stepTemperature * 1.8 + 32;
        stepTemperature = Math.round(tempF);
      }

      let allowBoost = false;
      if (i === 0) {
        allowBoost = true;
      }

      const mashStep: IMashStep = {
        index: i,
        name: stepName,
        temperature: stepTemperature,
        stepTime: stepStepTime,
        time: stepTime,
        extendStepTimeIfNeeded: true,
        allowBoost: allowBoost,
        boil: false,
        additions: [],
        pumpMode: "manual",
        pumpOnSeconds: 300,
        pumpOffSeconds: 45,
        holdForConfirmation: /strike|mash[- ]in/i.test(stepName),
        heatingProfile: "auto",
        timerStartMode: "onTarget",
      };
      beer.mashSteps.push(mashStep);

      // add start sparge notifiation, sprage type doesn't exist yet in beerxml
      if (stepName?.toLowerCase().indexOf("sparge") > -1) {
        const notification: INotification = {
          name: "Sparge",
          message: t("import.start_sparge"),
          timeFromStart: totalMashTime, // time is start of this step
          timePoint: 0,
          buzzer: true,
          done: false,
        };

        beer.mashNotifications.push(notification);
      }

      totalMashTime += stepStepTime + stepTime;

      // grain add time is first step time
      if (i === 0) {
        grainAddTime = stepStepTime;
      }
    }
  }

  // Add grain add Notification
  const fermentableSection = beerToImport.getElementsByTagName("FERMENTABLES")[0];
  const fermentables = fermentableSection?.getElementsByTagName("FERMENTABLE");
  if (fermentables != null && fermentables.length > 0) {
    let fermentablesText = "";

    for (let i = 0; i < fermentables.length; i += 1) {
      const fermentable = fermentables[i];
      const fermentableName = fermentable.getElementsByTagName("NAME")[0]?.textContent || "Fermentable";
      const fermentableAmount = Number.parseFloat(fermentable.getElementsByTagName("AMOUNT")[0].textContent || "0") * 1000; // all beerxml weight are in kg

      let isMashedString: string | null = null;
      if (fermentable.getElementsByTagName("RECOMMEND_MASH").length > 0) {
        isMashedString = fermentable.getElementsByTagName("RECOMMEND_MASH")[0].textContent;
      } else if (fermentable.getElementsByTagName("NOT_FERMENTABLE").length > 0) {
        // brewfather seems to use non standard NOT_FERMENTABLE tag
        isMashedString = fermentable.getElementsByTagName("NOT_FERMENTABLE")[0].textContent;
      }

      const isMashed = isMashedString != null && isMashedString.toLowerCase() === "true";

      const afterBoilString = fermentable.getElementsByTagName("ADD_AFTER_BOIL")[0]?.textContent;
      const afterBoil = afterBoilString != null && afterBoilString.toLowerCase() === "true";

      if (isMashed) {
        fermentablesText += `${fermentableAmount}g of ${fermentableName}\n`;
      } else if (afterBoil) {
        lateBoilAdditions.push(`${fermentableAmount}g of ${fermentableName}`);
      }
    }

    if (fermentablesText !== "") {
      const notification: INotification = {
        name: "Fermentables",
        message: fermentablesText,
        timeFromStart: grainAddTime,
        timePoint: 0,
        buzzer: true,
      };

      beer.mashNotifications.push(notification);
    }
  }

  // Convert Boil Steps
  let boilTemp = 100;

  // Some beerxmls seems to include eqyuipent that can contain biol settings in C
  if (beerToImport.getElementsByTagName("EQUIPMENT").length > 0) {
    const equipment = beerToImport.getElementsByTagName("EQUIPMENT")[0];
    if (equipment.getElementsByTagName("BOILING_POINT").length > 0) {
      boilTemp = Number.parseInt(equipment.getElementsByTagName("BOILING_POINT")[0].textContent || "0", 10);
    }
  }

  // convert to F when device is in F mode
  if (appStore.temperatureScale === TemperatureScale.Fahrenheit) {
    // Fahrenheit = (Celsius * 1.8) + 32
    const tempF = boilTemp * 1.8 + 32;
    boilTemp = Math.round(tempF);
  }

  const boilStep: IMashStep = {
    index: 0,
    name: "Boil",
    temperature: boilTemp,
    stepTime: 0,
    time: boilTime,
    extendStepTimeIfNeeded: true,
    allowBoost: true,
    boil: true,
    additions: lateBoilAdditions.map((name) => ({
      name,
      timeRemainingMinutes: 0,
      alerted: false,
      acknowledged: false,
    })),
    pumpMode: "manual",
    pumpOnSeconds: 300,
    pumpOffSeconds: 45,
    holdForConfirmation: false,
    heatingProfile: "boil",
    timerStartMode: "onTarget",
  };
  beer.boilSteps.push(boilStep);

  // Convert Hops to Notifications
  const hopsSection = beerToImport.getElementsByTagName("HOPS")[0];
  const hops = hopsSection?.getElementsByTagName("HOP");
  if (hops != null && hops.length > 0) {
    for (let i = 0; i < hops.length; i += 1) {
      const hop = hops[i];
      const hopUse = hop.getElementsByTagName("USE")[0]?.textContent || "";

      // we don't run that long, dry hop is not our job
      if (hopUse === "Dry Hop" || hopUse === "Dry") {
        continue;
      }

      const hopName = hop.getElementsByTagName("NAME")[0]?.textContent || "Hop";
      const hopAmount = Number.parseFloat(hop.getElementsByTagName("AMOUNT")[0].textContent || "0") * 1000; // all beerxml weight are in kg
      const hopInfusTime = Number.parseInt(hop.getElementsByTagName("TIME")[0].textContent || "0", 10); // this is not the add time but the infusion time

      if (hopUse === "Boil") {
        const timeRemainingMinutes = Math.max(0, Math.min(boilTime, hopInfusTime));
        beer.boilSteps[0].additions.push({
          name: `${hopName} ${hopAmount}g`,
          timeRemainingMinutes,
          alerted: false,
          acknowledged: false,
        });
      } else if (hopUse === "Mash") {
        const hopAddTime = totalMashTime - hopInfusTime;

        const notification: INotification = {
          name: "Hop",
          message: `${hopAmount}g of ${hopName}`,
          timeFromStart: hopAddTime,
          timePoint: 0,
          buzzer: true,
        };

        beer.mashNotifications.push(notification);
      }
    }
  }

  // Convert Misc like herbs etc
  const miscsSection = beerToImport.getElementsByTagName("MISCS")[0];
  const miscs = miscsSection?.getElementsByTagName("MISC");
  if (miscs != null && miscs.length > 0) {
    for (let i = 0; i < miscs.length; i += 1) {
      const misc = miscs[i];
      const miscUse = misc.getElementsByTagName("USE")[0]?.textContent || "";

      if (miscUse === "Primary") {
        continue;
      }

      const miscName = misc.getElementsByTagName("NAME")[0]?.textContent || "Adjunct";
      const miscType = misc.getElementsByTagName("TYPE")[0]?.textContent || "Other";
      const miscInfusTime = Number.parseInt(misc.getElementsByTagName("TIME")[0].textContent || "0", 10); // this is not the add time but the infusion time
      const miscAmount = Number.parseFloat(misc.getElementsByTagName("AMOUNT")[0].textContent || "0") * 1000; // all beerxml weight are in kg

      if (miscUse === "Boil") {
        const timeRemainingMinutes = Math.max(0, Math.min(boilTime, miscInfusTime));
        beer.boilSteps[0].additions.push({
          name: `${miscName} ${miscAmount}g (${miscType})`,
          timeRemainingMinutes,
          alerted: false,
          acknowledged: false,
        });
      } else if (miscUse === "Mash") {
        const notification: INotification = {
          name: `${miscType}`,
          message: `${miscAmount}g of ${miscName}`,
          timeFromStart: 0,
          timePoint: 0,
          buzzer: true,
        };

        beer.mashNotifications.push(notification);
      }
    }
  }

  // we need to group our notifications on time and merge
  const groupedMash = groupBy(beer.mashNotifications, (n) => n.timeFromStart);
  beer.mashNotificationsGrouped = [];
  groupedMash.forEach((group, key) => {
    if (group.values.length === 1) {
      // only one so just add
      beer.mashNotificationsGrouped.push(group[0]);
    } else {
      // else combine
      let newName = "";
      let newMessage = "";
      let buzzer = false;

      group.forEach((notification) => {
        // when not yet in name add
        if (newName.indexOf(notification.name) === -1) {
          if (newName === "") {
            newName = notification.name;
          } else {
            newName += ` / ${notification.name}`;
          }
        }
        newMessage += `${notification.message}\n`;

        if (notification.buzzer) {
          buzzer = true;
        }
      });

      const newNotification: INotification = {
        name: newName,
        message: newMessage,
        timeFromStart: key,
        timePoint: 0,
        buzzer,
      };
      beer.mashNotificationsGrouped.push(newNotification);
    }
  });

  const groupedBoil = groupBy(beer.boilNotifications, (n) => n.timeFromStart);
  beer.boilNotificationsGrouped = [];
  groupedBoil.forEach((group, key) => {
    if (group.values.length === 1) {
      // only one so just add
      beer.boilNotificationsGrouped.push(group[0]);
    } else {
      // else combine
      let newName = "";
      let newMessage = "";
      let buzzer = false;

      group.forEach((notification) => {
        // when not yet in name add
        if (newName.indexOf(notification.name) === -1) {
          if (newName === "") {
            newName = notification.name;
          } else {
            newName += ` / ${notification.name}`;
          }
        }
        newMessage += `${notification.message}\n`;

        if (notification.buzzer) {
          buzzer = true;
        }
      });

      const newNotification: INotification = {
        name: newName,
        message: newMessage,
        timeFromStart: key,
        timePoint: 0,
        buzzer,
      };
      beer.boilNotificationsGrouped.push(newNotification);
    }
  });

  importedBeer.value = beer;
};

const isRecord = (value: unknown): value is Record<string, unknown> => typeof value === "object" && value !== null && !Array.isArray(value);

const asArray = (value: unknown): Array<unknown> => (Array.isArray(value) ? value : []);

const readNumber = (...values: Array<unknown>): number | undefined => {
  for (const value of values) {
    const parsed = typeof value === "number" ? value : typeof value === "string" ? Number.parseFloat(value) : Number.NaN;
    if (Number.isFinite(parsed)) {
      return parsed;
    }
  }
  return undefined;
};

const readString = (...values: Array<unknown>): string | undefined => {
  for (const value of values) {
    if (typeof value === "string" && value.trim() !== "") {
      return value.trim();
    }
  }
  return undefined;
};

const temperatureForDisplay = (temperatureC: number) => {
  if (appStore.temperatureScale === TemperatureScale.Fahrenheit) {
    return Math.round(temperatureC * 1.8 + 32);
  }
  return Math.round(temperatureC);
};

const formatIngredientName = (name: string, amount: unknown, unit: unknown) => {
  const parsedAmount = readNumber(amount);
  const unitText = readString(unit)?.toLowerCase();
  if (parsedAmount === undefined) {
    return name;
  }

  if (unitText === "kg") {
    return `${name} ${Math.round(parsedAmount * 1000)}g`;
  }
  if (unitText === "g" || unitText === "gram" || unitText === "grams") {
    return `${name} ${Math.round(parsedAmount)}g`;
  }
  if (unitText === "oz") {
    return `${name} ${Math.round(parsedAmount * 28.3495)}g`;
  }
  return unitText ? `${name} ${parsedAmount}${unitText}` : `${name} ${parsedAmount}`;
};

const parseBrewfatherRecipe = (recipe: Record<string, unknown>) => {
  const beer = new ImportedBeer();
  const recipeData = isRecord(recipe.recipe) ? recipe.recipe : recipe;
  const mash = isRecord(recipeData.mash) ? recipeData.mash : {};
  beer.name = readString(recipe.name, recipeData.name, recipe.recipeName) ?? "Imported Recipe";

  const mashStepData = asArray(mash.steps ?? recipeData.mashSteps);
  mashStepData.forEach((value, index) => {
    if (!isRecord(value)) {
      return;
    }

    const temperature = readNumber(value.stepTemp, value.temperature, value.temp);
    const time = readNumber(value.stepTime, value.time, value.duration);
    if (temperature === undefined || time === undefined) {
      return;
    }

    beer.mashSteps.push({
      index: beer.mashSteps.length,
      name: readString(value.name) ?? `Mash Step ${index + 1}`,
      temperature: temperatureForDisplay(temperature),
      stepTime: Math.max(0, Math.round(readNumber(value.rampTime, value.ramp) ?? 0)),
      time: Math.max(0, Math.round(time)),
      extendStepTimeIfNeeded: true,
      allowBoost: beer.mashSteps.length === 0,
      boil: false,
      additions: [],
      pumpMode: "manual",
      pumpOnSeconds: 300,
      pumpOffSeconds: 45,
      holdForConfirmation: /strike|mash[- ]in/i.test(readString(value.name) ?? ""),
      heatingProfile: "auto",
      timerStartMode: "onTarget",
    });
  });

  const boil = isRecord(recipeData.boil) ? recipeData.boil : {};
  const boilTime = Math.max(0, Math.round(readNumber(recipeData.boilTime, recipeData.boil_time, boil.time) ?? 0));
  const boilStep: IMashStep = {
    index: 0,
    name: "Boil",
    temperature: temperatureForDisplay(readNumber(recipeData.boilTemperature, boil.temperature) ?? 100),
    stepTime: 0,
    time: boilTime,
    extendStepTimeIfNeeded: true,
    allowBoost: true,
    boil: true,
    additions: [],
    pumpMode: "manual",
    pumpOnSeconds: 300,
    pumpOffSeconds: 45,
    holdForConfirmation: false,
    heatingProfile: "boil",
    timerStartMode: "onTarget",
  };

  const addIngredient = (item: Record<string, unknown>, kind: "hop" | "misc") => {
    const use = readString(item.use)?.toLowerCase();
    if (use !== "boil" && use !== "flameout") {
      return;
    }

    const name = readString(item.name) ?? (kind === "hop" ? "Hop" : "Adjunct");
    const time = use === "flameout"
      ? 0
      : readNumber(item.time, item.timeRemainingMinutes, item.boilTime);
    if (time === undefined || time < 0) {
      return;
    }

    const addition: IBoilAddition = {
      name: formatIngredientName(name, item.amount, item.unit ?? (kind === "hop" ? "g" : undefined)),
      timeRemainingMinutes: Math.min(boilTime, Math.round(time)),
      alerted: false,
      acknowledged: false,
    };
    boilStep.additions.push(addition);
  };

  asArray(recipeData.hops).forEach((value) => {
    if (isRecord(value)) {
      addIngredient(value, "hop");
    }
  });
  asArray(recipeData.miscs).forEach((value) => {
    if (isRecord(value)) {
      addIngredient(value, "misc");
    }
  });

  beer.boilSteps.push(boilStep);
  importedBeer.value = beer;
};

const parseFile = () => {
  brewfatherBatchSelection.value = false;
  if (selectedFileType.value === "json") {
    try {
      const parsed: unknown = JSON.parse(fileData.value);
      const candidates = Array.isArray(parsed) ? parsed : isRecord(parsed) && Array.isArray(parsed.recipes) ? parsed.recipes : isRecord(parsed) && isRecord(parsed.recipe) ? [parsed.recipe] : [parsed];
      jsonRecipes.value = candidates.filter(isRecord);

      if (jsonRecipes.value.length === 0) {
        alert.value = t("import.no_recipes");
        alertType.value = "warning";
      } else if (jsonRecipes.value.length === 1) {
        parseBrewfatherRecipe(jsonRecipes.value[0]);
      } else {
        foundRecipies.value = jsonRecipes.value.map((recipe, index) => ({
          title: readString(recipe.name, recipe.recipeName) ?? `Recipe ${index + 1}`,
          value: index,
        }));
        showSelection.value = true;
      }
    } catch (error) {
      alert.value = error instanceof Error ? error.message : String(error);
      alertType.value = "error";
    }
    return;
  }

  const parser = new DOMParser();
  xmlDoc.value = parser.parseFromString(fileData.value, "text/xml");
  if (xmlDoc.value.getElementsByTagName("parsererror").length > 0) {
    alert.value = t("import.invalid_xml");
    alertType.value = "error";
    return;
  }

  const recipeCount = xmlDoc.value.getElementsByTagName("RECIPE").length;
  if (recipeCount === 0) {
    alert.value = t("import.no_recipes");
    alertType.value = "warning";
  } else if (recipeCount === 1) {
    const firstBeer = xmlDoc.value.getElementsByTagName("RECIPE")[0];

    parseBeer(firstBeer);
  } else {
    foundRecipies.value = [];
    const recipes = xmlDoc.value.getElementsByTagName("RECIPE");

    for (let i = 0; i < recipes.length; i += 1) {
      const name = recipes[i].getElementsByTagName("NAME")[0].textContent;
      foundRecipies.value.push({
        title: name || "unnamed",
        value: i,
      });
    }

    // Show dialog to select a beer
    showSelection.value = true;
  }
};

const selectBeer = async (args: any) => {
  if (selectedFileType.value === "json") {
    showSelection.value = false;
    if (brewfatherBatchSelection.value) {
      const batch = brewfatherBatches.value[args.id];
      const batchId = batch == null ? undefined : readString(batch._id, batch.id);
      if (webConn?.rootUrl == null || batchId === undefined) {
        alert.value = t("import.brewfather_invalid_batch");
        alertType.value = "error";
        brewfatherBatchSelection.value = false;
        return;
      }
      try {
        const response = await fetch(
          `${webConn.rootUrl}api/brewfather/batches/${encodeURIComponent(batchId)}`,
        );
        const detail: unknown = await response.json();
        if (!response.ok || !isRecord(detail)) {
          const errorMessage = isRecord(detail) && typeof detail.error === "string"
            ? detail.error
            : t("import.brewfather_fetch_failed");
          throw new Error(errorMessage);
        }
        parseBrewfatherRecipe(detail);
      } catch (error) {
        alert.value = error instanceof Error ? error.message : String(error);
        alertType.value = "error";
      } finally {
        brewfatherBatchSelection.value = false;
      }
      return;
    }
    const recipe = jsonRecipes.value[args.id];
    if (recipe !== undefined) {
      parseBrewfatherRecipe(recipe);
    }
    return;
  }

  if (xmlDoc.value == null) {
    return;
  }

  showSelection.value = false;

  if (args.id > -1) {
    const beer = xmlDoc.value.getElementsByTagName("RECIPE")[args.id];
    parseBeer(beer);
  }
};

const checkBrewfatherCredentials = async () => {
  const result = await webConn?.doPostRequest({ command: "GetSystemSettings", data: null });
  brewfatherConfigured.value =
    result?.success === true &&
    typeof result.data?.brewfatherUserId === "string" &&
    result.data.brewfatherUserId.trim() !== "" &&
    typeof result.data?.brewfatherApiKey === "string" &&
    result.data.brewfatherApiKey.trim() !== "";
};

const fetchBrewfatherBatches = async () => {
  if (webConn?.rootUrl == null || !brewfatherConfigured.value) {
    return;
  }
  brewfatherFetchBusy.value = true;
  alert.value = "";
  try {
    const batches: Array<Record<string, unknown>> = [];
    for (const status of ["Planning", "Brewing"]) {
      const response = await fetch(
        `${webConn.rootUrl}api/brewfather/batches?status=${status}`,
      );
      const result: unknown = await response.json();
      if (!response.ok) {
        const errorMessage = isRecord(result) && typeof result.error === "string"
          ? result.error
          : t("import.brewfather_fetch_failed");
        throw new Error(errorMessage);
      }
      if (!Array.isArray(result)) {
        throw new Error(t("import.brewfather_invalid_response"));
      }
      batches.push(...result.filter(isRecord));
    }
    brewfatherBatches.value = batches;
    if (batches.length === 0) {
      alert.value = t("import.brewfather_no_batches");
      alertType.value = "warning";
      return;
    }
    brewfatherBatchSelection.value = true;
    selectedFileType.value = "json";
    foundRecipies.value = batches.map((batch, index) => {
      const recipe = isRecord(batch.recipe) ? batch.recipe : {};
      const title = readString(batch.name, recipe.name) ?? `Batch ${index + 1}`;
      const batchNo = readString(batch.batchNo);
      return { title: batchNo ? `${title} (#${batchNo})` : title, value: index };
    });
    showSelection.value = true;
  } catch (error) {
    alert.value = error instanceof Error ? error.message : String(error);
    alertType.value = "error";
  } finally {
    brewfatherFetchBusy.value = false;
  }
};

onMounted(() => {
  checkBrewfatherCredentials().catch((error: unknown) => {
    alert.value = error instanceof Error ? error.message : String(error);
    alertType.value = "error";
  });
});

const fileSelected = () => {
  if (chosenFiles.value == null || chosenFiles.value.length === 0) {
    alert.value = t("import.no_file_choosen");
    alertType.value = "warning";
    return;
  }

  const file = chosenFiles.value[0];
  const fileName = file.name.toLowerCase();
  selectedFileType.value = fileName.endsWith(".json") ? "json" : "xml";
  const reader = new FileReader();
  reader.readAsText(file);
  reader.onload = () => {
    fileData.value = reader.result;
    parseFile();
  };
  reader.onerror = () => {
    alert.value = t("import.file_read_failed");
    alertType.value = "error";
  };
};

const refreshAppStoreSchedules = async () => {
  await appStore.getMashSchedules();
};

const upload = async () => {
  if (importedBeer.value == null || importedBeer.value.name == null || importedBeer.value.name === "") {
    alert.value = t("import.import_first");
    alertType.value = "warning";
    return;
  }

  if (webConn == null) {
    alertType.value = "error";
    alert.value = t("configurationBackup.connection_unavailable");
    return;
  }

  uploading.value = true;
  try {
    const schedules: Array<IMashSchedule> = [
      {
        name: `${importedBeer.value.name} (Mash)`,
        boil: false,
        temporary: temporary.value,
        steps: [...importedBeer.value.mashSteps],
        notifications: [...importedBeer.value.mashNotificationsGrouped],
      },
      {
        name: `${importedBeer.value.name} (Boil)`,
        boil: true,
        temporary: temporary.value,
        steps: [...importedBeer.value.boilSteps],
        notifications: [...importedBeer.value.boilNotificationsGrouped],
      },
    ];

    for (const schedule of schedules) {
      const result = await webConn.doPostRequest({
        command: temporary.value ? "SetMashSchedule" : "SaveMashSchedule",
        data: schedule,
      });
      if (!result.success) {
        throw new Error(result.message || t("control.action_failed"));
      }
    }

    alertType.value = "success";
    alert.value = t("import.import_complete");
    await refreshAppStoreSchedules();
  } catch (error) {
    alertType.value = "error";
    alert.value = error instanceof Error ? error.message : String(error);
  } finally {
    uploading.value = false;
  }
};

const temporaryChanged = () => {
  // we need to check if we have reached our max
  if (!temporary.value) {
    const mashName = `${importedBeer.value.name} (Mash)`;
    const boilName = `${importedBeer.value.name} (Boil)`;

    const count = appStore.mashSchedules.filter((s) => s.name !== mashName && s.name !== boilName).length;
    if (count > appStore.maxSchedules.valueOf() - 2) {
      alert.value = `Only ${appStore.maxSchedules} Schedules can be saved!`;
      alertType.value = "warning";
      temporary.value = true;
    }
  }
};
</script>

<template>
  <v-container class="spacing-playground pa-6" fluid>
    <v-alert :type="alertType" v-if="alert" closable @click:close="alert = ''">{{ alert }}</v-alert>

    <v-dialog v-model="showSelection" max-width="500px">
      <v-card>
        <v-toolbar density="compact" color="dialog-header">
          <v-toolbar-title>{{t('import.select_beer')}}</v-toolbar-title>
        </v-toolbar>

        <v-card-text>
          <v-container>
            <v-list :items="foundRecipies" @click:select="selectBeer" />
          </v-container>
        </v-card-text>

        <v-card-actions>
          <v-spacer />
          <v-btn color="blue-darken-1" variant="text" @click="showSelection = false">
            Cancel
          </v-btn>
        </v-card-actions>
      </v-card>
    </v-dialog>

    <v-form fast-fail @submit.prevent>
      <v-row align="center">
        <v-col cols="12" md="8">
          <v-file-input :label='t("import.import_beer")' accept=".xml,.json,application/xml,application/json" :multiple="false" v-model="chosenFiles" @change="fileSelected" />
        </v-col>
        <v-col cols="12" md="4">
          <v-btn
            color="primary"
            class="mb-5"
            :loading="brewfatherFetchBusy"
            :disabled="!brewfatherConfigured || brewfatherFetchBusy"
            @click="fetchBrewfatherBatches">
            {{ t("import.fetch_brewfather") }}
          </v-btn>
        </v-col>
      </v-row>
      <v-row>
        <v-col cols="12" sm="6" md="6" lg="3">
          <v-text-field v-model="importedBeer.name" readonly :label='t("import.name")' />
        </v-col>
        <v-col cols="12" md="3">
          <v-switch v-model="temporary" label="Temporary" color="green" @change="temporaryChanged">
            <template v-slot:append>
              <v-tooltip :text='t("import.temporary_tooltip")'>
                <template v-slot:activator="{ props }">
                  <v-icon size="small" v-bind="props">{{ mdiHelp }}</v-icon>
                </template>
              </v-tooltip>
            </template>
          </v-switch>
        </v-col>
        <v-col cols="12" md="3">
          <v-btn color="success" class="mt-4 mr-2" :loading="uploading" :disabled="uploading" @click="upload"> {{t("import.save_to_controller")}} </v-btn>
        </v-col>
      </v-row>
      <v-row>
        <v-col cols="12">
          <StepEditor v-model="importedBeer.mashSteps" :items-per-page="10" :allow-new="true" :default-boil="false" :label='t("import.mash_steps")' />
        </v-col>
      </v-row>
      <v-row>
        <v-col cols="12">
          <NotificationEditor v-model="importedBeer.mashNotificationsGrouped" :items-per-page="10" :allow-new="true" :label='t("import.mash_notifications")' />
        </v-col>
      </v-row>
      <v-row>
        <v-col cols="12">
          <StepEditor v-model="importedBeer.boilSteps" :items-per-page="10" :allow-new="true" :default-boil="true" :label='t("import.boil_steps")' />
        </v-col>
      </v-row>
      <v-row>
        <v-col cols="12">
          <NotificationEditor v-model="importedBeer.boilNotificationsGrouped" :items-per-page="10" :allow-new="true" :label='t("import.boil_notifications")' />
        </v-col>
      </v-row>
    </v-form>
  </v-container>

</template>
