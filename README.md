
# ESP Brew Engine

## Description

ESP Brew Engine is a brew controller for ESP32, it can be used to control maish and cooking.

It is open source and build in c++ using esp-idf RTOS.

## Release v1.7.2

- Adds independent saved Mash / Step Hold and Boil / High-Temp PID profiles, profile-specific auto-tune, and a CONTROL-page Auto PID / Manual Boil Power selector.
- Adds scheduled and Ready At starts, dough-in confirmation holds, interval-pump heating interlocks, probe-differential protection, and the refreshed 20×4 LCD status display.
- Adds configurable ntfy.sh and Telegram push notifications, per-event alert triggers, and a live test-notification endpoint.
- Adds direct Brewfather REST API v2 batch pull using stored Basic Auth credentials and streaming HTTPS proxy endpoints.
- Adds a strict five-second panic task watchdog for heater/PID control and an optional, debounced liquid-level safety trip.
- Extends configuration backup to schema v4 with PID profiles, notification settings, Brewfather credentials, and level-sensor configuration while retaining support for earlier backups.
- Includes the v1.7.0 dual-element staging and safety interlocks, configurable GPIO 27 controls, timed boil additions, and Brewfather JSON / BeerXML recipe import.

## Features

- Multiple Configurable Maish Schedules.
- Configurable PID control.
- Up to 10 Configurable Heaters.
- Up to 10 One-wire Sensors.
- Automatic Stirring / Pumping Intervals.
- Temperature logging to MQTT.
- OTA Firmware update.
- Ability to enable/disable/detect sensors at runtime.
- Ability to specify Absolute and Relative Compensation.
- Support for Celsius and Fahrenheit.
- Support for Buzzer.
- Support for Notifications.
- Speech Notificaitons via webinterface.
- Import BeerXML.
- Import Brewfather JSON recipes.
- Fetch Planning and Brewing batches directly from Brewfather REST API v2 and import batch recipes.
- Dark/Light Theme.
- Separate saved Mash / Step Hold and Boil / High-Temp PID profiles, with profile-specific auto-tune (65°C Tyreus–Luyben for mash and 96°C Pessen Integral for boil).
- Max Power Boil steps use the Boil PID unless Manual Boil Power (%) is enabled; boil soft-start and steady-power caps remain in force.
- (Optional) Hardware I2C 20x4 display.
- (Optional) Hardware control buttons.

## Screenshots

![Alt text](images/control.png "Control")
![Alt text](images/mash_schedules.png "Schedules")

## Supported Devices

It should work with most esp32 controllers, but the easiest way is to use an esp board which already has 4 relays on it.

![Alt text](images/example_board.png "Relais Board X4")


## How to use (binary with loader)

Its recomended to flash with loader, that way you can always go into recovery mode and flash new firmwares over wifi.

https://github.com/jeroen79/esp-brew-engine/wiki/How-to-use-(binary-with-loader)


## How to use (source with loader)

Its recomended to flash with loader, that way you can always go into recovery mode and flash new firmwares.

https://github.com/jeroen79/esp-brew-engine/wiki/How-to-use-(source-with-loader)

## How to use (source without loader)

https://github.com/jeroen79/esp-brew-engine/wiki/How-to-use-(source-without-loader)


## Factory Reset

https://github.com/jeroen79/esp-brew-engine/wiki/Factory-Reset


## Wifi

To configure wifi either do idf.py menuconfig, and configure wifi SSID and password, or let esp-brew-engine start an access point wich you can connect to and configure wifi in the webinterface.

Be sure to at least change te password!, but it is also recommended to swith to station mode instead of ap!

Default Wifi settings are:
SSID: EspBrewEngine
Password: EspBrewEngine123

## Connecting with Browser

Just open your browser and enter http://BrewEngine, or if still in access point mode http://192.168.4.1

Hostname can also be changed via menuconfig.

*Dns does not work when in access point mode, esp-idf doesn't have a dns server atm. 


## Debug

```bash
idf.py monitor 
```

