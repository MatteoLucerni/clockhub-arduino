#include "web_server.h"
#include "globals.h"
#include "scheduler.h"
#include "storage.h"
#include "time_utils.h"
#include "ota_manager.h"
#include "config.h"
#include "web_assets.h"
#include <Arduino.h>

static int pinFailCount = 0;
static unsigned long pinFirstFailTime = 0;
static const int PIN_MAX_ATTEMPTS = 5;
static const unsigned long PIN_LOCKOUT_MS = 300000UL;

static String parseParam(const String& req, const String& key, char terminator = '&') {
  int idx = req.indexOf(key);
  if (idx < 0) return "";
  int start = idx + key.length();
  int end = req.indexOf(terminator, start);
  if (end < 0) end = req.indexOf(' ', start);
  if (end < 0) return req.substring(start);
  return req.substring(start, end);
}

class BufferedClient {
public:
  explicit BufferedClient(WiFiClient& c) : client(c), len(0) {}
  void print(const String& s) { write(s.c_str(), s.length()); }
  void println(const String& s) { print(s); write("\r\n", 2); }
  void println() { write("\r\n", 2); }
  void writeBytes(const uint8_t* data, size_t n) { write((const char*)data, n); }
  void flush() {
    if (len > 0) {
      client.write((const uint8_t*)buf, len);
      len = 0;
    }
  }
private:
  void write(const char* data, size_t n) {
    while (n > 0) {
      size_t space = sizeof(buf) - len;
      size_t chunk = (n < space) ? n : space;
      memcpy(buf + len, data, chunk);
      len += chunk;
      data += chunk;
      n -= chunk;
      if (len == sizeof(buf)) flush();
    }
  }
  WiFiClient& client;
  static char buf[2048];
  size_t len;
};

char BufferedClient::buf[2048];

static String extractPinValue(const String& source, const String& key) {
  int idx = source.indexOf(key);
  if (idx < 0) return "";
  int start = idx + key.length();
  int end = start;
  while (end < (int)source.length()) {
    char c = source.charAt(end);
    if (c == '&' || c == ' ' || c == ';' || c == '\r' || c == '\n') break;
    end++;
  }
  return source.substring(start, end);
}

static String authCookieHeader() {
  return "Set-Cookie: pin=" + String(access_pin) + "; Max-Age=" + String(AUTH_COOKIE_MAX_AGE_SEC) + "; Path=/; HttpOnly; SameSite=Lax";
}

static const char* const SCHEDULE_NAMES[SCHEDULE_COUNT] = {"Weekdays", "Weekend"};

static bool deferredOtaRecheck = false;

static String queryParam(const String& line, const String& key) {
  int idx = line.indexOf("?" + key + "=");
  if (idx < 0) idx = line.indexOf("&" + key + "=");
  if (idx < 0) return "";
  return parseParam(line.substring(idx + 1), key + "=");
}

static bool intParam(const String& line, const String& key, long& out) {
  String v = queryParam(line, key);
  if (v.length() == 0 || v.length() > 9) return false;
  unsigned int i = (v.charAt(0) == '-') ? 1 : 0;
  if (i == v.length()) return false;
  for (; i < v.length(); i++) {
    if (!isDigit(v.charAt(i))) return false;
  }
  out = v.toInt();
  return true;
}

static String jsonEscape(const String& s) {
  String out = "";
  out.reserve(s.length() + 8);
  for (unsigned int i = 0; i < s.length(); i++) {
    char c = s.charAt(i);
    if (c == '"' || c == '\\') { out += '\\'; out += c; }
    else if (c == '\n') out += "\\n";
    else if ((uint8_t)c < 0x20) out += ' ';
    else out += c;
  }
  return out;
}

static String jsonStr(const String& s) {
  return "\"" + jsonEscape(s) + "\"";
}

static const char* jsonBool(bool b) {
  return b ? "true" : "false";
}

static const char* LOCKED_MSG = "Locked: an alarm is less than 1 hour away";
static const char* CLOCK_MSG = "Clock not synced yet. Try again in a minute.";

