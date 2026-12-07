# ClockHub: Arduino UNO R4 WiFi

Smart wake-up light/alarm system: Weekdays/Weekend alarm schedules with
per-occurrence skip/change, pump control, motorized blind, Alexa announcements
(VoiceMonkey), DuckDNS, iOS-style web dashboard with PIN login, and wireless
("OneTap OTA") firmware updates.

## Hardware / Toolchain

- Board: Arduino UNO R4 WiFi (Renesas RA4M1 + ESP32-S3 WiFi co-processor)
- PlatformIO env: `uno_r4_wifi` (platform `renesas-ra`, framework `arduino`)
- PlatformIO executable: `C:\Users\Matteo\.platformio\penv\Scripts\pio.exe`
- WiFi co-processor (ESP32-S3) connectivity firmware **must stay at 0.5.2** to
  match the PlatformIO toolchain. `platformio.ini` pins `platform = renesas-ra@1.8.0`
  (`framework-arduinorenesas-uno` **1.5.1**), whose OTAUpdate/Modem libraries
  target firmware **0.5.2** (`WIFI_FIRMWARE_LATEST_VERSION` in `WiFiS3/WiFi.h`).
  Newer platforms (1.9.0+ / framework 1.6.0+) target modem firmware **0.6.0**:
  do NOT remove the pin without also updating the board firmware and this note;
  the pin was a deliberate choice (2026-07-07) to keep OTA working on 0.5.2.
  **Do NOT upgrade the board firmware past 0.5.2** (e.g. to 0.6.0 via Arduino IDE):
  `download()`/`verify()` still work, but the firmware-transfer step `update()`
  speaks the old protocol to the newer firmware and dies with an ESP32
  `uart_get_buffered_data_len(...) uart driver error`, never completing the flash.
  If it ever gets bumped, downgrade back to 0.5.2 in Arduino IDE (Tools → Firmware
  Updater) until PlatformIO ships a framework that targets the newer firmware.