To quit Ctrl-T Ctrl-X.


## Connect sensors

https://github.com/jeroen79/esp-brew-engine/wiki/One-Wire-Sensors


## Attaching a 2004 LCD I2C display 
Displays the current schedule step and countdown, target/current temperature and thermal rate, heater duty and pump state. It refreshes every 500 ms.
Uses the standard PCF8574 backpack pin mapping.
- I2C address defaults to 0x27. Address is configurable in Kconfig and System Settings as decimal 39.
- SCL/SDA set to 0 still disables the display.
- Default SCL is GPIO22, SDA is GPIO21.
- It is recommended to use a +5V level shifter for SCL/SDA to the display. 
- The status row prioritizes addition alerts, PID auto-tune progress and safety-trip reason; while idle it displays the local IP address.

## Attaching buttons 
Added four configurable, debounced, active-low button inputs:
- Defaulted to GPIO 13: toggles stirring.
- Defaulted to GPIO 14: starts/stops the last selected schedule.
- Defaulted to GPIO 26: pauses/resumes the running schedule.
- Defaulted to GPIO 27: a short press acknowledges a pending boil-addition alert or confirms dough-in; otherwise, hold for 1.5 seconds to skip the remainder of the current schedule step. A configured buzzer gives a brief confirmation chirp after a step advance.
- GPIO 27 does not overlap the default stir output (GPIO 25), heaters (GPIO 32/33), buzzer (GPIO 18), or 1-Wire bus (GPIO 17).
- Internal pull-ups are enabled; wire each momentary button between its GPIO and GND.
- Set button pin to 0 to disable it.
- Button pins that conflict with another button or a configured hardware GPIO are disabled at startup.
- Schedule start is ignored safely when no schedule has been selected.
- Pins are configurable through Kconfig and the web System Settings page. Changes require a restart.

## Control page

- Start/Stop controls the selected brew schedule.
- Pause/Resume is enabled only while a schedule is running or paused, and uses the same handler as the GPIO 26 button.
- Advance / Skip Step is enabled when a next schedule step is available and asks for confirmation before skipping the current step.
- Stir / Pump toggles the relay and reflects the current stir/pump state.
- The page shows live SSR 1/SSR 2 duty and power plus combined live wattage. During boil, automatic mode uses the Boil PID; Manual Boil Power (%) can be enabled to set SSR 1 power directly. SSR 2 is off by default and can be enabled for extra vigor.
- A latched safety trip displays its cause. Acknowledge is available only after all selected control probes are healthy; an active schedule stays paused and must be resumed manually.
- Choose Start Now, Start At, or Ready At. Ready At estimates the heat-up lead time from the configured batch volume and the 4,400 W elements; NTP and the configured local POSIX timezone are used for scheduling.
- When a step requests dough-in confirmation, the controller holds target temperature without starting the timer, chirps, and can send a push notification. Confirm on this page or with GPIO 27.
- Push Notifications supports ntfy.sh, Telegram, or both, with optional ntfy bearer authentication and per-event alert switches. Use Send Test Notification to verify saved or currently edited settings. Provider credentials are stored in NVS and included in configuration backups; protect exported backup files.
- The page indicates when a probe-spread or interval-pump-rest interlock is withholding heat.

## Dual-element heating and safety

