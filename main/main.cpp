/*
 * esp-brew-engine
 * Copyright (C) Dekien Jeroen 2024
 *
 */
#include "esp_log.h"
#include "driver/gpio.h"
#include "esp_idf_version.h"
#include "esp_task_wdt.h"

#include "hal/efuse_hal.h"

#include "wifi-connect.h"
#include "brew-engine.h"
#include "settings-manager.h"
#include <cstdlib>

using std::cout;
using std::endl;
using std::runtime_error;

#ifndef CONFIG_ONEWIRE
#define CONFIG_ONEWIRE 17
#endif

#ifndef CONFIG_DISPLAY_SCL
#define CONFIG_DISPLAY_SCL 22
#endif

#ifndef CONFIG_DISPLAY_SDA
#define CONFIG_DISPLAY_SDA 21
#endif

#define OneWire_IO (gpio_num_t) CONFIG_ONEWIRE /* gpio number for one wire */
#define DisplaySCL_IO (gpio_num_t) CONFIG_DISPLAY_SCL /* gpio number for display SCL */
#define DisplaySDA_IO (gpio_num_t) CONFIG_DISPLAY_SDA /* gpio number for display SDA */
#define Heat1_IO (gpio_num_t) CONFIG_HEAT1     /* gpio number for heater 1  */
#define Heat2_IO (gpio_num_t) CONFIG_HEAT2     /* gpio number for heater 2 */
#define Stir_IO (gpio_num_t) CONFIG_STIR       /* gpio number for stir */
#define MQTT_URI CONFIG_MQTT_URI

WiFiConnect *wifiConnector;
string MacAddress;

BrewEngine *brewEngine;
SettingsManager *settingsManager;

static const char *TAG = "Main";

static void initializeDefaultSafeOutputs()
{
    uint8_t offLevel = 0;
#if defined(CONFIG_InvertOutputs)
    offLevel = 1;
#endif
    const gpio_num_t outputPins[] = {
        (gpio_num_t)CONFIG_HEAT1,
        (gpio_num_t)CONFIG_HEAT2,
        (gpio_num_t)CONFIG_STIR,
    };
    for (gpio_num_t pin : outputPins)
    {
        if (pin <= GPIO_NUM_0 || !GPIO_IS_VALID_GPIO(pin))
        {
            continue;
        }
        gpio_reset_pin(pin);
        gpio_set_level(pin, offLevel);
        gpio_set_direction(pin, GPIO_MODE_OUTPUT);
    }
}

static void configureControlTaskWatchdog()
{
#if ESP_IDF_VERSION >= ESP_IDF_VERSION_VAL(5, 0, 0)
    esp_task_wdt_config_t config = {};
    config.timeout_ms = 5000;
    config.idle_core_mask = 0;
#if defined(CONFIG_ESP_TASK_WDT_CHECK_IDLE_TASK_CPU0)
    config.idle_core_mask |= 1U << 0;
#endif
#if defined(CONFIG_ESP_TASK_WDT_CHECK_IDLE_TASK_CPU1)
    config.idle_core_mask |= 1U << 1;
#endif
    config.trigger_panic = true;
    esp_err_t error = esp_task_wdt_reconfigure(&config);
    if (error == ESP_ERR_INVALID_STATE)
    {
        error = esp_task_wdt_init(&config);
    }
#else
    esp_err_t error = esp_task_wdt_init(5, true);
    if (error == ESP_ERR_INVALID_STATE)
    {
        error = esp_task_wdt_deinit();
        if (error == ESP_OK)
        {
            error = esp_task_wdt_init(5, true);
        }
    }
#endif
    if (error != ESP_OK)
    {
        ESP_LOGE(TAG, "Could not configure 5-second panic task watchdog: %s", esp_err_to_name(error));
        abort();
    }
}

/* Inside .cpp file, app_main function must be declared with C linkage */
extern "C" void app_main(void)
{
    cout << "BrewEngine booting up!" << endl;

    try
    {
        initializeDefaultSafeOutputs();
        configureControlTaskWatchdog();

        // We get the mac address from the efuse, this is our unique idenfitier
        uint8_t macArray[6];
        char macChars[18] = {0};
        efuse_hal_get_mac(macArray);
        sprintf(macChars, "%X:%X:%X:%X:%X:%X", macArray[0], macArray[1], macArray[2], macArray[3], macArray[4], macArray[5]);
        string macAddress = macChars;
        ESP_LOGI(TAG, "MacAddress: %s", macChars);

        // Our settings manager is helper for the nvs_get/write
        settingsManager = new SettingsManager();
        settingsManager->Init();
        string timezone = settingsManager->Read("timezone", (string)"AEST-10");
        setenv("TZ", timezone.c_str(), 1);
        tzset();

        brewEngine = new BrewEngine(settingsManager);
        brewEngine->PrepareSafeOutputs();

        // WifiConnect is a helper that connects to wifi or starts a wifi ap
        wifiConnector = new WiFiConnect(settingsManager);
        brewEngine->Hostname = wifiConnector->Hostname;
        wifiConnector->GotIpCallback = [](string ipAddress)
        {
            brewEngine->setLocalIpAddress(ipAddress);
            return ipAddress;
        };

        // We use the webinterface of our app to save the wifi settings, so we need to pipe the get/save functions through
        auto fpGetSettingsJson = std::bind(&WiFiConnect::GetSettingsJson, wifiConnector);
        auto fpSaveSettingsJson = std::bind(&WiFiConnect::SaveSettingsJson, wifiConnector, std::placeholders::_1);
        auto fpScanJson = std::bind(&WiFiConnect::Scan, wifiConnector);

        brewEngine->GetWifiSettingsJson = fpGetSettingsJson;
        brewEngine->SaveWifiSettingsJson = fpSaveSettingsJson;
        brewEngine->ScanWifiJson = fpScanJson;
        wifiConnector->Connect();
        brewEngine->Init();

        ESP_LOGI(TAG, "BrewEngine booted");
    }
    catch (const runtime_error &e)
    {
        cout << "Exception caught: " << e.what() << endl;
    }

    cout << "app_main done" << endl;
}
