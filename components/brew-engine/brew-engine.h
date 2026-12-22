/*
 * esp-brew-engine
 * Copyright (C) Dekien Jeroen 2024
 *
 */
#ifndef MAIN_BrewEngine_H_
#define MAIN_BrewEngine_H_

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/event_groups.h"

#include "esp_log.h"
#include <esp_http_server.h>
#include "esp_ota_ops.h"
#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "esp_lcd_io_i2c.h"
#include "esp_lcd_panel_io.h"

#include <atomic>
#include <cstdint>
#include <iostream>
#include <string>
#include <sstream>
#include <functional> //function pass
#include <chrono>
#include <deque>
#include <iomanip>
#include <ranges>
#include <map>
#include <mutex>
#include <utility>
#include <vector>

#include "onewire_bus.h"
#include "ds18b20.h"

#include "mqtt_client.h"

#include "pidController.hpp"

#include "heater.h"

#include "mash-schedule.h"
#include "execution-step.h"
#include "temperature-sensor.h"
#include "notification.h"

#include "settings-manager.h"

#include "nlohmann_json.hpp"

#define ONEWIRE_MAX_DS18B20 10

enum TemperatureScale
{
    Celsius = 0,
    Fahrenheit = 1
};

enum BoostStatus
{
    Off = 0,
    Boost = 1,
    Rest = 2
};

using namespace std;
using namespace std::chrono;
using std::cout;
using std::endl;
using json = nlohmann::json;

class BrewEngine
{
private:
    static void readLoop(void *arg);
    static void pidLoop(void *arg);
    static void outputLoop(void *arg);
    static void controlLoop(void *arg);
    static void stirLoop(void *arg);
    static void displayLoop(void *arg);
    static void buttonLoop(void *arg);
    static void reboot(void *arg);
    static void factoryReset(void *arg);
    static void buzzer(void *arg);
    static void chirp(void *arg);
    static void safetyAlarmLoop(void *arg);
    static void boilAdditionAlarmLoop(void *arg);
    static void scheduledStartLoop(void *arg);
    static void pidAutoTuneLoop(void *arg);
    static void sendNotificationTask(void *arg);
    static esp_err_t notificationTestHandler(httpd_req_t *req);
    static esp_err_t brewfatherGetHandler(httpd_req_t *req);

    struct NotificationPayload
    {
        string provider;
        string ntfyServer;
        string ntfyTopic;
        string ntfyToken;
        string telegramBotToken;
        string telegramChatId;
        string title;
        string message;
    };
    enum class NotificationEvent
    {
        StrikeReady,
        HopAlert,
        StepComplete,
        BrewComplete,
        SafetyTrip
    };

    void readTempSensorSettings();
    void detectOnewireTemperatureSensors();
    esp_err_t initOneWire();
    void initMqtt();
    void initHeaters();
    void initDisplay();
    void initButtons();
    esp_err_t displayWriteByte(uint8_t value, bool data);
    esp_err_t displayWriteLine(uint8_t row, const char *text);
    void readSystemSettings();
    void updateLevelSensor();
    void queueNotification(const string &title, const string &message, NotificationEvent event);
    NotificationPayload notificationPayload(const string &title, const string &message) const;
    static bool deliverNotification(const NotificationPayload &payload, string &result);
    json testNotification(const json &data);
    void readSettings();
    void saveMashSchedules();
    void setMashSchedule(const json &jSchedule);
    void savePIDSettings();
    string saveSystemSettingsJson(const json &config);
    void tripSafety(const string &reason);
    bool controlProbesHealthy() const;
    bool controlReadFresh() const;
    void monitorSafety();
    void updateHeaterDuty(int outputPercent);
    void addDefaultMash();
    void start();
    void togglePause();
    bool canAdvanceScheduleStep() const;
    bool advanceScheduleStep();
    void togglePump();
    string armScheduledStart(const json &data);
    void loadSchedule();
    void recalculateScheduleAfterOverTime();
    void updateBoilAdditionAlerts(uint16_t scheduleStepIndex, bool isBoil, system_clock::time_point now);
    void acknowledgeBoilAdditionAlerts();
    json getBoilAdditionsJson();
    bool differentialGuardActive() const;
    void updateStepPump(const ExecutionStep *step);
    void confirmDoughIn();
    void stop();
    void logRemote(const string &message);
    void addDefaultHeaters();
    void readHeaterSettings();
    void saveHeaterSettings(const json &jHeaters);

    void saveTempSensorSettings(const json &jTempSensors);
    void startStir(const json &stirConfig);
    void stopStir();
    string bootIntoRecovery();

    string processCommand(const string &payLoad);

