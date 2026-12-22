/*
 * esp-brew-engine
 * Copyright (C) Dekien Jeroen 2024
 */
#include "brew-engine.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <memory>
#include <new>
#include <limits>
#include "esp_rom_sys.h"
#include "esp_idf_version.h"
#include "esp_task_wdt.h"
#include "esp_http_client.h"
#include "esp_crt_bundle.h"
#include "mbedtls/base64.h"

using namespace std;
using json = nlohmann::json;

static const char *TAG = "BrewEngine";

#ifndef CONFIG_LEVEL_SENSOR
#define CONFIG_LEVEL_SENSOR 0
#endif

#ifndef CONFIG_LEVEL_SENSOR_ACTIVE_LOW
#define CONFIG_LEVEL_SENSOR_ACTIVE_LOW 1
#endif

namespace
{
constexpr uint8_t LCD_RS = 0x01;
constexpr uint8_t LCD_ENABLE = 0x04;
constexpr uint8_t LCD_BACKLIGHT = 0x08;
constexpr uint8_t LCD_ROW_OFFSETS[] = {0x00, 0x40, 0x14, 0x54};

float toCelsius(float temperature, TemperatureScale scale)
{
	return scale == Fahrenheit ? (temperature - 32.0f) * (5.0f / 9.0f) : temperature;
}
}

// esp http server only works with static handlers, no other option atm then to save a pointer.
BrewEngine *mainInstance;

BrewEngine::BrewEngine(SettingsManager *settingsManager)
{
	ESP_LOGI(TAG, "BrewEngine Construct");
	this->settingsManager = settingsManager;
	mainInstance = this;
}

void BrewEngine::PrepareSafeOutputs()
{
	this->readSystemSettings();
	this->readHeaterSettings();

	this->gpioHigh = this->invertOutputs ? 0 : 1;
	this->gpioLow = this->invertOutputs ? 1 : 0;
	this->initHeaters();

	if (this->stir_PIN > GPIO_NUM_0 && GPIO_IS_VALID_GPIO(this->stir_PIN))
	{
		gpio_reset_pin(this->stir_PIN);
		gpio_set_level(this->stir_PIN, this->gpioLow);
		gpio_set_direction(this->stir_PIN, GPIO_MODE_OUTPUT);
	}
	if (this->levelSensorEnabled)
	{
		uint64_t reservedPinMask = 0;
		auto reservePin = [&reservedPinMask](gpio_num_t pin)
		{
			if (pin > GPIO_NUM_0 && GPIO_IS_VALID_GPIO(pin))
			{
				reservedPinMask |= 1ULL << pin;
			}
		};
		reservePin(this->stir_PIN);
		reservePin(this->buzzer_PIN);
		reservePin(this->oneWire_PIN);
		reservePin(this->displayScl_PIN);
		reservePin(this->displaySda_PIN);
		for (const auto &heater : this->heaters)
		{
			reservePin(heater->pinNr);
		}
		if (reservedPinMask & (1ULL << this->levelSensor_PIN))
		{
			ESP_LOGE(TAG, "Level sensor GPIO%d conflicts with a configured hardware pin; disabling it", this->levelSensor_PIN);
			this->levelSensor_PIN = GPIO_NUM_0;
			this->levelSensorEnabled = false;
		}
		else
		{
			gpio_reset_pin(this->levelSensor_PIN);
			gpio_config_t config = {};
			config.pin_bit_mask = 1ULL << this->levelSensor_PIN;
			config.mode = GPIO_MODE_INPUT;
			config.pull_up_en = this->levelSensorActiveLow ? GPIO_PULLUP_ENABLE : GPIO_PULLUP_DISABLE;
			config.pull_down_en = this->levelSensorActiveLow ? GPIO_PULLDOWN_DISABLE : GPIO_PULLDOWN_ENABLE;
			config.intr_type = GPIO_INTR_DISABLE;
			const esp_err_t error = gpio_config(&config);
			if (error != ESP_OK)
			{
				ESP_LOGE(TAG, "Could not initialize level sensor GPIO%d: %s", this->levelSensor_PIN, esp_err_to_name(error));
				this->levelSensorEnabled = false;
			}
			else
			{
				const bool present = (gpio_get_level(this->levelSensor_PIN) == 0) == this->levelSensorActiveLow;
				this->levelSensorCandidate = present;
				this->levelSensorCandidateSince = steady_clock::now();
				this->levelSensorLiquidPresent = false;
				this->levelSensorDebounced = false;
			}
		}
	}
	this->safeOutputsPrepared = true;
}

void BrewEngine::Init()
{
	if (!this->safeOutputsPrepared)
	{
		this->PrepareSafeOutputs();
	}

	if (!this->stir_PIN)
	{
		ESP_LOGW(TAG, "StirPin is not configured!");

		this->stirStatusText = "Disabled";
	}
	else
	{
		gpio_set_level(this->stir_PIN, this->gpioLow);
	}

	if (!this->buzzer_PIN)
	{
		ESP_LOGW(TAG, "Buzzer is not configured!");
	}
	else
	{
		gpio_reset_pin(this->buzzer_PIN);
		gpio_set_direction(this->buzzer_PIN, GPIO_MODE_OUTPUT);
		gpio_set_level(this->buzzer_PIN, this->gpioLow);
	}

	// read other settings like maishschedules and pid
	this->readSettings();

	this->readTempSensorSettings();

	this->initOneWire();

	this->detectOnewireTemperatureSensors();

	this->initMqtt();

	this->run = true;
	if (xTaskCreate(&this->safetyAlarmLoop, "safety_alarm_task", 2048, this, 6,
					&this->safetyAlarmTaskHandle) != pdPASS)
	{
		ESP_LOGE(TAG, "Could not start safety alarm task");
		this->safetyAlarmTaskHandle = NULL;
	}
	if (xTaskCreate(&this->boilAdditionAlarmLoop, "boil_addition_alarm", 2048, this, 5, NULL) != pdPASS)
	{
		ESP_LOGE(TAG, "Could not start boil addition alarm task");
	}
	this->initButtons();
	this->initDisplay();

	xTaskCreate(&this->readLoop, "readloop_task", 4096, this, 5, NULL);

	this->server = this->startWebserver();
}

void BrewEngine::initHeaters()
{
	for (auto const &heater : this->heaters)
	{
		ESP_LOGI(TAG, "Heater %s Configured", heater->name.c_str());

		gpio_reset_pin(heater->pinNr);
		gpio_set_level(heater->pinNr, this->gpioLow);
		gpio_set_direction(heater->pinNr, GPIO_MODE_OUTPUT);
	}
}

esp_err_t BrewEngine::displayWriteByte(uint8_t value, bool data)
{
	uint8_t mode = LCD_BACKLIGHT | (data ? LCD_RS : 0);
	uint8_t high = (value & 0xF0) | mode;
	uint8_t low = ((value << 4) & 0xF0) | mode;
	uint8_t sequence[] = {
		high,
		(uint8_t)(high | LCD_ENABLE),
		high,
		low,
		(uint8_t)(low | LCD_ENABLE),
		low,
	};

	return esp_lcd_panel_io_tx_param(this->displayIo, -1, sequence, sizeof(sequence));
}

esp_err_t BrewEngine::displayWriteLine(uint8_t row, const char *text)
{
	if (row >= 4)
	{
		return ESP_ERR_INVALID_ARG;
	}

	esp_err_t err = this->displayWriteByte(0x80 | LCD_ROW_OFFSETS[row], false);
	bool padding = false;
	for (size_t column = 0; err == ESP_OK && column < 20; column++)
	{
		if (!padding && text[column] == '\0')
		{
			padding = true;
		}
		uint8_t character = padding ? ' ' : (uint8_t)text[column];
		err = this->displayWriteByte(character, true);
	}
	return err;
}

void BrewEngine::initDisplay()
{
	if (!this->displayScl_PIN || !this->displaySda_PIN)
	{
		ESP_LOGI(TAG, "Display is disabled");
		return;
	}

	i2c_master_bus_config_t busConfig = {};
	busConfig.i2c_port = I2C_NUM_0;
	busConfig.sda_io_num = this->displaySda_PIN;
	busConfig.scl_io_num = this->displayScl_PIN;
	busConfig.clk_source = I2C_CLK_SRC_DEFAULT;
	busConfig.glitch_ignore_cnt = 7;
	busConfig.flags.enable_internal_pullup = true;

	esp_err_t err = i2c_new_master_bus(&busConfig, &this->displayBus);
	if (err != ESP_OK)
	{
		ESP_LOGE(TAG, "Could not initialize display I2C bus: %s", esp_err_to_name(err));
		return;
	}

	esp_lcd_panel_io_i2c_config_t ioConfig = {};
	ioConfig.dev_addr = this->displayAddress;
	ioConfig.control_phase_bytes = 1;
	ioConfig.dc_bit_offset = 0;
	ioConfig.lcd_cmd_bits = 8;
	ioConfig.lcd_param_bits = 8;
	ioConfig.flags.disable_control_phase = true;
	ioConfig.scl_speed_hz = 100000;

	err = esp_lcd_new_panel_io_i2c(this->displayBus, &ioConfig, &this->displayIo);
	if (err != ESP_OK)
	{
		ESP_LOGE(TAG, "Could not initialize display at 0x%02X: %s", this->displayAddress, esp_err_to_name(err));
		i2c_del_master_bus(this->displayBus);
		this->displayBus = NULL;
		return;
	}

	// HD44780 4-bit initialization through the common PCF8574 backpack mapping.
	esp_rom_delay_us(50000);
	uint8_t initSequence[] = {0x30, 0x30, 0x30, 0x20};
	for (uint8_t nibble : initSequence)
	{
		uint8_t sequence[] = {
			(uint8_t)(nibble | LCD_BACKLIGHT),
			(uint8_t)(nibble | LCD_BACKLIGHT | LCD_ENABLE),
			(uint8_t)(nibble | LCD_BACKLIGHT),
		};
		err = esp_lcd_panel_io_tx_param(this->displayIo, -1, sequence, sizeof(sequence));
		if (err != ESP_OK)
		{
			break;
		}
		esp_rom_delay_us(5000);
	}

	if (err == ESP_OK) err = this->displayWriteByte(0x28, false); // 4-bit, 2-line font (also used by 20x4)
	if (err == ESP_OK) err = this->displayWriteByte(0x08, false); // display off
	if (err == ESP_OK) err = this->displayWriteByte(0x01, false); // clear
	esp_rom_delay_us(2000);
	if (err == ESP_OK) err = this->displayWriteByte(0x06, false); // increment cursor
	if (err == ESP_OK) err = this->displayWriteByte(0x0C, false); // display on, cursor off

	if (err != ESP_OK)
	{
		ESP_LOGE(TAG, "Could not configure display at 0x%02X: %s", this->displayAddress, esp_err_to_name(err));
		esp_lcd_panel_io_del(this->displayIo);
		i2c_del_master_bus(this->displayBus);
		this->displayIo = NULL;
		this->displayBus = NULL;
		return;
	}

	ESP_LOGI(TAG, "2004 display initialized at I2C address 0x%02X", this->displayAddress);
	xTaskCreate(&this->displayLoop, "display_task", 3072, this, 4, NULL);
}

void BrewEngine::displayLoop(void *arg)
{
	BrewEngine *instance = (BrewEngine *)arg;
	char oneLine[21];
	char twoLine[21];
	char threeLine[21];
	char fourLine[21];

	while (instance->run)
	{
		const float currentC = toCelsius(instance->temperature, instance->temperatureScale);
		const float targetC = toCelsius(instance->targetTemperature, instance->temperatureScale);
		const float rateCPerMinute = instance->thermalRateCPerMinute.load();

		const ExecutionStep *step = nullptr;
		auto currentStep = instance->executionSteps.find(instance->currentMashStep);
		if (currentStep != instance->executionSteps.end())
		{
			step = currentStep->second;
		}
		if (instance->delayedStartArmed)
		{
			const time_t armedTime = system_clock::to_time_t(instance->scheduledStartAt);
			struct tm localTime = {};
			localtime_r(&armedTime, &localTime);
			snprintf(oneLine, sizeof(oneLine), "ARMED %02d:%02d", localTime.tm_hour, localTime.tm_min);
		}
		else if (instance->doughInPending)
		{
			snprintf(oneLine, sizeof(oneLine), "HOLD: DOUGH-IN?");
		}
		else if (step)
		{
			const auto remaining = duration_cast<seconds>(step->time - system_clock::now()).count();
			if (instance->schedulePaused)
			{
				snprintf(oneLine, sizeof(oneLine), "PAUSED %-11.11s", step->name.c_str());
			}
			else
			{
				const unsigned int displayStepIndex = std::min<uint16_t>(99, step->scheduleStepIndex);
				const unsigned int displayMinutes = (unsigned int)std::min<int64_t>(999, std::max<int64_t>(0, remaining) / 60);
				const unsigned int displaySeconds = (unsigned int)(std::max<int64_t>(0, remaining) % 60);
				snprintf(oneLine, sizeof(oneLine), "%02u %-8.8s %03u:%02u",
					displayStepIndex, step->name.c_str(), displayMinutes, displaySeconds);
			}
		}
		else
		{
			snprintf(oneLine, sizeof(oneLine), "IDLE %-14.14s", instance->selectedMashScheduleName.c_str());
		}

		snprintf(twoLine, sizeof(twoLine), "%.1f/%.1fC %+4.1fC/m", currentC, targetC, rateCPerMinute);
		uint8_t firstDuty = 0;
		uint8_t secondDuty = 0;
		for (const auto &heater : instance->heaters)
		{
			if (heater->pinNr == GPIO_NUM_32) firstDuty = heater->burnTime;
			if (heater->pinNr == GPIO_NUM_33) secondDuty = heater->burnTime;
		}
		const char *pumpState = instance->pumpIntervalMode ? "CYC" :
			(instance->pumpIsOn ? "ON" : "OFF");
		snprintf(threeLine, sizeof(threeLine), "H1:%u%%H2:%u%%P:%s",
			firstDuty, secondDuty, pumpState);
		if (instance->safetyTripLatched &&
			instance->safetyTripReason == "Low Liquid / Level Sensor Trip")
		{
			snprintf(fourLine, sizeof(fourLine), "LOW LIQUID SENSOR");
		}
		else if (instance->boilAdditionAlertActive)
		{
			string additionName = "ALERT";
			{
				std::lock_guard<std::mutex> lock(instance->boilAdditionMutex);
				auto activeAddition = std::find_if(instance->runtimeBoilAdditions.begin(),
					instance->runtimeBoilAdditions.end(), [](const BrewEngine::RuntimeBoilAddition &addition)
					{
						return addition.alerted && !addition.acknowledged;
					});
				if (activeAddition != instance->runtimeBoilAdditions.end())
				{
					additionName = activeAddition->name;
				}
			}
			snprintf(fourLine, sizeof(fourLine), ">> ADD: %.8s <<", additionName.c_str());
		}
		else if (instance->safetyTripLatched)
		{
			snprintf(fourLine, sizeof(fourLine), "SAFETY: %.12s", instance->safetyTripReason.c_str());
		}
		else if (instance->pidAutoTuneActive)
		{
			snprintf(fourLine, sizeof(fourLine), "PID TUNE %u/5", instance->pidAutoTuneCycles.load());
		}
		else if (instance->controlRun && instance->probeDifferentialInterlock)
		{
			snprintf(fourLine, sizeof(fourLine), "PROBE SPREAD HOLD");
		}
		else
		{
			snprintf(fourLine, sizeof(fourLine), "%-20.20s",
				instance->controlRun ? instance->selectedMashScheduleName.c_str() : instance->localIpAddress.c_str());
		}

		if (instance->displayWriteLine(0, oneLine) != ESP_OK ||
			instance->displayWriteLine(1, twoLine) != ESP_OK ||
			instance->displayWriteLine(2, threeLine) != ESP_OK ||
			instance->displayWriteLine(3, fourLine) != ESP_OK)
		{
			ESP_LOGW(TAG, "Failed to update display");
		}

		vTaskDelay(pdMS_TO_TICKS(500));
	}

	vTaskDelete(NULL);
}

void BrewEngine::initButtons()
{
	uint64_t reservedPinMask = 0;
	uint64_t buttonPinMask = 0;
	auto reservePin = [&reservedPinMask](gpio_num_t pin)
	{
		if (pin > GPIO_NUM_0 && GPIO_IS_VALID_GPIO(pin))
		{
			reservedPinMask |= 1ULL << pin;
		}
	};
	reservePin(this->stir_PIN);
	reservePin(this->buzzer_PIN);
	reservePin(this->oneWire_PIN);
	reservePin(this->displayScl_PIN);
	reservePin(this->displaySda_PIN);
	reservePin(this->levelSensor_PIN);
	for (const auto &heater : this->heaters)
	{
		reservePin(heater->pinNr);
	}

	auto addButton = [&reservedPinMask, &buttonPinMask](gpio_num_t &pin, const char *name)
	{
		if (pin == GPIO_NUM_0)
		{
			return;
		}
		if (!GPIO_IS_VALID_GPIO(pin) || pin > GPIO_NUM_33)
		{
			ESP_LOGE(TAG, "%s button GPIO%d is invalid; disabling it", name, pin);
			pin = GPIO_NUM_NC;
			return;
		}
		uint64_t pinBit = 1ULL << pin;
		if (reservedPinMask & pinBit)
		{
			ESP_LOGE(TAG, "%s button GPIO%d conflicts with a configured hardware pin; disabling it", name, pin);
			pin = GPIO_NUM_NC;
			return;
		}
		if (buttonPinMask & pinBit)
		{
			ESP_LOGE(TAG, "%s button GPIO%d conflicts with another button; disabling it", name, pin);
			pin = GPIO_NUM_NC;
			return;
		}
		buttonPinMask |= pinBit;
	};

	addButton(this->stirButton_PIN, "Stir");
	addButton(this->scheduleButton_PIN, "Schedule");
	addButton(this->nextScheduleButton_PIN, "Pause/resume");
	addButton(this->advanceStepButton_PIN, "Advance step");
	if (buttonPinMask == 0)
	{
		ESP_LOGI(TAG, "Button inputs are disabled");
		return;
	}

	gpio_config_t config = {};
	config.pin_bit_mask = buttonPinMask;
	config.mode = GPIO_MODE_INPUT;
	config.pull_up_en = GPIO_PULLUP_ENABLE;
	config.pull_down_en = GPIO_PULLDOWN_DISABLE;
	config.intr_type = GPIO_INTR_DISABLE;
	esp_err_t err = gpio_config(&config);
	if (err != ESP_OK)
	{
		ESP_LOGE(TAG, "Could not initialize button inputs: %s", esp_err_to_name(err));
		return;
	}

	ESP_LOGI(TAG, "Button inputs initialized (stir GPIO%d, schedule GPIO%d, pause/resume GPIO%d, advance GPIO%d)",
		this->stirButton_PIN, this->scheduleButton_PIN, this->nextScheduleButton_PIN, this->advanceStepButton_PIN);
	xTaskCreate(&this->buttonLoop, "button_task", 4096, this, 4, NULL);
}

void BrewEngine::buttonLoop(void *arg)
{
	BrewEngine *instance = (BrewEngine *)arg;
	struct ButtonState
	{
		gpio_num_t pin;
		bool candidatePressed = false;
		bool stablePressed = false;
		uint8_t stableSamples = 0;
	};

	ButtonState stirButton = {instance->stirButton_PIN};
	ButtonState scheduleButton = {instance->scheduleButton_PIN};
	ButtonState pauseResumeButton = {instance->nextScheduleButton_PIN};
	ButtonState advanceStepButton = {instance->advanceStepButton_PIN};
	TickType_t advancePressStartedAt = 0;
	bool advanceAlertDuringPress = false;

	auto pressed = [](ButtonState &button)
	{
		if (button.pin <= GPIO_NUM_0)
		{
			return false;
		}

		bool currentPressed = gpio_get_level(button.pin) == 0;
		if (currentPressed != button.candidatePressed)
		{
			button.candidatePressed = currentPressed;
			button.stableSamples = 1;
		}
		else if (button.stableSamples < 3)
		{
			button.stableSamples++;
		}

		if (button.stableSamples >= 3 && button.stablePressed != button.candidatePressed)
		{
			button.stablePressed = button.candidatePressed;
			return button.stablePressed;
		}
		return false;
	};

	while (instance->run)
	{
		if (pressed(stirButton))
		{
			instance->togglePump();
		}

		if (pressed(scheduleButton))
		{
			if (instance->delayedStartArmed)
			{
				ESP_LOGI(TAG, "Scheduled start cancelled by button");
				instance->stop();
			}
			else if (instance->controlRun)
			{
				ESP_LOGI(TAG, "Schedule stopped by button");
				instance->stop();
			}
			else
			{
				if (instance->selectedMashScheduleName.empty())
				{
					ESP_LOGW(TAG, "No schedule selected; ignoring schedule button");
				}
				else
				{
					ESP_LOGI(TAG, "Schedule started by button");
					instance->start();
				}
			}
		}

		if (pressed(pauseResumeButton))
		{
			if (instance->controlRun)
			{
				instance->togglePause();
			}
			else
			{
				ESP_LOGW(TAG, "No running schedule; ignoring pause/resume button");
			}
		}

		bool wasAdvancePressed = advanceStepButton.stablePressed;
		pressed(advanceStepButton);
		bool isAdvancePressed = advanceStepButton.stablePressed;
		if (!wasAdvancePressed && isAdvancePressed)
		{
			advancePressStartedAt = xTaskGetTickCount();
			advanceAlertDuringPress = instance->boilAdditionAlertActive.load();
		}
		if (isAdvancePressed && instance->boilAdditionAlertActive.load())
		{
			advanceAlertDuringPress = true;
		}
		if (wasAdvancePressed && !isAdvancePressed)
		{
			TickType_t pressDuration = xTaskGetTickCount() - advancePressStartedAt;
			if (instance->boilAdditionAlertActive.load())
			{
				advanceAlertDuringPress = true;
				instance->acknowledgeBoilAdditionAlerts();
			}
			else if (!advanceAlertDuringPress && instance->doughInPending.load())
			{
				instance->confirmDoughIn();
			}
			else if (!advanceAlertDuringPress && pressDuration >= pdMS_TO_TICKS(1500))
			{
				if (!instance->advanceScheduleStep())
				{
					ESP_LOGW(TAG, "No next schedule step available; ignoring advance button");
				}
			}
			advanceAlertDuringPress = false;
		}

		vTaskDelay(pdMS_TO_TICKS(20));
	}

	vTaskDelete(NULL);
}