static String nextAlarmJson(unsigned long nowEpoch) {
  AlarmOccurrence next;
  if (!nextAlarm(nowEpoch, next)) return "null";

  long today = epochDayNumber(nowEpoch);
  String rel;
  if (next.dayNumber == today) rel = "Today";
  else if (next.dayNumber == today + 1) rel = "Tomorrow";
  else rel = daysOfWeek[dayOfWeekFromDayNumber(next.dayNumber)];

  const char* labels[3];
  unsigned long times[3];
  int count = 0;
  if (sysConfig.lightEnabled) { labels[count] = "Light"; times[count++] = next.epoch - (unsigned long)sysConfig.lightLeadMinutes * 60UL; }
  if (sysConfig.blindEnabled) { labels[count] = "Blind"; times[count++] = next.epoch - (unsigned long)sysConfig.blindLeadMinutes * 60UL; }
  if (sysConfig.pumpEnabled)  { labels[count] = "Pump";  times[count++] = next.epoch; }
  for (int i = 1; i < count; i++) {
    for (int j = i; j > 0 && times[j] < times[j - 1]; j--) {
      unsigned long t = times[j]; times[j] = times[j - 1]; times[j - 1] = t;
      const char* l = labels[j]; labels[j] = labels[j - 1]; labels[j - 1] = l;
    }
  }
  String chips = "";
  for (int i = 0; i < count; i++) {
    chips += String(i > 0 ? "," : "") + "[\"" + labels[i] + "\",\"" + formatEpochTime(times[i]) + "\"]";
  }

  const AlarmSchedule& sched = alarmSchedule(next.which);
  return "{\"w\":" + String(next.which) + ",\"ep\":" + String(next.epoch)
    + ",\"t\":\"" + formatTime(next.hour, next.minute) + "\",\"day\":" + jsonStr(rel + ", " + shortDate(next.dayNumber))
    + ",\"ch\":" + jsonBool(next.changed) + ",\"usual\":\"" + formatTime(sched.hour, sched.minute) + "\",\"chips\":[" + chips + "]}";
}

static String scheduleJson(int which, unsigned long nowEpoch) {
  const AlarmSchedule& sched = alarmSchedule(which);
  AlarmOccurrence target;
  bool hasTarget = sched.enabled && nextOccurrence(which, nowEpoch, true, target);
  AlarmOccurrence after;
  bool hasAfter = hasTarget && nextOccurrence(which, target.epoch, false, after);
  String t = formatTime(sched.hour, sched.minute);
  String note = "";
  if (hasTarget && target.skipped) note = "Skipping " + shortDate(target.dayNumber);
  else if (hasTarget && target.changed) note = shortDate(target.dayNumber) + " at " + formatTime(target.hour, target.minute) + " only";
  return "{\"on\":" + String(jsonBool(sched.enabled)) + ",\"t\":\"" + t + "\""
    + ",\"cur\":\"" + (hasTarget && target.changed ? formatTime(target.hour, target.minute) : t) + "\""
    + ",\"nx\":\"" + (hasTarget ? shortDate(target.dayNumber) : String("")) + "\""
    + ",\"nd\":" + String(hasTarget ? target.dayNumber : 0L)
    + ",\"sk\":" + jsonBool(hasTarget && target.skipped) + ",\"ch\":" + jsonBool(hasTarget && target.changed)
    + ",\"ag\":\"" + (hasAfter ? shortDate(after.dayNumber) : String("")) + "\""
    + ",\"note\":" + jsonStr(note) + "}";
}

