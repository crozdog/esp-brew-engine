<script lang="ts" setup>
import { IMashStep, defaultMashStep } from "@/interfaces/IMashStep";
import { useAppStore } from "@/store/app";
import { mdiDelete, mdiPencil } from "@mdi/js";
import { ref, watch } from "vue";
import { useI18n } from "vue-i18n";
const { t } = useI18n({ useScope: "global" });

const appStore = useAppStore();

const props = defineProps({
  label: { type: String, required: false, default: "Steps" },
  itemsPerPage: { type: Number, required: false, default: 50 },
  allowNew: { type: Boolean, required: false, default: true },
  defaultBoil: { type: Boolean, required: false, default: false },
});

// steps as 2-way data with v-model
const steps = defineModel<Array<IMashStep>>({ required: true });

const itemsPerPage = ref<number>(props.itemsPerPage);
watch(
  () => props.itemsPerPage,
  () => {
    itemsPerPage.value = props.itemsPerPage;
  },
);

const allowNew = ref<boolean>(props.allowNew);
watch(
  () => props.allowNew,
  () => {
    allowNew.value = props.allowNew;
  },
);

// Steps
const tableStepsHeaders = ref<Array<any>>([
  { title: t("stepEditor.index"), key: "index", align: "start" },
  { title: t("stepEditor.name"), key: "name", align: "start" },
  { title: `${t("stepEditor.temperature")} ${appStore.tempUnit}`, key: "temperature", align: "end" },
  { title: t("stepEditor.step_time"), key: "stepTime", align: "end" },
  { title: t("stepEditor.extend_step_time"), key: "extendStepTimeIfNeeded", align: "end" },
  { title: t("stepEditor.allow_boost"), key: "allowBoost", align: "end" },
  { title: t("stepEditor.pid_profile"), key: "boil", align: "end" },
  { title: t("stepEditor.additions"), key: "additions", align: "end" },
  { title: t("stepEditor.hold_time"), key: "time", align: "end" },
  { title: t("stepEditor.actions"), key: "actions", sortable: false },
]);
const sortStepsBy = ref<Array<any>>([{ key: "index", order: "asc" }]);

const showStepDialog = ref<boolean>(false);
const showStepDeleteDialog = ref<boolean>(false);
const editingStep = ref<IMashStep>(defaultMashStep);
const newAdditionName = ref("");
const newAdditionTime = ref(0);

const closeDialog = async () => {
  showStepDialog.value = false;
};

const closeDeleteDialog = async () => {
  showStepDeleteDialog.value = false;
};

const editStep = async (item: IMashStep) => {
  item.additions ??= [];
  item.pumpMode ??= "manual";
  item.pumpOnSeconds ??= 300;
  item.pumpOffSeconds ??= 45;
  item.holdForConfirmation ??= false;
  item.heatingProfile ??= "auto";
  item.timerStartMode ??= "onTarget";
  editingStep.value = item;
  showStepDialog.value = true;
};

const newStep = async () => {
  const step = { ...defaultMashStep, additions: [] };
  step.boil = props.defaultBoil;

  // increment index if there are already steps, otherwise default 0 is ok
  if (steps.value.length > 0) {
    step.index = Math.max(...steps.value.map((s) => s.index)) + 1;
  }

  steps.value.push(step);

  editingStep.value = step;
  showStepDialog.value = true;
};

const addBoilAddition = () => {
  const name = newAdditionName.value.trim();
  if (!name || !Number.isInteger(newAdditionTime.value) || newAdditionTime.value < 0) {
    return;
  }

  editingStep.value.additions.push({
    name,
    timeRemainingMinutes: newAdditionTime.value,
    alerted: false,
    acknowledged: false,
  });
  newAdditionName.value = "";
  newAdditionTime.value = 0;
};

const stepNameChanged = (name: string) => {
  const normalized = name.toLowerCase();
  if (!editingStep.value.holdForConfirmation && (normalized.includes("strike") || normalized.includes("mash-in") || normalized.includes("mash in"))) {
    editingStep.value.holdForConfirmation = true;
  }
};

