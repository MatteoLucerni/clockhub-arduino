#pragma once

#include <Arduino.h>

String formatTime(int h, int m);
String formatEpochTime(unsigned long epoch);
long epochDayNumber(unsigned long epoch);
int dayOfWeekFromDayNumber(long dayNumber);
String shortDate(long dayNumber);
String longDate(long dayNumber);

// Returns UTC offset in seconds for Italy (Europe/Rome):
// 7200 during CEST (last Sun March → last Sun October), else 3600 (CET).
int getItalyUTCOffset(unsigned long epochUTC);