static String stateJson() {
  unsigned long nowEpoch = timeClient.getEpochTime();
  bool locked = isScheduleLocked();
  int pos = currentBlindPosition();

  String j = "{\"now\":" + String(nowEpoch) + ",\"lock\":" + jsonBool(locked)
    + ",\"lockMsg\":" + jsonStr(locked ? scheduleErrorMsg : String(""))
    + ",\"next\":" + nextAlarmJson(nowEpoch)
    + ",\"sched\":[" + scheduleJson(SCHEDULE_WEEKDAY, nowEpoch) + "," + scheduleJson(SCHEDULE_WEEKEND, nowEpoch) + "]";

  j += ",\"act\":{\"pen\":" + String(jsonBool(sysConfig.pumpEnabled)) + ",\"dur\":" + String(sysConfig.runDuration)
    + ",\"len\":" + jsonBool(sysConfig.lightEnabled) + ",\"lead\":" + String(sysConfig.lightLeadMinutes)
    + ",\"ben\":" + jsonBool(sysConfig.blindEnabled) + ",\"blead\":" + String(sysConfig.blindLeadMinutes) + "}";

  j += ",\"motor\":{\"bopen\":" + String(sysConfig.blindOpenDuration) + ",\"bclose\":" + String(sysConfig.blindCloseDuration) + ",\"p\":[";
  for (int i = 0; i < 6; i++) j += String(i > 0 ? "," : "") + String(sysConfig.motorSlowdown[i]);
  j += "]},\"sld\":" + String(sysConfig.fallingAsleepMinutes);

  j += ",\"os\":{\"armed\":" + String(jsonBool(oneShot.armed)) + ",\"ep\":" + String(oneShot.triggerEpoch)
    + ",\"pen\":" + jsonBool(oneShot.pumpEnabled) + ",\"len\":" + jsonBool(oneShot.lightEnabled) + ",\"lead\":" + String(oneShot.lightLeadMinutes)
    + ",\"ben\":" + jsonBool(oneShot.blindEnabled) + ",\"blead\":" + String(oneShot.blindLeadMinutes) + "}";

  j += ",\"blind\":{\"pos\":" + String(pos) + ",\"dir\":" + String(blindManualActive ? blindManualDirection : 0)
    + ",\"lock\":" + jsonBool(isBlindClosingLocked()) + "}";

  j += ",\"pump\":{\"manual\":" + String(jsonBool(manualOverride)) + ",\"on\":" + jsonBool(digitalRead(PUMP_PIN) == HIGH) + "}";

  j += ",\"fw\":{\"cur\":" + jsonStr(FIRMWARE_VERSION) + ",\"upd\":" + jsonBool(otaUpdateAvailable)
    + ",\"latest\":" + jsonStr(otaLatestVersion) + ",\"err\":" + jsonStr(otaState == OTA_ERROR ? otaErrorMsg : String(""))
    + ",\"note\":" + jsonStr(otaCheckNote) + ",\"last\":\"" + (otaLastCheckEpoch > 0 ? formatEpochTime(otaLastCheckEpoch) : String("")) + "\""
    + ",\"applyLock\":" + jsonBool(locked || blindManualActive) + "}}";
  return j;
}

static bool alarmApi(const String& line, String& msg) {
  String op = queryParam(line, "op");
  long whichVal = -1;
  if (!intParam(line, "w", whichVal) || whichVal < 0 || whichVal >= SCHEDULE_COUNT) { msg = "Invalid request"; return false; }
  int which = (int)whichVal;
  if (!timeClient.isTimeSet()) { msg = CLOCK_MSG; return false; }
  if (isScheduleLocked()) { msg = LOCKED_MSG; return false; }

  unsigned long nowEpoch = timeClient.getEpochTime();
  AlarmSchedule& sched = alarmSchedule(which);
  AlarmOverride& ov = alarmOverrides.entries[which];
  String name = SCHEDULE_NAMES[which];

  if (op == "set") {
    long hVal = -1, mVal = -1;
    if (!intParam(line, "h", hVal) || !intParam(line, "m", mVal) || hVal < 0 || hVal > 23 || mVal < 0 || mVal > 59) { msg = "Invalid time"; return false; }
    int h = (int)hVal;
    int m = (int)mVal;

    if (queryParam(line, "s") == "next") {
      AlarmOccurrence target;
      if (!sched.enabled || !nextOccurrence(which, nowEpoch, true, target)) { msg = name + " alarm is off"; return false; }
      unsigned long newEpoch = (unsigned long)target.dayNumber * 86400UL + (unsigned long)h * 3600UL + (unsigned long)m * 60UL;
      if (newEpoch <= nowEpoch) { msg = formatTime(h, m) + " has already passed. Pick a later time."; return false; }
      releaseAlarmOverride(which, nowEpoch);
      if (h == sched.hour && m == sched.minute) {
        msg = shortDate(target.dayNumber) + " back to " + formatTime(h, m);
      } else {
        ov = {true, false, target.dayNumber, h, m};
        msg = "Only " + shortDate(target.dayNumber) + " set to " + formatTime(h, m);
      }
      saveAlarmOverrides();
      return true;
    }

    sched.hour = h;
    sched.minute = m;
    sched.enabled = true;
    if (ov.active && !ov.skip) {
      releaseAlarmOverride(which, nowEpoch);
      saveAlarmOverrides();
    }
    saveConfig();
    msg = name + " alarm set to " + formatTime(h, m);
    return true;
  }

  if (op == "skip") {
    AlarmOccurrence target;
    if (!sched.enabled || !nextOccurrence(which, nowEpoch, true, target)) { msg = name + " alarm is off"; return false; }
    if (target.skipped) { msg = shortDate(target.dayNumber) + " is already skipped"; return false; }
    releaseAlarmOverride(which, nowEpoch);
    ov = {true, true, target.dayNumber, sched.hour, sched.minute};
    saveAlarmOverrides();
    msg = shortDate(target.dayNumber) + " skipped";
    return true;
  }

  if (op == "off") {
    sched.enabled = false;
    releaseAlarmOverride(which, nowEpoch);
    saveConfig();
    saveAlarmOverrides();
    msg = name + " alarm off";
    return true;
  }

  if (op == "on") {
    sched.enabled = true;
    saveConfig();
    msg = name + " alarm on";
    return true;
  }

  if (op == "restore") {
    if (ov.active) {
      releaseAlarmOverride(which, nowEpoch);
      saveAlarmOverrides();
    }
    msg = name + " back to " + formatTime(sched.hour, sched.minute);
    return true;
  }

  msg = "Invalid request";
  return false;
}

