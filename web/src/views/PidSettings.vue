<script lang="ts" setup>
import WebConn from "@/helpers/webConn";
import { IPidSettings } from "@/interfaces/IPidSettings";
import { mdiHelp } from "@mdi/js";
import { inject, onBeforeUnmount, onMounted, ref, watch } from "vue";

const webConn = inject<WebConn>("webConn");
const tuneProfile = ref<"mash" | "boil">("mash");
const tuneSetpointC = ref(65);
const tuneBusy = ref(false);
const tuneError = ref("");
const saveError = ref("");
const tunePollId = ref<number>();

const pidSettings = ref<IPidSettings>({
  mashPid: { kp: 0, ki: 0, kd: 0 },
  boilPid: { kp: 0, ki: 0, kd: 0 },
  kP: 0,
  kI: 0,
  kD: 0,
  boilkP: 0,
  boilkI: 0,
  boilkD: 0,
  pidLoopTime: 60,
  stepInterval: 60,
  boostModeUntil: 85,
});

const getData = async () => {
  const requestData = {
    command: "GetPIDSettings",
    data: null,
  };

  const [apiResult, tuneStatusResult] = await Promise.all([webConn?.doPostRequest(requestData), webConn?.doPostRequest({ command: "GetPIDAutoTuneStatus", data: null })]);

  if (apiResult === undefined || apiResult.success === false || tuneStatusResult === undefined || tuneStatusResult.success === false) {
    return;
  }
  const settings = apiResult.data as IPidSettings;
  const tuneStatus = tuneStatusResult.data as IPidSettings;
  pidSettings.value = {
    ...settings,
    mashPid: settings.mashPid ?? {
      kp: settings.kP ?? 0,
      ki: settings.kI ?? 0,
      kd: settings.kD ?? 0,
    },
    boilPid: settings.boilPid ?? {
      kp: settings.boilkP ?? 0,
      ki: settings.boilkI ?? 0,
      kd: settings.boilkD ?? 0,
    },
    pidAutoTuneActive: tuneStatus.pidAutoTuneActive,
    pidAutoTuneComplete: tuneStatus.pidAutoTuneComplete,
    pidAutoTuneCycles: tuneStatus.pidAutoTuneCycles,
    pidAutoTuneSetpointC: tuneStatus.pidAutoTuneSetpointC,
    pidAutoTuneProfile: tuneStatus.pidAutoTuneProfile,
    pidAutoTuneKp: tuneStatus.pidAutoTuneKp,
    pidAutoTuneKi: tuneStatus.pidAutoTuneKi,
    pidAutoTuneKd: tuneStatus.pidAutoTuneKd,
    pidAutoTuneMessage: tuneStatus.pidAutoTuneMessage,
    controlProbesHealthy: tuneStatus.controlProbesHealthy,
    controlIdle: tuneStatus.controlIdle,
  };
  tuneBusy.value = tuneStatusResult.data.pidAutoTuneActive === true;
  if ((tuneBusy.value || tuneStatusResult.data.pidAutoTuneComplete) &&
    (tuneStatusResult.data.pidAutoTuneProfile === "mash" || tuneStatusResult.data.pidAutoTuneProfile === "boil")) {
    tuneProfile.value = tuneStatusResult.data.pidAutoTuneProfile;
    tuneSetpointC.value = tuneStatusResult.data.pidAutoTuneSetpointC ??
      (tuneProfile.value === "boil" ? 96 : 65);
  }
  if (!tuneBusy.value) {
    stopTunePolling();
  }
};

onMounted(() => {
  getData();
});

const stopTunePolling = () => {
  if (tunePollId.value !== undefined) {
    window.clearInterval(tunePollId.value);
    tunePollId.value = undefined;
  }
};

const pollTune = () => {
  stopTunePolling();
  tunePollId.value = window.setInterval(() => {
    void getData();
  }, 1000);
};