- The default GPIO 32 and GPIO 33 heater records are 2,200 W each. Existing saved heater settings are preserved.
- The live wattage readout uses each heater's saved watt rating; review Heater Settings if it does not match the installed elements.
- While heating toward a target more than 3°C away, both elements run at full power. Within the ramp threshold, GPIO 33 is disabled and GPIO 32 is regulated by PID.
- Entering a boil step or reaching 98.5°C disables GPIO 33 and caps GPIO 32 at 65% for the five-minute soft-start. Afterward, automatic mode uses the Boil PID, capped by the configured steady-power limit; CONTROL can switch to Manual Boil Power (%) to set that limit directly. The optional SSR 2 boil control enables GPIO 33 at full duty.
- A selected DS18B20 probe returning an error, −127°C, 85°C, or a value outside the configured −5°C to 115°C range for more than three seconds while heating trips the safety interlock.
- An optional liquid-present sensor can be configured in System Settings or Kconfig. GPIO 0 disables it; Active Low / Active High selects which input level means liquid is present. Changes to its GPIO or polarity take effect after reboot. The input is debounced for 300 ms, uses the matching internal pull-up/down, and on a dry signal latches `Low Liquid / Level Sensor Trip`, shuts down both heaters, and requires liquid restoration plus manual acknowledgement. Conflicting GPIO assignments are disabled during startup.
- Dry-run protection monitors temperature while an SSR is commanded above 50% duty. It trips on a rise above 15°C/min with two active elements, above 8°C/min with one, or a rise below 0.2°C over three minutes while under 95°C.
- A safety trip immediately disables all heater outputs, pauses an active schedule, persists across reboot, and sounds a repeating GPIO 18 alarm. Acknowledge clears the latch but never resumes heating automatically.
- All staging and safety thresholds can be changed in System Settings and are included in configuration backup and restore.
- The heater/PID task is subscribed to a five-second Task Watchdog Timer configured to panic on timeout. Heater and pump outputs are driven OFF before Wi-Fi startup, using the configured relay polarity.

## Boil additions and recipe import

- Boil steps can include timed hop and adjunct additions. Each addition is scheduled by minutes remaining in the boil, including 0 minutes for flameout.
- The Control page shows the current boil countdown and an addition checklist. Due additions stay visible and sound a three-chirp GPIO 18 alert every 10 seconds until acknowledged.
- A short press of Button 4 (GPIO 27) acknowledges an active addition alert. Otherwise, holding it for 1.5 seconds skips to the next schedule step; an alert encountered during the press prevents a skip.
- The recipe importer accepts BeerXML (`.xml`) and Brewfather JSON (`.json`) files in the browser, then allows mash/boil steps and additions to be reviewed and edited before upload.
- The Import page can retrieve Planning and Brewing batches from Brewfather API v2. The ESP32 proxies HTTPS responses as streams from `api.brewfather.app`, avoiding full batch-response buffering in firmware. Configure a User ID and API Key with the `batches.read` scope in System Settings.
- Imports create separate Mash and Boil schedules, preserving the existing schedule workflow. Addition names, remaining-boil times, and alert state are included in configuration backups; older backups without additions remain supported.

## Per-step pump, heating and timer profiles

- Each schedule step supports Manual, Continuous ON, or Interval Cycle pump control. Interval ON/OFF durations are configurable; the default cycle is 300 seconds ON and 45 seconds OFF.
- During an interval OFF rest, both heater outputs are forced off. Heating resumes when the pump returns ON. If multiple selected control probes differ by more than the configured spread (default 3.5°C), heating is also held until they equalize.
- GPIO 13 and the CONTROL page can manually toggle the pump relay. The manual override takes priority over the step mode until a new schedule starts.
- Step profiles include Auto Dual-Ramp → Single-Hold, Gentle Step-Mash Ramp, and Max Power Boil. Timer mode can start immediately or wait for target temperature; Strike/Mash-In steps can wait for explicit dough-in confirmation.
- The Settings / PID page offers idle-only relay-feedback auto-tuning with healthy control probes. It runs SSR 1 only, preserves safety interlocks, uses Tyreus–Luyben at 65°C for Mash and Pessen Integral at 96°C for Boil, and applies gains only to the selected profile. Tuned gains account for the configured Celsius/Fahrenheit controller units.
- Pump, profile, timer, dough-in, probe-spread, batch-volume, timezone, notification, Brewfather, and level-sensor settings are included in configuration backup schema v4. Schema v1–v3 backups remain restorable. Backup files contain credentials and should be stored securely.

## Planned Features (possible)
- Resume maish from custom timepoint.
- Dns server so when in AP mode the resolving the hostname works.