static bool settingApi(const String& line, String& msg) {
  String field = queryParam(line, "f");
  long v = 0;
  if (field.length() == 0 || !intParam(line, "v", v)) { msg = "Invalid request"; return false; }

  if (field == "sld") {
    sysConfig.fallingAsleepMinutes = (int)max(0L, v);
    saveConfig();
    msg = "Saved";
    return true;
  }
  if (isScheduleLocked()) { msg = LOCKED_MSG; return false; }

  if (field == "pen")         sysConfig.pumpEnabled        = (v != 0);
  else if (field == "len")    sysConfig.lightEnabled       = (v != 0);
  else if (field == "ben")    sysConfig.blindEnabled       = (v != 0);
  else if (field == "dur")    sysConfig.runDuration        = (int)max(1L, v);
  else if (field == "lead")   sysConfig.lightLeadMinutes   = (int)max(0L, v);
  else if (field == "blead")  sysConfig.blindLeadMinutes   = (int)max(0L, v);
  else if (field == "bopen")  sysConfig.blindOpenDuration  = (int)max(1L, v);
  else if (field == "bclose") sysConfig.blindCloseDuration = (int)max(1L, v);
  else if (field.length() == 2 && field.charAt(0) == 'p' && field.charAt(1) >= '0' && field.charAt(1) <= '5') {
    sysConfig.motorSlowdown[field.charAt(1) - '0'] = (uint8_t)constrain(v, 0L, 100L);
  }
  else { msg = "Invalid request"; return false; }

  saveConfig();
  msg = "Saved";
  return true;
}

static bool oneShotApi(const String& line, String& msg) {
  String op = queryParam(line, "op");
  if (op == "cancel") {
    if (oneShot.armed) {
      oneShot.armed = false;
      oneShot.pumpDone = oneShot.lightDone = oneShot.blindDone = false;
      saveOneShot();
    }
    msg = "One-shot cancelled";
    return true;
  }
  if (op != "arm") { msg = "Invalid request"; return false; }
  if (!timeClient.isTimeSet()) { msg = CLOCK_MSG; return false; }

  if (isScheduleLocked()) { msg = LOCKED_MSG; return false; }
  // !oneShot.armed guards against a stale page (e.g. a second tab still
  // showing the arm form) silently clobbering an already-armed one-shot.
  if (oneShot.armed) { msg = "A one-shot alarm is already armed"; return false; }
  long hours = 0, minutes = 0;
  if (!intParam(line, "h", hours) || !intParam(line, "m", minutes) || hours < 0 || hours > 23 || minutes < 0 || minutes > 59) { msg = "Use 0-23 hours and 0-59 minutes"; return false; }
  long lightLead = oneShot.lightLeadMinutes, blindLead = oneShot.blindLeadMinutes;
  if ((queryParam(line, "lead").length() > 0 && !intParam(line, "lead", lightLead))
      || (queryParam(line, "blead").length() > 0 && !intParam(line, "blead", blindLead))) { msg = "Invalid lead time"; return false; }
  long totalMin = hours * 60L + minutes;
  bool pE = queryParam(line, "pen") == "1";
  bool lE = queryParam(line, "len") == "1";
  bool bE = queryParam(line, "ben") == "1";
  if (totalMin <= 0) { msg = "Set a delay first"; return false; }
  if (!pE && !lE && !bE) { msg = "Turn on at least one action"; return false; }

  oneShot.armed        = true;
  oneShot.triggerEpoch = timeClient.getEpochTime() + (unsigned long)totalMin * 60UL;
  oneShot.pumpEnabled  = pE;
  oneShot.lightEnabled = lE;
  oneShot.blindEnabled = bE;
  oneShot.lightLeadMinutes = (int)max(0L, lightLead);
  oneShot.blindLeadMinutes = (int)max(0L, blindLead);
  oneShot.pumpDone = oneShot.lightDone = oneShot.blindDone = false;
  saveOneShot();
  msg = "One-shot armed for " + formatEpochTime(oneShot.triggerEpoch);
  return true;
}

