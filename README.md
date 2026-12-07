# ClockHub Arduino

A smart wake-up light system built on the **Arduino UNO R4 WiFi**.

The device runs a local, iPhone-style web dashboard for alarm configuration, triggers a VoiceMonkey Alexa announcement before wake-up time, activates a pump (connected to a grow light or similar device) at the scheduled alarm, and drives a motorized blind on its own schedule. Network presence is maintained via DuckDNS dynamic DNS, and firmware can be updated wirelessly ("OneTap OTA")

## Features

- Two alarm schedules, like the iPhone Sleep Schedule: **Weekdays** (Mon-Fri)
  and **Weekend** (Sat-Sun), each with its own fixed time and on/off switch
- Change or skip **only the next alarm** of a schedule, or change/turn off the
  whole schedule; one-time changes reset themselves after that alarm
- One-shot alarm: trigger pump/light/blind once, a set number of hours/minutes
  from now, with its own independent light/blind lead times
- Configurable pump run duration
- Configurable light lead time (VoiceMonkey fires N minutes before alarm)
- Motorized blind with scheduled open/close, manual open/close/stop controls,
  position tracking, and a lock window around alarm times
- Sleep cycle calculator (bedtimes for the next alarm, wake times if you sleep now)
- PIN-protected web interface served directly from the Arduino, with
  lockout after repeated failed attempts
- iOS-style dashboard: "Next alarm" card with live countdown, collapsible
  sections with summaries, bottom action sheets, automatic light/dark theme,
  settings saved as you change them
- Wireless firmware updates ("OneTap OTA") with an update-available badge on
  the dashboard
- Static LAN IP for reliable local access
- Automatic DuckDNS updates every 5 minutes
- All settings persisted to EEPROM (survive power cycles)

## Hardware

| Component          | Details                            |
| ------------------ | ---------------------------------- |
| Microcontroller    | Arduino UNO R4 WiFi                |
| Pump output        | Pin 7 (pump / relay control)       |
| Blind motor driver | ENA: pin 9, IN1: pin 8, IN2: pin 6 |
| Power              | USB or DC barrel jack              |

## Prerequisites