    httpd_handle_t startWebserver(void);
    void stopWebserver(httpd_handle_t server);
    static esp_err_t indexGetHandler(httpd_req_t *req);
    static esp_err_t logoGetHandler(httpd_req_t *req);
    static esp_err_t manifestGetHandler(httpd_req_t *req);
    static esp_err_t otherGetHandler(httpd_req_t *req);
    static esp_err_t apiPostHandler(httpd_req_t *req);
    static esp_err_t apiOptionsHandler(httpd_req_t *req);
    static esp_err_t notificationTestOptionsHandler(httpd_req_t *req);
    static esp_err_t brewfatherOptionsHandler(httpd_req_t *req);

    // small helpers
    static string to_iso_8601(std::chrono::time_point<std::chrono::system_clock> t);

    SettingsManager *settingsManager;
    httpd_handle_t server;

    TemperatureScale temperatureScale = Celsius;
    float temperature = 0;                                         // average temp, we use float beceasue ds18b20_get_temperature returns float, no point in going more percise
    float targetTemperature = 0;                                   // requested temp
    std::optional<float> overrideTargetTemperature = std::nullopt; // manualy overwritten temp
    std::map<uint64_t, float> currentTemperatures;                 // map with last temp for each sensor
    std::map<time_t, int8_t> tempLog;                              // integer log of averages, only used to show running history on web

    // pid
    uint8_t pidOutput = 0;
    std::optional<int8_t> manualOverrideOutput = std::nullopt;

    double mashkP = 10;
    double mashkI = 1;
    double mashkD = 10;

    double boilkP = 10;
    double boilkI = 2;
    double boilkD = 2;

    uint16_t pidLoopTime = 60; // time in seconds for a full loop,
    bool resetPitTime = false; // bool to reset pit , we do this when out target changes
    float tempMargin = 0.5;    // we don't want to nitpick about 0.5°C, water heating is not that percise

    uint8_t boostModeUntil = 85;

    float rampThresholdC = 3.0f;
    float boilTriggerC = 98.5f;
    uint8_t boilSoftStartPowerPercent = 65;
    uint16_t boilSoftStartDurationMin = 5;
    uint8_t boilSteadyPowerPercent = 85;
    uint8_t sensorFaultTimeoutSec = 3;
    int8_t probeMinC = -5;
    int8_t probeMaxC = 115;
    uint8_t dryRunDutyThresholdPercent = 50;
    uint16_t dryRunActiveTimeSec = 60;
    uint8_t dryRunDualRiseCPerMin = 15;
    uint8_t dryRunSingleRiseCPerMin = 8;
    float dryRunNoRiseMinC = 0.2f;
    uint16_t dryRunNoRiseTimeSec = 180;
    uint8_t dryRunNoRiseMaxTempC = 95;
    float probeDifferentialLimitC = 3.5f;
    float batchVolumeLitres = 40.0f;
    string timezone = "AEST-10";
    string brewfatherUserId;
    string brewfatherApiKey;
    mutable std::mutex brewfatherConfigMutex;
    gpio_num_t levelSensor_PIN = GPIO_NUM_0;
    bool levelSensorActiveLow = true;
    uint8_t levelSensorConfiguredPin = 0;
    bool levelSensorConfiguredActiveLow = true;
    std::atomic<bool> levelSensorEnabled{false};
    std::atomic<bool> levelSensorLiquidPresent{true};
    std::atomic<bool> levelSensorDebounced{false};
    bool levelSensorCandidate = false;
    steady_clock::time_point levelSensorCandidateSince;
    bool safeOutputsPrepared = false;
    string notifyProvider = "ntfy";
    string ntfyServer = "https://ntfy.sh";
    string ntfyTopic;
    string ntfyToken;
    string telegramBotToken;
    string telegramChatId;
    bool notifyStrikeReady = true;
    bool notifyHopAlert = true;
    bool notifyStepComplete = true;
    bool notifyBrewComplete = true;
    bool notifySafetyTrip = true;
    mutable std::mutex notificationConfigMutex;

    // execution
    bool run = false;
    bool controlRun = false;   // true when a program is running
    std::atomic<bool> schedulePaused{false};
    system_clock::time_point pauseStartedAt;
    bool boilRun = false;      // true when a boil schedule  is running
    bool skipTempLoop = false; // When we are changing temp settings we temporarily need to skip our temp loop
    BoostStatus boostStatus;   // Status of boost

    bool inOverTime = false; // when a step time isn't reached we go in overtime, we need this to know that we need recalcualtion
    std::atomic<bool> safetyTripLatched{false};
    std::atomic<int64_t> lastHealthyControlReadMs{0};
    std::atomic<bool> boilSecondElementEnabled{false};
    string safetyTripReason;
    TaskHandle_t safetyAlarmTaskHandle = NULL;
    std::map<uint64_t, steady_clock::time_point> sensorFaultSince;
    steady_clock::time_point highDutyStartedAt;
    float highDutyStartTempC = 0;
    uint8_t highDutyElementCount = 0;
    bool highDutyMonitoring = false;
    std::deque<std::pair<steady_clock::time_point, float>> highDutyTempHistory;
    std::deque<std::pair<steady_clock::time_point, float>> thermalTempHistory;
    std::atomic<float> thermalRateCPerMinute{0};
    steady_clock::time_point boilSoftStartStartedAt;
    bool boilSoftStartActive = false;