void BrewEngine::readSystemSettings()
{
	ESP_LOGI(TAG, "Reading System Settings");

	// io settings
	this->oneWire_PIN = (gpio_num_t)this->settingsManager->Read("onewirePin", (uint16_t)CONFIG_ONEWIRE);
	this->displayScl_PIN = (gpio_num_t)this->settingsManager->Read("displaySclPin", (uint16_t)CONFIG_DISPLAY_SCL);
	this->displaySda_PIN = (gpio_num_t)this->settingsManager->Read("displaySdaPin", (uint16_t)CONFIG_DISPLAY_SDA);
	this->displayAddress = this->settingsManager->Read("displayAddr", (uint8_t)CONFIG_DISPLAY_ADDRESS);
	this->stir_PIN = (gpio_num_t)this->settingsManager->Read("stirPin", (uint16_t)CONFIG_STIR);
	this->stirButton_PIN = (gpio_num_t)this->settingsManager->Read("stirButtonPin", (uint16_t)CONFIG_STIR_BUTTON);
	this->scheduleButton_PIN = (gpio_num_t)this->settingsManager->Read("schedButtonPin", (uint16_t)CONFIG_SCHEDULE_BUTTON);
	this->nextScheduleButton_PIN = (gpio_num_t)this->settingsManager->Read("nextSchedBtnPin", (uint16_t)CONFIG_NEXT_SCHEDULE_BUTTON);
	this->advanceStepButton_PIN = (gpio_num_t)this->settingsManager->Read("advanceStepButtonPin", (uint16_t)CONFIG_ADVANCE_STEP_BUTTON);
	this->buzzer_PIN = (gpio_num_t)this->settingsManager->Read("buzzerPin", (uint16_t)CONFIG_BUZZER);
	this->buzzerTime = this->settingsManager->Read("buzzerTime", (uint8_t)2);
	this->levelSensor_PIN = (gpio_num_t)this->settingsManager->Read("levelSensorPin", (uint16_t)CONFIG_LEVEL_SENSOR);
	bool defaultLevelSensorActiveLow = false;
#if defined(CONFIG_LEVEL_SENSOR_ACTIVE_LOW)
	defaultLevelSensorActiveLow = true;
#endif
	this->levelSensorActiveLow = this->settingsManager->Read("lvlActiveLow", defaultLevelSensorActiveLow);
	if (this->levelSensor_PIN != GPIO_NUM_0 &&
		(!GPIO_IS_VALID_GPIO(this->levelSensor_PIN) || this->levelSensor_PIN > GPIO_NUM_33))
	{
		ESP_LOGE(TAG, "Level sensor GPIO%d is invalid; disabling it", this->levelSensor_PIN);
		this->levelSensor_PIN = GPIO_NUM_0;
	}
	this->levelSensorConfiguredPin = (uint8_t)this->levelSensor_PIN;
	this->levelSensorConfiguredActiveLow = this->levelSensorActiveLow;
	this->levelSensorEnabled = this->levelSensor_PIN != GPIO_NUM_0;
	this->levelSensorLiquidPresent = !this->levelSensorEnabled;
	this->levelSensorDebounced = !this->levelSensorEnabled;
	this->levelSensorCandidate = false;

	bool configInvertOutputs = false;
// is there a cleaner way to do this?, config to bool doesn't seem to work properly
#if defined(CONFIG_InvertOutputs)
	configInvertOutputs = true;
#endif
	this->invertOutputs = this->settingsManager->Read("invertOutputs", configInvertOutputs);

	// mqtt
	this->mqttUri = this->settingsManager->Read("mqttUri", (string)CONFIG_MQTT_URI);

	// temperature scale
	uint8_t defaultConfigScale = 0; // default to Celsius
#if defined(CONFIG_SCALE_FAHRENHEIT)
	defaultConfigScale = Fahrenheit;
#endif

	this->temperatureScale = (TemperatureScale)this->settingsManager->Read("tempScale", defaultConfigScale);

	this->rampThresholdC = this->settingsManager->Read("rampC10", (uint16_t)30) / 10.0f;
	this->boilTriggerC = this->settingsManager->Read("boilC10", (uint16_t)985) / 10.0f;
	this->boilSoftStartPowerPercent = this->settingsManager->Read("softPct", (uint8_t)65);
	this->boilSoftStartDurationMin = this->settingsManager->Read("softMin", (uint16_t)5);
	this->boilSteadyPowerPercent = this->settingsManager->Read("steadyPct", (uint8_t)85);
	this->sensorFaultTimeoutSec = this->settingsManager->Read("faultSec", (uint8_t)3);
	this->probeMinC = this->settingsManager->Read("probeMinC", (int8_t)-5);
	this->probeMaxC = (int8_t)this->settingsManager->Read("probeMaxC", (uint16_t)115);
	this->dryRunDutyThresholdPercent = this->settingsManager->Read("dryDuty", (uint8_t)50);
	this->dryRunActiveTimeSec = this->settingsManager->Read("dryStart", (uint16_t)60);
	this->dryRunDualRiseCPerMin = this->settingsManager->Read("dryDual", (uint8_t)15);
	this->dryRunSingleRiseCPerMin = this->settingsManager->Read("drySingle", (uint8_t)8);
	this->dryRunNoRiseMinC = this->settingsManager->Read("dryRiseC10", (uint16_t)2) / 10.0f;
	this->dryRunNoRiseTimeSec = this->settingsManager->Read("dryNoRise", (uint16_t)180);
	this->dryRunNoRiseMaxTempC = this->settingsManager->Read("dryMaxC", (uint8_t)95);
	this->probeDifferentialLimitC = this->settingsManager->Read("probeDiffC10", (uint16_t)35) / 10.0f;
	this->batchVolumeLitres = this->settingsManager->Read("batchLitres10", (uint16_t)400) / 10.0f;
	this->timezone = this->settingsManager->Read("timezone", (string)"AEST-10");
	this->brewfatherUserId = this->settingsManager->Read("bfUserId", (string)"");
	this->brewfatherApiKey = this->settingsManager->Read("bfApiKey", (string)"");
	this->notifyProvider = this->settingsManager->Read("nProv", (string)"ntfy");
	this->ntfyServer = this->settingsManager->Read("nServer", (string)"https://ntfy.sh");
	this->ntfyTopic = this->settingsManager->Read("ntfyTopic", (string)"");
	this->ntfyToken = this->settingsManager->Read("nToken", (string)"");
	this->telegramBotToken = this->settingsManager->Read("tgBot", (string)"");
	this->telegramChatId = this->settingsManager->Read("tgChat", (string)"");
	this->notifyStrikeReady = this->settingsManager->Read("nStrike", true);
	this->notifyHopAlert = this->settingsManager->Read("nHop", true);
	this->notifyStepComplete = this->settingsManager->Read("nStep", true);
	this->notifyBrewComplete = this->settingsManager->Read("nBrew", true);
	this->notifySafetyTrip = this->settingsManager->Read("nSafety", true);
	setenv("TZ", this->timezone.c_str(), 1);
	tzset();

	const auto validRange = [](double value, double minimum, double maximum)
	{
		return std::isfinite(value) && value >= minimum && value <= maximum;
	};
	if (!validRange(this->rampThresholdC, 0.1, 20.0))
		this->rampThresholdC = 3.0f;
	if (!validRange(this->boilTriggerC, 90.0, 110.0))
		this->boilTriggerC = 98.5f;
	if (!validRange(this->boilSoftStartPowerPercent, 0.0, 100.0))
		this->boilSoftStartPowerPercent = 65;
	if (!validRange(this->boilSoftStartDurationMin, 1.0, 30.0))
		this->boilSoftStartDurationMin = 5;
	if (!validRange(this->boilSteadyPowerPercent, 0.0, 100.0))
		this->boilSteadyPowerPercent = 85;
	if (!validRange(this->sensorFaultTimeoutSec, 1.0, 30.0))
		this->sensorFaultTimeoutSec = 3;
	if (!validRange(this->probeMinC, -20.0, 20.0))
		this->probeMinC = -5;
	if (!validRange(this->probeMaxC, 80.0, 125.0))
		this->probeMaxC = 115;
	if (this->probeMinC >= this->probeMaxC)
	{
		this->probeMinC = -5;
		this->probeMaxC = 115;
	}
	if (!validRange(this->dryRunDutyThresholdPercent, 50.0, 99.0))
		this->dryRunDutyThresholdPercent = 50;
	if (!validRange(this->dryRunActiveTimeSec, 30.0, 600.0))
		this->dryRunActiveTimeSec = 60;
	if (!validRange(this->dryRunDualRiseCPerMin, 1.0, 40.0))
		this->dryRunDualRiseCPerMin = 15;
	if (!validRange(this->dryRunSingleRiseCPerMin, 1.0, 40.0))
		this->dryRunSingleRiseCPerMin = 8;
	if (!validRange(this->dryRunNoRiseMinC, 0.1, 5.0))
		this->dryRunNoRiseMinC = 0.2f;
	if (!validRange(this->dryRunNoRiseTimeSec, 60.0, 600.0))
		this->dryRunNoRiseTimeSec = 180;
	if (!validRange(this->dryRunNoRiseMaxTempC, 80.0, 110.0))
		this->dryRunNoRiseMaxTempC = 95;
	if (!validRange(this->probeDifferentialLimitC, 0.5, 15.0))
		this->probeDifferentialLimitC = 3.5f;
	if (!validRange(this->batchVolumeLitres, 1.0, 1000.0))
		this->batchVolumeLitres = 40.0f;
	if (this->notifyProvider != "none" && this->notifyProvider != "ntfy" &&
		this->notifyProvider != "telegram" && this->notifyProvider != "both")
		this->notifyProvider = "ntfy";
	if (this->ntfyServer.empty() || this->ntfyServer.rfind("https://", 0) != 0)
		this->ntfyServer = "https://ntfy.sh";

	if (this->settingsManager->Read("safetyTrip", false))
	{
		this->safetyTripLatched = true;
		this->safetyTripReason = this->settingsManager->Read("safetyReason", (string)"Safety interlock was triggered.");
		this->statusText = "SAFETY TRIP";
	}

	ESP_LOGI(TAG, "Reading System Settings Done");
}