- [PlatformIO](https://platformio.org/) (VS Code extension or CLI)
- Python 3.x (bundled with PlatformIO)
- A 2.4 GHz WiFi network
- A [VoiceMonkey](https://voicemonkey.io/) account (for Alexa announcements)
- A [DuckDNS](https://www.duckdns.org/) account (for remote access)

## Setup

### 1. Clone the repository

```bash
git clone https://github.com/YOUR_USERNAME/clockhub-arduino.git
cd clockhub-arduino
```

### 2. Create your credentials file

```bash
cp .env.example .env
```

Open `.env` in any text editor and fill in your real values:

```bash
WIFI_SSID=YourNetworkName
WIFI_PASS=YourPassword
API_TOKEN=your_voicemonkey_api_token
MONKEY_ID=your_voicemonkey_device_id
SPEAKER_ID=your_voicemonkey_speaker_id
DUCK_TOKEN=your-duckdns-token
DUCK_DOMAIN=your-subdomain
ACCESS_PIN=123456
ARDUINO_IP=192.168.1.100
GATEWAY_IP=192.168.1.1
SUBNET_MASK=255.255.255.0
DNS_IP=8.8.8.8
```

`SPEAKER_ID` is optional: it's the VoiceMonkey "Speaker" device used for
spoken feedback (e.g. blind status announcements). Leave it empty to disable
TTS announcements.

The `.env` file is gitignored and will never be committed.

### 3. Build and upload

```bash
pio run --target upload
```

On every build, `extra_scripts/load_env.py` reads `.env` and auto-generates `src/config.h`. You never need to edit `config.h` manually.

### 4. Access the web interface

Open a browser and navigate to the IP address you set in `ARDUINO_IP`. Enter your `ACCESS_PIN` when prompted.

## Using the Alarms

- **Next alarm card** (top of the dashboard): shows when the next alarm rings,
  a live countdown and when light, blind and pump will start.
  - **Change**: pick a time, then choose **Only <day>** (that single alarm,
    then back to the usual time) or **Every weekday / weekend day** (the whole
    schedule).
  - **Skip**: choose **Skip only <day>** (rings again on the following day) or
    **Turn off** the whole schedule until you turn it back on.
  - A changed or skipped alarm is always shown, with **Restore** / **Undo**.
- **Schedule rows**: tap a time to change it, use the switch to turn a schedule
  on or off. Turning a schedule off asks the same "only next" or "all" question.
- Only one day per schedule can be skipped or changed at a time.
- **Lock window**: from 1 hour before an alarm until it has rung, alarms and
  settings cannot be changed, skipped or turned off. The blind cannot be
  stopped, closed or re-positioned from 30 minutes before to 30 minutes after
  an alarm.
- Pump, light and blind settings (and their lead times) apply to both
  schedules.

## How Credentials Work

```
.env  ← you edit this
  |
  └─> extra_scripts/load_env.py  (runs at build time)
        |
        └─> src/config.h  (auto-generated, gitignored)
              |
              └─> src/main.cpp, src/network.cpp  (#include "config.h")
```

`.env` is the single source of truth for all credentials. `src/config.h` is regenerated on every `pio run` and is never committed to git.

## Project Structure

```
clockhub-arduino/
├── .env.example              # Credentials template (copy to .env)
├── .gitignore
├── platformio.ini
├── README.md
├── extra_scripts/
│   └── load_env.py           # Reads .env, generates src/config.h + FIRMWARE_VERSION
├── tools/
│   └── ota_tools/             # Vendored .bin -> .ota conversion tools (used by CI)
├── .github/workflows/
│   └── ota-build.yml         # Builds firmware and publishes OTA release on push to main
└── src/
    ├── main.cpp              # setup(), loop(), global definitions
    ├── config.h              # Auto-generated (gitignored)
    ├── config.h.example      # config.h template for reference
    ├── types.h               # Config, AlarmSchedule, AlarmOverride, OneShotAlarm structs, pins and constants
    ├── globals.h             # extern declarations for all shared globals
    ├── storage.h / .cpp      # EEPROM: config (with migration), one-shot, alarm overrides, blind position
    ├── time_utils.h / .cpp   # formatTime(), date helpers, Italy DST offset
    ├── network.h / .cpp      # updateDuckDNS(), triggerVoiceMonkey(), setupWiFi()
    ├── scheduler.h / .cpp    # alarm occurrences, lock windows, runAlarmLogic(), runOneShotLogic()
    ├── web_server.h / .cpp   # HTTP server, route dispatch, dashboard HTML/CSS/JS
    ├── ota_manager.h / .cpp  # OTA version check + apply ("OneTap" updates)
    └── root_ca.h             # CA cert for raw.githubusercontent.com (OTA downloads)
```

## Web Interface Endpoints

| Endpoint                                       | Description                                                                                       |
| ---------------------------------------------- | ------------------------------------------------------------------------------------------------- |
| `/`                                            | PIN page (unauthenticated) or main dashboard (with valid `pin=` param or cookie)                  |
| `/LOGIN`                                       | Validate PIN and redirect to the dashboard                                                        |
| `/ALARM_SET?w=0\|1&s=next\|all&h=&m=`          | Change the time of only the next alarm (`next`) or of the whole schedule (`all`, also turns it on) |
| `/ALARM_SKIP?w=0\|1`                           | Skip only the next alarm of a schedule                                                            |
| `/ALARM_OFF?w=0\|1` / `/ALARM_ON?w=0\|1`        | Turn a schedule off / on                                                                          |
| `/ALARM_RESTORE?w=0\|1`                        | Undo a skip or a one-time change                                                                  |
| `/SET?f=<field>&v=<value>`                     | Save a single setting (used by the dashboard autosave); replies `OK`, `LOCKED` or `ERR`           |
| `/ARM_ONESHOT`                                 | Arm the one-shot alarm: hours/minutes from now, pump/light/blind flags, light/blind lead times    |
| `/CANCEL_ONESHOT`                              | Disarm the one-shot alarm (always allowed, even during its own lock window)                       |
| `/TOGGLE`                                      | Manual pump on/off override                                                                       |
| `/BLIND_OPEN` / `/BLIND_CLOSE` / `/BLIND_STOP` | Manual blind control                                                                              |
| `/BLIND_FORCE_POS?pos=0\|100`                  | Reset the tracked blind position without moving the motor                                         |
| `/CHECK_LOCK`                                  | Lock state query (`0` or `1`, used by dashboard JS polling)                                       |
| `/OTA_CHECK`                                   | Force an immediate check for a new firmware version                                               |
| `/OTA_APPLY`                                   | Download, verify and apply the latest OTA firmware, then reboot                                   |
| `/OTA_DISMISS`                                 | Clear an OTA error message                                                                        |

`w=0` is the Weekdays schedule, `w=1` the Weekend schedule.

### PIN authentication

The PIN page uses a custom JavaScript masking layer (`type="text"` + `inputmode="numeric"`) so characters are never visually displayed: only bullet points appear. The form submits automatically 1.5 seconds after the last keypress, without revealing the PIN length. After 5 failed attempts the interface locks for 5 minutes.

## OTA Updates ("OneTap")

On every push to `main`, a GitHub Actions workflow builds the firmware and
publishes it to the `ota-releases` branch. The device periodically checks for
a newer version and shows an "Update" badge on the dashboard's Firmware
section. Applying the update is a single explicit tap with a confirmation
sheet; the device then downloads, verifies and flashes the new
firmware and reboots itself. The update button is disabled while the alarm
lock window is active or the blind is moving.

## Contributing

1. Fork the repository
2. Create a feature branch: `git checkout -b feature/my-feature`
3. Commit your changes; make sure `.env` and `src/config.h` are **not** included
4. Open a pull request

## License

MIT License
