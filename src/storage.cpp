#include "storage.h"
#include "globals.h"
#include <EEPROM.h>

struct BlindPosStore { int checkKey; int positionPct; };
static const int BLIND_POS_ADDR     = 256;
static const int BLIND_POS_CHECK_KEY = 54321;
static const int ONESHOT_ADDR = 300;
static const int OVERRIDES_ADDR = 400;

struct LegacyDaySetting {
  bool active;
  int hour;
  int minute;
};

struct LegacyConfig {
  bool globalEnabled;
  bool pumpEnabled;
  int runDuration;
  bool lightEnabled;
  int lightLeadMinutes;
  int fallingAsleepMinutes;
  LegacyDaySetting schedule[7];
  bool blindEnabled;
  int blindLeadMinutes;
  int blindOpenDuration;
  int blindCloseDuration;
  uint8_t motorSlowdown[6];
  int checkKey;
};

static const int LEGACY_CONFIG_CHECK_KEY = 12352;

static_assert(sizeof(Config) <= BLIND_POS_ADDR, "Config overlaps the blind position slot");
static_assert(sizeof(LegacyConfig) <= BLIND_POS_ADDR, "LegacyConfig layout changed");
static_assert(ONESHOT_ADDR + sizeof(OneShotAlarm) <= OVERRIDES_ADDR, "OneShotAlarm overlaps the alarm overrides slot");

static void applyDefaultConfig() {
  sysConfig.pumpEnabled = true;
  sysConfig.runDuration = 10;
  sysConfig.lightEnabled = true;
  sysConfig.lightLeadMinutes = 30;
  sysConfig.fallingAsleepMinutes = 15;
  sysConfig.blindEnabled = true;
  sysConfig.blindLeadMinutes = 30;
  sysConfig.blindOpenDuration = 150;
  sysConfig.blindCloseDuration = 150;
  // Last 30% slowdown: power at 70%, 75%, 80%, 85%, 90%, 95% of run
  uint8_t defaultSlowdown[6] = {80, 75, 70, 60, 40, 25};
  for (int i = 0; i < 6; i++) sysConfig.motorSlowdown[i] = defaultSlowdown[i];
  sysConfig.weekday = {true, 8, 30};
  sysConfig.weekend = {true, 10, 0};
}

static void migrateLegacyConfig(const LegacyConfig& legacy) {
  sysConfig.pumpEnabled = legacy.pumpEnabled;
  sysConfig.runDuration = legacy.runDuration;
  sysConfig.lightEnabled = legacy.lightEnabled;
  sysConfig.lightLeadMinutes = legacy.lightLeadMinutes;
  sysConfig.fallingAsleepMinutes = legacy.fallingAsleepMinutes;
  sysConfig.blindEnabled = legacy.blindEnabled;
  sysConfig.blindLeadMinutes = legacy.blindLeadMinutes;
  sysConfig.blindOpenDuration = legacy.blindOpenDuration;
  sysConfig.blindCloseDuration = legacy.blindCloseDuration;
  for (int i = 0; i < 6; i++) sysConfig.motorSlowdown[i] = legacy.motorSlowdown[i];
  const LegacyDaySetting& monday = legacy.schedule[1];
  const LegacyDaySetting& sunday = legacy.schedule[0];
  sysConfig.weekday = {legacy.globalEnabled && monday.active, monday.hour, monday.minute};
  sysConfig.weekend = {legacy.globalEnabled && sunday.active, sunday.hour, sunday.minute};
}

void loadConfig() {
  EEPROM.get(0, sysConfig);
  if (sysConfig.checkKey == CONFIG_CHECK_KEY) return;
  LegacyConfig legacy;
  EEPROM.get(0, legacy);
  if (legacy.checkKey == LEGACY_CONFIG_CHECK_KEY) {
    migrateLegacyConfig(legacy);
  } else {
    applyDefaultConfig();
  }
  sysConfig.checkKey = CONFIG_CHECK_KEY;
  EEPROM.put(0, sysConfig);
}

void saveConfig() {
  EEPROM.put(0, sysConfig);
}

void loadBlindPosition() {
  BlindPosStore store;
  EEPROM.get(BLIND_POS_ADDR, store);
  blindPositionPct = (store.checkKey == BLIND_POS_CHECK_KEY) ? store.positionPct : -1;
}

void saveBlindPosition() {
  BlindPosStore store = { BLIND_POS_CHECK_KEY, blindPositionPct };
  EEPROM.put(BLIND_POS_ADDR, store);
}

void loadOneShot() {
  EEPROM.get(ONESHOT_ADDR, oneShot);
  if (oneShot.checkKey != ONESHOT_CHECK_KEY) {
    oneShot.armed = false;
    oneShot.triggerEpoch = 0;
    oneShot.pumpEnabled = false;
    oneShot.lightEnabled = true;
    oneShot.blindEnabled = true;
    oneShot.lightLeadMinutes = 0;
    oneShot.blindLeadMinutes = 1;
    oneShot.pumpDone = false;
    oneShot.lightDone = false;
    oneShot.blindDone = false;
    oneShot.checkKey = ONESHOT_CHECK_KEY;
    EEPROM.put(ONESHOT_ADDR, oneShot);
  }
}

void saveOneShot() {
  EEPROM.put(ONESHOT_ADDR, oneShot);
}

void loadAlarmOverrides() {
  EEPROM.get(OVERRIDES_ADDR, alarmOverrides);
  if (alarmOverrides.checkKey != OVERRIDES_CHECK_KEY) {
    for (int i = 0; i < SCHEDULE_COUNT; i++) {
      alarmOverrides.entries[i] = {false, false, 0, 0, 0};
      alarmOverrides.quietDay[i] = 0;
    }
    alarmOverrides.checkKey = OVERRIDES_CHECK_KEY;
    EEPROM.put(OVERRIDES_ADDR, alarmOverrides);
  }
}

void saveAlarmOverrides() {
  EEPROM.put(OVERRIDES_ADDR, alarmOverrides);
}