const startTune = async () => {
  tuneError.value = "";
  const result = await webConn?.doPostRequest({
    command: "StartPIDAutoTune",
    data: { targetProfile: tuneProfile.value, setpointC: tuneSetpointC.value },
  });
  if (!result?.success) {
    tuneError.value = result?.message ?? "Could not start PID auto-tune.";
    return;
  }
  tuneBusy.value = true;
  await getData();
  pollTune();
};

const cancelTune = async () => {
  await webConn?.doPostRequest({ command: "CancelPIDAutoTune", data: null });
  stopTunePolling();
  tuneBusy.value = false;
  await getData();
};

const applyTune = async () => {
  tuneError.value = "";
  const result = await webConn?.doPostRequest({
    command: "ApplyPIDAutoTune",
    data: { targetProfile: pidSettings.value.pidAutoTuneProfile },
  });
  if (!result?.success) {
    tuneError.value = result?.message ?? "Could not apply PID auto-tune result.";
    return;
  }
  await getData();
};

onBeforeUnmount(() => {
  stopTunePolling();
});

const save = async () => {
  if (pidSettings.value == null) {
    return;
  }

  saveError.value = "";
  // force looptime to be int
  pidSettings.value.pidLoopTime = Math.floor(pidSettings.value.pidLoopTime);

  const requestData = {
    command: "SavePIDSettings",
    data: {
      ...pidSettings.value,
      kP: pidSettings.value.mashPid?.kp,
      kI: pidSettings.value.mashPid?.ki,
      kD: pidSettings.value.mashPid?.kd,
      boilkP: pidSettings.value.boilPid?.kp,
      boilkI: pidSettings.value.boilPid?.ki,
      boilkD: pidSettings.value.boilPid?.kd,
    },
  };

  const result = await webConn?.doPostRequest(requestData);
  if (!result?.success) {
    saveError.value = result?.message ?? "Could not save PID settings.";
  }
};

watch(tuneProfile, (profile) => {
  tuneSetpointC.value = profile === "boil" ? 96 : 65;
}, { flush: "sync" });
</script>