static bool blindApi(const String& line, String& msg) {
  String op = queryParam(line, "op");
  if (op == "open") {
    int curPos    = currentBlindPosition();
    if (curPos == -1) curPos = 0;
    int remainPct = 100 - curPos;
    if (remainPct > 0) {
      if (blindManualActive && blindManualDirection == -1) delay(300);
      blindRunStartPos     = curPos;
      blindManualActive    = true;
      blindManualDirection = 1;
      blindRunStartMs      = millis();
      blindRunFullMs       = (unsigned long)sysConfig.blindOpenDuration * 1000UL;
      blindRunTotalMs      = blindRunFullMs * (unsigned long)remainPct / 100UL;
      msg = "Opening the blind";
      return true;
    }
    pendingAnnounceMsg   = "The blind is already open";
    msg = "The blind is already open";
    return false;
  }

  if (isBlindClosingLocked()) {
    pendingAnnounceMsg = "Blind locked: alarm window active";
    msg = "Blind locked: alarm window active";
    return false;
  }

  if (op == "close") {
    int curPos    = currentBlindPosition();
    if (curPos == -1) curPos = 100;
    int remainPct = curPos;
    if (remainPct > 0) {
      if (blindManualActive && blindManualDirection == 1) delay(300);
      blindRunStartPos     = curPos;
      blindManualActive    = true;
      blindManualDirection = -1;
      blindRunStartMs      = millis();
      blindRunFullMs       = (unsigned long)sysConfig.blindCloseDuration * 1000UL;
      blindRunTotalMs      = blindRunFullMs * (unsigned long)remainPct / 100UL;
      msg = "Closing the blind";
      return true;
    }
    pendingAnnounceMsg   = "The blind is already closed";
    msg = "The blind is already closed";
    return false;
  }

  if (op == "stop") {
    if (blindManualActive) {
      blindPositionPct = currentBlindPosition();
      saveBlindPosition();
    }
    blindManualActive    = false;
    blindManualDirection = 0;
    msg = "Blind stopped";
    return true;
  }

  if (op == "pos") {
    long posVal = -1;
    if (!intParam(line, "pos", posVal)) { msg = "Invalid request"; return false; }
    blindManualActive    = false;
    blindManualDirection = 0;
    blindPositionPct     = (int)constrain(posVal, 0L, 100L);
    saveBlindPosition();
    msg = blindPositionPct == 0 ? "Position set to closed" : "Position set to open";
    return true;
  }

  msg = "Invalid request";
  return false;
}

static bool pumpApi(const String& line, String& msg) {
  String op = queryParam(line, "op");
  if (op == "start") {
    manualOverride = true;
    msg = "Pump running";
    return true;
  }
  if (op == "stop") {
    manualOverride = false;
    digitalWrite(PUMP_PIN, LOW);
    msg = "Pump stopped";
    return true;
  }
  msg = "Invalid request";
  return false;
}

static bool otaApi(const String& line, String& msg) {
  String op = queryParam(line, "op");
  if (op == "check") {
    if (otaCheckBusy()) {
      otaCheckNote = "Device busy (pump or blind running). Try again shortly.";
      msg = otaCheckNote;
      return false;
    }
    checkForUpdateNow(2);
    if (otaCheckNote.length() > 0) { msg = otaCheckNote; return false; }
    msg = otaUpdateAvailable ? "Update available: " + otaLatestVersion : String("Firmware is up to date");
    return true;
  }
  if (op == "dismiss") {
    otaState = OTA_IDLE;
    otaErrorMsg = "";
    otaCheckNote = "";
    msg = "Dismissed";
    return true;
  }
  msg = "Invalid request";
  return false;
}

static void sendJson(BufferedClient& out, const char* status, const String& body) {
  out.println(String("HTTP/1.1 ") + status);
  out.println("Content-Type: application/json");
  out.println("Cache-Control: no-store");
  out.println("Connection: close");
  out.println();
  out.print(body);
}

static void handleApi(BufferedClient& out, const String& line) {
  if (line.indexOf("GET /api/state") >= 0) {
    sendJson(out, "200 OK", "{\"ok\":true,\"state\":" + stateJson() + "}");
    return;
  }

  String msg = "";
  bool ok = false;
  if (line.indexOf("GET /api/alarm") >= 0)        ok = alarmApi(line, msg);
  else if (line.indexOf("GET /api/set") >= 0)     ok = settingApi(line, msg);
  else if (line.indexOf("GET /api/oneshot") >= 0) ok = oneShotApi(line, msg);
  else if (line.indexOf("GET /api/blind") >= 0)   ok = blindApi(line, msg);
  else if (line.indexOf("GET /api/pump") >= 0)    ok = pumpApi(line, msg);
  else if (line.indexOf("GET /api/ota") >= 0)     ok = otaApi(line, msg);
  else {
    sendJson(out, "404 Not Found", "{\"ok\":false,\"msg\":\"Unknown endpoint\"}");
    return;
  }

  sendJson(out, "200 OK", "{\"ok\":" + String(jsonBool(ok)) + ",\"msg\":" + jsonStr(msg) + ",\"state\":" + stateJson() + "}");
}

