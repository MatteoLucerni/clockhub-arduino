#include "time_utils.h"
#include "globals.h"

static unsigned long lastSundayEpoch(int year, int month) {
  static const int daysInMonth[] = {31,28,31,30,31,30,31,31,30,31,30,31};
  bool leap = (year % 4 == 0 && (year % 100 != 0 || year % 400 == 0));

  unsigned long days = 0;
  for (int y = 1970; y < year; y++) {
    bool ly = (y % 4 == 0 && (y % 100 != 0 || y % 400 == 0));
    days += ly ? 366 : 365;
  }
  for (int m = 0; m < month - 1; m++) {
    days += daysInMonth[m] + (m == 1 && leap ? 1 : 0);
  }
  int lastDay = daysInMonth[month - 1] + (month == 2 && leap ? 1 : 0);
  unsigned long lastDayAbs = days + lastDay - 1;
  int dow = (lastDayAbs + 4) % 7;
  unsigned long lastSunday = lastDayAbs - dow;

  return lastSunday * 86400UL + 3600UL;
}

int getItalyUTCOffset(unsigned long epochUTC) {
  int year = 1970;
  unsigned long rem = epochUTC;
  while (true) {
    bool leap = (year % 4 == 0 && (year % 100 != 0 || year % 400 == 0));
    unsigned long sy = (leap ? 366UL : 365UL) * 86400UL;
    if (rem < sy) break;
    rem -= sy;
    year++;
  }

  unsigned long dstStart = lastSundayEpoch(year, 3);
  unsigned long dstEnd   = lastSundayEpoch(year, 10);

  return (epochUTC >= dstStart && epochUTC < dstEnd) ? 7200 : 3600;
}

String formatTime(int h, int m) {
  char buffer[6];
  sprintf(buffer, "%02d:%02d", h, m);
  return String(buffer);
}

static const char* const SHORT_DAYS[] = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};
static const char* const SHORT_MONTHS[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};

long epochDayNumber(unsigned long epoch) {
  return (long)(epoch / 86400UL);
}

int dayOfWeekFromDayNumber(long dayNumber) {
  return (int)((dayNumber + 4) % 7);
}

static void civilFromDays(long z, int& year, int& month, int& day) {
  z += 719468;
  long era = (z >= 0 ? z : z - 146096) / 146097;
  unsigned long doe = (unsigned long)(z - era * 146097);
  unsigned long yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
  unsigned long doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
  unsigned long mp = (5 * doy + 2) / 153;
  day = (int)(doy - (153 * mp + 2) / 5 + 1);
  month = (int)(mp < 10 ? mp + 3 : mp - 9);
  year = (int)((long)yoe + era * 400 + (month <= 2 ? 1 : 0));
}

String shortDate(long dayNumber) {
  int y, m, d;
  civilFromDays(dayNumber, y, m, d);
  return String(SHORT_DAYS[dayOfWeekFromDayNumber(dayNumber)]) + " " + String(d) + " " + SHORT_MONTHS[m - 1];
}

String longDate(long dayNumber) {
  int y, m, d;
  civilFromDays(dayNumber, y, m, d);
  return String(daysOfWeek[dayOfWeekFromDayNumber(dayNumber)]) + " " + String(d) + " " + SHORT_MONTHS[m - 1];
}

String formatEpochTime(unsigned long epoch) {
  unsigned long secOfDay = epoch % 86400UL;
  return formatTime((int)(secOfDay / 3600UL), (int)((secOfDay % 3600UL) / 60UL));
}
