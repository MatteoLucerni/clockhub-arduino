#include "scheduler.h"
#include "globals.h"
#include "network.h"
#include "storage.h"
#include "time_utils.h"
#include <Arduino.h>

// direction: 1 = open (backward), -1 = close (forward), 0 = stop
// power: 0-255 PWM value
static void setMotor(int direction, uint8_t power = 255) {
  if (direction == 1) {
    digitalWrite(MOTOR_IN1, LOW);
    digitalWrite(MOTOR_IN2, HIGH);
    analogWrite(MOTOR_ENA, power);
  } else if (direction == -1) {
    digitalWrite(MOTOR_IN1, HIGH);
    digitalWrite(MOTOR_IN2, LOW);
    analogWrite(MOTOR_ENA, power);
  } else {
    analogWrite(MOTOR_ENA, 0);
    digitalWrite(MOTOR_IN1, LOW);
    digitalWrite(MOTOR_IN2, LOW);
  }
}

// Returns PWM (0-255) for the current moment in a timed run.
// Slowdown threshold is always the last 30% of fullMs (the complete open/close duration),
// regardless of how short the actual run is (e.g. partial travel from mid-position).
static uint8_t calcMotorPWM(unsigned long elapsed, unsigned long runMs, unsigned long fullMs) {
  if (runMs == 0 || elapsed >= runMs) return 0;
  unsigned long timeFromEnd = runMs - elapsed;
  unsigned long slowdownMs  = fullMs * 3 / 10;  // 30% of full duration
  unsigned long segMs       = fullMs / 20;       // 5% of full duration per segment
  if (segMs == 0 || timeFromEnd > slowdownMs) return 255;
  uint8_t seg;
  if      (timeFromEnd < segMs)         seg = 5;  // 95-100%
  else if (timeFromEnd < segMs * 2UL)   seg = 4;  // 90-95%
  else if (timeFromEnd < segMs * 3UL)   seg = 3;  // 85-90%
  else if (timeFromEnd < segMs * 4UL)   seg = 2;  // 80-85%
  else if (timeFromEnd < segMs * 5UL)   seg = 1;  // 75-80%
  else                                  seg = 0;  // 70-75%
  return (uint8_t)((uint32_t)sysConfig.motorSlowdown[seg] * 255 / 100);
}

// Non-blocking pump timer, shared by the weekly schedule and the one-shot
// alarm. Starting a run while one is already active just resets the timer
// (the pin is already HIGH), so two triggers landing in the same loop()
// tick coalesce into a single continuous run instead of two back-to-back
// blocking delay() calls.
static bool pumpRunActive = false;
static unsigned long pumpRunStartMs = 0;
static unsigned long pumpRunDurationMs = 0;

static void startPumpRun(int durationSec) {
  digitalWrite(PUMP_PIN, HIGH);
  pumpRunActive     = true;
  pumpRunStartMs    = millis();
  pumpRunDurationMs = (unsigned long)durationSec * 1000UL;
}

static void updatePumpRun() {
  if (!pumpRunActive) return;
  if (millis() - pumpRunStartMs >= pumpRunDurationMs) {
    if (!manualOverride) digitalWrite(PUMP_PIN, LOW);
    pumpRunActive = false;
  }
}

// Returns the estimated blind position (0=closed, 100=open, -1=unknown).
// If the motor is currently running, interpolates from the run start position.
int currentBlindPosition() {
  if (!blindManualActive || blindRunTotalMs == 0 || blindRunStartPos < 0)
    return blindPositionPct;
  unsigned long elapsed = millis() - blindRunStartMs;
  if (elapsed >= blindRunTotalMs) return (blindManualDirection == 1) ? 100 : 0;
  int pos;
  if (blindManualDirection == 1)
    pos = blindRunStartPos + (int)((long)(100 - blindRunStartPos) * (long)elapsed / (long)blindRunTotalMs);
  else
    pos = blindRunStartPos - (int)((long)blindRunStartPos       * (long)elapsed / (long)blindRunTotalMs);
  return constrain(pos, 0, 100);
}

AlarmSchedule& alarmSchedule(int which) {
  return which == SCHEDULE_WEEKEND ? sysConfig.weekend : sysConfig.weekday;
}

static bool scheduleRunsOn(int which, int dayOfWeek) {
  bool weekend = (dayOfWeek == 0 || dayOfWeek == 6);
  return which == SCHEDULE_WEEKEND ? weekend : !weekend;
}

