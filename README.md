
# ESP Brew Engine

## Description

ESP Brew Engine is a brew controller for ESP32, it can be used to control maish and cooking.

It is open source and build in c++ using esp-idf RTOS.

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
- Dark/Light Theme.
- 2 PID settings, one for mash and one for boil.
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
Displays set target and current temperature once per second, including °C/°F.
Uses the standard PCF8574 backpack pin mapping.
- I2C address defaults to 0x27. Address is configurable in Kconfig and System Settings as decimal 39.
- SCL/SDA set to 0 still disables the display.
- Default SCL is GPIO22, SDA is GPIO21.
- It is recommended to use a +5V level shifter for SCL/SDA to the display. 

## Attaching buttons 
Added four configurable, debounced, active-low button inputs:
- Defaulted to GPIO 13: toggles stirring.
- Defaulted to GPIO 14: starts/stops the last selected schedule.
- Defaulted to GPIO 26: pauses/resumes the running schedule.
- Defaulted to GPIO 27: hold for 1.5 seconds to skip the remainder of the current schedule step and advance to the next step. A configured buzzer gives a brief confirmation chirp.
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

## Planned Features (possible)
- Resume maish from custom timepoint.
- Dns server so when in AP mode the resolving the hostname works.