string BrewEngine::saveSystemSettingsJson(const json &config)
{
	ESP_LOGI(TAG, "Saving System Settings");

	const auto validateNumber = [&config](const char *key, double minimum, double maximum) -> bool
	{
		if (!config.contains(key))
		{
			return true;
		}
		if (!config[key].is_number())
		{
			return false;
		}
		double value = config[key].get<double>();
		return std::isfinite(value) && value >= minimum && value <= maximum;
	};

	const std::pair<const char *, std::pair<double, double>> safetyRanges[] = {
		{"rampThresholdC", {0.1, 20.0}},
		{"boilTriggerC", {90.0, 110.0}},
		{"boilSoftStartPowerPercent", {0.0, 100.0}},
		{"boilSoftStartDurationMin", {1.0, 30.0}},
		{"boilSteadyPowerPercent", {0.0, 100.0}},
		{"sensorFaultTimeoutSec", {1.0, 30.0}},
		{"probeMinC", {-20.0, 20.0}},
		{"probeMaxC", {80.0, 125.0}},
		{"dryRunDutyThresholdPercent", {50.0, 99.0}},
		{"dryRunActiveTimeSec", {30.0, 600.0}},
		{"dryRunDualRiseCPerMin", {1.0, 40.0}},
		{"dryRunSingleRiseCPerMin", {1.0, 40.0}},
		{"dryRunNoRiseMinC", {0.1, 5.0}},
		{"dryRunNoRiseTimeSec", {60.0, 600.0}},
		{"dryRunNoRiseMaxTempC", {80.0, 110.0}},
		{"probeDifferentialLimitC", {0.5, 15.0}},
		{"batchVolumeLitres", {1.0, 1000.0}},
	};

	for (const auto &[key, range] : safetyRanges)
	{
		if (!validateNumber(key, range.first, range.second))
		{
			return string("Invalid value for ") + key + ".";
		}
	}

	const char *integerSettings[] = {
		"boilSoftStartPowerPercent",
		"boilSoftStartDurationMin",
		"boilSteadyPowerPercent",
		"sensorFaultTimeoutSec",
		"probeMinC",
		"probeMaxC",
		"dryRunDutyThresholdPercent",
		"dryRunActiveTimeSec",
		"dryRunDualRiseCPerMin",
		"dryRunSingleRiseCPerMin",
		"dryRunNoRiseTimeSec",
		"dryRunNoRiseMaxTempC",
	};
	for (const char *key : integerSettings)
	{
		if (config.contains(key) && std::floor(config[key].get<double>()) != config[key].get<double>())
		{
			return string("Expected an integer for ") + key + ".";
		}
	}

	const double requestedMinC = config.contains("probeMinC") ? config["probeMinC"].get<double>() : this->probeMinC;
	const double requestedMaxC = config.contains("probeMaxC") ? config["probeMaxC"].get<double>() : this->probeMaxC;
	if (requestedMinC >= requestedMaxC)
	{
		return "Probe minimum temperature must be below its maximum.";
	}
	string requestedTimezone;
	string requestedBrewfatherUserId;
	string requestedBrewfatherApiKey;
	{
		std::lock_guard<std::mutex> lock(this->brewfatherConfigMutex);
		requestedBrewfatherUserId = this->brewfatherUserId;
		requestedBrewfatherApiKey = this->brewfatherApiKey;
	}
	int requestedLevelSensorPin = this->levelSensor_PIN;
	bool requestedLevelSensorActiveLow = this->levelSensorActiveLow;
	string requestedNtfyTopic;
	string requestedNotifyProvider = this->notifyProvider;
	string requestedNtfyServer = this->ntfyServer;
	string requestedNtfyToken = this->ntfyToken;
	string requestedTelegramBotToken = this->telegramBotToken;
	string requestedTelegramChatId = this->telegramChatId;
	bool requestedNotifyStrikeReady = this->notifyStrikeReady;
	bool requestedNotifyHopAlert = this->notifyHopAlert;
	bool requestedNotifyStepComplete = this->notifyStepComplete;
	bool requestedNotifyBrewComplete = this->notifyBrewComplete;
	bool requestedNotifySafetyTrip = this->notifySafetyTrip;
	if (config.contains("timezone"))
	{
		if (!config["timezone"].is_string())
			return "Timezone must be a POSIX timezone string.";
		requestedTimezone = config["timezone"].get<string>();
		if (requestedTimezone.empty() || requestedTimezone.size() > 64 ||
			requestedTimezone.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+-:,.") != string::npos)
			return "Timezone contains invalid characters.";
	}
	if (config.contains("brewfatherUserId"))
	{
		if (!config["brewfatherUserId"].is_string())
			return "Brewfather User ID must be a string.";
		requestedBrewfatherUserId = config["brewfatherUserId"].get<string>();
		if (requestedBrewfatherUserId.size() > 128 ||
			requestedBrewfatherUserId.find_first_of("\r\n:") != string::npos)
			return "Brewfather User ID is invalid.";
	}
	if (config.contains("brewfatherApiKey"))
	{
		if (!config["brewfatherApiKey"].is_string())
			return "Brewfather API key must be a string.";
		requestedBrewfatherApiKey = config["brewfatherApiKey"].get<string>();
		if (requestedBrewfatherApiKey.size() > 256 ||
			requestedBrewfatherApiKey.find_first_of("\r\n") != string::npos)
			return "Brewfather API key is invalid.";
	}
	if (config.contains("levelSensorPin"))
	{
		if (!config["levelSensorPin"].is_number_integer())
			return "Level sensor GPIO must be an integer.";
		requestedLevelSensorPin = config["levelSensorPin"].get<int>();
		if (requestedLevelSensorPin < 0 || requestedLevelSensorPin > 33 ||
			(requestedLevelSensorPin != 0 && !GPIO_IS_VALID_GPIO(requestedLevelSensorPin)))
			return "Level sensor GPIO must be 0 (disabled) or a valid GPIO from 1 to 33.";
	}
	if (config.contains("levelSensorActiveLow"))
	{
		if (!config["levelSensorActiveLow"].is_boolean())
			return "Level sensor polarity must be a boolean.";
		requestedLevelSensorActiveLow = config["levelSensorActiveLow"].get<bool>();
	}
	if (config.contains("ntfyTopic"))
	{
		if (!config["ntfyTopic"].is_string())
			return "ntfy topic must be a string.";
		requestedNtfyTopic = config["ntfyTopic"].get<string>();
		if (requestedNtfyTopic.size() > 64 ||
			requestedNtfyTopic.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_-") != string::npos)
			return "ntfy topic may contain only letters, numbers, underscores, and hyphens.";
	}
	if (config.contains("notifyProvider"))
	{
		if (!config["notifyProvider"].is_string())
			return "Notification provider must be a string.";
		requestedNotifyProvider = config["notifyProvider"].get<string>();
		if (requestedNotifyProvider != "none" && requestedNotifyProvider != "ntfy" &&
			requestedNotifyProvider != "telegram" && requestedNotifyProvider != "both")
			return "Notification provider must be none, ntfy, telegram, or both.";
	}
	if (config.contains("ntfyServer"))
	{
		if (!config["ntfyServer"].is_string())
			return "ntfy server must be a string.";
		requestedNtfyServer = config["ntfyServer"].get<string>();
		if (requestedNtfyServer.size() > 256 || requestedNtfyServer.rfind("https://", 0) != 0 ||
			requestedNtfyServer.find_first_of("\r\n \t?#@") != string::npos)
			return "ntfy server must be a valid HTTPS base URL.";
		while (requestedNtfyServer.size() > 8 && requestedNtfyServer.back() == '/')
			requestedNtfyServer.pop_back();
	}
	if (config.contains("ntfyToken"))
	{
		if (!config["ntfyToken"].is_string())
			return "ntfy bearer token must be a string.";
		requestedNtfyToken = config["ntfyToken"].get<string>();
		if (requestedNtfyToken.size() > 512 || requestedNtfyToken.find_first_of("\r\n") != string::npos)
			return "ntfy bearer token is invalid.";
	}
	if (config.contains("telegramBotToken"))
	{
		if (!config["telegramBotToken"].is_string())
			return "Telegram bot token must be a string.";
		requestedTelegramBotToken = config["telegramBotToken"].get<string>();
		if (requestedTelegramBotToken.size() > 256 ||
			requestedTelegramBotToken.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789:_-") != string::npos)
			return "Telegram bot token contains invalid characters.";
	}
	if (config.contains("telegramChatId"))
	{
		if (!config["telegramChatId"].is_string())
			return "Telegram chat ID must be a string.";
		requestedTelegramChatId = config["telegramChatId"].get<string>();
		if (requestedTelegramChatId.size() > 64 ||
			requestedTelegramChatId.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_-") != string::npos)
			return "Telegram chat ID contains invalid characters.";
	}
	const std::pair<const char *, bool *> notificationTriggers[] = {
		{"notifyStrikeReady", &requestedNotifyStrikeReady},
		{"notifyHopAlert", &requestedNotifyHopAlert},
		{"notifyStepComplete", &requestedNotifyStepComplete},
		{"notifyBrewComplete", &requestedNotifyBrewComplete},
		{"notifySafetyTrip", &requestedNotifySafetyTrip},
	};
	for (const auto &[key, value] : notificationTriggers)
	{
		if (config.contains(key))
		{
			if (!config[key].is_boolean())
				return string("Expected a boolean for ") + key + ".";
			*value = config[key].get<bool>();
		}
	}

	const auto writeUint8 = [this, &config](const char *key, const char *storageKey, uint8_t &setting)
	{
		if (config.contains(key))
		{
			setting = (uint8_t)config[key].get<unsigned int>();
			this->settingsManager->Write(storageKey, setting);
		}
	};
	const auto writeUint16 = [this, &config](const char *key, const char *storageKey, uint16_t &setting)
	{
		if (config.contains(key))
		{
			setting = (uint16_t)config[key].get<unsigned int>();
			this->settingsManager->Write(storageKey, setting);
		}
	};
	const auto writeTenths = [this, &config](const char *key, const char *storageKey, float &setting)
	{
		if (config.contains(key))
		{
			const uint16_t storedValue = (uint16_t)lround(config[key].get<double>() * 10.0);
			setting = storedValue / 10.0f;
			this->settingsManager->Write(storageKey, storedValue);
		}
	};

	writeTenths("rampThresholdC", "rampC10", this->rampThresholdC);
	writeTenths("boilTriggerC", "boilC10", this->boilTriggerC);
	writeUint8("boilSoftStartPowerPercent", "softPct", this->boilSoftStartPowerPercent);
	writeUint16("boilSoftStartDurationMin", "softMin", this->boilSoftStartDurationMin);
	writeUint8("boilSteadyPowerPercent", "steadyPct", this->boilSteadyPowerPercent);
	writeUint8("sensorFaultTimeoutSec", "faultSec", this->sensorFaultTimeoutSec);

	if (config.contains("probeMinC"))
	{
		this->probeMinC = (int8_t)config["probeMinC"].get<int>();
		this->settingsManager->Write("probeMinC", this->probeMinC);
	}
	if (config.contains("probeMaxC"))
	{
		this->probeMaxC = (int8_t)config["probeMaxC"].get<int>();
		this->settingsManager->Write("probeMaxC", (uint16_t)this->probeMaxC);
	}

	writeUint8("dryRunDutyThresholdPercent", "dryDuty", this->dryRunDutyThresholdPercent);
	writeUint16("dryRunActiveTimeSec", "dryStart", this->dryRunActiveTimeSec);
	writeUint8("dryRunDualRiseCPerMin", "dryDual", this->dryRunDualRiseCPerMin);
	writeUint8("dryRunSingleRiseCPerMin", "drySingle", this->dryRunSingleRiseCPerMin);
	writeTenths("dryRunNoRiseMinC", "dryRiseC10", this->dryRunNoRiseMinC);
	writeUint16("dryRunNoRiseTimeSec", "dryNoRise", this->dryRunNoRiseTimeSec);
	writeUint8("dryRunNoRiseMaxTempC", "dryMaxC", this->dryRunNoRiseMaxTempC);
	writeTenths("probeDifferentialLimitC", "probeDiffC10", this->probeDifferentialLimitC);
	writeTenths("batchVolumeLitres", "batchLitres10", this->batchVolumeLitres);

	if (config.contains("timezone"))
	{
		this->timezone = requestedTimezone;
		this->settingsManager->Write("timezone", this->timezone);
		setenv("TZ", this->timezone.c_str(), 1);
		tzset();
	}
	if (config.contains("brewfatherUserId") || config.contains("brewfatherApiKey"))
	{
		std::lock_guard<std::mutex> lock(this->brewfatherConfigMutex);
		if (config.contains("brewfatherUserId"))
		{
			this->brewfatherUserId = requestedBrewfatherUserId;
			this->settingsManager->Write("bfUserId", this->brewfatherUserId);
		}
		if (config.contains("brewfatherApiKey"))
		{
			this->brewfatherApiKey = requestedBrewfatherApiKey;
			this->settingsManager->Write("bfApiKey", this->brewfatherApiKey);
		}
	}
	if (config.contains("levelSensorPin"))
	{
		this->levelSensorConfiguredPin = (uint8_t)requestedLevelSensorPin;
		this->settingsManager->Write("levelSensorPin", (uint16_t)requestedLevelSensorPin);
	}
	if (config.contains("levelSensorActiveLow"))
	{
		this->levelSensorConfiguredActiveLow = requestedLevelSensorActiveLow;
		this->settingsManager->Write("lvlActiveLow", this->levelSensorConfiguredActiveLow);
	}
	{
		std::lock_guard<std::mutex> lock(this->notificationConfigMutex);
		if (config.contains("notifyProvider"))
		{
			this->notifyProvider = requestedNotifyProvider;
			this->settingsManager->Write("nProv", this->notifyProvider);
		}
		if (config.contains("ntfyServer"))
		{
			this->ntfyServer = requestedNtfyServer;
			this->settingsManager->Write("nServer", this->ntfyServer);
		}
		if (config.contains("ntfyTopic"))
		{
			this->ntfyTopic = requestedNtfyTopic;
			this->settingsManager->Write("ntfyTopic", this->ntfyTopic);
		}
		if (config.contains("ntfyToken"))
		{
			this->ntfyToken = requestedNtfyToken;
			this->settingsManager->Write("nToken", this->ntfyToken);
		}
		if (config.contains("telegramBotToken"))
		{
			this->telegramBotToken = requestedTelegramBotToken;
			this->settingsManager->Write("tgBot", this->telegramBotToken);
		}
		if (config.contains("telegramChatId"))
		{
			this->telegramChatId = requestedTelegramChatId;
			this->settingsManager->Write("tgChat", this->telegramChatId);
		}
		for (const auto &[key, value] : notificationTriggers)
		{
			if (config.contains(key))
			{
				bool &setting = key == string("notifyStrikeReady") ? this->notifyStrikeReady :
					key == string("notifyHopAlert") ? this->notifyHopAlert :
					key == string("notifyStepComplete") ? this->notifyStepComplete :
					key == string("notifyBrewComplete") ? this->notifyBrewComplete :
					this->notifySafetyTrip;
				setting = *value;
				const char *storageKey = key == string("notifyStrikeReady") ? "nStrike" :
					key == string("notifyHopAlert") ? "nHop" :
					key == string("notifyStepComplete") ? "nStep" :
					key == string("notifyBrewComplete") ? "nBrew" : "nSafety";
				this->settingsManager->Write(storageKey, setting);
			}
		}
	}

	if (!config["onewirePin"].is_null() && config["onewirePin"].is_number())
	{
		this->settingsManager->Write("onewirePin", (uint16_t)config["onewirePin"]);
		this->oneWire_PIN = (gpio_num_t)config["onewirePin"];
	}
	if (!config["displaySclPin"].is_null() && config["displaySclPin"].is_number())
	{
		this->settingsManager->Write("displaySclPin", (uint16_t)config["displaySclPin"]);
		this->displayScl_PIN = (gpio_num_t)config["displaySclPin"];
	}
	if (!config["displaySdaPin"].is_null() && config["displaySdaPin"].is_number())
	{
		this->settingsManager->Write("displaySdaPin", (uint16_t)config["displaySdaPin"]);
		this->displaySda_PIN = (gpio_num_t)config["displaySdaPin"];
	}
	if (!config["displayAddress"].is_null() && config["displayAddress"].is_number_unsigned())
	{
		uint8_t address = (uint8_t)config["displayAddress"];
		if (address >= 0x08 && address <= 0x77)
		{
			this->settingsManager->Write("displayAddr", address);
			this->displayAddress = address;
		}
	}
	if (!config["stirPin"].is_null() && config["stirPin"].is_number())
	{
		this->settingsManager->Write("stirPin", (uint16_t)config["stirPin"]);
		this->stir_PIN = (gpio_num_t)config["stirPin"];
	}
	if (!config["stirButtonPin"].is_null() && config["stirButtonPin"].is_number())
	{
		int pin = config["stirButtonPin"];
		if (pin >= 0 && pin <= 33 && (pin == 0 || GPIO_IS_VALID_GPIO(pin)))
		{
			this->settingsManager->Write("stirButtonPin", (uint16_t)pin);
			this->stirButton_PIN = (gpio_num_t)pin;
		}
	}
	if (!config["scheduleButtonPin"].is_null() && config["scheduleButtonPin"].is_number())
	{
		int pin = config["scheduleButtonPin"];
		if (pin >= 0 && pin <= 33 && (pin == 0 || GPIO_IS_VALID_GPIO(pin)))
		{
			this->settingsManager->Write("schedButtonPin", (uint16_t)pin);
			this->scheduleButton_PIN = (gpio_num_t)pin;
		}
	}
	if (!config["nextScheduleButtonPin"].is_null() && config["nextScheduleButtonPin"].is_number())
	{
		int pin = config["nextScheduleButtonPin"];
		if (pin >= 0 && pin <= 33 && (pin == 0 || GPIO_IS_VALID_GPIO(pin)))
		{
			this->settingsManager->Write("nextSchedBtnPin", (uint16_t)pin);
			this->nextScheduleButton_PIN = (gpio_num_t)pin;
		}
	}
	if (!config["advanceStepButtonPin"].is_null() && config["advanceStepButtonPin"].is_number())
	{
		int pin = config["advanceStepButtonPin"];
		if (pin >= 0 && pin <= 33 && (pin == 0 || GPIO_IS_VALID_GPIO(pin)))
		{
			this->settingsManager->Write("advanceStepButtonPin", (uint16_t)pin);
			this->advanceStepButton_PIN = (gpio_num_t)pin;
		}
	}
	if (!config["buzzerPin"].is_null() && config["buzzerPin"].is_number())
	{
		this->settingsManager->Write("buzzerPin", (uint16_t)config["buzzerPin"]);
		this->buzzer_PIN = (gpio_num_t)config["buzzerPin"];
	}
	if (!config["buzzerTime"].is_null() && config["buzzerTime"].is_number())
	{
		this->settingsManager->Write("buzzerTime", (uint8_t)config["buzzerTime"]);
		this->buzzerTime = (uint8_t)config["buzzerTime"];
	}
	if (!config["invertOutputs"].is_null() && config["invertOutputs"].is_boolean())
	{
		this->settingsManager->Write("invertOutputs", (bool)config["invertOutputs"]);
		this->invertOutputs = (bool)config["invertOutputs"];
	}
	if (!config["mqttUri"].is_null() && config["mqttUri"].is_string())
	{
		this->settingsManager->Write("mqttUri", (string)config["mqttUri"]);
		this->mqttUri = config["mqttUri"];
	}
	if (!config["temperatureScale"].is_null() && config["temperatureScale"].is_number())
	{
		uint8_t scale = (uint8_t)config["temperatureScale"];
		this->settingsManager->Write("tempScale", scale); // key is limited to x chars so we shorten it
		this->temperatureScale = (TemperatureScale)config["temperatureScale"];
	}

	ESP_LOGI(TAG, "Saving System Settings Done");
	return "";
}

void BrewEngine::readSettings()
{
	ESP_LOGI(TAG, "Reading Settings");

	vector<uint8_t> empty = json::to_msgpack(json::array({}));
	vector<uint8_t> serialized = this->settingsManager->Read("mashschedules", empty);

	json jSchedules = json::from_msgpack(serialized);

	if (jSchedules.empty())
	{
		ESP_LOGI(TAG, "Adding Default Mash Schedules");
		this->addDefaultMash();
		this->saveMashSchedules();
	}
	else
	{
		for (const auto &el : jSchedules.items())
		{
			json jSchedule = el.value();

			auto schedule = new MashSchedule();
			schedule->from_json(jSchedule);

			this->mashSchedules.insert_or_assign(schedule->name, schedule);
		}
	}

	// we save and load pid doubles as unit16 becease nvs doesnt' have double support, and we are happy with only 1 decimal
	uint16_t pint = this->settingsManager->Read("kP", (uint16_t)(this->mashkP * 10));
	uint16_t iint = this->settingsManager->Read("kI", (uint16_t)(this->mashkI * 10));
	uint16_t dint = this->settingsManager->Read("kD", (uint16_t)(this->mashkD * 10));

	this->mashkP = (double)pint / 10;
	this->mashkI = (double)iint / 10;
	this->mashkD = (double)dint / 10;

	uint16_t bpint = this->settingsManager->Read("boilkP", (uint16_t)(this->boilkP * 10));
	uint16_t biint = this->settingsManager->Read("boilkI", (uint16_t)(this->boilkI * 10));
	uint16_t bdint = this->settingsManager->Read("boilkD", (uint16_t)(this->boilkD * 10));

	this->boilkP = (double)bpint / 10;
	this->boilkI = (double)biint / 10;
	this->boilkD = (double)bdint / 10;

	this->pidLoopTime = this->settingsManager->Read("pidLoopTime", (uint16_t)CONFIG_PID_LOOPTIME);
	this->stepInterval = this->settingsManager->Read("stepInterval", (uint16_t)CONFIG_PID_LOOPTIME); // we use same as pidloop time

	this->boostModeUntil = this->settingsManager->Read("boostModeUntil", (uint8_t)this->boostModeUntil);
}

void BrewEngine::setMashSchedule(const json &jSchedule)
{
	json newSteps = jSchedule["steps"];

	auto newMash = new MashSchedule();
	newMash->name = jSchedule["name"].get<string>();
	newMash->boil = jSchedule["boil"].get<bool>();

	for (auto const &step : newMash->steps)
	{
		delete step;
	}
	newMash->steps.clear();

	for (auto &el : newSteps.items())
	{
		auto jStep = el.value();

		auto newStep = new MashStep();
		newStep->from_json(jStep, newMash->boil);
		newMash->steps.push_back(newStep);
	}

	newMash->sort_steps();

	json newNotifications = jSchedule["notifications"];
	for (auto const &notification : newMash->notifications)
	{
		delete notification;
	}
	newMash->notifications.clear();

	for (auto &el : newNotifications.items())
	{
		auto jNotification = el.value();

		auto newNotification = new Notification();
		newNotification->from_json(jNotification);
		newMash->notifications.push_back(newNotification);
	}

	newMash->sort_notifications();

	this->mashSchedules.insert_or_assign(newMash->name, newMash);
}

void BrewEngine::saveMashSchedules()
{
	ESP_LOGI(TAG, "Saving Mash Schedules");

	json jSchedules = json::array({});
	for (auto const &[key, mashSchedule] : this->mashSchedules)
	{

		if (!mashSchedule->temporary)
		{
			json jSchedule = mashSchedule->to_json();
			jSchedules.push_back(jSchedule);
		}
	}

	// serialize to MessagePack for size
	vector<uint8_t> serialized = json::to_msgpack(jSchedules);

	this->settingsManager->Write("mashschedules", serialized);

	ESP_LOGI(TAG, "Saving Mash Schedules Done, %d bytes", serialized.size());
}

void BrewEngine::savePIDSettings()
{
	ESP_LOGI(TAG, "Saving PID Settings");

	uint16_t pint = static_cast<uint16_t>(this->mashkP * 10);
	uint16_t iint = static_cast<uint16_t>(this->mashkI * 10);
	uint16_t dint = static_cast<uint16_t>(this->mashkD * 10);

	this->settingsManager->Write("kP", pint);
	this->settingsManager->Write("kI", iint);
	this->settingsManager->Write("kD", dint);

	uint16_t bpint = static_cast<uint16_t>(this->boilkP * 10);
	uint16_t biint = static_cast<uint16_t>(this->boilkI * 10);
	uint16_t bdint = static_cast<uint16_t>(this->boilkD * 10);

	this->settingsManager->Write("boilkP", bpint);
	this->settingsManager->Write("boilkI", biint);
	this->settingsManager->Write("boilkD", bdint);

	this->settingsManager->Write("pidLoopTime", this->pidLoopTime);
	this->settingsManager->Write("stepInterval", this->stepInterval);

	this->settingsManager->Write("boostModeUntil", this->boostModeUntil);

	ESP_LOGI(TAG, "Saving PID Settings Done");
}

void BrewEngine::addDefaultMash()
{
	auto defaultMash = new MashSchedule();
	defaultMash->name = "Default";
	defaultMash->boil = false;

	auto defaultMash_s1 = new MashStep();
	defaultMash_s1->index = 0;
	defaultMash_s1->name = "Beta Amylase";
	defaultMash_s1->temperature = (this->temperatureScale == Celsius) ? 64 : 150;
	defaultMash_s1->stepTime = 5;
	defaultMash_s1->extendStepTimeIfNeeded = true;
	defaultMash_s1->allowBoost = true;
	defaultMash_s1->time = 45;
	defaultMash->steps.push_back(defaultMash_s1);

	auto defaultMash_s2 = new MashStep();
	defaultMash_s2->index = 1;
	defaultMash_s2->name = "Alpha Amylase";
	defaultMash_s2->temperature = (this->temperatureScale == Celsius) ? 72 : 160;
	defaultMash_s2->stepTime = 5;
	defaultMash_s2->extendStepTimeIfNeeded = true;
	defaultMash_s2->allowBoost = false;
	defaultMash_s2->time = 20;
	defaultMash->steps.push_back(defaultMash_s2);

	auto defaultMash_s3 = new MashStep();
	defaultMash_s3->index = 2;
	defaultMash_s3->name = "Mash Out";
	defaultMash_s3->temperature = (this->temperatureScale == Celsius) ? 78 : 170;
	defaultMash_s3->stepTime = 5;
	defaultMash_s3->extendStepTimeIfNeeded = true;
	defaultMash_s3->allowBoost = false;
	defaultMash_s3->time = 5;
	defaultMash->steps.push_back(defaultMash_s3);

	auto defaultMash_n1 = new Notification();
	defaultMash_n1->name = "Add Grains";
	defaultMash_n1->message = "Please add Grains";
	defaultMash_n1->timeFromStart = 5;
	defaultMash_n1->buzzer = true;
	defaultMash->notifications.push_back(defaultMash_n1);

	auto defaultMash_n2 = new Notification();
	defaultMash_n2->name = "Start Lautering";
	defaultMash_n2->message = "Please Start Lautering/Sparging";
	defaultMash_n2->timeFromStart = 85;
	defaultMash_n2->buzzer = true;
	defaultMash->notifications.push_back(defaultMash_n2);

	this->mashSchedules.insert_or_assign(defaultMash->name, defaultMash);

	auto ryeMash = new MashSchedule();
	ryeMash->name = "Rye Mash";
	ryeMash->boil = false;

	auto ryeMash_s1 = new MashStep();
	ryeMash_s1->index = 0;
	ryeMash_s1->name = "Beta Glucanase";
	ryeMash_s1->temperature = (this->temperatureScale == Celsius) ? 43 : 110;
	ryeMash_s1->stepTime = 5;
	ryeMash_s1->extendStepTimeIfNeeded = true;
	ryeMash_s1->allowBoost = true;
	ryeMash_s1->time = 20;
	ryeMash->steps.push_back(ryeMash_s1);

	auto ryeMash_s2 = new MashStep();
	ryeMash_s2->index = 1;
	ryeMash_s2->name = "Beta Amylase";
	ryeMash_s2->temperature = (this->temperatureScale == Celsius) ? 64 : 150;
	ryeMash_s2->stepTime = 5;
	ryeMash_s2->extendStepTimeIfNeeded = true;
	ryeMash_s2->allowBoost = false;
	ryeMash_s2->time = 45;
	ryeMash->steps.push_back(ryeMash_s2);

	auto ryeMash_s3 = new MashStep();
	ryeMash_s3->index = 2;
	ryeMash_s3->name = "Alpha Amylase";
	ryeMash_s3->temperature = (this->temperatureScale == Celsius) ? 72 : 160;
	ryeMash_s3->stepTime = 5;
	ryeMash_s3->extendStepTimeIfNeeded = true;
	ryeMash_s3->allowBoost = false;
	ryeMash_s3->time = 20;
	ryeMash->steps.push_back(ryeMash_s3);

	auto ryeMash_s4 = new MashStep();
	ryeMash_s4->index = 3;
	ryeMash_s4->name = "Mash Out";
	ryeMash_s4->temperature = (this->temperatureScale == Celsius) ? 78 : 170;
	ryeMash_s4->stepTime = 5;
	ryeMash_s4->extendStepTimeIfNeeded = true;
	ryeMash_s4->allowBoost = false;
	ryeMash_s4->time = 5;
	ryeMash->steps.push_back(ryeMash_s4);

	auto ryeMash_n1 = new Notification();
	ryeMash_n1->name = "Add Grains";
	ryeMash_n1->message = "Please add Grains";
	ryeMash_n1->timeFromStart = 5;
	ryeMash_n1->buzzer = true;
	ryeMash->notifications.push_back(ryeMash_n1);

	auto ryeMash_n2 = new Notification();
	ryeMash_n2->name = "Start Lautering";
	ryeMash_n2->message = "Please Start Lautering/Sparging";
	ryeMash_n2->timeFromStart = 110;
	ryeMash_n2->buzzer = true;
	ryeMash->notifications.push_back(ryeMash_n2);

	this->mashSchedules.insert_or_assign(ryeMash->name, ryeMash);

	auto boil = new MashSchedule();
	boil->name = "Boil 70 Min";
	boil->boil = true;

	auto boil_s1 = new MashStep();
	boil_s1->index = 0;
	boil_s1->name = "Boil";
	boil_s1->temperature = (this->temperatureScale == Celsius) ? 101 : 214;
	boil_s1->stepTime = 0;
	boil_s1->extendStepTimeIfNeeded = true;
	boil_s1->time = 70;
	boil_s1->boil = true;
	boil->steps.push_back(boil_s1);

	auto boil_n1 = new Notification();
	boil_n1->name = "Bittering Hops";
	boil_n1->message = "Please add Bittering Hops";
	boil_n1->timeFromStart = 0;
	boil_n1->buzzer = true;
	boil->notifications.push_back(boil_n1);

	auto boil_n2 = new Notification();
	boil_n2->name = "Aroma Hops";
	boil_n2->message = "Please add Aroma Hops";
	boil_n2->timeFromStart = 55;
	boil_n2->buzzer = true;
	boil->notifications.push_back(boil_n2);

	this->mashSchedules.insert_or_assign(boil->name, boil);
}

void BrewEngine::addDefaultHeaters()
{
	auto defaultHeater1 = new Heater();
	defaultHeater1->id = 1;
	defaultHeater1->name = "Heater 1";
	defaultHeater1->pinNr = (gpio_num_t)CONFIG_HEAT1;
	defaultHeater1->preference = 1;
	defaultHeater1->watt = 2200;
	defaultHeater1->useForMash = true;
	defaultHeater1->useForBoil = true;

	this->heaters.push_back(defaultHeater1);

	auto defaultHeater2 = new Heater();
	defaultHeater2->id = 2;
	defaultHeater2->name = "Heater 2";
	defaultHeater2->pinNr = (gpio_num_t)CONFIG_HEAT2;
	defaultHeater2->preference = 2;
	defaultHeater2->watt = 2200;
	defaultHeater2->useForMash = true;
	defaultHeater2->useForBoil = true;
	this->heaters.push_back(defaultHeater2);
}

void BrewEngine::readHeaterSettings()
{
	vector<uint8_t> empty = json::to_msgpack(json::array({}));
	vector<uint8_t> serialized = this->settingsManager->Read("heaters", empty);

	json jHeaters = json::from_msgpack(serialized);

	if (jHeaters.empty())
	{
		ESP_LOGI(TAG, "Adding Default Heaters");
		this->addDefaultHeaters();
	}
	else
	{

		for (auto &el : jHeaters.items())
		{
			auto jHeater = el.value();

			auto heater = new Heater();
			heater->from_json(jHeater);

			ESP_LOGI(TAG, "Heater From Settings ID:%d", heater->id);

			this->heaters.push_back(heater);
		}
	}

	// Sort on preference
	sort(this->heaters.begin(), this->heaters.end(), [](Heater *h1, Heater *h2)
		 { return (h1->preference < h2->preference); });
}

void BrewEngine::saveHeaterSettings(const json &jHeaters)
{
	ESP_LOGI(TAG, "Saving Heater Settings");

	if (!jHeaters.is_array())
	{
		ESP_LOGW(TAG, "Heater settings must be an array!");
		return;
	}

	// wait for stop
	vTaskDelay(pdMS_TO_TICKS(1000));

	// clear
	for (auto const &heater : this->heaters)
	{
		delete heater;
	}
	this->heaters.clear();

	uint8_t newId = 0;

	// update running data
	for (auto &el : jHeaters.items())
	{
		newId++;

		if (newId > 10)
		{
			ESP_LOGE(TAG, "Only 10 heaters supported!");
			continue;
		}

		auto jHeater = el.value();
		jHeater["id"] = newId;

		auto heater = new Heater();
		heater->from_json(jHeater);
		heater->id = newId;

		this->heaters.push_back(heater);
	}

	// Sort on preference
	sort(this->heaters.begin(), this->heaters.end(), [](Heater *h1, Heater *h2)
		 { return (h1->preference < h2->preference); });

	// Serialize to MessagePack for size
	vector<uint8_t> serialized = json::to_msgpack(jHeaters);

	this->settingsManager->Write("heaters", serialized);

	// re-init so they can be used
	this->initHeaters();

	ESP_LOGI(TAG, "Saving Heater Settings Done");
}

void BrewEngine::readTempSensorSettings()
{
	vector<uint8_t> empty = json::to_msgpack(json::array({}));
	vector<uint8_t> serialized = this->settingsManager->Read("tempsensors", empty);

	json jTempSensors = json::from_msgpack(serialized);

	for (auto &el : jTempSensors.items())
	{
		auto jSensor = el.value();

		auto sensor = new TemperatureSensor();
		sensor->from_json(jSensor);

		uint64_t sensorId = sensor->id;

		ESP_LOGI(TAG, "Sensor From Settings address: %016llX, ID:%llu", sensorId, sensorId);

		this->sensors.insert_or_assign(sensorId, sensor);
	}
}

void BrewEngine::saveTempSensorSettings(const json &jTempSensors)
{
	ESP_LOGI(TAG, "Saving Temp Sensor Settings");

	if (!jTempSensors.is_array())
	{
		ESP_LOGW(TAG, "Temp settings must be an array!");
		return;
	}

	// we need to temp stop our temp read loop while we change the sensor data
	this->skipTempLoop = true;
	vTaskDelay(pdMS_TO_TICKS(2000));

	// update running data
	for (auto &el : jTempSensors.items())
	{
		auto jSensor = el.value();
		string stringId = jSensor["id"].get<string>();
		uint64_t sensorId = std::stoull(stringId);

		std::map<uint64_t, TemperatureSensor *>::iterator it;
		it = this->sensors.find(sensorId);

		if (it == this->sensors.end())
		{
			// doesn't exist anymore, just ignore
			ESP_LOGI(TAG, "doesn't exist anymore, just ignore %llu", sensorId);
			continue;
		}
		else
		{
			ESP_LOGI(TAG, "Updating Sensor %llu", sensorId);
			// update it
			TemperatureSensor *sensor = it->second;
			sensor->name = jSensor["name"];
			sensor->color = jSensor["color"];

			if (!jSensor["useForControl"].is_null() && jSensor["useForControl"].is_boolean())
			{
				sensor->useForControl = jSensor["useForControl"];
			}

			if (!jSensor["show"].is_null() && jSensor["show"].is_boolean())
			{
				sensor->show = jSensor["show"];

				if (!sensor->show)
				{
					// when show is disabled we also remove it from current, so it doesn't showup anymore
					this->currentTemperatures.erase(sensorId);
				}
			}

			if (!jSensor["compensateAbsolute"].is_null() && jSensor["compensateAbsolute"].is_number())
			{
				sensor->compensateAbsolute = (float)jSensor["compensateAbsolute"];
			}

			if (!jSensor["compensateRelative"].is_null() && jSensor["compensateRelative"].is_number())
			{
				sensor->compensateRelative = (float)jSensor["compensateRelative"];
			}
		}
	}

	// We also need to delete sensors that are no longer in the list
	vector<uint64_t> sensorsToDelete;

	for (auto const &[key, sensor] : this->sensors)
	{
		uint64_t sensorId = sensor->id;
		string stringId = to_string(sensorId); // json doesn't support unit64 so in out json id is string
		auto foundSensor = std::find_if(jTempSensors.begin(), jTempSensors.end(), [&stringId](const json &x)
										{
											auto it = x.find("id");
											return it != x.end() and it.value() == stringId; });

		// remove it
		if (foundSensor == jTempSensors.end())
		{
			ESP_LOGI(TAG, "Erasing Sensor %llu", sensorId);
			sensorsToDelete.push_back(sensorId);
			this->currentTemperatures.erase(sensorId);
		}
	}

	// erase in second loop, we can't mutate wile in auto loop (c++ limitation atm)
	for (auto &sensorId : sensorsToDelete)
	{
		this->sensors.erase(sensorId);
	}

	// // Convert sensors to json and save to nvram
	json jSensors = json::array({});

	for (auto const &[key, val] : this->sensors)
	{
		json jSensor = val->to_json();
		jSensors.push_back(jSensor);
	}

	// Serialize to MessagePack for size
	vector<uint8_t> serialized = json::to_msgpack(jSensors);

	this->settingsManager->Write("tempsensors", serialized);

	// continue our temp loop
	this->skipTempLoop = false;

	ESP_LOGI(TAG, "Saving Temp Sensor Settings Done");
}

void BrewEngine::initMqtt()
{
	// return if no broker is configured
	if (this->mqttUri.find("mqtt://") == std::string::npos)
	{
		return;
	}

	ESP_LOGI(TAG, "initMqtt: Start");

	esp_mqtt_client_config_t mqtt5_cfg = {};
	mqtt5_cfg.broker.address.uri = this->mqttUri.c_str();
	mqtt5_cfg.session.protocol_ver = MQTT_PROTOCOL_V_5;
	mqtt5_cfg.network.disable_auto_reconnect = false;

	this->mqttClient = esp_mqtt_client_init(&mqtt5_cfg);
	// atm we don't need an event
	// esp_mqtt_client_register_event(this->mqttClient, MQTT_EVENT_ANY, this->mqtt_event_handler, this);
	esp_err_t err = esp_mqtt_client_start(this->mqttClient);

	if (err != ESP_OK)
	{
		ESP_LOGW(TAG, "Error Creating MQTT Client");
		return;
	}

	// string iso_datetime = this->to_iso_8601(std::chrono::system_clock::now());
	// string iso_date = iso_datetime.substr(0, 10);

	// we create a topic and just post all out data to runningLog, more complex configuration can follow in the future
	this->mqttTopic = "esp-brew-engine/" + this->Hostname + "/history";
	this->mqttTopicLog = "esp-brew-engine/" + this->Hostname + "/log";
	this->mqttEnabled = true;

	ESP_LOGI(TAG, "initMqtt: Done");
}

esp_err_t BrewEngine::initOneWire()
{
	ESP_LOGI(TAG, "initOneWire: Start");

	onewire_bus_config_t bus_config = {};
	bus_config.bus_gpio_num = this->oneWire_PIN;

	onewire_bus_rmt_config_t rmt_config = {};
	rmt_config.max_rx_bytes = 10; // 1byte ROM command + 8byte ROM number + 1byte device command

	esp_err_t err = onewire_new_bus_rmt(&bus_config, &rmt_config, &this->obh);
	if (err != ESP_OK)
	{
		this->obh = nullptr;
		ESP_LOGE(TAG, "Could not initialize 1-Wire bus: %s", esp_err_to_name(err));
		return err;
	}

	ESP_LOGI(TAG, "1-Wire bus installed on GPIO%d", this->oneWire_PIN);

	ESP_LOGI(TAG, "initOneWire: Done");
	return ESP_OK;
}

void BrewEngine::detectOnewireTemperatureSensors()
{
	// we need to temp stop our temp read loop while we change the sensor data
	this->skipTempLoop = true;
	vTaskDelay(pdMS_TO_TICKS(2000));

	if (!this->obh && this->initOneWire() != ESP_OK)
	{
		this->skipTempLoop = false;
		vTaskDelay(pdMS_TO_TICKS(1000));
		return;
	}

	// sensors are already loaded via json settings, but we need to add handles and status
	onewire_device_iter_handle_t iter = nullptr;
	esp_err_t search_result = onewire_new_device_iter(this->obh, &iter);
	if (search_result != ESP_OK)
	{
		ESP_LOGE(TAG, "Could not create 1-Wire device iterator: %s", esp_err_to_name(search_result));
		this->skipTempLoop = false;
		return;
	}

	ESP_LOGI(TAG, "Device iterator created, start searching...");

	for (auto &sensorEntry : this->sensors)
	{
		TemperatureSensor *sensor = sensorEntry.second;
		if (sensor->handle)
		{
			ds18b20_del_device(sensor->handle);
			sensor->handle = nullptr;
		}
		sensor->connected = false;
		sensor->validReading = false;
	}
	this->currentTemperatures.clear();

	int found = 0;
	bool resetBus = false;
	while (true)
	{
		onewire_device_t next_onewire_device = {};
		search_result = onewire_device_iter_get_next(iter, &next_onewire_device);

		if (search_result == ESP_ERR_NOT_FOUND)
		{
			break;
		}

		if (search_result != ESP_OK)
		{
			ESP_LOGE(TAG, "1-Wire discovery failed: %s", esp_err_to_name(search_result));
			resetBus = true;
			break;
		}

		ds18b20_config_t ds_cfg = {};
		ds18b20_device_handle_t newHandle = nullptr;
		esp_err_t device_err = ds18b20_new_device(&next_onewire_device, &ds_cfg, &newHandle);
		if (device_err == ESP_ERR_NOT_SUPPORTED)
		{
			ESP_LOGI(TAG, "Found an unknown device, address: %016llX", next_onewire_device.address);
			continue;
		}
		if (device_err != ESP_OK)
		{
			ESP_LOGE(TAG, "Could not initialize 1-Wire device: %s", esp_err_to_name(device_err));
			resetBus = true;
			break;
		}

		if (found >= ONEWIRE_MAX_DS18B20)
		{
			ESP_LOGI(TAG, "Max DS18B20 number reached, stop searching...");
			ds18b20_del_device(newHandle);
			break;
		}

		uint64_t sensorId = next_onewire_device.address;
		ESP_LOGI(TAG, "Found a DS18B20[%d], address: %016llX ID:%llu", found, sensorId, sensorId);
		found++;

		auto it = this->sensors.find(sensorId);
		if (it == this->sensors.end())
		{
			ESP_LOGI(TAG, "New Sensor");

			auto sensor = new TemperatureSensor();
			sensor->id = sensorId;
			sensor->name = to_string(sensorId);
			sensor->color = "#ffffff";
			sensor->useForControl = true;
			sensor->show = true;
			sensor->connected = true;
			sensor->validReading = false;
			sensor->compensateAbsolute = 0;
			sensor->compensateRelative = 1;
			sensor->handle = newHandle;
			this->sensors.insert_or_assign(sensor->id, sensor);
		}
		else
		{
			ESP_LOGI(TAG, "Existing Sensor");
			TemperatureSensor *sensor = it->second;
			if (sensor->handle)
			{
				ds18b20_del_device(sensor->handle);
			}
			sensor->handle = newHandle;
			sensor->connected = true;
			sensor->validReading = false;
		}

		esp_err_t resolution_err = ds18b20_set_resolution(newHandle, DS18B20_RESOLUTION_12B);
		if (resolution_err != ESP_OK)
		{
			ESP_LOGW(TAG, "Could not set DS18B20 resolution: %s", esp_err_to_name(resolution_err));
		}
	}

	esp_err_t iterator_err = onewire_del_device_iter(iter);
	if (iterator_err != ESP_OK)
	{
		ESP_LOGW(TAG, "Could not delete 1-Wire device iterator: %s", esp_err_to_name(iterator_err));
	}

	if (resetBus)
	{
		ESP_LOGW(TAG, "Recreating 1-Wire RMT bus after discovery failure");
		for (auto &sensorEntry : this->sensors)
		{
			TemperatureSensor *sensor = sensorEntry.second;
			if (sensor->handle)
			{
				ds18b20_del_device(sensor->handle);
				sensor->handle = nullptr;
			}
			sensor->connected = false;
			sensor->validReading = false;
		}
		this->currentTemperatures.clear();

		esp_err_t delete_err = onewire_bus_del(this->obh);
		if (delete_err != ESP_OK)
		{
			ESP_LOGW(TAG, "Could not delete 1-Wire bus: %s", esp_err_to_name(delete_err));
		}
		this->obh = nullptr;
		vTaskDelay(pdMS_TO_TICKS(1000));
		this->initOneWire();
	}

	ESP_LOGI(TAG, "Searching done, %d DS18B20 device(s) found", found);
	if (found == 0)
	{
		ESP_LOGI(TAG, "No DS18B20 probes found; retrying discovery can be done from Temperature Settings");
		vTaskDelay(pdMS_TO_TICKS(1000));
	}

	this->skipTempLoop = false;
}

void BrewEngine::start()
{
	if (this->delayedStartArmed)
	{
		return;
	}
	if (this->safetyTripLatched)
	{
		ESP_LOGW(TAG, "Cannot start while a safety trip is latched");
		return;
	}
	if (!this->controlProbesHealthy() || !this->controlReadFresh())
	{
		ESP_LOGW(TAG, "Cannot start without a fresh, healthy control probe");
		return;
	}
	if (this->levelSensorEnabled &&
		(!this->levelSensorDebounced || !this->levelSensorLiquidPresent))
	{
		ESP_LOGW(TAG, "Cannot start while the level sensor is not confirmed wet");
		return;
	}

	// don't start if we are already running
	if (!this->controlRun)
	{
		this->controlRun = true;
		this->schedulePaused = false;
		this->inOverTime = false;
		this->boostStatus = Off;
		this->overrideTargetTemperature = std::nullopt;
		this->boilSecondElementEnabled = false;
		this->boilPowerManualOverride = false;
		this->boilSoftStartActive = false;
		this->highDutyMonitoring = false;
		this->doughInPending = false;
		this->doughInConfirmed = false;
		this->manualPumpOverrideActive = false;
		this->pumpIsOn = false;
		if (this->stir_PIN > GPIO_NUM_0)
		{
			gpio_set_level(this->stir_PIN, this->gpioLow);
		}
		// clear old temp log
		this->tempLog.clear();

		// also clear old steps
		for (auto const &step : this->executionSteps)
		{
			delete step.second;
		}
		this->executionSteps.clear();

		if (this->selectedMashScheduleName.empty() == false)
		{
			this->loadSchedule();
			this->currentMashStep = 1; // 0 is current temp, so we can start at 1
			xTaskCreate(&this->controlLoop, "controlloop_task", 4096, this, 5, NULL);
		}
		else
		{

			// if no schedule is selected, we set the boil flag based on temperature
			if ((this->temperatureScale == Celsius && this->targetTemperature >= 100) || (this->temperatureScale == Fahrenheit && this->targetTemperature >= 212))
			{
				this->boilRun = true;
			}
			else
			{
				this->boilRun = false;
			}
		}

		if (this->boilRun || toCelsius(this->temperature, this->temperatureScale) >= this->boilTriggerC)
		{
			this->boilSoftStartActive = true;
			this->boilSoftStartStartedAt = steady_clock::now();
		}

		xTaskCreate(&this->pidLoop, "pidloop_task", 8192, this, 5, NULL);

		xTaskCreate(&this->outputLoop, "outputloop_task", 4096, this, 5, NULL);

		this->statusText = "Running";
	}
}

void BrewEngine::loadSchedule()
{
	auto pos = this->mashSchedules.find(this->selectedMashScheduleName);

	if (pos == this->mashSchedules.end())
	{
		ESP_LOGE(TAG, "Program with name: %s not found!", this->selectedMashScheduleName.c_str());
		return;
	}
	auto schedule = pos->second;

	system_clock::time_point prevTime = std::chrono::system_clock::now();

	for (auto const &step : this->executionSteps)
	{
		delete step.second;
	}
	this->executionSteps.clear();

	this->currentExecutionStep = 0;
	this->boilRun = schedule->steps.empty() ? schedule->boil :
		(schedule->steps.front()->boil || schedule->steps.front()->heatingProfile == "boil");
	int stepIndex = 0;
	std::vector<RuntimeBoilAddition> newRuntimeBoilAdditions;

	float prevTemp = this->temperature;
	// insert the current as starting point
	auto execStep0 = new ExecutionStep();
	execStep0->time = prevTime;
	execStep0->temperature = prevTemp;
	execStep0->extendIfNeeded = false;
	execStep0->boil = schedule->boil;
	execStep0->scheduleStepIndex = 0;
	this->executionSteps.insert(std::make_pair(stepIndex, execStep0));

	string iso_string = this->to_iso_8601(prevTime);
	ESP_LOGI(TAG, "Time:%s, Temp:%f Extend:%d", iso_string.c_str(), prevTemp, execStep0->extendIfNeeded);

	int extendNotifications = 0;

	stepIndex++;
	uint16_t scheduleStepIndex = 0;

	for (auto const &step : schedule->steps)
	{
		scheduleStepIndex++;
		// a step can actualy be 2 different executions, 1 step time that needs substeps calcualted, and one fixed
		int boilRampMinutes = step->stepTime;
		if (boilRampMinutes == 0 && step->extendStepTimeIfNeeded)
		{
			boilRampMinutes = 1;
		}
		auto boilStartTime = prevTime + seconds(boilRampMinutes > 0 ? boilRampMinutes * 60 : 10);
		if (step->boil || step->heatingProfile == "boil")
		{
			auto boilEndTime = boilStartTime + minutes(step->time);
			for (const auto &addition : step->additions)
			{
				newRuntimeBoilAdditions.push_back({
					scheduleStepIndex,
					addition.name,
					addition.timeRemainingMinutes,
					boilStartTime,
					boilEndTime,
					false,
					false,
				});
			}
		}

		if (step->stepTime > 0 || step->extendStepTimeIfNeeded)
		{

			int stepTime = step->stepTime;

			// when the users request step extended, we need a step so 0 isn't valid we default to 1 min
			if (stepTime == 0)
			{
				stepTime = 1;
				extendNotifications += 60;
			}

			auto stepEndTime = prevTime + minutes(stepTime);

			int subStepsInStep;

			// When boost mode is active we don't want substeps this only complicates things
			if (step->allowBoost && this->boostModeUntil > 0)
			{
				subStepsInStep = 1;
			}
			else
			{
				auto secondsInStep = chrono::duration_cast<chrono::seconds>(stepEndTime - prevTime).count();
				subStepsInStep = (secondsInStep / this->stepInterval) - 1;

				// we need atleast one step
				if (subStepsInStep < 1)
				{
					subStepsInStep = 1;
				}
			}

			float tempDiffPerStep = (step->temperature - prevTemp) / (float)subStepsInStep;

			float prevStepTemp = 0;

			for (int j = 0; j < subStepsInStep; j++)
			{
				system_clock::time_point executionStepTime = prevTime;
				executionStepTime += seconds((j + 1) * stepInterval);

				float subStepTemp = prevTemp + (tempDiffPerStep * ((float)j + 1));

				// insert the current as starting point
				auto execStep = new ExecutionStep();
				execStep->time = executionStepTime;
				execStep->temperature = subStepTemp;
				execStep->extendIfNeeded = false;
				execStep->boil = step->boil || step->heatingProfile == "boil";
				execStep->scheduleStepIndex = scheduleStepIndex;
				execStep->name = step->name;
				execStep->pumpMode = step->pumpMode;
				execStep->pumpOnSeconds = step->pumpOnSeconds;
				execStep->pumpOffSeconds = step->pumpOffSeconds;
				execStep->heatingProfile = step->heatingProfile;
				execStep->timerStartMode = step->timerStartMode;

				if (step->allowBoost && this->boostModeUntil > 0)
				{
					execStep->allowBoost = true;
				}
				else
				{
					execStep->allowBoost = false;
				}

				// set extend if needed on last step if configured
				if (j == (subStepsInStep - 1) && step->extendStepTimeIfNeeded)
				{
					execStep->extendIfNeeded = step->timerStartMode != "immediate";
				}

				float diff = abs(subStepTemp - prevStepTemp);
				// ESP_LOGI(TAG, "Diff:%f, subStepTemp:%f prevStepTemp:%f", diff, subStepTemp, prevStepTemp);

				// only insert if difference or if last step more then 1 degree
				if (diff > 1 || (j == subStepsInStep - 1))
				{
					this->executionSteps.insert(std::make_pair(stepIndex, execStep));
					prevStepTemp = execStep->temperature;
					stepIndex++;

					// Convert the time_point to an ISO 8601 string
					string iso_string = this->to_iso_8601(executionStepTime);

					ESP_LOGI(TAG, "Time:%s, Temp:%f Extend:%d", iso_string.c_str(), subStepTemp, execStep->extendIfNeeded);
				}
			}

			prevTime = stepEndTime;
			prevTemp = prevStepTemp;
		}
		else
		{
			// we start in 10 seconds
			auto stepEndTime = prevTime + seconds(10);

			// go directly to temp
			auto execStep = new ExecutionStep();
			execStep->time = stepEndTime;
			execStep->temperature = (float)step->temperature;
			execStep->extendIfNeeded = step->extendStepTimeIfNeeded && step->timerStartMode != "immediate";
			execStep->boil = step->boil || step->heatingProfile == "boil";
			execStep->scheduleStepIndex = scheduleStepIndex;
			execStep->name = step->name;
			execStep->pumpMode = step->pumpMode;
			execStep->pumpOnSeconds = step->pumpOnSeconds;
			execStep->pumpOffSeconds = step->pumpOffSeconds;
			execStep->heatingProfile = step->heatingProfile;
			execStep->timerStartMode = step->timerStartMode;

			this->executionSteps.insert(std::make_pair(stepIndex, execStep));

			stepIndex++;

			// Convert the time_point to an ISO 8601 string
			string iso_string = this->to_iso_8601(prevTime);

			ESP_LOGI(TAG, "Time:%s, Temp:%f Extend:%d", iso_string.c_str(), (float)step->temperature, execStep->extendIfNeeded);

			prevTime = stepEndTime;
			prevTemp = (float)step->temperature;
		}

		// for the hold time we just need add one point
		auto holdEndTime = prevTime + minutes(step->time);

		auto holdStep = new ExecutionStep();
		holdStep->time = holdEndTime;
		holdStep->temperature = (float)step->temperature;
		holdStep->extendIfNeeded = false;
		holdStep->boil = step->boil || step->heatingProfile == "boil";
		holdStep->scheduleStepIndex = scheduleStepIndex;
		holdStep->name = step->name;
		holdStep->pumpMode = step->pumpMode;
		holdStep->pumpOnSeconds = step->pumpOnSeconds;
		holdStep->pumpOffSeconds = step->pumpOffSeconds;
		holdStep->holdForConfirmation = step->holdForConfirmation;
		holdStep->heatingProfile = step->heatingProfile;
		holdStep->timerStartMode = step->timerStartMode;

		this->executionSteps.insert(std::make_pair(stepIndex, holdStep));
		stepIndex++;

		prevTime = holdEndTime;
		prevTemp = step->temperature; // is normaly the same but this could change in futrure

		string iso_string2 = this->to_iso_8601(holdEndTime);
		ESP_LOGI(TAG, "Hold Time:%s, Temp:%f ", iso_string2.c_str(), (float)step->temperature);
	}

	// also add notifications
	for (auto const &notification : this->notifications)
	{
		delete notification;
	}
	this->notifications.clear();

	for (auto const &notification : schedule->notifications)
	{
		auto notificationTime = execStep0->time + minutes(notification->timeFromStart) + seconds(extendNotifications);

		// copy notification to new map
		auto newNotification = new Notification();
		newNotification->name = notification->name;
		newNotification->message = notification->message;
		newNotification->timeFromStart = notification->timeFromStart + (extendNotifications / 60); // in minutes
		newNotification->timePoint = notificationTime;

		this->notifications.push_back(newNotification);
	}

	// increate version so client can follow changes
	this->runningVersion++;
	{
		std::lock_guard<std::mutex> lock(this->boilAdditionMutex);
		this->runtimeBoilAdditions = std::move(newRuntimeBoilAdditions);
	}
	this->boilAdditionAlertActive = false;
	this->boilStepActive = false;
	this->currentBoilStepIndex = 0;
	this->remainingBoilSeconds = 0;
}

void BrewEngine::updateBoilAdditionAlerts(uint16_t scheduleStepIndex, bool isBoil, system_clock::time_point now)
{
	bool activeStep = false;
	uint32_t remainingSeconds = 0;
	bool anyAlertActive = false;
	std::vector<string> newlyDueAdditions;

	{
		std::lock_guard<std::mutex> lock(this->boilAdditionMutex);
		for (auto &addition : this->runtimeBoilAdditions)
		{
			if (isBoil && addition.scheduleStepIndex == scheduleStepIndex && now >= addition.boilStartTime)
			{
				activeStep = true;
				auto remaining = chrono::duration_cast<chrono::seconds>(addition.boilEndTime - now).count();
				remainingSeconds = remaining > 0 ? (uint32_t)remaining : 0;

				if (!addition.alerted &&
					remaining <= (int64_t)addition.timeRemainingMinutes * 60)
				{
					addition.alerted = true;
					ESP_LOGI(TAG, "Boil addition alert: %s", addition.name.c_str());
					newlyDueAdditions.push_back(addition.name);
				}
			}

			if (addition.alerted && !addition.acknowledged)
			{
				anyAlertActive = true;
			}
		}

		this->boilStepActive = activeStep;
		this->currentBoilStepIndex = activeStep ? scheduleStepIndex : 0;
		this->remainingBoilSeconds = activeStep ? remainingSeconds : 0;
		this->boilAdditionAlertActive = anyAlertActive;
	}
	for (const auto &name : newlyDueAdditions)
	{
		this->queueNotification("Boil addition due", name + " is due now.", NotificationEvent::HopAlert);
	}
}

void BrewEngine::acknowledgeBoilAdditionAlerts()
{
	bool acknowledged = false;
	{
		std::lock_guard<std::mutex> lock(this->boilAdditionMutex);
		for (auto &addition : this->runtimeBoilAdditions)
		{
			if (addition.alerted && !addition.acknowledged)
			{
				addition.acknowledged = true;
				acknowledged = true;
			}
		}
		this->boilAdditionAlertActive = false;
	}

	if (acknowledged)
	{
		ESP_LOGI(TAG, "Boil addition alerts acknowledged");
	}
}

json BrewEngine::getBoilAdditionsJson()
{
	json additions = json::array();
	auto now = this->schedulePaused ? this->pauseStartedAt : system_clock::now();

	std::lock_guard<std::mutex> lock(this->boilAdditionMutex);
	for (const auto &addition : this->runtimeBoilAdditions)
	{
		int64_t secondsUntil = 0;
		if (now < addition.boilStartTime)
		{
			secondsUntil = chrono::duration_cast<chrono::seconds>(addition.boilStartTime - now).count() +
				chrono::duration_cast<chrono::seconds>(addition.boilEndTime - addition.boilStartTime).count() -
				(int64_t)addition.timeRemainingMinutes * 60;
		}
		else
		{
			secondsUntil = chrono::duration_cast<chrono::seconds>(addition.boilEndTime - now).count() -
				(int64_t)addition.timeRemainingMinutes * 60;
		}

		additions.push_back({
			{"scheduleStepIndex", addition.scheduleStepIndex},
			{"name", addition.name},
			{"timeRemainingMinutes", addition.timeRemainingMinutes},
			{"alerted", addition.alerted},
			{"acknowledged", addition.acknowledged},
			{"secondsUntil", secondsUntil > 0 ? json(secondsUntil) : json(0)},
		});
	}

	return {
		{"additions", additions},
		{"active", this->boilAdditionAlertActive.load()},
		{"boilStepActive", this->boilStepActive.load()},
		{"scheduleStepIndex", this->currentBoilStepIndex.load()},
		{"remainingSeconds", this->remainingBoilSeconds.load()},
	};
}

void BrewEngine::recalculateScheduleAfterOverTime()
{
	ESP_LOGI(TAG, "Recalculate Schedule after OverTime");

	int currentStepIndex = this->currentMashStep;

	auto currentPos = this->executionSteps.find(currentStepIndex);

	if (currentPos == this->executionSteps.end())
	{
		ESP_LOGE(TAG, "Steps not availible anymore");
		this->stop();
		return;
	}

	auto currentStep = currentPos->second;
	system_clock::time_point plannedEnd = currentStep->time;

	system_clock::time_point now = std::chrono::system_clock::now();
	auto extraSeconds = chrono::duration_cast<chrono::seconds>(now - plannedEnd).count();

	for (auto it = currentPos; it != this->executionSteps.end(); ++it)
	{
		auto step = it->second;
		auto newTime = step->time + seconds(extraSeconds);

		string iso_string = this->to_iso_8601(step->time);
		string iso_string2 = this->to_iso_8601(newTime);

		ESP_LOGI(TAG, "Time Changend From: %s, To:%s ", iso_string.c_str(), iso_string2.c_str());

		step->time = newTime;
	}

	{
		std::lock_guard<std::mutex> lock(this->boilAdditionMutex);
		uint16_t currentScheduleStep = currentPos->second->scheduleStepIndex;
		for (auto &addition : this->runtimeBoilAdditions)
		{
			if (addition.scheduleStepIndex >= currentScheduleStep)
			{
				addition.boilStartTime += seconds(extraSeconds);
				addition.boilEndTime += seconds(extraSeconds);
			}
		}
	}

	// also increase notifications
	for (auto &notification : this->notifications)
	{
		auto newTime = notification->timePoint + seconds(extraSeconds);

		string iso_string = this->to_iso_8601(notification->timePoint);
		string iso_string2 = this->to_iso_8601(newTime);

		ESP_LOGI(TAG, "Notification Time Changend From: %s, To:%s ", iso_string.c_str(), iso_string2.c_str());

		notification->timePoint = newTime;
	}

	// increate version so client can follow changes
	this->runningVersion++;
}

void BrewEngine::stop()
{
	this->delayedStartArmed = false;
	this->doughInPending = false;
	this->doughInConfirmed = false;
	this->pumpRestInterlock = false;
	this->stepPumpOverride = false;
	this->pumpIntervalMode = false;
	this->manualPumpOverrideActive = false;
	this->pumpIsOn = false;
	if (this->schedulePaused && this->stirRun)
	{
		this->stopStir();
	}
	this->schedulePaused = false;
	this->controlRun = false;
	this->boostStatus = Off;
	this->inOverTime = false;
	this->statusText = "Idle";
	this->boilSecondElementEnabled = false;
	this->boilAdditionAlertActive = false;
	this->boilStepActive = false;
	this->currentBoilStepIndex = 0;
	this->remainingBoilSeconds = 0;
	if (this->stir_PIN > GPIO_NUM_0)
	{
		gpio_set_level(this->stir_PIN, this->gpioLow);
	}
	this->pumpIsOn = false;
	this->stirRun = false;
	this->stirStatusText = "Idle";
}

string BrewEngine::armScheduledStart(const json &data)
{
	if (this->controlRun || this->delayedStartArmed)
	{
		return "A schedule is already running or armed.";
	}
	if (data.contains("startMode") && !data["startMode"].is_string())
	{
		return "Start mode must be a string.";
	}
	const string mode = data.value("startMode", string("now"));
	if (mode == "now")
	{
		this->delayedStartArmed = false;
		this->start();
		return "";
	}

	if (mode != "startAt" && mode != "readyAt")
	{
		return "Unknown schedule start mode.";
	}
	if (!data.contains("startTime") || !data["startTime"].is_string())
	{
		return "A local start time in HH:MM format is required.";
	}

	const string timeText = data["startTime"].get<string>();
	int hour = -1;
	int minute = -1;
	char trailing = '\0';
	if (timeText.size() != 5 || timeText[2] != ':' ||
		sscanf(timeText.c_str(), "%2d:%2d%c", &hour, &minute, &trailing) != 2 ||
		hour < 0 || hour > 23 || minute < 0 || minute > 59)
	{
		return "Start time must use HH:MM format.";
	}

	const auto now = system_clock::now();
	const time_t nowTime = system_clock::to_time_t(now);
	struct tm localTime = {};
	localtime_r(&nowTime, &localTime);
	if (localTime.tm_year < (2024 - 1900))
	{
		return "Time is not synchronized yet. Wait for NTP before scheduling a start.";
	}
	localTime.tm_hour = hour;
	localTime.tm_min = minute;
	localTime.tm_sec = 0;
	time_t requestedTime = mktime(&localTime);
	if (requestedTime <= nowTime)
	{
		localTime.tm_mday += 1;
		requestedTime = mktime(&localTime);
	}

	system_clock::time_point scheduledTime = system_clock::from_time_t(requestedTime);
	if (mode == "readyAt")
	{
		auto schedule = this->mashSchedules.find(this->selectedMashScheduleName);
		if (schedule == this->mashSchedules.end() || schedule->second->steps.empty())
		{
			return "Select a schedule with at least one step before choosing Ready At.";
		}
		const float targetC = toCelsius((float)schedule->second->steps.front()->temperature, this->temperatureScale);
		const float currentC = toCelsius(this->temperature, this->temperatureScale);
		const float energyKwh = this->batchVolumeLitres * 4.186f * std::max(0.0f, targetC - currentC) / 3600.0f;
		const auto leadTime = seconds((int64_t)std::ceil(energyKwh / (4.4f * 0.85f) * 3600.0f));
		scheduledTime -= leadTime;
		if (scheduledTime < now)
		{
			return "There is not enough lead time to reach the strike temperature by the selected ready time.";
		}
	}

	this->scheduledStartAt = scheduledTime;
	this->scheduledScheduleName = this->selectedMashScheduleName;
	this->delayedStartArmed = true;
	this->statusText = "Armed";
	if (xTaskCreate(&BrewEngine::scheduledStartLoop, "scheduled_start", 3072, this, 5, NULL) != pdPASS)
	{
		this->delayedStartArmed = false;
		this->statusText = "Idle";
		return "Could not start the scheduled-start timer.";
	}
	return "";
}

void BrewEngine::scheduledStartLoop(void *arg)
{
	BrewEngine *instance = (BrewEngine *)arg;
	while (instance->run && instance->delayedStartArmed)
	{
		const auto now = system_clock::now();
		if (now >= instance->scheduledStartAt)
		{
			instance->selectedMashScheduleName = instance->scheduledScheduleName;
			instance->delayedStartArmed = false;
			instance->start();
			vTaskDelete(NULL);
			return;
		}
		vTaskDelay(pdMS_TO_TICKS(1000));
	}
	vTaskDelete(NULL);
}

void BrewEngine::togglePause()
{
	if (this->safetyTripLatched)
	{
		ESP_LOGW(TAG, "Cannot resume while a safety trip is latched");
		return;
	}

	if (!this->controlRun || this->executionSteps.empty())
	{
		ESP_LOGW(TAG, "No running schedule; ignoring pause/resume request");
		return;
	}

	if (!this->schedulePaused)
	{
		this->schedulePaused = true;
		this->pauseStartedAt = std::chrono::system_clock::now();
		this->statusText = "PAUSED";
		this->pidOutput = 0;
		this->resetPitTime = true;

		for (auto &heater : this->heaters)
		{
			heater->burn = false;
			heater->burnTime = 0;
			gpio_set_level(heater->pinNr, this->gpioLow);
		}

		if (this->stir_PIN)
		{
			gpio_set_level(this->stir_PIN, this->gpioLow);
			this->pumpIsOn = false;
		}
		if (this->stirRun)
		{
			this->stirStatusText = "PAUSED";
		}

		ESP_LOGI(TAG, "Schedule paused");
		return;
	}

	auto resumedAt = std::chrono::system_clock::now();
	auto pauseDuration = resumedAt - this->pauseStartedAt;
	if (this->doughInPending)
	{
		this->doughInWaitStartedAt += pauseDuration;
	}
	if (this->stepPumpOverride)
	{
		this->stepPumpCycleStartedAt += duration_cast<steady_clock::duration>(pauseDuration);
	}
	for (auto &[stepIndex, step] : this->executionSteps)
	{
		if (stepIndex >= this->currentMashStep)
		{
			step->time += pauseDuration;
		}
	}
	{
		std::lock_guard<std::mutex> lock(this->boilAdditionMutex);
		for (auto &addition : this->runtimeBoilAdditions)
		{
			addition.boilStartTime += pauseDuration;
			addition.boilEndTime += pauseDuration;
		}
	}
	for (auto &notification : this->notifications)
	{
		if (!notification->done)
		{
			notification->timePoint += pauseDuration;
		}
	}
	if (this->stirRun)
	{
		auto stirPauseStartedAt = this->stirStartCycle > this->pauseStartedAt
			? this->stirStartCycle
			: this->pauseStartedAt;
		this->stirStartCycle += resumedAt - stirPauseStartedAt;
		this->stirStatusText = "Running";
	}

	this->schedulePaused = false;
	this->statusText = "Running";
	this->resetPitTime = true;
	this->runningVersion++;
	ESP_LOGI(TAG, "Schedule resumed");
}

bool BrewEngine::canAdvanceScheduleStep() const
{
	if (this->safetyTripLatched || !this->controlRun ||
		this->selectedMashScheduleName.empty() || this->executionSteps.empty())
	{
		return false;
	}

	auto currentStep = this->executionSteps.find(this->currentMashStep);
	if (currentStep == this->executionSteps.end())
	{
		return false;
	}

	for (auto step = this->executionSteps.upper_bound(this->currentMashStep);
		 step != this->executionSteps.end(); ++step)
	{
		if (step->second->scheduleStepIndex > currentStep->second->scheduleStepIndex)
		{
			return true;
		}
	}

	return false;
}

bool BrewEngine::advanceScheduleStep()
{
	if (!this->canAdvanceScheduleStep())
	{
		return false;
	}

	auto currentStep = this->executionSteps.find(this->currentMashStep);
	auto nextStep = this->executionSteps.upper_bound(this->currentMashStep);
	while (nextStep != this->executionSteps.end() &&
		nextStep->second->scheduleStepIndex <= currentStep->second->scheduleStepIndex)
	{
		++nextStep;
	}

	if (nextStep == this->executionSteps.end())
	{
		return false;
	}

	auto targetTime = this->schedulePaused ? this->pauseStartedAt : system_clock::now();
	auto timeShift = targetTime - nextStep->second->time;
	for (auto step = nextStep; step != this->executionSteps.end(); ++step)
	{
		step->second->time += timeShift;
	}
	for (auto &notification : this->notifications)
	{
		if (!notification->done)
		{
			notification->timePoint += timeShift;
			if (notification->timePoint < targetTime)
			{
				notification->done = true;
			}
		}
	}

	this->currentMashStep = nextStep->first;
	this->doughInPending = false;
	this->doughInConfirmed = false;
	this->inOverTime = false;
	this->boostStatus = Off;
	this->overrideTargetTemperature = std::nullopt;
	this->resetPitTime = true;
	this->runningVersion++;
	ESP_LOGI(TAG, "Advanced to schedule step %u", nextStep->second->scheduleStepIndex);

	if (xTaskCreate(&BrewEngine::chirp, "advance_chirp", 1024, this, 10, NULL) != pdPASS)
	{
		ESP_LOGW(TAG, "Could not start advance confirmation chirp");
	}

	return true;
}

void BrewEngine::togglePump()
{
	if (this->stir_PIN <= GPIO_NUM_0)
	{
		ESP_LOGW(TAG, "Pump relay is not configured");
		return;
	}

	const bool nextState = !this->pumpIsOn.load();
	this->manualPumpOverrideOn = nextState;
	this->manualPumpOverrideActive = true;
	this->pumpIsOn = nextState;
	this->stirRun = false;
	this->stirStatusText = nextState ? "Running" : "Idle";
	gpio_set_level(this->stir_PIN, nextState ? this->gpioHigh : this->gpioLow);
	this->resetPitTime = true;
}

void BrewEngine::updateStepPump(const ExecutionStep *step)
{
	if (this->stir_PIN <= GPIO_NUM_0)
	{
		this->pumpRestInterlock = false;
		this->stepPumpOverride = false;
		return;
	}

	const bool stepMode = step != nullptr && step->pumpMode != "manual";
	this->stepPumpOverride = stepMode;
	this->pumpIntervalMode = stepMode && step->pumpMode == "interval";

	bool pumpOn = false;
	bool restPhase = false;
	if (this->manualPumpOverrideActive)
	{
		pumpOn = this->manualPumpOverrideOn;
		restPhase = stepMode && step->pumpMode == "interval" && !pumpOn;
	}
	else if (stepMode)
	{
		if (this->stepPumpCycleStepIndex != step->scheduleStepIndex)
		{
			this->stepPumpCycleStepIndex = step->scheduleStepIndex;
			this->stepPumpCycleStartedAt = steady_clock::now();
		}

		if (step->pumpMode == "continuous")
		{
			pumpOn = true;
		}
		else
		{
			const auto cycleLength = seconds((uint32_t)step->pumpOnSeconds + step->pumpOffSeconds);
			const auto elapsed = duration_cast<seconds>(steady_clock::now() - this->stepPumpCycleStartedAt);
			const auto phase = cycleLength.count() > 0 ? elapsed.count() % cycleLength.count() : 0;
			pumpOn = phase < step->pumpOnSeconds;
			restPhase = !pumpOn;
		}
	}
	else if (this->stirRun)
	{
		pumpOn = this->pumpIsOn.load();
	}

	this->pumpRestInterlock = stepMode && step->pumpMode == "interval" && restPhase;
	this->pumpIsOn = pumpOn;
	if (stepMode || this->manualPumpOverrideActive)
	{
		gpio_set_level(this->stir_PIN, pumpOn ? this->gpioHigh : this->gpioLow);
		this->stirStatusText = pumpOn ? "Running" : (this->pumpRestInterlock ? "Rest" : "Idle");
	}
}

bool BrewEngine::differentialGuardActive() const
{
	float minimumC = std::numeric_limits<float>::max();
	float maximumC = std::numeric_limits<float>::lowest();
	uint8_t validProbes = 0;
	for (const auto &[sensorId, sensor] : this->sensors)
	{
		(void)sensorId;
		if (!sensor->useForControl || !sensor->connected || !sensor->validReading)
		{
			continue;
		}
		const float sensorC = toCelsius(sensor->lastTemp, this->temperatureScale);
		minimumC = std::min(minimumC, sensorC);
		maximumC = std::max(maximumC, sensorC);
		validProbes++;
	}

	return validProbes >= 2 && maximumC - minimumC > this->probeDifferentialLimitC;
}

void BrewEngine::confirmDoughIn()
{
	if (this->doughInPending)
	{
		this->doughInConfirmed = true;
	}
}

void BrewEngine::startStir(const json &stirConfig)
{
	if (!this->stir_PIN)
	{
		ESP_LOGW(TAG, "StirPin is not configured, ignoring startStir!");
		return;
	}

	system_clock::time_point now = std::chrono::system_clock::now();
	this->stirStartCycle = now;

	if (!stirConfig["max"].is_null() && stirConfig["max"].is_number())
	{
		this->stirTimeSpan = stirConfig["max"];
	}

	if (!stirConfig["intervalStart"].is_null() && stirConfig["intervalStart"].is_number())
	{
		this->stirIntervalStart = stirConfig["intervalStart"];
	}

	if (!stirConfig["intervalStop"].is_null() && stirConfig["intervalStop"].is_number())
	{
		this->stirIntervalStop = stirConfig["intervalStop"];
	}

	this->stirRun = true;

	xTaskCreate(&this->stirLoop, "stirloop_task", 4096, this, 10, &this->stirLoopHandle);

	this->stirStatusText = "Running";
}

void BrewEngine::stopStir()
{
	if (!this->stir_PIN)
	{
		ESP_LOGW(TAG, "StirPin is not configured, ignoring stopStir!");
		return;
	}

	this->stirRun = false;

	// stop at once
	gpio_set_level(this->stir_PIN, this->gpioLow);
	this->pumpIsOn = false;

	this->stirStatusText = "Idle";
}

void BrewEngine::stirLoop(void *arg)
{
	BrewEngine *instance = (BrewEngine *)arg;

	while (instance->run && instance->stirRun)
	{
		if (instance->stepPumpOverride || instance->manualPumpOverrideActive)
		{
			vTaskDelay(pdMS_TO_TICKS(500));
			continue;
		}

		if (instance->schedulePaused)
		{
			gpio_set_level(instance->stir_PIN, instance->gpioLow);
			instance->pumpIsOn = false;
			vTaskDelay(pdMS_TO_TICKS(1000));
			continue;
		}

		if (instance->stirIntervalStart == 0 && instance->stirIntervalStop == instance->stirTimeSpan)
		{
			// always on, just set high and wait for end
			gpio_set_level(instance->stir_PIN, instance->schedulePaused ? instance->gpioLow : instance->gpioHigh);
		}
		else
		{
			system_clock::time_point now = std::chrono::system_clock::now();

			auto startStirTime = instance->stirStartCycle + minutes(instance->stirIntervalStart);
			auto stopStirTime = instance->stirStartCycle + minutes(instance->stirIntervalStop);

			auto cycleEnd = instance->stirStartCycle + minutes(instance->stirTimeSpan);

			if (now >= startStirTime && now <= stopStirTime)
			{
				gpio_set_level(instance->stir_PIN, instance->schedulePaused ? instance->gpioLow : instance->gpioHigh);
			}
			else
			{
				gpio_set_level(instance->stir_PIN, instance->gpioLow);
			}

			// string iso_string1 = instance->to_iso_8601(now);
			// string iso_string2 = instance->to_iso_8601(startStirTime);
			// string iso_string3 = instance->to_iso_8601(stopStirTime);
			// string iso_string4 = instance->to_iso_8601(cycleEnd);

			// ESP_LOGI(TAG, "Stir Cycle Now: %s Start:%s Stop:%s CycleEnd: %s", iso_string1.c_str(), iso_string2.c_str(), iso_string3.c_str(), iso_string4.c_str());

			// start next cycle
			if (now >= cycleEnd)
			{
				instance->stirStartCycle = cycleEnd;
			}
		}

		instance->pumpIsOn = gpio_get_level(instance->stir_PIN) == instance->gpioHigh;
		vTaskDelay(pdMS_TO_TICKS(1000));
	}

	vTaskDelete(NULL);
}

void BrewEngine::readLoop(void *arg)
{
	BrewEngine *instance = (BrewEngine *)arg;

	int it = 0;
	auto lastTemperatureRead = steady_clock::now();

	while (instance->run)
	{
		vTaskDelay(pdMS_TO_TICKS(50));
		instance->updateLevelSensor();
		const auto sampleNow = steady_clock::now();
		if (duration_cast<milliseconds>(sampleNow - lastTemperatureRead).count() < 1000)
		{
			continue;
		}
		lastTemperatureRead = sampleNow;

		// When we are changing temp settings we temporarily need to skip our temp loop
		if (instance->skipTempLoop)
		{
			continue;
		}

		int nrOfSensors = 0;
		int controlSensorCount = 0;
		float sum = 0.0;
		const auto now = steady_clock::now();
		bool heating = false;
		for (const auto &heater : instance->heaters)
		{
			if ((heater->pinNr == GPIO_NUM_32 || heater->pinNr == GPIO_NUM_33) && heater->burnTime > 0)
			{
				heating = true;
				break;
			}
		}

		if (!heating)
		{
			instance->sensorFaultSince.clear();
		}

		for (auto &[key, sensor] : instance->sensors)
		{
			float temperature = 0;
			ds18b20_device_handle_t handle = sensor->handle;
			string stringId = std::to_string(key);

			if (sensor->useForControl)
			{
				controlSensorCount++;
			}
			else
			{
				instance->sensorFaultSince.erase(key);
			}

			auto markSensorFault = [&]()
			{
				sensor->validReading = false;
				if (heating && sensor->useForControl)
				{
					instance->sensorFaultSince.try_emplace(key, now);
				}
			};

			if (!handle || !sensor->connected)
			{
				markSensorFault();
				continue;
			}

			esp_err_t err = ds18b20_trigger_temperature_conversion(handle);

			if (err != ESP_OK)
			{
				ESP_LOGW(TAG, "Error Reading from [%s], disabling sensor!", stringId.c_str());
				sensor->connected = false;
				sensor->lastTemp = 0;
				markSensorFault();
				instance->currentTemperatures.erase(key);
				continue;
			};

			err = ds18b20_get_temperature(handle, &temperature);

			if (err != ESP_OK)
			{
				ESP_LOGW(TAG, "Error Reading from [%s], disabling sensor!", stringId.c_str());
				sensor->connected = false;
				sensor->lastTemp = 0;
				markSensorFault();
				instance->currentTemperatures.erase(key);
				continue;
			};

			if (temperature == -127.0f || temperature == 85.0f ||
				temperature < instance->probeMinC || temperature > instance->probeMaxC)
			{
				ESP_LOGW(TAG, "Invalid temperature from [%s]: %.2f C", stringId.c_str(), temperature);
				sensor->lastTemp = 0;
				markSensorFault();
				instance->currentTemperatures.erase(key);
				continue;
			}

			sensor->validReading = true;
			instance->sensorFaultSince.erase(key);

			// conversion needed
			if (instance->temperatureScale == Fahrenheit)
			{
				temperature = (temperature * 1.8) + 32;
			}

			ESP_LOGD(TAG, "temperature read from [%s]: %.2f°", stringId.c_str(), temperature);

			// apply compensation
			if (sensor->compensateAbsolute != 0)
			{
				temperature = temperature + sensor->compensateAbsolute;
			}
			if (sensor->compensateRelative != 0 && sensor->compensateRelative != 1)
			{
				temperature = temperature * sensor->compensateRelative;
			}

			if (sensor->useForControl)
			{
				sum += temperature;
				nrOfSensors++;
			}

			sensor->lastTemp = temperature;

			// we also add our temps to a map individualy, might be nice to see bottom and top temp in gui
			if (sensor->show)
			{
				instance->currentTemperatures.insert_or_assign(key, sensor->lastTemp);
			}
		}

		if (heating && controlSensorCount == 0)
		{
			instance->sensorFaultSince.try_emplace(0, now);
		}
		else
		{
			instance->sensorFaultSince.erase(0);
		}

		if (heating)
		{
			for (const auto &[sensorId, faultStartedAt] : instance->sensorFaultSince)
			{
				if (duration_cast<seconds>(now - faultStartedAt).count() > instance->sensorFaultTimeoutSec)
				{
					auto sensor = instance->sensors.find(sensorId);
					string reason = sensor == instance->sensors.end()
						? "No control temperature probe is selected."
						: "Control probe fault: " + sensor->second->name;
					instance->tripSafety(reason);
					break;
				}
			}
		}

		if (nrOfSensors == 0)
		{
			instance->temperature = 0;
			instance->thermalTempHistory.clear();
			instance->thermalRateCPerMinute = 0;
			instance->monitorSafety();
			continue;
		}

		float avg = sum / nrOfSensors;

		ESP_LOGD(TAG, "Avg Temperature: %.2f°", avg);

		instance->temperature = avg;
		instance->probeDifferentialInterlock = instance->differentialGuardActive();
		const float currentTempC = toCelsius(avg, instance->temperatureScale);
		instance->thermalTempHistory.emplace_back(now, currentTempC);
		while (instance->thermalTempHistory.size() > 1 &&
			instance->thermalTempHistory.front().first <= now - seconds(60))
		{
			instance->thermalTempHistory.pop_front();
		}
		if (instance->thermalTempHistory.size() >= 2)
		{
			const auto &first = instance->thermalTempHistory.front();
			const auto elapsed = duration_cast<seconds>(now - first.first).count();
			if (elapsed > 0)
				instance->thermalRateCPerMinute = (currentTempC - first.second) * 60.0f / (float)elapsed;
		}
		instance->monitorSafety();
		if (!instance->safetyTripLatched && instance->controlProbesHealthy())
		{
			instance->lastHealthyControlReadMs =
				duration_cast<milliseconds>(now.time_since_epoch()).count();
		}

		// when controlrun is true we need to keep out data
		if (instance->controlRun)
		{
			// we don't have that much ram so we log only every 5 cycles

			it++;
			if (it > 5)
			{
				it = 0;
				int lastTemp = 0;

				if (!instance->tempLog.empty())
				{
					auto lastValue = instance->tempLog.rbegin();
					lastTemp = lastValue->second;
				}

				if (lastTemp != (int)avg)
				{
					// decided agains chrono just make it a hell lot more complex
					// instance->tempLog.insert(std::make_pair(std::chrono::system_clock::now(), (int)avg));
					time_t current_raw_time = time(0);
					// System time: number of seconds since 00:00,
					instance->tempLog.insert(std::make_pair(current_raw_time, (int)avg));

					ESP_LOGI(TAG, "Logging: %d°", (int)avg);
				}
				else
				{
					ESP_LOGI(TAG, "Skip same");
				}
			}

			if (instance->mqttEnabled)
			{
				string iso_datetime = to_iso_8601(std::chrono::system_clock::now());
				json jPayload;
				jPayload["time"] = iso_datetime;
				jPayload["temp"] = instance->temperature;
				jPayload["target"] = instance->targetTemperature;
				jPayload["output"] = instance->pidOutput;
				string payload = jPayload.dump();

				esp_mqtt_client_publish(instance->mqttClient, instance->mqttTopic.c_str(), payload.c_str(), 0, 1, 1);
			}
		}
	}

	vTaskDelete(NULL);
}

void BrewEngine::updateLevelSensor()
{
	if (!this->levelSensorEnabled)
	{
		return;
	}

	const bool present = (gpio_get_level(this->levelSensor_PIN) == 0) == this->levelSensorActiveLow;
	const auto now = steady_clock::now();
	if (present != this->levelSensorCandidate)
	{
		this->levelSensorCandidate = present;
		this->levelSensorCandidateSince = now;
		return;
	}
	if (!this->levelSensorDebounced &&
		duration_cast<milliseconds>(now - this->levelSensorCandidateSince).count() >= 300)
	{
		this->levelSensorDebounced = true;
		this->levelSensorLiquidPresent = this->levelSensorCandidate;
		if (!this->levelSensorCandidate)
		{
			this->tripSafety("Low Liquid / Level Sensor Trip");
		}
		return;
	}
	if (this->levelSensorDebounced && this->levelSensorLiquidPresent != present &&
		duration_cast<milliseconds>(now - this->levelSensorCandidateSince).count() >= 300)
	{
		this->levelSensorLiquidPresent = this->levelSensorCandidate;
		if (!this->levelSensorCandidate)
		{
			this->tripSafety("Low Liquid / Level Sensor Trip");
		}
	}
}

bool BrewEngine::controlProbesHealthy() const
{
	bool foundControlProbe = false;
	for (const auto &[sensorId, sensor] : this->sensors)
	{
		if (!sensor->useForControl)
		{
			continue;
		}
		foundControlProbe = true;
		if (!sensor->connected || !sensor->validReading)
		{
			return false;
		}
	}
	return foundControlProbe;
}

bool BrewEngine::controlReadFresh() const
{
	const int64_t lastReadMs = this->lastHealthyControlReadMs.load();
	if (lastReadMs <= 0)
	{
		return false;
	}
	const int64_t nowMs = duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
	return nowMs >= lastReadMs &&
		nowMs - lastReadMs <= (int64_t)this->sensorFaultTimeoutSec * 1000;
}

void BrewEngine::tripSafety(const string &reason)
{
	if (this->safetyTripLatched.exchange(true))
	{
		return;
	}

	this->pidOutput = 0;
	this->boostStatus = Off;
	this->boilSecondElementEnabled = false;
	this->boilSoftStartActive = false;

	for (auto &heater : this->heaters)
	{
		heater->burn = false;
		heater->burnTime = 0;
		gpio_set_level(heater->pinNr, this->gpioLow);
	}

	const bool activeSchedule = !this->executionSteps.empty();
	if (activeSchedule)
	{
		this->schedulePaused = true;
		this->pauseStartedAt = system_clock::now();
		this->statusText = "PAUSED";
		if (this->stir_PIN)
		{
			gpio_set_level(this->stir_PIN, this->gpioLow);
		}
		if (this->stirRun)
		{
			this->stirStatusText = "PAUSED";
		}
	}
	else
	{
		this->schedulePaused = false;
		this->controlRun = false;
		this->statusText = "Idle";
	}

	this->safetyTripReason = reason;
	this->pumpIsOn = false;
	this->settingsManager->Write("safetyReason", reason);
	this->settingsManager->Write("safetyTrip", true);
	ESP_LOGE(TAG, "Safety trip: %s", reason.c_str());
	this->queueNotification("Critical safety interlock trip", reason, NotificationEvent::SafetyTrip);
}

void BrewEngine::monitorSafety()
{
	if (this->safetyTripLatched)
	{
		return;
	}

	const auto now = steady_clock::now();
	const float currentTempC = toCelsius(this->temperature, this->temperatureScale);

	if ((!this->controlRun && !this->pidAutoTuneActive) || this->schedulePaused || !this->controlProbesHealthy())
	{
		this->highDutyMonitoring = false;
		this->highDutyTempHistory.clear();
		return;
	}

	uint8_t activeElements = 0;
	for (const auto &heater : this->heaters)
	{
		if ((heater->pinNr == GPIO_NUM_32 || heater->pinNr == GPIO_NUM_33) &&
			heater->burnTime > this->dryRunDutyThresholdPercent)
		{
			activeElements++;
		}
	}

	if (activeElements == 0)
	{
		this->highDutyMonitoring = false;
		this->highDutyTempHistory.clear();
		return;
	}

	if (!this->highDutyMonitoring || activeElements != this->highDutyElementCount)
	{
		this->highDutyMonitoring = true;
		this->highDutyStartedAt = now;
		this->highDutyStartTempC = currentTempC;
		this->highDutyElementCount = activeElements;
		this->highDutyTempHistory.clear();
		this->highDutyTempHistory.emplace_back(now, currentTempC);
		return;
	}

	const auto elapsedSeconds = duration_cast<seconds>(now - this->highDutyStartedAt).count();
	this->highDutyTempHistory.emplace_back(now, currentTempC);
	while (this->highDutyTempHistory.size() > 1 &&
		   this->highDutyTempHistory[1].first <= now - seconds(60))
	{
		this->highDutyTempHistory.pop_front();
	}

	if (elapsedSeconds < this->dryRunActiveTimeSec)
	{
		return;
	}

	const float riseC = currentTempC - this->highDutyStartTempC;
	const uint8_t maximumRiseRate = activeElements > 1
		? this->dryRunDualRiseCPerMin
		: this->dryRunSingleRiseCPerMin;
	const auto rateWindowSeconds = duration_cast<seconds>(now - this->highDutyTempHistory.front().first).count();
	const float riseRateCPerMin = rateWindowSeconds > 0
		? (currentTempC - this->highDutyTempHistory.front().second) * 60.0f / (float)rateWindowSeconds
		: 0.0f;
	if (rateWindowSeconds >= 60 && riseRateCPerMin > maximumRiseRate)
	{
		this->tripSafety("Abnormally fast temperature rise while heating.");
		return;
	}

	if (elapsedSeconds >= this->dryRunNoRiseTimeSec &&
		this->highDutyStartTempC < this->dryRunNoRiseMaxTempC &&
		currentTempC < this->dryRunNoRiseMaxTempC &&
		riseC < this->dryRunNoRiseMinC)
	{
		this->tripSafety("Temperature did not rise as expected while heating.");
	}
}

void BrewEngine::updateHeaterDuty(int outputPercent)
{
	const float currentTempC = toCelsius(this->temperature, this->temperatureScale);
	const float targetTempC = toCelsius(this->targetTemperature, this->temperatureScale);
	const bool boilMode = this->boilRun || currentTempC >= this->boilTriggerC;

	if (boilMode && !this->boilSoftStartActive)
	{
		this->boilSoftStartActive = true;
		this->boilSoftStartStartedAt = steady_clock::now();
	}
	else if (!boilMode)
	{
		this->boilSoftStartActive = false;
		this->boilSecondElementEnabled = false;
	}

	for (auto &heater : this->heaters)
	{
		heater->enabled = false;
		heater->burnTime = 0;
		heater->burn = false;
	}

	if (this->safetyTripLatched || this->schedulePaused)
	{
		return;
	}
	if (this->pumpRestInterlock || this->probeDifferentialInterlock || !this->controlReadFresh() ||
		(this->levelSensorEnabled && (!this->levelSensorDebounced || !this->levelSensorLiquidPresent)))
	{
		return;
	}

	const bool manualPower = this->manualOverrideOutput.has_value() || this->boostStatus == Rest;
	const bool fastRamp = this->activeHeatingProfile != "gentle" && (this->boostStatus == Boost ||
		(targetTempC - currentTempC > this->rampThresholdC));

	if (boilMode)
	{
		const auto boilElapsed = duration_cast<minutes>(steady_clock::now() - this->boilSoftStartStartedAt).count();
		const bool softStart = boilElapsed < this->boilSoftStartDurationMin;
		int boilPercent = this->boilPowerManualOverride
			? this->boilSteadyPowerPercent
			: outputPercent;
		if (softStart)
		{
			boilPercent = std::min(boilPercent, (int)this->boilSoftStartPowerPercent);
		}
		else if (!this->boilPowerManualOverride)
		{
			boilPercent = std::min(boilPercent, (int)this->boilSteadyPowerPercent);
		}
		if (manualPower)
		{
			boilPercent = std::min(boilPercent, outputPercent);
		}

		for (auto &heater : this->heaters)
		{
			if (heater->pinNr == GPIO_NUM_32 && heater->useForBoil)
			{
				heater->burnTime = (uint8_t)boilPercent;
				heater->enabled = true;
			}
			else if (heater->pinNr == GPIO_NUM_33 && heater->useForBoil &&
					 this->boilSecondElementEnabled)
			{
				heater->burnTime = 100;
				heater->enabled = true;
			}
			else
			{
				heater->enabled = false;
			}
		}
	}
	else if (manualPower)
	{
		for (auto &heater : this->heaters)
		{
			heater->enabled = heater->pinNr == GPIO_NUM_32 && heater->useForMash;
			if (heater->enabled)
			{
				heater->burnTime = (uint8_t)outputPercent;
			}
		}
	}
	else if (fastRamp)
	{
		for (auto &heater : this->heaters)
		{
			heater->enabled = (heater->pinNr == GPIO_NUM_32 || heater->pinNr == GPIO_NUM_33) &&
				heater->useForMash;
			if (heater->enabled)
			{
				heater->burnTime = 100;
			}
		}
	}
	else
	{
		for (auto &heater : this->heaters)
		{
			heater->enabled = heater->pinNr == GPIO_NUM_32 && heater->useForMash;
			if (heater->enabled)
			{
				heater->burnTime = (uint8_t)outputPercent;
			}
		}
	}
}

void BrewEngine::pidLoop(void *arg)
{
	BrewEngine *instance = (BrewEngine *)arg;
	const esp_err_t watchdogAddError = esp_task_wdt_add(NULL);
	if (watchdogAddError != ESP_OK)
	{
		ESP_LOGE(TAG, "Could not subscribe heater/PID task to watchdog: %s", esp_err_to_name(watchdogAddError));
		instance->tripSafety("Control task watchdog subscription failed.");
		vTaskDelete(NULL);
		return;
	}

	auto feedWatchdog = [instance]() -> bool
	{
		if (!instance->controlProbesHealthy() || instance->safetyTripLatched ||
			(instance->levelSensorEnabled &&
				(!instance->levelSensorDebounced || !instance->levelSensorLiquidPresent)))
		{
			return false;
		}
		if (!instance->controlReadFresh())
		{
			instance->tripSafety("Control probe readings became stale.");
			return false;
		}
		const esp_err_t error = esp_task_wdt_reset();
		if (error != ESP_OK)
		{
			ESP_LOGE(TAG, "Could not feed heater/PID task watchdog: %s", esp_err_to_name(error));
			instance->tripSafety("Control task watchdog reset failed.");
			return false;
		}
		return true;
	};

	const auto isBoilProfileActive = [instance]()
	{
		return instance->boilRun ||
			toCelsius(instance->temperature, instance->temperatureScale) >= instance->boilTriggerC;
	};
	double kP, kI, kD;
	if (isBoilProfileActive())
	{
		kP = instance->boilkP;
		kI = instance->boilkI;
		kD = instance->boilkD;
	}
	else
	{
		kP = instance->mashkP;
		kI = instance->mashkI;
		kD = instance->mashkD;
	}

	PIDController pid(kP, kI, kD);
	pid.setMin(0);
	pid.setMax(100);
	pid.debug = false;
	bool pidProfileIsBoil = isBoilProfileActive();

	while (instance->run && instance->controlRun)
	{
		if (instance->safetyTripLatched)
		{
			instance->pidOutput = 0;
			for (auto &heater : instance->heaters)
			{
				heater->burn = false;
				heater->burnTime = 0;
				gpio_set_level(heater->pinNr, instance->gpioLow);
			}
			break;
		}
		if (instance->schedulePaused ||
			instance->pumpRestInterlock || instance->probeDifferentialInterlock ||
			(instance->levelSensorEnabled &&
				(!instance->levelSensorDebounced || !instance->levelSensorLiquidPresent)))
		{
			instance->pidOutput = 0;
			for (auto &heater : instance->heaters)
			{
				heater->burn = false;
				heater->burnTime = 0;
			}
			instance->updateHeaterDuty(0);
			feedWatchdog();
			vTaskDelay(pdMS_TO_TICKS(1000));
			continue;
		}

		const bool boilProfileIsActive = isBoilProfileActive();
		if (boilProfileIsActive != pidProfileIsBoil)
		{
			pidProfileIsBoil = boilProfileIsActive;
			if (pidProfileIsBoil)
			{
				pid = PIDController(instance->boilkP, instance->boilkI, instance->boilkD);
			}
			else
			{
				pid = PIDController(instance->mashkP, instance->mashkI, instance->mashkD);
			}
			pid.setMin(0);
			pid.setMax(100);
			pid.debug = false;

		}

		// Output is %
		int outputPercent = (int)pid.getOutput((double)instance->temperature, (double)instance->targetTemperature);
		instance->pidOutput = outputPercent;
		ESP_LOGI(TAG, "Pid Output: %d Target: %f", instance->pidOutput, instance->targetTemperature);

		// Manual override and boost
		if (instance->manualOverrideOutput.has_value())
		{
			// Here we don't override the pidOutput display since we want the user to see the pid values even when overriding
			outputPercent = instance->manualOverrideOutput.value();
		}
		else if (instance->boostStatus == Boost)
		{
			outputPercent = 100;
			instance->pidOutput = 100;
		}
		else if (instance->boostStatus == Rest)
		{
			outputPercent = 0;
			instance->pidOutput = 0;
		}

		instance->updateHeaterDuty(outputPercent);

		// we keep going for the desired pidlooptime and set the burn by percent
		for (int i = 0; i < instance->pidLoopTime; i++)
		{
			if (!instance->run || !instance->controlRun)
			{
				break;
			}
			if (instance->schedulePaused || instance->safetyTripLatched)
			{
				instance->pidOutput = 0;
				for (auto &heater : instance->heaters)
				{
					heater->burn = false;
					heater->burnTime = 0;
				}
				break;
			}

			instance->updateHeaterDuty(outputPercent);

			for (auto &heater : instance->heaters)
			{
				if (!heater->enabled)
				{
					continue;
				}

				int burnUntil = 0;

				if (heater->burnTime > 0)
				{
					burnUntil = ((double)heater->burnTime / 100) * (double)instance->pidLoopTime; // convert % back to seconds
				}

				if (burnUntil > i) // on
				{
					if (heater->burn != true) // only when not current, we don't want to spam the logs
					{
						heater->burn = true;
						ESP_LOGD(TAG, "Heater %s: On", heater->name.c_str());
					}
				}
				else // off
				{
					if (heater->burn != false) // only when not current, we don't want to spam the logs
					{
						heater->burn = false;
						ESP_LOGD(TAG, "Heater %s: Off", heater->name.c_str());
					}
				}
			}
			if (!feedWatchdog() && instance->safetyTripLatched)
			{
				break;
			}

			// when our target changes we also update our pid target
			if (instance->resetPitTime)
			{
				ESP_LOGI(TAG, "Reset Pid Timer");
				instance->resetPitTime = false;
				break;
			}

			vTaskDelay(pdMS_TO_TICKS(1000));
		}
	}

	instance->pidOutput = 0;
	const esp_err_t watchdogDeleteError = esp_task_wdt_delete(NULL);
	if (watchdogDeleteError != ESP_OK)
	{
		ESP_LOGE(TAG, "Could not unsubscribe heater/PID task from watchdog: %s",
			esp_err_to_name(watchdogDeleteError));
	}

	vTaskDelete(NULL);
}

void BrewEngine::outputLoop(void *arg)
{
	BrewEngine *instance = (BrewEngine *)arg;

	for (auto const &heater : instance->heaters)
	{
		gpio_set_level(heater->pinNr, instance->gpioLow);
	}

	while (instance->run && instance->controlRun)
	{
		vTaskDelay(pdMS_TO_TICKS(1000));

		for (auto const &heater : instance->heaters)
		{
			if (!instance->schedulePaused && !instance->safetyTripLatched &&
				!instance->pumpRestInterlock && !instance->probeDifferentialInterlock &&
				instance->controlReadFresh() &&
				(!instance->levelSensorEnabled ||
					(instance->levelSensorDebounced && instance->levelSensorLiquidPresent)) &&
				heater->burn)
			{
				ESP_LOGD(TAG, "Output %s: On", heater->name.c_str());
				gpio_set_level(heater->pinNr, instance->gpioHigh);
			}
			else
			{
				ESP_LOGD(TAG, "Output %s: Off", heater->name.c_str());
				gpio_set_level(heater->pinNr, instance->gpioLow);
			}

			if (instance->safetyTripLatched || instance->schedulePaused ||
				instance->pumpRestInterlock || instance->probeDifferentialInterlock ||
				!instance->controlReadFresh() ||
				(instance->levelSensorEnabled &&
					(!instance->levelSensorDebounced || !instance->levelSensorLiquidPresent)))
			{
				heater->burn = false;
				heater->burnTime = 0;
				gpio_set_level(heater->pinNr, instance->gpioLow);
			}
		}
	}

	// set outputs off and quit thread
	for (auto const &heater : instance->heaters)
	{
		gpio_set_level(heater->pinNr, instance->gpioLow);
	}

	vTaskDelete(NULL);
}

void BrewEngine::controlLoop(void *arg)
{
	BrewEngine *instance = (BrewEngine *)arg;

	// the pid needs to reset one step later so the next temp is set, oherwise it has a delay
	bool resetPIDNextStep = false;
	uint16_t lastNotifiedScheduleStep = std::numeric_limits<uint16_t>::max();
	string lastNotifiedScheduleStepName;

	// For boost mode to see if temp starts to drop
	float prevTemperature = instance->temperature;
	uint boostUntil = 0;

	while (instance->run && instance->controlRun)
	{
		if (instance->schedulePaused)
		{
			vTaskDelay(pdMS_TO_TICKS(100));
			continue;
		}

		system_clock::time_point now = std::chrono::system_clock::now();

		if (instance->executionSteps.size() >= instance->currentMashStep)
		{ // there are more steps
			int nextStepIndex = instance->currentMashStep;

			auto nextStep = instance->executionSteps.at(nextStepIndex);
			if (nextStep->scheduleStepIndex != lastNotifiedScheduleStep)
			{
				if (lastNotifiedScheduleStep != std::numeric_limits<uint16_t>::max())
				{
					instance->queueNotification("Brew step completed",
						lastNotifiedScheduleStepName + " completed.", NotificationEvent::StepComplete);
				}
				lastNotifiedScheduleStep = nextStep->scheduleStepIndex;
				lastNotifiedScheduleStepName = nextStep->name;
				instance->queueNotification("Brew step started",
					nextStep->name + " started.", NotificationEvent::StepComplete);
			}
			instance->boilRun = nextStep->boil;
			instance->activeHeatingProfile = nextStep->heatingProfile;
			instance->updateStepPump(nextStep);
			instance->probeDifferentialInterlock = instance->differentialGuardActive();
			if (nextStep->holdForConfirmation &&
				instance->doughInStepIndex.load() != nextStep->scheduleStepIndex)
			{
				instance->doughInStepIndex = nextStep->scheduleStepIndex;
				instance->doughInPending = false;
				instance->doughInConfirmed = false;
			}
			instance->updateBoilAdditionAlerts(nextStep->scheduleStepIndex, nextStep->boil, now);

			system_clock::time_point nextAction = nextStep->time;

			bool gotoNextStep = false;

			// set target when not overriden
			if (instance->overrideTargetTemperature.has_value())
			{
				instance->targetTemperature = instance->overrideTargetTemperature.value();
			}
			else
			{
				instance->targetTemperature = nextStep->temperature;
			}

			if (nextStep->holdForConfirmation &&
				instance->temperature >= instance->targetTemperature - instance->tempMargin)
			{
				if (!instance->doughInPending && !instance->doughInConfirmed)
				{
					instance->doughInPending = true;
					instance->doughInStepIndex = nextStep->scheduleStepIndex;
					instance->doughInWaitStartedAt = now;
					if (xTaskCreate(&BrewEngine::chirp, "strike_ready_chirp", 1024, instance, 10, NULL) != pdPASS)
					{
						ESP_LOGW(TAG, "Could not start strike-ready chirp");
					}
					instance->queueNotification("Strike water ready",
						"Strike water ready — confirm Dough-In to start mash timer",
						NotificationEvent::StrikeReady);
				}
				if (instance->doughInPending)
				{
					if (instance->doughInConfirmed)
					{
						const auto waitDuration = now - instance->doughInWaitStartedAt;
						for (auto &[stepIndex, scheduledStep] : instance->executionSteps)
						{
							if (stepIndex >= instance->currentMashStep)
							{
								scheduledStep->time += waitDuration;
							}
						}
						for (auto &notification : instance->notifications)
						{
							if (!notification->done)
							{
								notification->timePoint += waitDuration;
							}
						}
						{
							std::lock_guard<std::mutex> lock(instance->boilAdditionMutex);
							for (auto &addition : instance->runtimeBoilAdditions)
							{
								addition.boilStartTime += waitDuration;
								addition.boilEndTime += waitDuration;
							}
						}
						instance->doughInPending = false;
						instance->doughInConfirmed = false;
						instance->runningVersion++;
					}
					else
					{
						vTaskDelay(pdMS_TO_TICKS(250));
						continue;
					}
				}
			}

			uint secondsToGo = 0;
			// if its smaller 0 is ok!
			if (nextAction > now)
			{
				secondsToGo = chrono::duration_cast<chrono::seconds>(nextAction - now).count();
			}

			// Boost mode logic
			if (nextStep->allowBoost)
			{
				if (boostUntil == 0)
				{
					boostUntil = (uint)((nextStep->temperature / 100) * (float)instance->boostModeUntil);
				}

				if (instance->boostStatus == Off && instance->temperature < boostUntil)
				{

					ESP_LOGI(TAG, "Boost Start Until: %d", boostUntil);
					instance->logRemote("Boost Start");
					instance->boostStatus = Boost;
				}
				else if (instance->boostStatus == Boost && instance->temperature >= boostUntil)
				{
					// When in boost mode we wait unit boost temp is reched, pid is locked to 100% in boost mode
					ESP_LOGI(TAG, "Boost Rest Start");
					instance->logRemote("Boost Rest Start");
					instance->boostStatus = Rest;
				}
				else if (instance->boostStatus == Rest && instance->temperature < prevTemperature)
				{
					// When in boost rest mode, we wait until temperature drops pid is locked to 0%
					ESP_LOGI(TAG, "Boost Rest End");
					instance->logRemote("Boost Rest End");
					instance->boostStatus = Off;

					// Reset pid
					instance->resetPitTime = true;
				}
			}

			if (secondsToGo < 1)
			{ // change temp and increment Currentstep

				// string iso_string = instance->to_iso_8601(nextStep->time);
				// ESP_LOGI(TAG, "Control Time:%s, TempCur:%f, TempTarget:%d, Extend:%d, Overtime: %d", iso_string.c_str(), instance->temperature, nextStep->temperature, nextStep->extendIfNeeded, instance->inOverTime);

				if (nextStep->extendIfNeeded == true && instance->inOverTime == false && (nextStep->temperature - instance->temperature) >= instance->tempMargin)
				{
					// temp must be reached, we keep going but need to triger a recaluclation event when done
					ESP_LOGI(TAG, "OverTime Start");
					instance->logRemote("OverTime Start");
					instance->inOverTime = true;
				}
				else if (instance->inOverTime == true && (nextStep->temperature - instance->temperature) <= instance->tempMargin)
				{
					// we reached out temp after overtime, we need to recalc the rest and start going again
					ESP_LOGI(TAG, "OverTime Done");
					instance->logRemote("OverTime Done");
					instance->inOverTime = false;
					instance->recalculateScheduleAfterOverTime();
					gotoNextStep = true;
				}
				else if (instance->inOverTime == false)
				{
					ESP_LOGI(TAG, "Going to next Step");
					gotoNextStep = true;
					// also reset override on step change
					instance->overrideTargetTemperature = std::nullopt;
				}

				// else when in overtime just keep going until we reach temp
			}

			// the pid needs to reset one step later so the next temp is set, oherwise it has a delay
			if (resetPIDNextStep)
			{
				resetPIDNextStep = false;
				instance->resetPitTime = true;
			}

			if (gotoNextStep)
			{
				instance->currentMashStep++;

				// Also reset boost
				instance->boostStatus = Off;

				resetPIDNextStep = true;
			}

			// notifications, but only when not in overtime
			if (!instance->inOverTime && !instance->notifications.empty())
			{
				// filter out items that are not done
				auto isNotDone = [](Notification *notification)
				{ return notification->done == false; };

				auto notDone = instance->notifications | views::filter(isNotDone);

				if (!notDone.empty())
				{
					// they are sorted so we just have to check the first one
					auto first = notDone.front();

					if (now > first->timePoint)
					{
						ESP_LOGI(TAG, "Notify %s", first->name.c_str());

						string buzzerName = "buzzer" + first->name;
						xTaskCreate(&instance->buzzer, buzzerName.c_str(), 1024, instance, 10, NULL);

						first->done = true;
					}
				}
			}
		}
		else
		{
			// last step need to stop
			ESP_LOGI(TAG, "Program Finished");
			if (lastNotifiedScheduleStep != std::numeric_limits<uint16_t>::max())
			{
				instance->queueNotification("Brew step completed",
					lastNotifiedScheduleStepName + " completed.", NotificationEvent::StepComplete);
			}
			instance->queueNotification("Brew schedule finished", "The brew schedule has finished.",
				NotificationEvent::BrewComplete);
			instance->stop();
		}

		// For boost mode to see if temp starts to drop
		prevTemperature = instance->temperature;

		vTaskDelay(pdMS_TO_TICKS(1000));
	}

	vTaskDelete(NULL);
}

string BrewEngine::bootIntoRecovery()
{
	// recovery is our factory
	esp_partition_subtype_t t = ESP_PARTITION_SUBTYPE_APP_FACTORY;
	const esp_partition_t *factory_partition = esp_partition_find_first(ESP_PARTITION_TYPE_APP, t, NULL);

	if (factory_partition == NULL)
	{
		ESP_LOGE(TAG, "Factory Partition not found!");
		return "Error: Factory Partition not found!";
	}

	if (esp_ota_set_boot_partition(factory_partition) == ESP_OK)
	{
		return "Device is booting into recovery hold on!";
	}

	return "Error: Unable to chage boot Partition!";
}

void BrewEngine::reboot(void *arg)
{
	vTaskDelay(2000 / portTICK_PERIOD_MS);
	esp_restart();
}

void BrewEngine::buzzer(void *arg)
{
	BrewEngine *instance = (BrewEngine *)arg;

	if (instance->buzzer_PIN > 0)
	{
		auto buzzerMs = instance->buzzerTime * 1000;
		gpio_set_level(instance->buzzer_PIN, instance->gpioHigh);
		vTaskDelay(buzzerMs / portTICK_PERIOD_MS);
		gpio_set_level(instance->buzzer_PIN, instance->gpioLow);
	}

	vTaskDelete(NULL);
}

void BrewEngine::chirp(void *arg)
{
	BrewEngine *instance = (BrewEngine *)arg;

	if (instance->buzzer_PIN > GPIO_NUM_0)
	{
		gpio_set_level(instance->buzzer_PIN, instance->gpioHigh);
		vTaskDelay(pdMS_TO_TICKS(100));
		gpio_set_level(instance->buzzer_PIN, instance->gpioLow);
	}

	vTaskDelete(NULL);
}

void BrewEngine::queueNotification(const string &title, const string &message, NotificationEvent event)
{
	bool enabled = false;
	{
		std::lock_guard<std::mutex> lock(this->notificationConfigMutex);
		switch (event)
		{
		case NotificationEvent::StrikeReady: enabled = this->notifyStrikeReady; break;
		case NotificationEvent::HopAlert: enabled = this->notifyHopAlert; break;
		case NotificationEvent::StepComplete: enabled = this->notifyStepComplete; break;
		case NotificationEvent::BrewComplete: enabled = this->notifyBrewComplete; break;
		case NotificationEvent::SafetyTrip: enabled = this->notifySafetyTrip; break;
		}
	}
	if (!enabled)
	{
		return;
	}

	auto *payload = new (std::nothrow) NotificationPayload(this->notificationPayload(title, message));
	if (payload == nullptr)
	{
		ESP_LOGE(TAG, "Could not allocate notification request");
		return;
	}
	if (xTaskCreate(&BrewEngine::sendNotificationTask, "push_notify", 10240, payload, 4, NULL) != pdPASS)
	{
		delete payload;
		ESP_LOGE(TAG, "Could not start notification task");
	}
}

BrewEngine::NotificationPayload BrewEngine::notificationPayload(const string &title, const string &message) const
{
	std::lock_guard<std::mutex> lock(this->notificationConfigMutex);
	return {
		this->notifyProvider,
		this->ntfyServer,
		this->ntfyTopic,
		this->ntfyToken,
		this->telegramBotToken,
		this->telegramChatId,
		title,
		message,
	};
}

bool BrewEngine::deliverNotification(const NotificationPayload &payload, string &result)
{
	if (payload.provider == "none")
	{
		result = "Notifications are disabled.";
		return false;
	}

	bool succeeded = true;
	string failures;
	const auto performRequest = [&failures, &succeeded](const string &url, const string &body,
		const string &title, const string &bearerToken, bool jsonBody) -> bool
	{
		esp_http_client_config_t config = {};
		config.url = url.c_str();
		config.method = HTTP_METHOD_POST;
		config.timeout_ms = 7000;
		config.crt_bundle_attach = esp_crt_bundle_attach;
		esp_http_client_handle_t client = esp_http_client_init(&config);
		if (client == nullptr)
		{
			failures += failures.empty() ? "" : "; ";
			failures += "Could not initialize HTTPS client.";
			succeeded = false;
			return false;
		}
		if (jsonBody)
		{
			esp_http_client_set_header(client, "Content-Type", "application/json");
		}
		if (!title.empty())
		{
			esp_http_client_set_header(client, "Title", title.c_str());
		}
		if (!bearerToken.empty())
		{
			const string authorization = "Bearer " + bearerToken;
			esp_http_client_set_header(client, "Authorization", authorization.c_str());
		}
		esp_http_client_set_post_field(client, body.c_str(), body.size());
		const esp_err_t err = esp_http_client_perform(client);
		const int statusCode = err == ESP_OK ? esp_http_client_get_status_code(client) : 0;
		esp_http_client_cleanup(client);
		if (err != ESP_OK || statusCode < 200 || statusCode >= 300)
		{
			failures += failures.empty() ? "" : "; ";
			failures += err != ESP_OK
				? string("HTTPS request failed: ") + esp_err_to_name(err)
				: string("Notification service returned HTTP ") + std::to_string(statusCode) + ".";
			succeeded = false;
			return false;
		}
		return true;
	};

	if (payload.provider == "ntfy" || payload.provider == "both")
	{
		if (payload.ntfyTopic.empty())
		{
			failures += failures.empty() ? "" : "; ";
			failures += "ntfy topic is required.";
			succeeded = false;
		}
		else
		{
			string server = payload.ntfyServer;
			while (server.size() > 8 && server.back() == '/')
			{
				server.pop_back();
			}
			const string url = server + "/" + payload.ntfyTopic;
			performRequest(url, payload.message, payload.title, payload.ntfyToken, false);
		}
	}
	if (payload.provider == "telegram" || payload.provider == "both")
	{
		if (payload.telegramBotToken.empty() || payload.telegramChatId.empty())
		{
			failures += failures.empty() ? "" : "; ";
			failures += "Telegram bot token and chat ID are required.";
			succeeded = false;
		}
		else
		{
			const string url = "https://api.telegram.org/bot" + payload.telegramBotToken + "/sendMessage";
			const string body = json{{"chat_id", payload.telegramChatId}, {"text", payload.message}}.dump();
			performRequest(url, body, "", "", true);
		}
	}
	if (succeeded)
	{
		result = "Notification sent successfully.";
		return true;
	}
	result = failures.empty() ? "Notification provider is invalid." : failures;
	return false;
}

void BrewEngine::sendNotificationTask(void *arg)
{
	std::unique_ptr<NotificationPayload> request(static_cast<NotificationPayload *>(arg));
	const NotificationPayload payload = *request;
	request.reset();
	string result;
	if (!deliverNotification(payload, result))
	{
		ESP_LOGE(TAG, "Outbound notification failed: %s", result.c_str());
	}
	vTaskDelete(NULL);
}

json BrewEngine::testNotification(const json &data)
{
	NotificationPayload payload = this->notificationPayload("ESP Brew Engine test", "Test push notification from ESP Brew Engine.");
	if (!data.is_null() && !data.is_object())
	{
		return {{"ok", false}, {"message", "Notification test settings must be a JSON object."}};
	}

	const auto overrideString = [&data](const char *key, string &setting) -> bool
	{
		if (!data.contains(key))
		{
			return true;
		}
		if (!data[key].is_string())
		{
			return false;
		}
		setting = data[key].get<string>();
		return true;
	};
	if (!overrideString("notifyProvider", payload.provider) ||
		!overrideString("ntfyServer", payload.ntfyServer) ||
		!overrideString("ntfyTopic", payload.ntfyTopic) ||
		!overrideString("ntfyToken", payload.ntfyToken) ||
		!overrideString("telegramBotToken", payload.telegramBotToken) ||
		!overrideString("telegramChatId", payload.telegramChatId))
	{
		return {{"ok", false}, {"message", "Notification credentials must be strings."}};
	}
	if (payload.provider != "none" && payload.provider != "ntfy" &&
		payload.provider != "telegram" && payload.provider != "both")
	{
		return {{"ok", false}, {"message", "Notification provider must be none, ntfy, telegram, or both."}};
	}
	if (payload.provider == "ntfy" || payload.provider == "both")
	{
		if (payload.ntfyServer.size() > 256 || payload.ntfyServer.rfind("https://", 0) != 0 ||
			payload.ntfyServer.find_first_of("\r\n \t?#@") != string::npos ||
			payload.ntfyTopic.empty() || payload.ntfyTopic.size() > 64 ||
			payload.ntfyTopic.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_-") != string::npos ||
			payload.ntfyToken.size() > 512 || payload.ntfyToken.find_first_of("\r\n") != string::npos)
		{
			return {{"ok", false}, {"message", "Check the ntfy HTTPS server, topic, and optional bearer token."}};
		}
	}
	if (payload.provider == "telegram" || payload.provider == "both")
	{
		if (payload.telegramBotToken.empty() || payload.telegramBotToken.size() > 256 ||
			payload.telegramBotToken.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789:_-") != string::npos ||
			payload.telegramChatId.empty() || payload.telegramChatId.size() > 64 ||
			payload.telegramChatId.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_-") != string::npos)
		{
			return {{"ok", false}, {"message", "Check the Telegram bot token and chat ID."}};
		}
	}
	string message;
	const bool ok = deliverNotification(payload, message);
	return {{"ok", ok}, {"message", message}};
}

void BrewEngine::pidAutoTuneLoop(void *arg)
{
	BrewEngine *instance = (BrewEngine *)arg;
	const bool tuningBoilProfile = instance->pidAutoTuneProfile == "boil";
	Heater *primaryHeater = nullptr;
	for (const auto &heater : instance->heaters)
	{
		if (heater->pinNr == GPIO_NUM_32 &&
			(tuningBoilProfile ? heater->useForBoil : heater->useForMash))
		{
			primaryHeater = heater;
			break;
		}
	}
	if (primaryHeater == nullptr)
	{
		instance->pidAutoTuneMessage = tuningBoilProfile
			? "SSR 1 is not configured for boil heating."
			: "SSR 1 is not configured for mash heating.";
		instance->pidAutoTuneActive = false;
		instance->pidAutoTuneComplete = false;
		vTaskDelete(NULL);
		return;
	}

	const auto startedAt = steady_clock::now();
	const float setpointC = instance->pidAutoTuneSetpointC;
	bool relayOn = toCelsius(instance->temperature, instance->temperatureScale) < setpointC;
	float peakC = std::numeric_limits<float>::lowest();
	float troughC = std::numeric_limits<float>::max();
	std::vector<float> peaks;
	std::vector<float> troughs;
	std::vector<steady_clock::time_point> upperCrossings;
	std::vector<steady_clock::time_point> lowerCrossings;
	instance->pidAutoTuneMessage = "Relay test is running.";

	while (instance->run && instance->pidAutoTuneActive && !instance->safetyTripLatched)
	{
		const float currentC = toCelsius(instance->temperature, instance->temperatureScale);
		if (!instance->controlProbesHealthy())
		{
			instance->pidAutoTuneMessage = "Auto-tune stopped: a control probe is unhealthy.";
			break;
		}

		const bool shouldTurnOff = relayOn && currentC >= setpointC + 0.25f;
		const bool shouldTurnOn = !relayOn && currentC <= setpointC - 0.25f;
		if (relayOn)
		{
			peakC = std::max(peakC, currentC);
		}
		else
		{
			troughC = std::min(troughC, currentC);
		}

		if (shouldTurnOff)
		{
			relayOn = false;
			peaks.push_back(peakC);
			upperCrossings.push_back(steady_clock::now());
			peakC = std::numeric_limits<float>::lowest();
		}
		else if (shouldTurnOn)
		{
			relayOn = true;
			troughs.push_back(troughC);
			lowerCrossings.push_back(steady_clock::now());
			troughC = std::numeric_limits<float>::max();
			instance->pidAutoTuneCycles = (uint8_t)std::min(peaks.size(), troughs.size());
		}

		const bool allowHeat = relayOn && !instance->probeDifferentialInterlock &&
			!instance->pumpRestInterlock && !instance->safetyTripLatched &&
			instance->pidAutoTuneActive;
		for (const auto &heater : instance->heaters)
		{
			const bool primary = heater == primaryHeater;
			heater->burn = primary && allowHeat;
			heater->burnTime = heater->burn ? 100 : 0;
			gpio_set_level(heater->pinNr, heater->burn ? instance->gpioHigh : instance->gpioLow);
		}

		if (instance->pidAutoTuneCycles >= 5)
		{
			break;
		}
		if (duration_cast<minutes>(steady_clock::now() - startedAt).count() >= 45)
		{
			instance->pidAutoTuneMessage = "Auto-tune stopped after 45 minutes without five stable cycles.";
			break;
		}
		vTaskDelay(pdMS_TO_TICKS(500));
	}

	for (const auto &heater : instance->heaters)
	{
		heater->burn = false;
		heater->burnTime = 0;
		gpio_set_level(heater->pinNr, instance->gpioLow);
	}
	instance->pidAutoTuneActive = false;
	if (instance->safetyTripLatched)
	{
		instance->pidAutoTuneComplete = false;
		instance->pidAutoTuneMessage = "Auto-tune stopped by a safety trip.";
		vTaskDelete(NULL);
		return;
	}

	if (peaks.size() >= 4 && troughs.size() >= 4)
	{
		const size_t samples = std::min(peaks.size(), troughs.size());
		float averagePeak = 0;
		float averageTrough = 0;
		for (size_t i = 0; i < samples; i++)
		{
			averagePeak += peaks[i];
			averageTrough += troughs[i];
		}
		averagePeak /= (float)samples;
		averageTrough /= (float)samples;
		const float amplitude = (averagePeak - averageTrough) / 2.0f;

		std::vector<double> periods;
		for (size_t i = 1; i < upperCrossings.size(); i++)
		{
			periods.push_back(duration<double>(upperCrossings[i] - upperCrossings[i - 1]).count());
		}
		if (amplitude > 0.05f && !periods.empty())
		{
			double ultimatePeriod = 0;
			for (double period : periods) ultimatePeriod += period;
			ultimatePeriod /= periods.size();
			const double ultimateGain = (4.0 * 50.0) / (3.14159265358979323846 * amplitude);
			const double kp = tuningBoilProfile
				? 0.7 * ultimateGain
				: ultimateGain / 2.2;
			const double ti = (tuningBoilProfile ? 0.4 : 2.2) * ultimatePeriod;
			const double td = (tuningBoilProfile ? 0.15 : 1.0 / 6.3) * ultimatePeriod;
			const double sampleSeconds = std::max<uint16_t>(1, instance->pidLoopTime);
			const double pidUnitsPerC = instance->temperatureScale == Fahrenheit ? 1.8 : 1.0;
			instance->pidAutoTuneKp = kp / pidUnitsPerC;
			instance->pidAutoTuneKi = kp * sampleSeconds / (ti * pidUnitsPerC);
			instance->pidAutoTuneKd = kp * td / (sampleSeconds * pidUnitsPerC);
			const auto validGain = [](double gain)
			{
				return std::isfinite(gain) && gain >= 0.1 && gain <= 6553.5;
			};
			instance->pidAutoTuneComplete = validGain(instance->pidAutoTuneKp) &&
				validGain(instance->pidAutoTuneKi) && validGain(instance->pidAutoTuneKd);
			instance->pidAutoTuneMessage = instance->pidAutoTuneComplete
				? "Auto-tune complete. Review and apply the suggested gains."
				: "Auto-tune gains are outside the controller's supported range.";
		}
		else
		{
			instance->pidAutoTuneComplete = false;
			instance->pidAutoTuneMessage = "Auto-tune oscillation was too small to calculate gains.";
		}
	}
	else if (instance->pidAutoTuneMessage.find("Auto-tune stopped") != 0)
	{
		instance->pidAutoTuneComplete = false;
		instance->pidAutoTuneMessage = "Auto-tune ended before four complete cycles.";
	}
	vTaskDelete(NULL);
}

void BrewEngine::safetyAlarmLoop(void *arg)
{
	BrewEngine *instance = (BrewEngine *)arg;

	while (instance->run)
	{
		if (!instance->safetyTripLatched || instance->buzzer_PIN <= GPIO_NUM_0)
		{
			if (instance->buzzer_PIN > GPIO_NUM_0)
			{
				gpio_set_level(instance->buzzer_PIN, instance->gpioLow);
			}
			vTaskDelay(pdMS_TO_TICKS(200));
			continue;
		}

		for (int pulse = 0; pulse < 2 && instance->safetyTripLatched; pulse++)
		{
			gpio_set_level(instance->buzzer_PIN, instance->gpioHigh);
			vTaskDelay(pdMS_TO_TICKS(150));
			gpio_set_level(instance->buzzer_PIN, instance->gpioLow);
			vTaskDelay(pdMS_TO_TICKS(150));
		}
		vTaskDelay(pdMS_TO_TICKS(500));
	}

	if (instance->buzzer_PIN > GPIO_NUM_0)
	{
		gpio_set_level(instance->buzzer_PIN, instance->gpioLow);
	}
	instance->safetyAlarmTaskHandle = NULL;
	vTaskDelete(NULL);
}

void BrewEngine::boilAdditionAlarmLoop(void *arg)
{
	BrewEngine *instance = (BrewEngine *)arg;

	while (instance->run)
	{
		if (!instance->boilAdditionAlertActive || instance->safetyTripLatched ||
			instance->buzzer_PIN <= GPIO_NUM_0)
		{
			vTaskDelay(pdMS_TO_TICKS(250));
			continue;
		}

		for (int chirp = 0; chirp < 3 && instance->boilAdditionAlertActive &&
			 !instance->safetyTripLatched; chirp++)
		{
			gpio_set_level(instance->buzzer_PIN, instance->gpioHigh);
			vTaskDelay(pdMS_TO_TICKS(120));
			gpio_set_level(instance->buzzer_PIN, instance->gpioLow);
			vTaskDelay(pdMS_TO_TICKS(120));
		}

		for (int tick = 0; tick < 37 && instance->boilAdditionAlertActive &&
			 !instance->safetyTripLatched; tick++)
		{
			vTaskDelay(pdMS_TO_TICKS(250));
		}
	}

	if (instance->buzzer_PIN > GPIO_NUM_0)
	{
		gpio_set_level(instance->buzzer_PIN, instance->gpioLow);
	}
	vTaskDelete(NULL);
}

string BrewEngine::processCommand(const string &payLoad)
{
	json jCommand = json::parse(payLoad);
	string command = jCommand["command"];
	json data = jCommand["data"];

	ESP_LOGD(TAG, "processCommand %s", command.c_str());

	json resultData = {};
	string message = "";
	bool success = true;

	if (command == "Data")
	{
		time_t lastLogDateTime = time(0);

		json jTempLog = json::array({});
		if (!this->tempLog.empty())
		{
			auto lastLog = this->tempLog.rend();
			lastLogDateTime = lastLog->first;

			// If we have a last date we only need to send the log increment
			if (!data["lastDate"].is_null() && data["lastDate"].is_number())
			{
				time_t lastClientDate = (time_t)data["lastDate"];
				ESP_LOGD(TAG, "lastClientDate %s", ctime(&lastClientDate));

				// most efficient seems to loop reverse and add until date is reached
				for (auto iter = this->tempLog.rbegin(); iter != this->tempLog.rend(); ++iter)
				{
					if (iter->first > lastClientDate)
					{
						json jTempLogItem;
						jTempLogItem["time"] = iter->first;
						jTempLogItem["temp"] = iter->second;
						jTempLog.push_back(jTempLogItem);
					}
					else
					{
						break;
					}
				}
			}
			else
			{
				for (auto iter = this->tempLog.rbegin(); iter != this->tempLog.rend(); ++iter)
				{
					json jTempLogItem;
					jTempLogItem["time"] = iter->first;
					jTempLogItem["temp"] = iter->second;
					jTempLog.push_back(jTempLogItem);
				}
			}
		}

		// currenttemps is an array of current temps, they are not necessarily all used for control
		json jCurrentTemps = json::array({});
		for (auto const &[key, val] : this->currentTemperatures)
		{
			json jCurrentTemp;
			jCurrentTemp["sensor"] = to_string(key);			   // js doesn't support unint64
			jCurrentTemp["temp"] = (double)((int)(val * 10)) / 10; // round float to 1 digit for display
			jCurrentTemps.push_back(jCurrentTemp);
		}

		json jHeaterOutputs = json::array({});
		uint32_t combinedWattage = 0;
		for (gpio_num_t pin : {GPIO_NUM_32, GPIO_NUM_33})
		{
			json heaterOutput = {
				{"pin", pin},
				{"name", pin == GPIO_NUM_32 ? "SSR 1" : "SSR 2"},
				{"duty", 0},
				{"on", false},
				{"wattage", 0},
				{"powerWattage", 0},
			};

			for (const auto &heater : this->heaters)
			{
				if (heater->pinNr != pin)
				{
					continue;
				}
				const bool outputInterlocked = this->schedulePaused || this->safetyTripLatched ||
					this->pumpRestInterlock || this->probeDifferentialInterlock ||
					!this->controlReadFresh() ||
					(this->levelSensorEnabled &&
						(!this->levelSensorDebounced || !this->levelSensorLiquidPresent));
				const bool heaterOn = heater->burn && !outputInterlocked;
				const uint8_t duty = !outputInterlocked
					? heater->burnTime
					: 0;
				const uint32_t averageWattage = ((uint32_t)heater->watt * duty) / 100;
				heaterOutput["duty"] = duty;
				heaterOutput["on"] = heaterOn;
				heaterOutput["wattage"] = heater->watt;
				heaterOutput["powerWattage"] = averageWattage;
				combinedWattage += averageWattage;
				break;
			}
			jHeaterOutputs.push_back(heaterOutput);
		}

		resultData = {
			{"temp", (double)((int)(this->temperature * 10)) / 10}, // round float to 1 digit for display
			{"temps", jCurrentTemps},
			{"targetTemp", (double)((int)(this->targetTemperature * 10)) / 10}, // round float to 1 digit for display,
			{"manualOverrideTargetTemp", nullptr},
			{"output", this->pidOutput},
			{"manualOverrideOutput", nullptr},
			{"status", this->statusText},
			{"stirStatus", this->stirStatusText},
			{"pumpConfigured", this->stir_PIN > GPIO_NUM_0},
			{"pumpOn", this->pumpIsOn.load()},
			{"pumpRestInterlock", this->pumpRestInterlock.load()},
			{"pumpMode", this->stepPumpOverride.load() ? "step" : "manual"},
			{"probeDifferentialInterlock", this->probeDifferentialInterlock.load()},
			{"probeDifferentialLimitC", this->probeDifferentialLimitC},
			{"levelSensorEnabled", this->levelSensorEnabled.load()},
			{"levelSensorDebounced", this->levelSensorDebounced.load()},
			{"levelSensorLiquidPresent", this->levelSensorLiquidPresent.load()},
			{"levelSensorActiveLow", this->levelSensorActiveLow},
			{"doughInPending", this->doughInPending.load()},
			{"delayedStartArmed", this->delayedStartArmed.load()},
			{"scheduledStartAt", this->delayedStartArmed.load()
				? (int64_t)duration_cast<seconds>(this->scheduledStartAt.time_since_epoch()).count()
				: 0},
			{"thermalRateCPerMinute", this->thermalRateCPerMinute.load()},
			{"lastLogDateTime", lastLogDateTime},
			{"tempLog", jTempLog},
			{"runningVersion", this->runningVersion},
			{"canAdvanceScheduleStep", this->canAdvanceScheduleStep()},
			{"inOverTime", this->inOverTime},
			{"boostStatus", this->boostStatus},
			{"heaterOutputs", jHeaterOutputs},
			{"combinedWattage", combinedWattage},
			{"boilMode", this->boilRun ||
				toCelsius(this->temperature, this->temperatureScale) >= this->boilTriggerC},
			{"boilPowerPercent", this->boilSteadyPowerPercent},
			{"boilPowerManualOverride", this->boilPowerManualOverride.load()},
			{"boilSecondElementEnabled", this->boilSecondElementEnabled.load()},
			{"safetyTrip", this->safetyTripLatched.load()},
			{"safetyTripReason", this->safetyTripReason},
			{"controlProbesHealthy", this->controlProbesHealthy()},
			{"boilAdditions", this->getBoilAdditionsJson()},
		};

		if (this->manualOverrideOutput.has_value())
		{
			resultData["manualOverrideOutput"] = this->manualOverrideOutput.value();
		}

		if (this->overrideTargetTemperature.has_value())
		{
			resultData["manualOverrideTargetTemp"] = this->overrideTargetTemperature.value();
		}
	}
	else if (command == "GetRunningSchedule")
	{
		json jRunningSchedule;
		jRunningSchedule["version"] = this->runningVersion;

		json jExecutionSteps = json::array({});
		for (auto const &[key, val] : this->executionSteps)
		{
			json jExecutionStep = val->to_json();
			jExecutionSteps.push_back(jExecutionStep);
		}
		jRunningSchedule["steps"] = jExecutionSteps;

		json jNotifications = json::array({});
		for (auto &notification : this->notifications)
		{
			json jNotification = notification->to_json();
			jNotifications.push_back(jNotification);
		}
		jRunningSchedule["notifications"] = jNotifications;

		resultData = jRunningSchedule;
	}
	else if (command == "SetTemp")
	{

		if (data["targetTemp"].is_null())
		{
			this->overrideTargetTemperature = std::nullopt;

			// when not in a program also direclty set targtetemp
			if (this->selectedMashScheduleName.empty() == true)
			{
				this->targetTemperature = 0;
			}
		}
		else if (data["targetTemp"].is_number())
		{

			this->overrideTargetTemperature = (float)data["targetTemp"];

			// when not in a program also direclty set targtetemp
			if (this->selectedMashScheduleName.empty() == true)
			{
				this->targetTemperature = this->overrideTargetTemperature.value();
			}
		}
		else
		{
			this->overrideTargetTemperature = std::nullopt;

			message = "Incorrect data, integer or float expected!";
			success = false;
		}
	}
	else if (command == "SetOverrideOutput")
	{
		if (data["output"].is_null())
		{
			this->manualOverrideOutput = std::nullopt;
		}
		else if (data["output"].is_number() &&
				 std::isfinite(data["output"].get<double>()) &&
				 data["output"].get<double>() >= 0 &&
				 data["output"].get<double>() <= 100)
		{
			this->manualOverrideOutput = (int)data["output"];
		}
		else
		{
			message = "Override output must be a number from 0 to 100.";
			success = false;
		}

		if (success)
		{
			// reset so effect is immediate
			this->resetPitTime = true;
		}
	}
	else if (command == "Start")
	{
		if (this->safetyTripLatched)
		{
			message = "Acknowledge the safety trip before starting.";
			success = false;
		}
		else if (!this->controlProbesHealthy() || !this->controlReadFresh())
		{
			message = "Heating is blocked until a control probe has a fresh valid reading.";
			success = false;
		}
		else if (this->levelSensorEnabled &&
			(!this->levelSensorDebounced || !this->levelSensorLiquidPresent))
		{
			message = "Heating is blocked until the liquid level sensor confirms liquid.";
			success = false;
		}
		else if (data["selectedMashSchedule"].is_null())
		{
			this->selectedMashScheduleName.clear();
		}
		else
		{
			this->selectedMashScheduleName = (string)data["selectedMashSchedule"];
		}
		if (success)
		{
			message = this->armScheduledStart(data);
			if (!message.empty())
			{
				success = false;
			}
		}
	}
	else if (command == "TogglePump")
	{
		if (this->stir_PIN <= GPIO_NUM_0)
		{
			message = "Pump relay is not configured.";
			success = false;
		}
		else
		{
			this->togglePump();
		}
	}
	else if (command == "ConfirmDoughIn")
	{
		if (!this->doughInPending)
		{
			message = "No dough-in confirmation is currently pending.";
			success = false;
		}
		else
		{
			this->confirmDoughIn();
			message = "Dough-in confirmed; the step timer will start.";
		}
	}
	else if (command == "StartStir")
	{
		this->startStir(data);
	}
	else if (command == "Stop")
	{
		this->stop();
	}
	else if (command == "StopStir")
	{
		this->stopStir();
	}
	else if (command == "TogglePause")
	{
		if (this->safetyTripLatched)
		{
			message = "Acknowledge the safety trip before resuming.";
			success = false;
		}
		else if (!this->controlRun || this->executionSteps.empty())
		{
			message = "No running schedule to pause or resume.";
			success = false;
		}
		else
		{
			this->togglePause();
		}
	}
	else if (command == "AcknowledgeSafetyTrip")
	{
		if (!this->safetyTripLatched)
		{
			message = "No safety trip is active.";
		}
		else if (!this->controlProbesHealthy())
		{
			message = "Acknowledge blocked: all selected control probes must be connected and valid.";
			success = false;
		}
		else if (this->levelSensorEnabled &&
			(!this->levelSensorDebounced || !this->levelSensorLiquidPresent))
		{
			message = "Acknowledge blocked: restore liquid and wait for the level sensor to stabilize.";
			success = false;
		}
		else
		{
			this->settingsManager->Write("safetyTrip", false);
			this->settingsManager->Write("safetyReason", (string)"");
			this->safetyTripReason.clear();
			this->safetyTripLatched = false;
			if (!this->controlRun)
			{
				this->statusText = "Idle";
			}
			message = "Safety trip acknowledged. Heating remains stopped; manually resume or start.";
		}
	}
	else if (command == "AcknowledgeBoilAddition")
	{
		if (!this->boilAdditionAlertActive.load())
		{
			message = "No boil addition alert is active.";
			success = false;
		}
		else
		{
			this->acknowledgeBoilAdditionAlerts();
			message = "Boil addition alert acknowledged.";
		}
	}
	else if (command == "SetBoilPowerPercent")
	{
		if (!data.contains("powerPercent") || !data["powerPercent"].is_number() ||
			!std::isfinite(data["powerPercent"].get<double>()) ||
			data["powerPercent"].get<double>() < 0 || data["powerPercent"].get<double>() > 100)
		{
			message = "Boil power must be a number from 0 to 100.";
			success = false;
		}
		else
		{
			this->boilSteadyPowerPercent = (uint8_t)lround(data["powerPercent"].get<double>());
			this->settingsManager->Write("steadyPct", this->boilSteadyPowerPercent);
		}
	}
	else if (command == "SetBoilPowerMode")
	{
		const bool boilMode = this->boilRun ||
			toCelsius(this->temperature, this->temperatureScale) >= this->boilTriggerC;
		if (this->safetyTripLatched)
		{
			message = "Acknowledge the safety trip before changing boil power mode.";
			success = false;
		}
		else if (!boilMode || !this->controlRun || this->schedulePaused ||
			!data.contains("manualOverride") || !data["manualOverride"].is_boolean())
		{
			message = "Boil power mode can only be changed during an active boil.";
			success = false;
		}
		else
		{
			this->boilPowerManualOverride = data["manualOverride"].get<bool>();
		}
	}
	else if (command == "SetBoilSecondElement")
	{
		const bool boilMode = this->boilRun ||
			toCelsius(this->temperature, this->temperatureScale) >= this->boilTriggerC;
		if (this->safetyTripLatched)
		{
			message = "Acknowledge the safety trip before enabling a heater.";
			success = false;
		}
		else if (!boilMode || !this->controlRun || this->schedulePaused ||
				 !data.contains("enabled") || !data["enabled"].is_boolean())
		{
			message = "The second element can only be toggled during an active boil.";
			success = false;
		}
		else
		{
			this->boilSecondElementEnabled = data["enabled"].get<bool>();
		}
	}
	else if (command == "AdvanceScheduleStep")
	{
		if (!this->advanceScheduleStep())
		{
			message = "No next schedule step is available.";
			success = false;
		}
	}
	else if (command == "GetMashSchedules")
	{

		json jSchedules = json::array({});

		for (auto const &[key, val] : this->mashSchedules)
		{
			json jSchedule = val->to_json();
			jSchedules.push_back(jSchedule);
		}

		resultData = jSchedules;
	}
	else if (command == "SaveMashSchedule")
	{
		this->setMashSchedule(data);

		this->saveMashSchedules();
	}
	else if (command == "SetMashSchedule") // used by import function to set but not save
	{
		this->setMashSchedule(data);
	}
	else if (command == "DeleteMashSchedule")
	{
		string deleteName = (string)data["name"];

		auto pos = this->mashSchedules.find(deleteName);

		if (pos == this->mashSchedules.end())
		{
			message = "Schedule with name: " + deleteName + " not found";
			success = false;
		}
		else
		{
			this->mashSchedules.erase(pos);
			this->saveMashSchedules();
		}
	}
	else if (command == "GetPIDSettings")
	{
		resultData = {
			{"kP", this->mashkP},
			{"kI", this->mashkI},
			{"kD", this->mashkD},
			{"boilkP", this->boilkP},
			{"boilkI", this->boilkI},
			{"boilkD", this->boilkD},
			{"mashPid", {{"kp", this->mashkP}, {"ki", this->mashkI}, {"kd", this->mashkD}}},
			{"boilPid", {{"kp", this->boilkP}, {"ki", this->boilkI}, {"kd", this->boilkD}}},
			{"pidLoopTime", this->pidLoopTime},
			{"stepInterval", this->stepInterval},
			{"boostModeUntil", this->boostModeUntil},
		};
	}
	else if (command == "GetPIDAutoTuneStatus")
	{
		resultData = {
			{"controlProbesHealthy", this->controlProbesHealthy()},
			{"controlIdle", !this->controlRun && !this->delayedStartArmed && !this->pidAutoTuneActive},
			{"pidAutoTuneActive", this->pidAutoTuneActive.load()},
			{"pidAutoTuneComplete", this->pidAutoTuneComplete.load()},
			{"pidAutoTuneCycles", this->pidAutoTuneCycles.load()},
			{"pidAutoTuneSetpointC", this->pidAutoTuneSetpointC},
			{"pidAutoTuneProfile", this->pidAutoTuneProfile},
			{"pidAutoTuneKp", this->pidAutoTuneKp},
			{"pidAutoTuneKi", this->pidAutoTuneKi},
			{"pidAutoTuneKd", this->pidAutoTuneKd},
			{"pidAutoTuneMessage", this->pidAutoTuneMessage},
		};
	}
	else if (command == "SavePIDSettings")
	{
		const bool hasNamedProfiles = data.contains("mashPid") && data["mashPid"].is_object() &&
			data.contains("boilPid") && data["boilPid"].is_object() &&
			data["mashPid"].contains("kp") && data["mashPid"].contains("ki") &&
			data["mashPid"].contains("kd") && data["boilPid"].contains("kp") &&
			data["boilPid"].contains("ki") && data["boilPid"].contains("kd") &&
			data["mashPid"]["kp"].is_number() && data["mashPid"]["ki"].is_number() &&
			data["mashPid"]["kd"].is_number() && data["boilPid"]["kp"].is_number() &&
			data["boilPid"]["ki"].is_number() && data["boilPid"]["kd"].is_number();
		const bool hasLegacyProfiles = data.contains("kP") && data.contains("kI") &&
			data.contains("kD") && data.contains("boilkP") && data.contains("boilkI") &&
			data.contains("boilkD") && data["kP"].is_number() && data["kI"].is_number() &&
			data["kD"].is_number() && data["boilkP"].is_number() &&
			data["boilkI"].is_number() && data["boilkD"].is_number();
		const bool hasControlSettings = data.contains("pidLoopTime") &&
			data["pidLoopTime"].is_number_integer() && data.contains("stepInterval") &&
			data["stepInterval"].is_number_integer() && data.contains("boostModeUntil") &&
			data["boostModeUntil"].is_number_integer();
		if ((!hasNamedProfiles && !hasLegacyProfiles) || !hasControlSettings)
		{
			message = (!hasNamedProfiles && !hasLegacyProfiles)
				? "Both Mash and Boil PID profiles are required."
				: "PID loop, step interval, and boost settings are required.";
			success = false;
		}
		else
		{
			const json mash = hasNamedProfiles ? data["mashPid"] : json{
				{"kp", data["kP"]}, {"ki", data["kI"]}, {"kd", data["kD"]}};
			const json boil = hasNamedProfiles ? data["boilPid"] : json{
				{"kp", data["boilkP"]}, {"ki", data["boilkI"]}, {"kd", data["boilkD"]}};
			const double values[] = {
				mash["kp"].get<double>(), mash["ki"].get<double>(), mash["kd"].get<double>(),
				boil["kp"].get<double>(), boil["ki"].get<double>(), boil["kd"].get<double>()};
			const bool validGains = std::all_of(values, values + 6,
				[](double gain) { return std::isfinite(gain) && gain >= 0 && gain <= 6553.5; });
			if (!validGains)
			{
				message = "PID gains must be finite values from 0 to 6553.5.";
				success = false;
			}
			else
			{
				this->mashkP = values[0];
				this->mashkI = values[1];
				this->mashkD = values[2];
				this->boilkP = values[3];
				this->boilkI = values[4];
				this->boilkD = values[5];
			}
		}
		if (success)
		{
			this->pidLoopTime = data["pidLoopTime"].get<uint16_t>();
			this->stepInterval = data["stepInterval"].get<uint16_t>();
			this->boostModeUntil = data["boostModeUntil"].get<uint8_t>();
			this->savePIDSettings();
		}
	}
	else if (command == "StartPIDAutoTune")
	{
		const std::string targetProfile = data.contains("targetProfile") &&
			data["targetProfile"].is_string()
			? data["targetProfile"].get<std::string>()
			: "mash";
		const double setpoint = data.contains("setpointC") && data["setpointC"].is_number()
			? data["setpointC"].get<double>()
			: (targetProfile == "boil" ? 96.0 : 65.0);
		if (this->controlRun || this->delayedStartArmed || this->pidAutoTuneActive)
		{
			message = "PID auto-tune is available only while the controller is idle.";
			success = false;
		}
		else if (this->safetyTripLatched || !this->controlProbesHealthy())
		{
			message = "PID auto-tune requires healthy control probes and no safety trip.";
			success = false;
		}
		else if (targetProfile != "mash" && targetProfile != "boil")
		{
			message = "Auto-tune profile must be mash or boil.";
			success = false;
		}
		else if (!std::isfinite(setpoint) ||
			(targetProfile == "mash" && (setpoint < 40.0 || setpoint > 90.0)) ||
			(targetProfile == "boil" && (setpoint < 85.0 || setpoint > 105.0)))
		{
			message = targetProfile == "boil"
				? "Boil auto-tune setpoint must be between 85 and 105 °C."
				: "Mash auto-tune setpoint must be between 40 and 90 °C.";
			success = false;
		}
		else
		{
			this->pidAutoTuneProfile = targetProfile;
			this->pidAutoTuneSetpointC = (float)setpoint;
			this->pidAutoTuneCycles = 0;
			this->pidAutoTuneComplete = false;
			this->pidAutoTuneMessage = "Preparing relay test.";
			this->pidAutoTuneActive = true;
			if (xTaskCreate(&BrewEngine::pidAutoTuneLoop, "pid_auto_tune", 6144, this, 5, NULL) != pdPASS)
			{
				this->pidAutoTuneActive = false;
				message = "Could not start PID auto-tune.";
				success = false;
			}
		}
	}
	else if (command == "CancelPIDAutoTune")
	{
		this->pidAutoTuneActive = false;
		this->pidAutoTuneComplete = false;
		this->pidAutoTuneMessage = "PID auto-tune cancelled.";
		for (const auto &heater : this->heaters)
		{
			heater->burn = false;
			heater->burnTime = 0;
			gpio_set_level(heater->pinNr, this->gpioLow);
		}
	}
	else if (command == "ApplyPIDAutoTune")
	{
		if (this->pidAutoTuneActive || !this->pidAutoTuneComplete ||
			this->pidAutoTuneKp <= 0 || this->pidAutoTuneKi <= 0 || this->pidAutoTuneKd <= 0 ||
			(data.contains("targetProfile") && (!data["targetProfile"].is_string() ||
				data["targetProfile"].get<std::string>() != this->pidAutoTuneProfile)))
		{
			message = "No completed, valid auto-tune result is available for the selected profile.";
			success = false;
		}
		else
		{
			if (this->pidAutoTuneProfile == "boil")
			{
				this->boilkP = this->pidAutoTuneKp;
				this->boilkI = this->pidAutoTuneKi;
				this->boilkD = this->pidAutoTuneKd;
			}
			else
			{
				this->mashkP = this->pidAutoTuneKp;
				this->mashkI = this->pidAutoTuneKi;
				this->mashkD = this->pidAutoTuneKd;
			}
			this->savePIDSettings();
			this->pidAutoTuneComplete = false;
			this->pidAutoTuneMessage = this->pidAutoTuneProfile == "boil"
				? "Suggested gains saved and applied to the boil PID."
				: "Suggested gains saved and applied to the mash PID.";
		}
	}
	else if (command == "GetTempSettings")
	{
		// Convert sensors to json
		json jSensors = json::array({});

		for (auto const &[key, val] : this->sensors)
		{
			json jSensor = val->to_json();
			jSensors.push_back(jSensor);
		}

		resultData = jSensors;
	}
	else if (command == "SaveTempSettings")
	{
		this->saveTempSensorSettings(data);
	}
	else if (command == "DetectTempSensors")
	{
		this->detectOnewireTemperatureSensors();
	}
	else if (command == "GetHeaterSettings")
	{
		// Convert heaters to json
		json jHeaters = json::array({});

		for (auto const &heater : this->heaters)
		{
			json jHeater = heater->to_json();
			jHeaters.push_back(jHeater);
		}

		resultData = jHeaters;
	}
	else if (command == "SaveHeaterSettings")
	{
		if (this->controlRun)
		{
			message = "You cannot save heater settings while running!";
			success = false;
		}
		else
		{
			this->saveHeaterSettings(data);
		}
	}
	else if (command == "GetWifiSettings")
	{
		// get data from wifi-connect
		if (this->GetWifiSettingsJson)
		{
			resultData = this->GetWifiSettingsJson();
		}
	}
	else if (command == "SaveWifiSettings")
	{
		// save via wifi-connect
		if (this->SaveWifiSettingsJson)
		{
			this->SaveWifiSettingsJson(data);
		}
		message = "Please restart device for changes to have effect!";
	}
	else if (command == "ScanWifi")
	{
		// scans for networks
		if (this->ScanWifiJson)
		{
			resultData = this->ScanWifiJson();
		}
	}
	else if (command == "GetSystemSettings")
	{
		resultData = {
			{"onewirePin", this->oneWire_PIN},
			{"displaySclPin", this->displayScl_PIN},
			{"displaySdaPin", this->displaySda_PIN},
			{"displayAddress", this->displayAddress},
			{"stirPin", this->stir_PIN},
			{"stirButtonPin", this->stirButton_PIN},
			{"scheduleButtonPin", this->scheduleButton_PIN},
			{"nextScheduleButtonPin", this->nextScheduleButton_PIN},
			{"advanceStepButtonPin", this->advanceStepButton_PIN},
			{"buzzerPin", this->buzzer_PIN},
			{"buzzerTime", this->buzzerTime},
			{"invertOutputs", this->invertOutputs},
			{"mqttUri", this->mqttUri},
			{"temperatureScale", this->temperatureScale},
			{"rampThresholdC", this->rampThresholdC},
			{"boilTriggerC", this->boilTriggerC},
			{"boilSoftStartPowerPercent", this->boilSoftStartPowerPercent},
			{"boilSoftStartDurationMin", this->boilSoftStartDurationMin},
			{"boilSteadyPowerPercent", this->boilSteadyPowerPercent},
			{"sensorFaultTimeoutSec", this->sensorFaultTimeoutSec},
			{"probeMinC", (int)this->probeMinC},
			{"probeMaxC", (int)this->probeMaxC},
			{"dryRunDutyThresholdPercent", this->dryRunDutyThresholdPercent},
			{"dryRunActiveTimeSec", this->dryRunActiveTimeSec},
			{"dryRunDualRiseCPerMin", this->dryRunDualRiseCPerMin},
			{"dryRunSingleRiseCPerMin", this->dryRunSingleRiseCPerMin},
			{"dryRunNoRiseMinC", this->dryRunNoRiseMinC},
			{"dryRunNoRiseTimeSec", this->dryRunNoRiseTimeSec},
			{"dryRunNoRiseMaxTempC", this->dryRunNoRiseMaxTempC},
			{"probeDifferentialLimitC", this->probeDifferentialLimitC},
			{"batchVolumeLitres", this->batchVolumeLitres},
			{"timezone", this->timezone},
			{"levelSensorPin", this->levelSensorConfiguredPin},
			{"levelSensorActiveLow", this->levelSensorConfiguredActiveLow},
		};
		{
			std::lock_guard<std::mutex> lock(this->brewfatherConfigMutex);
			resultData["brewfatherUserId"] = this->brewfatherUserId;
			resultData["brewfatherApiKey"] = this->brewfatherApiKey;
		}
		const auto notificationSettings = this->notificationPayload("", "");
		resultData["notifyProvider"] = notificationSettings.provider;
		resultData["ntfyServer"] = notificationSettings.ntfyServer;
		resultData["ntfyTopic"] = notificationSettings.ntfyTopic;
		resultData["ntfyToken"] = notificationSettings.ntfyToken;
		resultData["telegramBotToken"] = notificationSettings.telegramBotToken;
		resultData["telegramChatId"] = notificationSettings.telegramChatId;
		{
			std::lock_guard<std::mutex> lock(this->notificationConfigMutex);
			resultData["notifyStrikeReady"] = this->notifyStrikeReady;
			resultData["notifyHopAlert"] = this->notifyHopAlert;
			resultData["notifyStepComplete"] = this->notifyStepComplete;
			resultData["notifyBrewComplete"] = this->notifyBrewComplete;
			resultData["notifySafetyTrip"] = this->notifySafetyTrip;
		}
	}
	else if (command == "SaveSystemSettings")
	{
		message = this->saveSystemSettingsJson(data);
		if (message.empty())
		{
			message = "Please restart device for changes to have effect!";
		}
		else
		{
			success = false;
		}
	}
	else if (command == "Reboot")
	{
		xTaskCreate(&this->reboot, "reboot_task", 1024, this, 5, NULL);
	}
	else if (command == "FactoryReset")
	{
		this->settingsManager->FactoryReset();
		message = "Device will restart shortly, reconnect to factory wifi settings to continue!";
		xTaskCreate(&this->reboot, "reboot_task", 1024, this, 5, NULL);
	}
	else if (command == "BootIntoRecovery")
	{
		message = this->bootIntoRecovery();

		if (message.find("Error") != std::string::npos)
		{
			success = false;
		}
		else
		{
			xTaskCreate(&this->reboot, "reboot_task", 1024, this, 5, NULL);
		}
	}

	json jResultPayload;
	jResultPayload["data"] = resultData;
	jResultPayload["success"] = success;

	if (message != "")
	{
		jResultPayload["message"] = message;
	}

	string resultPayload = jResultPayload.dump();

	return resultPayload;
}

httpd_handle_t BrewEngine::startWebserver(void)
{

	httpd_uri_t indexUri;
	indexUri.uri = "/";
	indexUri.method = HTTP_GET;
	indexUri.handler = this->indexGetHandler;

	httpd_uri_t logoUri;
	logoUri.uri = "/logo.svg";
	logoUri.method = HTTP_GET;
	logoUri.handler = this->logoGetHandler;

	httpd_uri_t manifestUri;
	manifestUri.uri = "/manifest.json";
	manifestUri.method = HTTP_GET;
	manifestUri.handler = this->manifestGetHandler;

	httpd_uri_t postUri;
	postUri.uri = "/api";
	postUri.method = HTTP_POST;
	postUri.handler = this->apiPostHandler;

	httpd_uri_t notificationTestUri = {};
	notificationTestUri.uri = "/api/notifications/test";
	notificationTestUri.method = HTTP_POST;
	notificationTestUri.handler = this->notificationTestHandler;

	httpd_uri_t optionsUri;
	optionsUri.uri = "/api";
	optionsUri.method = HTTP_OPTIONS;
	optionsUri.handler = this->apiOptionsHandler;

	httpd_uri_t notificationTestOptionsUri = {};
	notificationTestOptionsUri.uri = "/api/notifications/test";
	notificationTestOptionsUri.method = HTTP_OPTIONS;
	notificationTestOptionsUri.handler = this->notificationTestOptionsHandler;

	httpd_uri_t brewfatherListUri = {};
	brewfatherListUri.uri = "/api/brewfather/batches";
	brewfatherListUri.method = HTTP_GET;
	brewfatherListUri.handler = this->brewfatherGetHandler;

	httpd_uri_t brewfatherBatchUri = {};
	brewfatherBatchUri.uri = "/api/brewfather/batches/*";
	brewfatherBatchUri.method = HTTP_GET;
	brewfatherBatchUri.handler = this->brewfatherGetHandler;

	httpd_uri_t brewfatherListOptionsUri = {};
	brewfatherListOptionsUri.uri = "/api/brewfather/batches";
	brewfatherListOptionsUri.method = HTTP_OPTIONS;
	brewfatherListOptionsUri.handler = this->brewfatherOptionsHandler;

	httpd_uri_t brewfatherBatchOptionsUri = {};
	brewfatherBatchOptionsUri.uri = "/api/brewfather/batches/*";
	brewfatherBatchOptionsUri.method = HTTP_OPTIONS;
	brewfatherBatchOptionsUri.handler = this->brewfatherOptionsHandler;

	httpd_uri_t otherUri;
	otherUri.uri = "/*";
	otherUri.method = HTTP_GET;
	otherUri.handler = this->otherGetHandler;

	httpd_handle_t server = NULL;
	httpd_config_t config = HTTPD_DEFAULT_CONFIG();
	// whiout this the esp crashed whitout a proper warning
	config.stack_size = 20480;
	config.max_uri_handlers = 16;
	config.uri_match_fn = httpd_uri_match_wildcard;

	// Start the httpd server
	ESP_LOGI(TAG, "Starting server on port: '%d'", config.server_port);
	if (httpd_start(&server, &config) == ESP_OK)
	{
		// Set URI handlers
		httpd_register_uri_handler(server, &indexUri);
		httpd_register_uri_handler(server, &logoUri);
		httpd_register_uri_handler(server, &manifestUri);
		httpd_register_uri_handler(server, &postUri);
		httpd_register_uri_handler(server, &optionsUri);
		httpd_register_uri_handler(server, &notificationTestUri);
		httpd_register_uri_handler(server, &notificationTestOptionsUri);
		httpd_register_uri_handler(server, &brewfatherListUri);
		httpd_register_uri_handler(server, &brewfatherBatchUri);
		httpd_register_uri_handler(server, &brewfatherListOptionsUri);
		httpd_register_uri_handler(server, &brewfatherBatchOptionsUri);
		httpd_register_uri_handler(server, &otherUri);
		return server;
	}

	ESP_LOGI(TAG, "Error starting server!");
	return NULL;
}

esp_err_t BrewEngine::brewfatherOptionsHandler(httpd_req_t *req)
{
	httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");
	httpd_resp_set_hdr(req, "Access-Control-Allow-Methods", "GET, OPTIONS");
	httpd_resp_set_hdr(req, "Access-Control-Allow-Headers", "Content-Type");
	httpd_resp_send(req, NULL, 0);
	return ESP_OK;
}

esp_err_t BrewEngine::brewfatherGetHandler(httpd_req_t *req)
{
	httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");
	httpd_resp_set_type(req, "application/json");

	string userId;
	string apiKey;
	{
		std::lock_guard<std::mutex> lock(mainInstance->brewfatherConfigMutex);
		userId = mainInstance->brewfatherUserId;
		apiKey = mainInstance->brewfatherApiKey;
	}
	if (userId.empty() || apiKey.empty())
	{
		httpd_resp_set_status(req, "400 Bad Request");
		httpd_resp_sendstr(req, R"({"error":"Configure the Brewfather User ID and API Key in System Settings."})");
		return ESP_OK;
	}

	const string uri(req->uri);
	const string basePath = "/api/brewfather/batches";
	string remoteUrl;
	if (uri.compare(0, basePath.size(), basePath) != 0)
	{
		httpd_resp_set_status(req, "404 Not Found");
		httpd_resp_sendstr(req, R"({"error":"Unknown Brewfather endpoint."})");
		return ESP_OK;
	}

	const size_t pathEnd = uri.find('?');
	const string path = uri.substr(0, pathEnd);
	if (path == basePath)
	{
		string status = "Planning";
		char query[64] = {};
		if (httpd_req_get_url_query_str(req, query, sizeof(query)) == ESP_OK)
		{
			char requestedStatus[24] = {};
			if (httpd_query_key_value(query, "status", requestedStatus, sizeof(requestedStatus)) == ESP_OK)
			{
				status = requestedStatus;
			}
		}
		if (status != "Planning" && status != "Brewing")
		{
			httpd_resp_set_status(req, "400 Bad Request");
			httpd_resp_sendstr(req, R"({"error":"Status must be Planning or Brewing."})");
			return ESP_OK;
		}
		remoteUrl = "https://api.brewfather.app/v2/batches?status=" + status + "&limit=20";
	}
	else
	{
		if (path.compare(0, basePath.size() + 1, basePath + "/") != 0)
		{
			httpd_resp_set_status(req, "404 Not Found");
			httpd_resp_sendstr(req, R"({"error":"Unknown Brewfather endpoint."})");
			return ESP_OK;
		}
		const string batchId = path.substr(basePath.size() + 1);
		if (batchId.empty() || batchId.size() > 80 ||
			batchId.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_-") != string::npos)
		{
			httpd_resp_set_status(req, "400 Bad Request");
			httpd_resp_sendstr(req, R"({"error":"Invalid Brewfather batch ID."})");
			return ESP_OK;
		}
		remoteUrl = "https://api.brewfather.app/v2/batches/" + batchId;
	}

	esp_http_client_config_t clientConfig = {};
	clientConfig.url = remoteUrl.c_str();
	clientConfig.crt_bundle_attach = esp_crt_bundle_attach;
	clientConfig.timeout_ms = 20000;
	esp_http_client_handle_t client = esp_http_client_init(&clientConfig);
	if (client == NULL)
	{
		httpd_resp_set_status(req, "502 Bad Gateway");
		httpd_resp_sendstr(req, R"({"error":"Could not initialize the Brewfather HTTPS client."})");
		return ESP_OK;
	}

	const string credentials = userId + ":" + apiKey;
	unsigned char encodedCredentials[520] = {};
	size_t encodedLength = 0;
	const int encodeError = mbedtls_base64_encode(
		encodedCredentials,
		sizeof(encodedCredentials) - 1,
		&encodedLength,
		(const unsigned char *)credentials.data(),
		credentials.size());
	if (encodeError != 0)
	{
		esp_http_client_cleanup(client);
		httpd_resp_set_status(req, "500 Internal Server Error");
		httpd_resp_sendstr(req, R"({"error":"Could not prepare Brewfather authentication."})");
		return ESP_OK;
	}
	const string authorization = "Basic " + string((const char *)encodedCredentials, encodedLength);
	const esp_err_t headerError = esp_http_client_set_header(client, "Authorization", authorization.c_str());
	if (headerError != ESP_OK)
	{
		esp_http_client_cleanup(client);
		httpd_resp_set_status(req, "500 Internal Server Error");
		httpd_resp_sendstr(req, R"({"error":"Could not set Brewfather authentication header."})");
		return ESP_OK;
	}

	esp_err_t error = esp_http_client_open(client, 0);
	if (error != ESP_OK)
	{
		ESP_LOGE(TAG, "Could not open Brewfather HTTPS request: %s", esp_err_to_name(error));
		esp_http_client_cleanup(client);
		httpd_resp_set_status(req, "502 Bad Gateway");
		httpd_resp_sendstr(req, R"({"error":"Could not connect to the Brewfather API."})");
		return ESP_OK;
	}
	if (error == ESP_OK)
	{
		const int64_t responseLength = esp_http_client_fetch_headers(client);
		const int statusCode = esp_http_client_get_status_code(client);
		if (responseLength < 0 && statusCode == 0)
		{
			httpd_resp_set_status(req, "502 Bad Gateway");
			httpd_resp_sendstr(req, R"({"error":"Could not read the Brewfather API response headers."})");
			esp_http_client_close(client);
			esp_http_client_cleanup(client);
			return ESP_OK;
		}
		else if (statusCode < 200 || statusCode >= 300)
		{
			httpd_resp_set_status(req, statusCode == 401 || statusCode == 403
				? "502 Bad Gateway"
				: statusCode == 429 ? "503 Service Unavailable" : "502 Bad Gateway");
			httpd_resp_sendstr(req, statusCode == 401 || statusCode == 403
				? R"({"error":"Brewfather rejected the credentials or batches.read API scope."})"
				: statusCode == 429
					? R"({"error":"Brewfather API rate limit reached. Try again later."})"
					: R"({"error":"Brewfather API request failed."})");
			esp_http_client_close(client);
			esp_http_client_cleanup(client);
			return ESP_OK;
		}

		if (error == ESP_OK)
		{
			char buffer[1024];
			int bytesRead = 0;
			while ((bytesRead = esp_http_client_read(client, buffer, sizeof(buffer))) > 0)
			{
				if (httpd_resp_send_chunk(req, buffer, bytesRead) != ESP_OK)
				{
					error = ESP_FAIL;
					break;
				}
			}
			if (bytesRead < 0 || !esp_http_client_is_complete_data_received(client))
			{
				error = ESP_FAIL;
			}
			if (error == ESP_OK)
			{
				error = httpd_resp_send_chunk(req, NULL, 0);
			}
		}
	}
	esp_http_client_close(client);
	esp_http_client_cleanup(client);
	if (error != ESP_OK)
	{
		ESP_LOGE(TAG, "Brewfather proxy request failed: %s", esp_err_to_name(error));
		return ESP_FAIL;
	}
	return ESP_OK;
}

void BrewEngine::logRemote(const string &message)
{
	if (this->mqttEnabled)
	{
		string iso_datetime = this->to_iso_8601(std::chrono::system_clock::now());
		json jPayload;
		jPayload["time"] = iso_datetime;
		jPayload["level"] = "Debug";
		jPayload["message"] = message;
		string payload = jPayload.dump();

		esp_mqtt_client_publish(this->mqttClient, this->mqttTopicLog.c_str(), payload.c_str(), 0, 1, 1);
	}
}

void BrewEngine::stopWebserver(httpd_handle_t server)
{
	// Stop the httpd server
	httpd_stop(server);
}

esp_err_t BrewEngine::indexGetHandler(httpd_req_t *req)
{
	// ESP_LOGI(TAG, "index_get_handler");
	extern const unsigned char index_html_start[] asm("_binary_index_html_gz_start");
	extern const unsigned char index_html_end[] asm("_binary_index_html_gz_end");
	const size_t index_html_size = (index_html_end - index_html_start);
	httpd_resp_set_type(req, "text/html");
	httpd_resp_set_hdr(req, "Content-Encoding", "gzip");
	httpd_resp_send(req, (const char *)index_html_start, index_html_size);

	return ESP_OK;
}

esp_err_t BrewEngine::logoGetHandler(httpd_req_t *req)
{
	extern const unsigned char logo_svg_file_start[] asm("_binary_logo_svg_gz_start");
	extern const unsigned char logo_svg_file_end[] asm("_binary_logo_svg_gz_end");
	const size_t logo_svg_file_size = (logo_svg_file_end - logo_svg_file_start);
	httpd_resp_set_type(req, "image/svg+xml");
	httpd_resp_set_hdr(req, "Content-Encoding", "gzip");
	httpd_resp_send(req, (const char *)logo_svg_file_start, logo_svg_file_size);

	return ESP_OK;
}

esp_err_t BrewEngine::manifestGetHandler(httpd_req_t *req)
{
	extern const unsigned char manifest_json_file_start[] asm("_binary_manifest_json_start");
	extern const unsigned char manifest_json_file_end[] asm("_binary_manifest_json_end");
	const size_t manifest_json_file_size = (manifest_json_file_end - manifest_json_file_start);
	httpd_resp_set_type(req, "application/json");
	httpd_resp_send(req, (const char *)manifest_json_file_start, manifest_json_file_size);

	return ESP_OK;
}

esp_err_t BrewEngine::otherGetHandler(httpd_req_t *req)
{
	httpd_resp_set_status(req, "307 Temporary Redirect");
	httpd_resp_set_hdr(req, "Location", "/");
	httpd_resp_send(req, "<html><body>Wrong</body></html>", 0); // Response body can be empty

	return ESP_OK;
}

esp_err_t BrewEngine::apiPostHandler(httpd_req_t *req)
{
	string stringBuffer;
	char buf[256];
	uint32_t ret;
	uint32_t remaining = req->content_len;

	while (remaining > 0)
	{
		// Read the data
		int nBytes = (std::min<uint32_t>)(remaining, sizeof(buf));

		if ((ret = httpd_req_recv(req, buf, nBytes)) <= 0)
		{
			if (ret == HTTPD_SOCK_ERR_TIMEOUT)
			{
				// Timeout, just continue
				continue;
			}

			return ESP_FAIL;
		}

		size_t bytes_read = ret;

		remaining -= bytes_read;

		// append to buffer
		stringBuffer.append((char *)buf, bytes_read);
	}

	string commandResult = mainInstance->processCommand(stringBuffer);

	const char *returnBuf = commandResult.c_str();
	httpd_resp_set_type(req, "text/plain");
	httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");
	httpd_resp_sendstr(req, returnBuf);

	return ESP_OK;
}

esp_err_t BrewEngine::notificationTestHandler(httpd_req_t *req)
{
	httpd_resp_set_type(req, "application/json");
	httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");
	if (req->content_len > 4096)
	{
		httpd_resp_set_status(req, "400 Bad Request");
		httpd_resp_sendstr(req, R"({"ok":false,"message":"Request body must not exceed 4096 bytes."})");
		return ESP_OK;
	}

	string body;
	body.reserve(req->content_len);
	char buffer[512];
	size_t remaining = req->content_len;
	while (remaining > 0)
	{
		const size_t chunk = std::min(remaining, sizeof(buffer));
		const int received = httpd_req_recv(req, buffer, chunk);
		if (received <= 0)
		{
			if (received == HTTPD_SOCK_ERR_TIMEOUT)
			{
				continue;
			}
			return ESP_FAIL;
		}
		body.append(buffer, received);
		remaining -= (size_t)received;
	}

	json result;
	try
	{
		result = mainInstance->testNotification(body.empty() ? json::object() : json::parse(body));
	}
	catch (const json::exception &error)
	{
		result = {{"ok", false}, {"message", string("Invalid JSON request: ") + error.what()}};
		httpd_resp_set_status(req, "400 Bad Request");
	}
	httpd_resp_sendstr(req, result.dump().c_str());
	return ESP_OK;
}

// needed for cors
esp_err_t BrewEngine::apiOptionsHandler(httpd_req_t *req)
{
	string commandResult = "";
	const char *returnBuf = commandResult.c_str();

	httpd_resp_set_type(req, "text/plain");
	httpd_resp_set_hdr(req, "Access-Control-Max-Age", "1728000");
	httpd_resp_set_hdr(req, "Access-Control-Allow-Methods", "GET, POST, PUT, DELETE, PATCH, OPTIONS");
	httpd_resp_set_hdr(req, "Access-Control-Allow-Headers", "Authorization,Content-Type,Accept,Origin,User-Agent,DNT,Cache-Control,X-Mx-ReqToken,Keep-Alive,X-Requested-With,If-Modified-Since");
	httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");
	httpd_resp_set_status(req, "204");
	httpd_resp_sendstr(req, returnBuf);

	return ESP_OK;
}

esp_err_t BrewEngine::notificationTestOptionsHandler(httpd_req_t *req)
{
	httpd_resp_set_type(req, "application/json");
	httpd_resp_set_hdr(req, "Access-Control-Max-Age", "1728000");
	httpd_resp_set_hdr(req, "Access-Control-Allow-Methods", "POST, OPTIONS");
	httpd_resp_set_hdr(req, "Access-Control-Allow-Headers", "Content-Type,Accept,Origin");
	httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");
	httpd_resp_set_status(req, "204");
	httpd_resp_send(req, NULL, 0);
	return ESP_OK;
}

string BrewEngine::to_iso_8601(std::chrono::time_point<std::chrono::system_clock> t)
{

	// convert to time_t which will represent the number of
	// seconds since the UNIX epoch, UTC 00:00:00 Thursday, 1st. January 1970
	auto epoch_seconds = std::chrono::system_clock::to_time_t(t);

	// Format this as date time to seconds resolution
	// e.g. 2016-08-30T08:18:51
	std::stringstream stream;
	stream << std::put_time(gmtime(&epoch_seconds), "%FT%T");

	// If we now convert back to a time_point we will get the time truncated
	// to whole seconds
	auto truncated = std::chrono::system_clock::from_time_t(epoch_seconds);

	// Now we subtract this seconds count from the original time to
	// get the number of extra microseconds..
	auto delta_us = std::chrono::duration_cast<std::chrono::microseconds>(t - truncated).count();

	// And append this to the output stream as fractional seconds
	// e.g. 2016-08-30T08:18:51.867479
	stream << "." << std::fixed << std::setw(6) << std::setfill('0') << delta_us;

	return stream.str();
}