bool nextOccurrence(int which, unsigned long afterEpoch, bool includeSkipped, AlarmOccurrence& out) {
  const AlarmSchedule& sched = alarmSchedule(which);
  const AlarmOverride& ov = alarmOverrides.entries[which];
  long firstDay = epochDayNumber(afterEpoch);
  for (int i = 0; i < 9; i++) {
    long day = firstDay + i;
    if (!scheduleRunsOn(which, dayOfWeekFromDayNumber(day))) continue;
    bool hasOverride = ov.active && ov.dayNumber == day;
    bool changed = hasOverride && !ov.skip;
    bool skipped = hasOverride && ov.skip;
    if (!hasOverride && day == alarmOverrides.quietDay[which]) continue;
    int h = changed ? ov.hour : sched.hour;
    int m = changed ? ov.minute : sched.minute;
    unsigned long epoch = (unsigned long)day * 86400UL + (unsigned long)h * 3600UL + (unsigned long)m * 60UL;
    if (epoch <= afterEpoch) continue;
    if (skipped && !includeSkipped) continue;
    out = {which, epoch, day, h, m, changed, skipped};
    return true;
  }
  return false;
}

bool nextAlarm(unsigned long afterEpoch, AlarmOccurrence& out) {
  bool found = false;
  for (int w = 0; w < SCHEDULE_COUNT; w++) {
    if (!alarmSchedule(w).enabled) continue;
    AlarmOccurrence occ;
    if (!nextOccurrence(w, afterEpoch, false, occ)) continue;
    if (!found || occ.epoch < out.epoch) {
      out = occ;
      found = true;
    }
  }
  return found;
}

static void startBlindOpenRun() {
  int startPos  = (blindPositionPct == -1) ? 0 : blindPositionPct;
  int remainPct = 100 - startPos;
  if (remainPct > 0) {
    blindRunStartPos     = startPos;
    blindManualActive    = true;
    blindManualDirection = 1;
    blindRunStartMs      = millis();
    blindRunFullMs       = (unsigned long)sysConfig.blindOpenDuration * 1000UL;
    blindRunTotalMs      = blindRunFullMs * (unsigned long)remainPct / 100UL;
  }
}

bool isScheduleLocked() {
  unsigned long nowEpoch = timeClient.getEpochTime();

  if (oneShot.armed) {
    long secsUntil = (long)oneShot.triggerEpoch - (long)nowEpoch;
    if (secsUntil <= (long)ALARM_LOCK_WINDOW_SEC) {
      scheduleErrorMsg = "One-shot alarm at " + formatEpochTime(oneShot.triggerEpoch);
      return true;
    }
  }

  AlarmOccurrence occ;
  if (nextAlarm(nowEpoch - ALARM_TRIGGER_WINDOW_SEC, occ) && occ.epoch <= nowEpoch + ALARM_LOCK_WINDOW_SEC) {
    scheduleErrorMsg = "Alarm at " + formatTime(occ.hour, occ.minute);
    return true;
  }

  return false;
}

bool isBlindClosingLocked() {
  if (oneShot.armed && oneShot.blindEnabled) {
    long blindTrigger = (long)oneShot.triggerEpoch - (long)oneShot.blindLeadMinutes * 60L;
    long secsUntil = blindTrigger - (long)timeClient.getEpochTime();
    if (secsUntil <= 1800 && secsUntil >= -1800) {
      return true;
    }
  }

  unsigned long nowEpoch = timeClient.getEpochTime();
  for (int w = 0; w < SCHEDULE_COUNT; w++) {
    if (!alarmSchedule(w).enabled) continue;
    AlarmOccurrence occ;
    if (nextOccurrence(w, nowEpoch - BLIND_LOCK_WINDOW_SEC, false, occ) && occ.epoch <= nowEpoch + BLIND_LOCK_WINDOW_SEC) {
      return true;
    }
  }

  return false;
}

static bool inTriggerWindow(unsigned long nowEpoch, unsigned long triggerEpoch) {
  return nowEpoch >= triggerEpoch && nowEpoch - triggerEpoch < ALARM_TRIGGER_WINDOW_SEC;
}

static unsigned long overrideEpoch(int which) {
  const AlarmOverride& ov = alarmOverrides.entries[which];
  const AlarmSchedule& sched = alarmSchedule(which);
  int h = ov.skip ? sched.hour : ov.hour;
  int m = ov.skip ? sched.minute : ov.minute;
  return (unsigned long)ov.dayNumber * 86400UL + (unsigned long)h * 3600UL + (unsigned long)m * 60UL;
}

void releaseAlarmOverride(int which, unsigned long nowEpoch) {
  AlarmOverride& ov = alarmOverrides.entries[which];
  if (!ov.active) return;
  if (overrideEpoch(which) <= nowEpoch) alarmOverrides.quietDay[which] = ov.dayNumber;
  ov.active = false;
}