    struct RuntimeBoilAddition
    {
        uint16_t scheduleStepIndex;
        string name;
        int timeRemainingMinutes;
        system_clock::time_point boilStartTime;
        system_clock::time_point boilEndTime;
        bool alerted = false;
        bool acknowledged = false;
    };
    std::mutex boilAdditionMutex;
    std::vector<RuntimeBoilAddition> runtimeBoilAdditions;
    std::atomic<bool> boilAdditionAlertActive{false};
    std::atomic<bool> boilStepActive{false};
    std::atomic<uint16_t> currentBoilStepIndex{0};
    std::atomic<uint32_t> remainingBoilSeconds{0};
    std::atomic<bool> pumpRestInterlock{false};
    std::atomic<bool> pumpIntervalMode{false};
    std::atomic<bool> probeDifferentialInterlock{false};
    std::atomic<bool> stepPumpOverride{false};
    std::atomic<bool> manualPumpOverrideActive{false};
    std::atomic<bool> manualPumpOverrideOn{false};
    std::atomic<bool> pumpIsOn{false};
    steady_clock::time_point stepPumpCycleStartedAt;
    uint16_t stepPumpCycleStepIndex = 0;
    std::atomic<bool> doughInPending{false};
    std::atomic<uint16_t> doughInStepIndex{0};
    std::atomic<bool> doughInConfirmed{false};
    system_clock::time_point doughInWaitStartedAt;
    std::atomic<bool> delayedStartArmed{false};
    system_clock::time_point scheduledStartAt;
    string scheduledScheduleName;
    string activeHeatingProfile = "auto";
    std::atomic<bool> boilPowerManualOverride{false};
    std::string localIpAddress = "";
    std::atomic<bool> pidAutoTuneActive{false};
    std::atomic<bool> pidAutoTuneComplete{false};
    std::atomic<uint8_t> pidAutoTuneCycles{0};
    float pidAutoTuneSetpointC = 65.0f;
    std::string pidAutoTuneProfile = "mash";
    double pidAutoTuneKp = 0;
    double pidAutoTuneKi = 0;
    double pidAutoTuneKd = 0;
    string pidAutoTuneMessage;

    string statusText = "Idle";
    std::map<string, MashSchedule *> mashSchedules;
    string selectedMashScheduleName;
    uint16_t currentMashStep;

    std::map<uint16_t, ExecutionStep *> executionSteps; // calculated real steps
    uint16_t currentExecutionStep = 0;
    uint16_t stepInterval = 60;  // calcualte a substep every x seconds
    uint16_t runningVersion = 0; // we increase our version after recalc, so client can keep uptodate with planning

    // IO
    uint8_t gpioHigh = 1;
    uint8_t gpioLow = 0;
    bool invertOutputs;

    std::vector<Heater *> heaters; // we support up to 10 heaters

    gpio_num_t oneWire_PIN;
    gpio_num_t displayScl_PIN;
    gpio_num_t displaySda_PIN;
    uint8_t displayAddress;
    gpio_num_t stir_PIN;
    gpio_num_t stirButton_PIN;
    gpio_num_t scheduleButton_PIN;
    gpio_num_t nextScheduleButton_PIN;
    gpio_num_t advanceStepButton_PIN;
    gpio_num_t buzzer_PIN;

    uint8_t buzzerTime; // in seconds

    i2c_master_bus_handle_t displayBus = NULL;
    esp_lcd_panel_io_handle_t displayIo = NULL;

    std::deque<Notification *> notifications;

    string mqttUri;

    // MQTT
    bool mqttEnabled = false; // when broker is set and connection sucseeds we set this to true
    esp_mqtt_client_handle_t mqttClient;
    string mqttTopic = "";
    string mqttTopicLog = "";

    // stirring/pumping
    TaskHandle_t stirLoopHandle = NULL;
    string stirStatusText = "Idle";
    bool stirRun = false;
    uint16_t stirTimeSpan = 10; // stir timespan in minutes
    uint16_t stirIntervalStart = 0;
    uint16_t stirIntervalStop = 5;
    system_clock::time_point stirStartCycle;

    // one wire
    onewire_bus_handle_t obh = nullptr;
    std::map<uint64_t, TemperatureSensor *> sensors; // map with sensor id and handle

public:
    BrewEngine(SettingsManager *settingsManager); // constructor
    void setLocalIpAddress(const string &ipAddress) { this->localIpAddress = ipAddress; } // constructor
    void PrepareSafeOutputs();
    void Init();

    string Hostname;

    // callbacks
    std::function<json()> GetWifiSettingsJson;
    std::function<void(json)> SaveWifiSettingsJson;
    std::function<json()> ScanWifiJson;
};

#endif /* MAIN_BrewEngine_H_ */