<template>
  <v-container class="spacing-playground pa-6" fluid>
    <v-card variant="outlined" class="mb-6">
      <v-card-title>{{ $t("pidSettings.autotune_title") }}</v-card-title>
      <v-card-text>
        <v-row align="center">
          <v-col cols="12" md="3">
            <v-select
              v-model="tuneProfile"
              :items="[
                { title: $t('pidSettings.mash_profile'), value: 'mash' },
                { title: $t('pidSettings.boil_profile'), value: 'boil' },
              ]"
              :label="$t('pidSettings.autotune_profile')"
              :disabled="tuneBusy || pidSettings.pidAutoTuneComplete" />
          </v-col>
          <v-col cols="12" md="3">
            <v-text-field
              v-model.number="tuneSetpointC"
              type="number"
              :min="tuneProfile === 'boil' ? 85 : 40"
              :max="tuneProfile === 'boil' ? 105 : 90"
              step="0.5"
              :label="$t('pidSettings.autotune_setpoint')" />
          </v-col>
          <v-col cols="12" md="2">
            <v-btn
              color="primary"
              :disabled="tuneBusy || !pidSettings.controlProbesHealthy || !pidSettings.controlIdle"
              @click="startTune">
              {{ $t("pidSettings.autotune_start") }}
            </v-btn>
          </v-col>
          <v-col cols="12" md="2">
            <v-btn v-if="tuneBusy" color="error" @click="cancelTune">{{ $t("pidSettings.autotune_cancel") }}</v-btn>
            <v-btn
              v-else-if="pidSettings.pidAutoTuneComplete"
              color="success"
              @click="applyTune">
              {{ $t("pidSettings.autotune_apply") }}
            </v-btn>
          </v-col>
        </v-row>
        <div class="text-caption mb-2">
          {{ $t(tuneProfile === "boil" ? "pidSettings.autotune_boil_rule" : "pidSettings.autotune_mash_rule") }}
        </div>
        <div v-if="tuneError" class="text-error mb-2">{{ tuneError }}</div>
        <div v-if="pidSettings.pidAutoTuneMessage">{{ pidSettings.pidAutoTuneMessage }}</div>
        <div v-if="tuneBusy">
          {{ $t("pidSettings.autotune_progress", [pidSettings.pidAutoTuneCycles ?? 0]) }}
        </div>
        <div v-if="pidSettings.pidAutoTuneComplete">
          {{ $t("pidSettings.autotune_results", [
            $t(pidSettings.pidAutoTuneProfile === "boil" ? "pidSettings.boil_profile" : "pidSettings.mash_profile"),
            (pidSettings.pidAutoTuneKp ?? 0).toFixed(2),
            (pidSettings.pidAutoTuneKi ?? 0).toFixed(3),
            (pidSettings.pidAutoTuneKd ?? 0).toFixed(2),
          ]) }}
        </div>
        <div v-if="!pidSettings.controlProbesHealthy" class="text-caption">
          {{ $t("pidSettings.autotune_idle_required") }}
        </div>
      </v-card-text>
    </v-card>
    <v-form fast-fail @submit.prevent>

      <v-row>
        <v-col cols="12" md="3">
          <v-text-field type="number" v-model.number="pidSettings.pidLoopTime" :label="$t('pidSettings.pidLoopTime')">
            <template v-slot:append>
              <v-tooltip :text="$t('pidSettings.pidLoopTime_tooltip')">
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
          <v-text-field type="number" v-model.number="pidSettings.stepInterval" :label="$t('pidSettings.stepInterval')">
            <template v-slot:append>
              <v-tooltip :text="$t('pidSettings.stepInterval_tooltip')">
                <template v-slot:activator="{ props }">
                  <v-icon size="small" v-bind="props">{{ mdiHelp }}</v-icon>
                </template>
              </v-tooltip>
            </template>
          </v-text-field>
        </v-col>
      </v-row>

      <v-row class="mt-4">
        <v-col cols="12" md="6">
          <v-card variant="outlined" class="pa-3">
            <div class="text-subtitle-2 mb-2">{{ $t("pidSettings.mash_profile") }}</div>
            <v-divider />
            <v-row class="mt-2">
              <v-col cols="4"><v-text-field type="number" v-model.number="pidSettings.mashPid.kp" label="Kp" /></v-col>
              <v-col cols="4"><v-text-field type="number" v-model.number="pidSettings.mashPid.ki" label="Ki" /></v-col>
              <v-col cols="4"><v-text-field type="number" v-model.number="pidSettings.mashPid.kd" label="Kd" /></v-col>
            </v-row>
          </v-card>
        </v-col>
        <v-col cols="12" md="6">
          <v-card variant="outlined" class="pa-3">
            <div class="text-subtitle-2 mb-2">{{ $t("pidSettings.boil_profile") }}</div>
            <v-divider />
            <v-row class="mt-2">
              <v-col cols="4"><v-text-field type="number" v-model.number="pidSettings.boilPid.kp" label="Kp" /></v-col>
              <v-col cols="4"><v-text-field type="number" v-model.number="pidSettings.boilPid.ki" label="Ki" /></v-col>
              <v-col cols="4"><v-text-field type="number" v-model.number="pidSettings.boilPid.kd" label="Kd" /></v-col>
            </v-row>
          </v-card>
        </v-col>
      </v-row>

      <div class="text-subtitle-2 mt-4 mb-2">{{ $t('pidSettings.boost') }}</div>

      <v-row class="mt-4 mb-2">
        <v-col cols="12" md="3">
          <v-text-field type="number" v-model.number="pidSettings.boostModeUntil" :label="$t('pidSettings.boost_until')" :min="0" :max="100">
            <template v-slot:append>
              <v-tooltip :text="$t('pidSettings.boost_until_tooltip')">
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
          <v-btn color="success" class="mt-4 mr-2" @click="save"> {{ $t('general.save') }} </v-btn>
        </v-col>
      </v-row>
      <div v-if="saveError" class="text-error mt-2">{{ saveError }}</div>

    </v-form>
  </v-container>
</template>