const openStepsDeleteDialog = async (item: IMashStep) => {
  editingStep.value = item;
  showStepDeleteDialog.value = true;
};

const stepDeleteItemOk = async () => {
  steps.value = steps.value.filter((s) => s !== editingStep.value);

  closeDeleteDialog();
};
</script>

<template>
  <v-data-table
    :sort-by="sortStepsBy"
    :items-per-page="itemsPerPage"
    :headers="tableStepsHeaders"
    :items="steps"
    density="compact"
    item-value="name">
    <template v-slot:top>
      <v-toolbar density="compact">
        <v-toolbar-title>{{ props.label }}</v-toolbar-title>
        <v-spacer />
        <v-btn color="secondary" variant="outlined" class="mr-5" v-if="allowNew" @click="newStep()">{{t('stepEditor.new_step')}}</v-btn>

        <v-dialog v-model="showStepDialog" max-width="500px">
          <v-card>
            <v-toolbar density="compact" color="dialog-header">
              <v-toolbar-title>{{t('general.edit')}}</v-toolbar-title>
            </v-toolbar>

            <v-card-text>
              <v-container>
                <v-row>
                  <v-text-field type="number" v-model.number="editingStep.index" :label='t("stepEditor.index")' />
                </v-row>
                <v-row>
                  <v-text-field v-model="editingStep.name" :label='t("stepEditor.name")' @update:model-value="stepNameChanged" />
                </v-row>
                <v-row>
                  <v-text-field type="number" v-model.number="editingStep.temperature" :label="`${t('stepEditor.temperature')} ${appStore.tempUnit}`" />
                </v-row>
                <v-row>
                  <v-text-field type="number" v-model.number="editingStep.stepTime" :label='t("stepEditor.step_time")' />
                </v-row>
                <v-row>
                  <v-checkbox v-model="editingStep.extendStepTimeIfNeeded" :label='t("stepEditor.extend_step_time")' />
                </v-row>     
               <v-row>
                  <v-checkbox v-model="editingStep.allowBoost" :label='t("stepEditor.allow_boost")' />
                </v-row>
                <v-row>
                  <v-checkbox v-model="editingStep.boil" :label='t("stepEditor.use_boil_pid")' />
                </v-row>
                <v-row>
                  <v-select
                    v-model="editingStep.heatingProfile"
                    :items="[
                      { title: t('stepEditor.profile_auto'), value: 'auto' },
                      { title: t('stepEditor.profile_gentle'), value: 'gentle' },
                      { title: t('stepEditor.profile_boil'), value: 'boil' },
                    ]"
                    :label='t("stepEditor.heating_profile")' />
                </v-row>
                <v-row>
                  <v-select
                    v-model="editingStep.timerStartMode"
                    :items="[
                      { title: t('stepEditor.timer_on_target'), value: 'onTarget' },
                      { title: t('stepEditor.timer_immediate'), value: 'immediate' },
                    ]"
                    :label='t("stepEditor.timer_start_mode")' />
                </v-row>
                <v-row>
                  <v-text-field type="number" v-model.number="editingStep.time" :label='t("stepEditor.hold_time")' />
                </v-row>
                <v-row>
                  <v-checkbox
                    v-model="editingStep.holdForConfirmation"
                    :label='t("stepEditor.hold_for_dough_in")' />
                </v-row>
                <v-row>
                  <v-select
                    v-model="editingStep.pumpMode"
                    :items="[
                      { title: t('stepEditor.pump_manual'), value: 'manual' },
                      { title: t('stepEditor.pump_continuous'), value: 'continuous' },
                      { title: t('stepEditor.pump_interval'), value: 'interval' },
                    ]"
                    :label='t("stepEditor.pump_mode")' />
                </v-row>
                <v-row v-if="editingStep.pumpMode === 'interval'">
                  <v-col cols="6">
                    <v-text-field
                      v-model.number="editingStep.pumpOnSeconds"
                      type="number"
                      min="1"
                      max="3600"
                      :label='t("stepEditor.pump_on_seconds")' />
                  </v-col>
                  <v-col cols="6">
                    <v-text-field
                      v-model.number="editingStep.pumpOffSeconds"
                      type="number"
                      min="1"
                      max="3600"
                      :label='t("stepEditor.pump_off_seconds")' />
                  </v-col>
                </v-row>
                <v-row v-if="editingStep.boil">
                  <v-col cols="12">
                    <div class="text-subtitle-2 mb-2">{{ t("stepEditor.additions") }}</div>
                    <v-row v-for="(addition, additionIndex) in editingStep.additions" :key="additionIndex" align="center">
                      <v-col cols="6">
                        <v-text-field v-model="addition.name" :label='t("stepEditor.addition_name")' />
                      </v-col>
                      <v-col cols="4">
                        <v-text-field
                          v-model.number="addition.timeRemainingMinutes"
                          type="number"
                          min="0"
                          max="1440"
                          :label='t("stepEditor.addition_time_remaining")' />
                      </v-col>
                      <v-col cols="2">
                        <v-btn
                          icon
                          size="small"
                          color="error"
                          :aria-label='t("general.delete")'
                          @click="editingStep.additions.splice(additionIndex, 1)">
                          <v-icon :icon="mdiDelete" />
                        </v-btn>
                      </v-col>
                    </v-row>
                    <v-row align="center">
                      <v-col cols="6">
                        <v-text-field v-model="newAdditionName" :label='t("stepEditor.addition_name")' />
                      </v-col>
                      <v-col cols="4">
                        <v-text-field
                          v-model.number="newAdditionTime"
                          type="number"
                          min="0"
                          max="1440"
                          :label='t("stepEditor.addition_time_remaining")' />
                      </v-col>
                      <v-col cols="2">
                        <v-btn
                          color="secondary"
                          variant="outlined"
                          :disabled="!newAdditionName.trim() || !Number.isInteger(newAdditionTime) || newAdditionTime < 0 || newAdditionTime > 1440"
                          @click="addBoilAddition">
                          {{ t("stepEditor.add_addition") }}
                        </v-btn>
                      </v-col>
                    </v-row>
                  </v-col>
                </v-row>
              </v-container>
            </v-card-text>

            <v-card-actions>
              <v-spacer />
              <v-btn color="blue-darken-1" variant="text" @click="closeDialog">
                {{ t('general.close') }}
              </v-btn>
            </v-card-actions>
          </v-card>
        </v-dialog>
        <v-dialog v-model="showStepDeleteDialog" max-width="500px">
          <v-card>
            <v-card-title class="text-h5">{{ t('general.delete_message') }}</v-card-title>
            <v-card-actions>
              <v-spacer />
              <v-btn color="blue-darken-1" variant="text" @click="closeDeleteDialog">{{ t('general.cancel') }}</v-btn>
              <v-btn color="blue-darken-1" variant="text" @click="stepDeleteItemOk">{{ t('general.ok') }}</v-btn>
              <v-spacer />
            </v-card-actions>
          </v-card>
        </v-dialog>
      </v-toolbar>
    </template>
    <template v-slot:[`item.actions`]="{ item }">
      <v-icon size="small" class="me-2" @click="editStep(item)" :icon="mdiPencil" />
      <v-icon size="small" @click="openStepsDeleteDialog(item)" :icon="mdiDelete" />
    </template>
    <template v-slot:[`item.extendStepTimeIfNeeded`]="{ item }">
      <v-checkbox-btn class="align-right justify-center" v-model="item.extendStepTimeIfNeeded" disabled />
    </template>
    <template v-slot:[`item.allowBoost`]="{ item }">
      <v-checkbox-btn class="align-right justify-center" v-model="item.allowBoost" disabled />
    </template>
    <template v-slot:[`item.boil`]="{ item }">
      {{ item.boil ? t("stepEditor.boil") : t("stepEditor.mash") }}
    </template>
    <template v-slot:[`item.additions`]="{ item }">
      <span v-if="!item.additions?.length">—</span>
      <div v-for="(addition, additionIndex) in item.additions" :key="`${item.index}-${additionIndex}`">
        {{ addition.name }} ({{ addition.timeRemainingMinutes }} min)
      </div>
    </template>

  </v-data-table>
</template>