static void serveAsset(BufferedClient& out, const char* contentType, const uint8_t* data, size_t len) {
  out.println("HTTP/1.1 200 OK");
  out.println(String("Content-Type: ") + contentType);
  out.println("Content-Encoding: gzip");
  out.println("Content-Length: " + String((unsigned long)len));
  out.println("Cache-Control: public, max-age=31536000, immutable");
  out.println("Connection: close");
  out.println();
  out.writeBytes(data, len);
}

static void serveShell(BufferedClient& out, const String& pinParam) {
  out.println("HTTP/1.1 200 OK");
  out.println("Content-Type: text/html; charset=utf-8");
  out.println("Cache-Control: no-store");
  out.println(authCookieHeader());
  out.println("Connection: close");
  out.println();
  out.print("<!DOCTYPE html><html lang=\"en\"><head><meta charset=\"UTF-8\">"
    "<meta name=\"viewport\" content=\"width=device-width, initial-scale=1, viewport-fit=cover\">"
    "<meta name=\"color-scheme\" content=\"light dark\"><link rel=\"icon\" href=\"data:,\"><title>ClockHub</title>"
    "<link rel=\"stylesheet\" href=\"/app.css?v=" WEB_ASSETS_VERSION "\"></head><body>"
    "<div class=\"wrap\" id=\"app\"></div><div id=\"toast\" role=\"status\" aria-live=\"polite\"></div>"
    "<div id=\"ov\"><div id=\"sh\" role=\"dialog\" aria-modal=\"true\"></div></div><script>var P='");
  out.print(pinParam);
  out.print("',ST=");
  out.print(stateJson());
  out.println(";</script><script src=\"/app.js?v=" WEB_ASSETS_VERSION "\"></script></body></html>");
}

static void servePinPage(BufferedClient& client, const String& errorMsg = "", bool locked = false, bool clearStaleCookie = false) {
  client.println("HTTP/1.1 200 OK");
  client.println("Content-type:text/html");
  if (clearStaleCookie) {
    client.println("Set-Cookie: pin=; Max-Age=0; Path=/");
  }
  client.println("Connection: close");
  client.println();
  client.println("<!DOCTYPE html><html><head><meta charset=\"UTF-8\"><meta name=\"viewport\" content=\"width=device-width, initial-scale=1\"><link rel=\"icon\" href=\"data:,\">");
  client.println("<style>body{font-family:-apple-system,system-ui,sans-serif;text-align:center;margin:0;padding:40px 10px;background-color:#efeff4;}.card{background:white;padding:30px;margin:60px auto;max-width:300px;border-radius:12px;box-shadow:0 2px 5px rgba(0,0,0,0.05);}h2{font-size:1.2rem;color:#333;margin-bottom:20px;}#pinInput{padding:12px;width:100%;text-align:center;font-size:26px;letter-spacing:10px;border:1px solid #ccc;border-radius:6px;box-sizing:border-box;margin-bottom:15px;caret-color:transparent;}.error{background:#ff3b30;color:white;padding:10px;border-radius:8px;margin-bottom:15px;font-size:0.9rem;}</style>");
  client.println("</head><body><div class=\"card\"><h2>ClockHub</h2>");
  if (errorMsg.length() > 0) {
    client.println("<div class=\"error\">" + errorMsg + "</div>");
  } else {
    client.println("<p style=\"color:#888;font-size:0.9rem;margin-bottom:15px\">Enter PIN to access</p>");
  }
  if (!locked) {
    client.println("<form id=\"pinForm\" action=\"/\" method=\"GET\">");
    client.println("<input type=\"text\" id=\"pinInput\" inputmode=\"numeric\" placeholder=\"PIN\" autocomplete=\"off\" autocorrect=\"off\" autocapitalize=\"off\" spellcheck=\"false\" autofocus>");
    client.println("<input type=\"hidden\" name=\"pin\" id=\"pinHidden\">");
    client.println("</form>");
    client.println("<script>");
    client.println("var pin='',timer=null,dot=String.fromCharCode(8226);");
    client.println("var inp=document.getElementById('pinInput');");
    client.println("var hid=document.getElementById('pinHidden');");
    client.println("inp.addEventListener('input',function(){");
    client.println("  var raw=this.value;");
    client.println("  if(raw.length>pin.length){");
    client.println("    pin+=raw.slice(pin.length).replace(/[^0-9]/g,'');");
    client.println("  } else {");
    client.println("    pin=pin.slice(0,raw.length);");
    client.println("  }");
    client.println("  this.value=dot.repeat(pin.length);");
    client.println("  hid.value=pin;");
    client.println("  clearTimeout(timer);");
    client.println("  if(pin.length>0) timer=setTimeout(function(){document.getElementById('pinForm').submit();},1500);");
    client.println("});");
    client.println("</script>");
  }
  client.println("</div></body></html>");
}

