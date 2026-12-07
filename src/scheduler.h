#pragma once

#include "types.h"

bool isScheduleLocked();
bool isBlindClosingLocked();
void runAlarmLogic();
void runOneShotLogic();
int  currentBlindPosition();
AlarmSchedule& alarmSchedule(int which);
bool nextOccurrence(int which, unsigned long afterEpoch, bool includeSkipped, AlarmOccurrence& out);
bool nextAlarm(unsigned long afterEpoch, AlarmOccurrence& out);
void releaseAlarmOverride(int which, unsigned long nowEpoch);