static void expireAlarmOverrides(unsigned long nowEpoch) {
  bool changed = false;
  for (int w = 0; w < SCHEDULE_COUNT; w++) {
    if (!alarmOverrides.entries[w].active) continue;
    if (nowEpoch > overrideEpoch(w) + ALARM_TRIGGER_WINDOW_SEC * 2UL) {
      releaseAlarmOverride(w, nowEpoch);
      changed = true;
    }
  }
  if (changed) saveAlarmOverrides();
}

static unsigned long lastPumpEpoch[SCHEDULE_COUNT]  = {0, 0};
static unsigned long lastLightEpoch[SCHEDULE_COUNT] = {0, 0};
static unsigned long lastBlindEpoch[SCHEDULE_COUNT] = {0, 0};

void runAlarmLogic() {
  // Non-blocking blind motor state machine
  if (blindManualActive) {
    unsigned long elapsed = millis() - blindRunStartMs;
    if (elapsed >= blindRunTotalMs) {
      setMotor(0);
      blindPositionPct     = (blindManualDirection == 1) ? 100 : 0;
      saveBlindPosition();
      blindManualActive    = false;
      blindManualDirection = 0;
    } else {
      setMotor(blindManualDirection, calcMotorPWM(elapsed, blindRunTotalMs, blindRunFullMs));
    }
  } else {
    setMotor(0);
  }

  updatePumpRun();

  if (manualOverride) {
    digitalWrite(PUMP_PIN, HIGH);
    return;
  }

  if (!timeClient.isTimeSet()) return;

  unsigned long nowEpoch = timeClient.getEpochTime();
  expireAlarmOverrides(nowEpoch);

  for (int w = 0; w < SCHEDULE_COUNT; w++) {
    if (!alarmSchedule(w).enabled) continue;
    AlarmOccurrence occ;
    if (!nextOccurrence(w, nowEpoch - ALARM_TRIGGER_WINDOW_SEC, false, occ)) continue;

    unsigned long lightAt = occ.epoch - (unsigned long)sysConfig.lightLeadMinutes * 60UL;
    if (sysConfig.lightEnabled && lastLightEpoch[w] != occ.epoch && inTriggerWindow(nowEpoch, lightAt)) {
      triggerVoiceMonkey();
      lastLightEpoch[w] = occ.epoch;
    }

    unsigned long blindAt = occ.epoch - (unsigned long)sysConfig.blindLeadMinutes * 60UL;
    if (sysConfig.blindEnabled && !blindManualActive && lastBlindEpoch[w] != occ.epoch && inTriggerWindow(nowEpoch, blindAt)) {
      startBlindOpenRun();
      lastBlindEpoch[w] = occ.epoch;
    }

    if (sysConfig.pumpEnabled && lastPumpEpoch[w] != occ.epoch && inTriggerWindow(nowEpoch, occ.epoch)) {
      startPumpRun(sysConfig.runDuration);
      lastPumpEpoch[w] = occ.epoch;
    }
  }
}

void runOneShotLogic() {
  if (!oneShot.armed) return;
  unsigned long nowEpoch = timeClient.getEpochTime();

  if (oneShot.lightEnabled && !oneShot.lightDone &&
      (long)oneShot.triggerEpoch - (long)oneShot.lightLeadMinutes * 60L - (long)nowEpoch <= 0) {
    triggerVoiceMonkey();
    oneShot.lightDone = true;
    saveOneShot();
  }

  if (oneShot.blindEnabled && !oneShot.blindDone && !blindManualActive &&
      (long)oneShot.triggerEpoch - (long)oneShot.blindLeadMinutes * 60L - (long)nowEpoch <= 0) {
    startBlindOpenRun();
    oneShot.blindDone = true;
    saveOneShot();
  }

  // Skip (don't mark done) while a manual pump override is active, so the
  // one-shot doesn't fight it for PUMP_PIN, it fires as soon as the
  // override is lifted, since nowEpoch only ever moves forward.
  if (oneShot.pumpEnabled && !oneShot.pumpDone && !manualOverride && nowEpoch >= oneShot.triggerEpoch) {
    startPumpRun(sysConfig.runDuration);
    oneShot.pumpDone = true;
    saveOneShot();
  }

  bool pumpDone  = !oneShot.pumpEnabled  || oneShot.pumpDone;
  bool lightDone = !oneShot.lightEnabled || oneShot.lightDone;
  bool blindDone = !oneShot.blindEnabled || oneShot.blindDone;
  if (nowEpoch >= oneShot.triggerEpoch && pumpDone && lightDone && blindDone) {
    oneShot.armed = false;
    oneShot.pumpDone = oneShot.lightDone = oneShot.blindDone = false;
    saveOneShot();
  }
}