void handleWebRequest() {
  WiFiClient client = server.available();
  if (!client) return;
  lastWebActivityMs = millis();

  String currentLine = "";
  String request = "";
  unsigned long requestStartMs = millis();

  while (client.connected()) {
    unsigned long elapsed = millis() - requestStartMs;
    if (elapsed > HTTP_REQUEST_TIMEOUT_MS) break;
    if (request.length() == 0 && elapsed > HTTP_FIRSTBYTE_TIMEOUT_MS) break;
    if (client.available()) {
      char c = client.read();
      request += c;
      if (c == '\n') {
        if (currentLine.length() == 0) {
          BufferedClient out(client);

          int reqLineEnd = request.indexOf('\n');
          String requestLine = (reqLineEnd > 0) ? request.substring(0, reqLineEnd) : request;

          if (requestLine.indexOf("GET /favicon") >= 0 || requestLine.indexOf("GET /apple-touch-icon") >= 0) {
            out.println("HTTP/1.1 404 Not Found");
            out.println("Connection: close");
            out.println();
            out.flush();
            break;
          }

          if (requestLine.startsWith("GET /app.css")) {
            serveAsset(out, "text/css; charset=utf-8", APP_CSS_GZ, APP_CSS_GZ_LEN);
            out.flush();
            break;
          }
          if (requestLine.startsWith("GET /app.js")) {
            serveAsset(out, "application/javascript; charset=utf-8", APP_JS_GZ, APP_JS_GZ_LEN);
            out.flush();
            break;
          }

          String urlPin = extractPinValue(requestLine, "pin=");
          String cookiePin = "";
          int cookieIdx = request.indexOf("Cookie:");
          if (cookieIdx >= 0) {
            int cookieEnd = request.indexOf('\n', cookieIdx);
            String cookieLine = (cookieEnd > 0) ? request.substring(cookieIdx, cookieEnd) : request.substring(cookieIdx);
            cookiePin = extractPinValue(cookieLine, "pin=");
          }
          bool isPinValid = (urlPin.length() > 0 && urlPin == String(access_pin))
            || (cookiePin.length() > 0 && cookiePin == String(access_pin));

          if (request.indexOf("GET /LOGIN") >= 0) {
            if (isPinValid) {
              out.println("HTTP/1.1 302 Found");
              out.println("Location: /?pin=" + String(access_pin));
              out.println(authCookieHeader());
              out.println("Connection: close");
              out.println();
            } else {
              servePinPage(out);
            }
            out.flush();
            break;
          }

          if (!isPinValid && request.indexOf("GET /CHECK_LOCK") < 0) {
            bool hasUrlPin = (urlPin.length() > 0);
            bool hasStaleCookie = (cookiePin.length() > 0);

            if (pinFailCount > 0 && (millis() - pinFirstFailTime) >= PIN_LOCKOUT_MS) {
              pinFailCount = 0;
            }

            if (requestLine.indexOf("GET /api/") >= 0) {
              if (hasUrlPin && pinFailCount < PIN_MAX_ATTEMPTS) {
                if (pinFailCount == 0) pinFirstFailTime = millis();
                pinFailCount++;
              }
              sendJson(out, "401 Unauthorized", "{\"ok\":false,\"auth\":false}");
              out.flush();
              break;
            }

            if (pinFailCount >= PIN_MAX_ATTEMPTS) {
              int minsLeft = (int)((PIN_LOCKOUT_MS - (millis() - pinFirstFailTime)) / 60000) + 1;
              servePinPage(out, "Too many attempts. Try again in " + String(minsLeft) + " min.", true, hasStaleCookie);
            } else if (hasUrlPin) {
              if (pinFailCount == 0) pinFirstFailTime = millis();
              pinFailCount++;
              int remaining = PIN_MAX_ATTEMPTS - pinFailCount;
              if (remaining > 0) {
                servePinPage(out, "Incorrect PIN. Remaining attempts: " + String(remaining), false, hasStaleCookie);
              } else {
                servePinPage(out, "Too many attempts. Try again in 5 min.", true, hasStaleCookie);
              }
            } else {
              servePinPage(out, "", false, hasStaleCookie);
            }
            out.flush();
            break;
          }

          pinFailCount = 0;

          String pinParam = "pin=" + String(access_pin);

          if (request.indexOf("GET /CHECK_LOCK") >= 0) {
            out.println("HTTP/1.1 200 OK");
            out.println("Content-type:text/plain");
            out.println("Connection: close");
            out.println();
            out.print(isScheduleLocked() ? "1" : "0");
            out.flush();
            break;
          }

          if (requestLine.indexOf("GET /api/") >= 0) {
            handleApi(out, requestLine);
            out.flush();
            break;
          }

          if (request.indexOf("GET /OTA_APPLY") >= 0) {
            if (isScheduleLocked() || blindManualActive) {
              // Redirect instead of rendering the dashboard as the response to
              // this URL, otherwise the browser's address bar stays on
              // "/OTA_APPLY?..." and a later reload would re-attempt the apply.
              out.println("HTTP/1.1 302 Found");
              out.println("Location: /?" + pinParam);
              out.println("Connection: close");
              out.println();
              out.flush();
              break;
            }
            // Send a self-reloading "updating" page, close this socket, then free
            // the ESP32's other sockets (the :80 listener and the NTP UDP socket)
            // before starting the OTA. The OTAUpdate examples run the OTA in a clean
            // network state right after WiFi connect; with our web server and NTP
            // sockets still open, the apply step (which resets the modem) hangs.
            // Closing the browser socket first also gives it a real response instead
            // of retrying /OTA_APPLY (which caused a reboot loop). On success
            // startOtaUpdate() reboots and never returns; on failure we restore the
            // services so the dashboard keeps working (the OTA_ERROR state is then
            // shown when this page reloads).
            out.println("HTTP/1.1 200 OK");
            out.println("Content-type:text/html");
            out.println("Connection: close");
            out.println();
            out.println("<!DOCTYPE html><html><head><meta charset=\"utf-8\">"
              "<meta http-equiv=\"refresh\" content=\"180;url=/?" + pinParam + "\">"
              "<title>Updating...</title></head>"
              "<body style=\"font-family:sans-serif;text-align:center;padding-top:40px\">"
              "<h2>Firmware update in progress...</h2>"
              "<p>The device is downloading and applying the new firmware, then it will reboot.</p>"
              "<p>This page returns to the dashboard automatically as soon as the device is back online.</p>"
              "<script>function n(){setTimeout(p,4000);}"
              "function p(){fetch('/CHECK_LOCK',{cache:'no-store'}).then(function(r){"
              "if(r.ok){location.replace('/?" + pinParam + "');}else{n();}}).catch(n);}"
              "setTimeout(p,20000);</script>"
              "</body></html>");
            out.flush();
            client.flush();
            client.stop();
            server.end();     // free the :80 listening socket
            ntpUDP.stop();    // free the NTP UDP socket
            delay(100);       // let the socket teardown settle before the OTA
            if (!startOtaUpdate()) {
              // OTA failed (success reboots the device), restore network services.
              server.begin();
              timeClient.begin();
            }
            return;
          }

          // Force a fresh OTA check on a real dashboard load while there's
          // OTA state worth re-verifying (a pending update or a failed apply) -
          // otherwise the card stays stuck showing "UPDATE NOW"/the old error
          // until the next periodic check (up to OTA_CHECK_INTERVAL) or a manual
          // "Check for updates" tap. Skipped when everything's already idle, and
          // throttled to at most once per OTA_DASHBOARD_RECHECK_MS, so page
          // loads don't pay a blocking HTTPS round-trip every time.
          if ((otaState == OTA_ERROR || otaUpdateAvailable)
              && (millis() - lastOtaCheck >= OTA_DASHBOARD_RECHECK_MS)
              && !otaCheckBusy()) {
            deferredOtaRecheck = true;
          }
          serveShell(out, pinParam);
          out.flush();
          break;

        } else {
          currentLine = "";
        }
      } else if (c != '\r') {
        currentLine += c;
      }
    }
  }
  client.stop();
  if (deferredOtaRecheck) {
    deferredOtaRecheck = false;
    checkForUpdateNow(1);
  }
}