- OTA call requirements (mirror the library's `OTA` / `OTANonBlocking` examples):
  `begin()`, `download()` and `update()` must all receive the **same destination
  path** (`"/update.bin"`), where the co-processor writes the downloaded `.ota`.
  The no-arg variants give the download no storage target: it fails with
  `Error::Modem` (-26) and wedges the modem. The examples also run the OTA in a
  **clean network state** (right after WiFi connect, nothing else open); our
  `/OTA_APPLY` handler replicates that: it sends its HTTP response, **closes the
  browser socket** (which also avoids a retry/reboot loop), then **`server.end()` +
  `ntpUDP.stop()`** before calling the OTA, restoring them (`server.begin()` /
  `timeClient.begin()`) only on failure. With the :80 listener or NTP UDP socket
  still open, the apply step (which resets the modem) hangs. NB: the
  `uart_get_buffered_data_len(...) uart driver error` the ESP32 logs during the
  apply is **benign noise** (it shows up in the stock OTA example too), so don't
  chase it. We use the blocking sequence
  `begin(path)`→`download(url,path)`→`verify()`→`update(path)`→`reset()`.

### Common commands

```sh
pio run -e uno_r4_wifi              # build
pio run -e uno_r4_wifi -t upload    # build + flash via USB (close any open
                                     # Serial Monitor first: Windows locks COM3)
```

## Project structure

```
src/main.cpp           setup() + loop() + global definitions
src/types.h            AlarmSchedule, Config, OneShotAlarm, AlarmOverride(s),
                       AlarmOccurrence structs, pin numbers, timing/lock constants
src/globals.h          extern declarations for all shared globals
src/storage.h/.cpp     EEPROM: loadConfig() (with legacy migration), saveConfig(),
                       loadOneShot(), saveOneShot(), loadAlarmOverrides(),
                       saveAlarmOverrides(), blind position
src/time_utils.h/.cpp  formatTime(), formatEpochTime(), epochDayNumber(),
                       dayOfWeekFromDayNumber(), shortDate(), longDate(), DST offset
src/network.h/.cpp     DuckDNS, VoiceMonkey/Alexa announcements, WiFi setup
src/scheduler.h/.cpp   nextOccurrence(), nextAlarm(), releaseAlarmOverride(),
                       isScheduleLocked(), isBlindClosingLocked(), runAlarmLogic(),
                       runOneShotLogic() (see "Weekly alarms" / "One-shot alarm")
src/web_server.h/.cpp  handleWebRequest(), PIN page, HTML shell, gzipped assets,
                       /api/* JSON endpoints (see "Dashboard")
src/web_assets.h       AUTO-GENERATED, gitignored: gzipped web/app.css + web/app.js
web/app.css, app.js    Dashboard UI source (edit these, not web_assets.h)
src/ota_manager.h/.cpp OTA version check + apply (see "OTA" below)
src/root_ca.h          CA cert for raw.githubusercontent.com (OTA downloads)
src/config.h           AUTO-GENERATED, gitignored (see "Credentials" below)
```

## Credentials: handle with care

- `.env` (gitignored) holds real secrets: WiFi, VoiceMonkey API token, DuckDNS
  token, ACCESS_PIN, static IP config.
- `extra_scripts/load_env.py` runs pre-build and generates `src/config.h`
  (also gitignored) from `.env`, plus `FIRMWARE_VERSION` (git short SHA, or
  `FW_VERSION` env var set by CI, or `"dev"`).
- `extra_scripts/build_web.py` also runs pre-build: it gzips `web/app.css` and
  `web/app.js` into `src/web_assets.h` (byte arrays) and defines
  `WEB_ASSETS_VERSION` from a hash of the **source** files (not the gzip output,
  which differs between zlib versions, e.g. Windows vs CI).
- **Never print, log, or commit the contents of `.env` or `src/config.h`.**
  When discussing the CI workflow's `DOTENV_CONTENTS` secret, never echo its
  value.

## OTA update system ("OneTap")

- On push to `main`, `.github/workflows/ota-build.yml` builds the firmware,
  converts `firmware.bin` → `firmware.ota` (board `UNOR4WIFI`, via vendored
  `tools/ota_tools/{lzss.py,lzss.so,bin2ota.py}`), and force-pushes
  `firmware.ota` + `version.txt` to the orphan branch `ota-releases`.
- The device polls `ota-releases/version.txt` every `OTA_CHECK_INTERVAL`
  (`src/types.h`, currently 30 min) and compares it to the compiled-in
  `FIRMWARE_VERSION`.
- The dashboard "Firmware" section shows an "Update" (or "Error") badge in its
  collapsed header; applying it (`/OTA_APPLY`) is a single explicit tap + a
  confirmation action sheet, then **blocks** `loop()` for the
  download/verify/update before the device reboots itself.
  It's disabled while `isScheduleLocked()` or `blindManualActive`.
- If `setCACert`/TLS starts failing, regenerate `src/root_ca.h` per the
  comment at the top of that file.

## Weekly alarms (Weekdays / Weekend)

- Two **fixed** schedules modeled on the iPhone Sleep Schedule:
  `SCHEDULE_WEEKDAY` (Mon-Fri) and `SCHEDULE_WEEKEND` (Sat-Sun), stored as
  `sysConfig.weekday` / `sysConfig.weekend` (`AlarmSchedule {enabled, hour,
  minute}`), accessed via `alarmSchedule(which)`. There is no global "System
  Enabled" switch anymore. Pump/light/blind enable flags and lead times are
  **shared** by both schedules (user decision).
- EEPROM: `Config` uses `CONFIG_CHECK_KEY`. `loadConfig()` migrates the
  pre-rework layout (`LegacyConfig` in `storage.cpp`, checkKey `12352`,
  `globalEnabled` + `DaySetting schedule[7]`): weekday = Monday's time,
  weekend = Sunday's time, `enabled = globalEnabled && day.active`, all other
  settings carried over. `LegacyConfig` must stay byte-identical to the old
  struct: don't edit it. Flashing a pre-rework firmware afterwards resets the
  config to defaults (its checkKey no longer matches).
- **Per-occurrence exceptions** ("only the next alarm"): `AlarmOverrides` at
  `OVERRIDES_ADDR = 400` with its own `checkKey`, one `AlarmOverride` per
  schedule: `{active, skip, dayNumber, hour, minute}` (skip = don't ring that
  day; otherwise ring at the changed time that day only). Only **one** exception
  per schedule at a time; the dashboard explains this when a day is already
  skipped.
- Day numbers are `localEpoch / 86400` (same reference as
  `timeClient.getEpochTime()`), day of week `(day + 4) % 7`.
- `quietDay[]`: when an override is released after its time has already passed
  (expiry, or replaced/cleared by a route), its day is stored so that day's
  **normal** time can't come back. Without it, "only Wed at 06:45" also rang at
  the regular 08:30 once the override expired. Always clear overrides through
  `releaseAlarmOverride()` (then `saveAlarmOverrides()`), never by setting
  `active = false` directly.
- Scheduling is epoch based: `nextOccurrence(which, afterEpoch,
  includeSkipped, out)` returns the first occurrence strictly after
  `afterEpoch`, applying the override and `quietDay`. `runAlarmLogic()` takes
  the occurrence after `now - ALARM_TRIGGER_WINDOW_SEC` for each enabled
  schedule and fires light (VoiceMonkey), blind open and pump when `now` is
  within 60 s after their trigger time, de-duplicated per schedule by
  `lastLightEpoch`/`lastBlindEpoch`/`lastPumpEpoch` (RAM). Skipped occurrences
  fire nothing (lead actions included); changed ones move the lead actions too.
  While `manualOverride` is on, weekly triggers are not evaluated (unchanged
  pre-rework behavior). Nothing fires until `timeClient.isTimeSet()` (before
  the first NTP sync the epoch counts from 1970).
- Lead actions are **not** fired late: if "only the next alarm" is moved so
  early that its light/blind trigger time has already passed, only the pump
  rings (user decision, do not "fix").
- Locks: `isScheduleLocked()` is true when the one-shot or the next
  non-skipped alarm is within `ALARM_LOCK_WINDOW_SEC` (1 h, also during the
  trigger minute), and sets `scheduleErrorMsg` ("Alarm at HH:MM") for the
  dashboard banner. The lock blocks **everything** schedule-related, including
  Skip / Change / Restore / turning schedules off: the user wants it so they
  can't dodge being woken up. `isBlindClosingLocked()` blocks blind Stop/Close/
  position fixes from 30 min before to 30 min after an alarm.
- API (`alarmApi()`): `/api/alarm?op=set&w=0|1&s=next|all&h=&m=`,
  `op=skip|off|on|restore&w=` (restore = Undo skip / Restore changed time).
  `s=next` rejects a time that has already passed; `s=all` also turns the
  schedule on and drops a one-time change (a skip is kept). All ops are
  rejected while locked or before the first NTP sync.

## One-shot alarm

- `OneShotAlarm` (`src/types.h`) is a separate struct from `Config`, persisted at
  its own EEPROM address (`ONESHOT_ADDR = 300` in `storage.cpp`, with its own
  `checkKey`), so adding/changing one-shot fields never touches the weekly
  schedule's EEPROM layout or `checkKey`.
- The one-shot stores an **absolute epoch** (`triggerEpoch`, same reference as
  `timeClient.getEpochTime()`) computed once at arm time
  (`now + hours*60+minutes minutes`). This sidesteps all midnight/day-of-week
  edge cases for a "fire once, N minutes from now" event.
- `runOneShotLogic()` (`scheduler.cpp`) runs every `loop()` and auto-disarms
  once the trigger has passed and every enabled action (pump/light/blind) has
  run; it reuses `sysConfig.runDuration` and `sysConfig.blindOpenDuration`
  rather than having its own durations. Its pump branch skips (without
  marking done) while `manualOverride` is active, so it never fights a manual
  pump run for `PUMP_PIN`: it fires as soon as the override is lifted, since
  `nowEpoch` only moves forward.
- `pumpDone`/`lightDone`/`blindDone` live **inside** `OneShotAlarm` (persisted
  by `saveOneShot()` right after each fires), not as bare RAM globals: a
  reboot mid-cycle must not replay an action that already completed.
- Pump activation (`startPumpRun()`/`updatePumpRun()` in `scheduler.cpp`) is a
  non-blocking `millis()`-based timer, and blind opening uses
  `startBlindOpenRun()`; both are shared by `runAlarmLogic()` and
  `runOneShotLogic()` instead of `delay()`. Starting a pump run while one is
  already active just resets the timer, so a weekly alarm and a one-shot
  landing on the same pump trigger in the same `loop()` tick coalesce into one
  continuous run instead of blocking twice back-to-back.
- `isScheduleLocked()`/`isBlindClosingLocked()` check the one-shot's lock
  window first, independently of whether the weekly schedules are enabled, so
  the one-shot still locks settings/OTA when both schedules are off.
- The one-shot has its own endpoint (`/api/oneshot?op=arm&h=&m=&pen=&len=
  &lead=&ben=&blead=` / `op=cancel`), separate from the settings autosave,
  since arming is a distinct action from saving settings. Arming is rejected
  while already armed (prevents a stale page/duplicate request from silently
  clobbering a pending one-shot), while locked, before the first NTP sync, and
  outside 0-23 h / 0-59 min; cancel is a no-op when not armed, and is never
  blocked by the lock it itself creates.

## Dashboard

- **Architecture** (driven by measurements: the board sends only ~2-8 KB/s, a
  full 28 KB server-rendered page took 4-16 s, a small request ~0.05-0.2 s):
  - `GET /` (authenticated) returns a ~1.5 KB HTML shell with the initial state
    embedded (`var P='pin=...',ST={...}`) and links `/app.css?v=` /
    `/app.js?v=WEB_ASSETS_VERSION`.
  - `/app.css` and `/app.js` are served **without auth**, gzipped from flash,
    with `Cache-Control: public, max-age=31536000, immutable`, so the browser
    downloads them once per asset version.
  - `web/app.js` builds the whole UI client-side and re-renders from state.
    Every action is a `GET /api/...` returning
    `{"ok":bool,"msg":"...","state":{...}}` (`stateJson()`); no redirects or
    page reloads. Endpoints: `/api/state`, `/api/alarm`, `/api/set`,
    `/api/oneshot`, `/api/blind?op=open|close|stop|pos&pos=`,
    `/api/pump?op=start|stop`, `/api/ota?op=check|dismiss`. Unauthenticated
    API calls get `401` JSON (the client then goes to `/`). `/OTA_APPLY` stays
    a full-page navigation, `/CHECK_LOCK` stays for its reconnect page.
  - Every integer query parameter goes through `intParam()`, which rejects
    anything that is not an integer (`toInt()` silently turned `abc` into 0).
  - The dashboard-load OTA re-check (`deferredOtaRecheck`) runs **after** the
    shell response is sent and the socket closed, not before.
- **Feedback rules** (user decision): the tapped button shows a spinner and the
  other sheet options are disabled; a sheet closes only after the board
  confirms (`sheetCall()`), otherwise it shows the error inline with retry.
  Requests time out after 10 s (25 s for the OTA check) and are serialized
  through one client-side queue (`call()`). Settings switches/numbers update
  immediately and are reverted from the returned state if refused; fields being
  edited or with a pending save are never overwritten by a refresh.
- **Live state**: `/api/state` every 15 s (2 s while the blind moves), right
  away when the tab becomes visible again, and 5 s after an alarm is due. Two
  failed refreshes in a row show the "ClockHub is not responding" banner.
- iOS Clock / Settings look: "Next alarm" hero card (time, live countdown,
  Light/Blind/Pump chips, Change / Skip, Restore / Undo notes), Weekdays and
  Weekend rows (tap the time to edit, switch to turn on/off), then collapsible
  sections grouped as One-shot alarm, DEVICES (Blind, Pump) and SETTINGS
  (Wake-up actions, Blind motor, Sleep cycles, Firmware). Light/dark theme via
  `prefers-color-scheme` CSS variables. Sections start **collapsed**, show a
  summary in their header, and the open ones are remembered in `localStorage`
  (`open`).
- Two-choice dialogs ("Only Tue 8 Dec" vs "Every weekday", "Skip only ..." vs
  "Turn off all weekdays") and confirmations are bottom **action sheets**
  (`sheet()` / `ask()`), not `confirm()`. Editing from the hero card highlights
  "next only"; editing from a schedule row highlights the whole schedule. The
  time field is a native `<input type="time">` (iOS wheel).
- Settings fields for `/api/set?f=<field>&v=<int>`: `pen`, `len`, `ben`, `dur`,
  `lead`, `blead`, `bopen`, `bclose`, `p0`-`p5`, `sld`; all are rejected while
  locked except `sld` (falling-asleep minutes).
- The sleep-cycle calculator runs client-side (default wake time = next alarm).
- Server strings reach the UI only through JSON (`jsonStr()` escapes them) and
  are inserted with `textContent`, never `innerHTML`.

## Conventions

- **Everything user-facing (dashboard text, button labels, action sheets,
  error messages, code comments) is in English.** The only
  exception is `pendingAnnounceMsg` strings sent to Alexa via VoiceMonkey,
  which should match whatever language the Alexa device is configured for
  (currently Italian was changed to English per user request: confirm before
  reverting).
- Toggle-style boolean settings (Weekdays/Weekend on, Pump/Light/Blind
  enabled, one-shot actions) use the `.sw` iOS switch (`<input type="checkbox"
  class="sw" role="switch">`), built in `web/app.js` via `swRow()`. Number
  settings use `numRow()`, collapsible sections use `sec()`.
