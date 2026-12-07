#include "web_server.h"
#include "globals.h"
#include "scheduler.h"
#include "storage.h"
#include "time_utils.h"
#include "ota_manager.h"
#include "config.h"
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

static String flashNotice = "";

static const char* const SCHEDULE_NAMES[SCHEDULE_COUNT]    = {"Weekdays", "Weekend"};
static const char* const SCHEDULE_DAYS[SCHEDULE_COUNT]     = {"Mon-Fri", "Sat-Sun"};
static const char* const SCHEDULE_KINDS[SCHEDULE_COUNT]    = {"weekday", "weekend"};
static const char* const SCHEDULE_EVERY[SCHEDULE_COUNT]    = {"Every weekday (Mon-Fri)", "Every weekend day (Sat-Sun)"};
static const char* const SCHEDULE_OFF_ALL[SCHEDULE_COUNT]  = {"Turn off all weekdays", "Turn off the weekend"};

static String queryParam(const String& line, const String& key) {
  int idx = line.indexOf("?" + key + "=");
  if (idx < 0) idx = line.indexOf("&" + key + "=");
  if (idx < 0) return "";
  return parseParam(line.substring(idx + 1), key + "=");
}

static void handleAlarmRoute(const String& line) {
  String whichVal = queryParam(line, "w");
  if (whichVal.length() == 0) return;
  int which = whichVal.toInt();
  if (which < 0 || which >= SCHEDULE_COUNT) return;
  if (isScheduleLocked()) {
    flashNotice = "Locked: an alarm is less than 1 hour away";
    return;
  }

  unsigned long nowEpoch = timeClient.getEpochTime();
  AlarmSchedule& sched = alarmSchedule(which);
  AlarmOverride& ov = alarmOverrides.entries[which];
  String name = SCHEDULE_NAMES[which];

  if (line.indexOf("GET /ALARM_SET") >= 0) {
    String hVal = queryParam(line, "h");
    String mVal = queryParam(line, "m");
    if (hVal.length() == 0 || mVal.length() == 0) return;
    int h = hVal.toInt();
    int m = mVal.toInt();
    if (h < 0 || h > 23 || m < 0 || m > 59) return;

    if (queryParam(line, "s") == "next") {
      AlarmOccurrence target;
      if (!sched.enabled || !nextOccurrence(which, nowEpoch, true, target)) return;
      unsigned long newEpoch = (unsigned long)target.dayNumber * 86400UL + (unsigned long)h * 3600UL + (unsigned long)m * 60UL;
      if (newEpoch <= nowEpoch) {
        flashNotice = formatTime(h, m) + " has already passed. Pick a later time.";
        return;
      }
      releaseAlarmOverride(which, nowEpoch);
      if (h == sched.hour && m == sched.minute) {
        flashNotice = shortDate(target.dayNumber) + " back to " + formatTime(h, m);
      } else {
        ov = {true, false, target.dayNumber, h, m};
        flashNotice = "Only " + shortDate(target.dayNumber) + " set to " + formatTime(h, m);
      }
      saveAlarmOverrides();
    } else {
      sched.hour = h;
      sched.minute = m;
      sched.enabled = true;
      if (ov.active && !ov.skip) {
        releaseAlarmOverride(which, nowEpoch);
        saveAlarmOverrides();
      }
      saveConfig();
      flashNotice = name + " alarm set to " + formatTime(h, m);
    }
  }
  else if (line.indexOf("GET /ALARM_SKIP") >= 0) {
    AlarmOccurrence target;
    if (!sched.enabled || !nextOccurrence(which, nowEpoch, true, target) || target.skipped) return;
    releaseAlarmOverride(which, nowEpoch);
    ov = {true, true, target.dayNumber, sched.hour, sched.minute};
    saveAlarmOverrides();
    flashNotice = shortDate(target.dayNumber) + " skipped";
  }
  else if (line.indexOf("GET /ALARM_OFF") >= 0) {
    sched.enabled = false;
    releaseAlarmOverride(which, nowEpoch);
    saveConfig();
    saveAlarmOverrides();
    flashNotice = name + " alarm off";
  }
  else if (line.indexOf("GET /ALARM_ON") >= 0) {
    sched.enabled = true;
    saveConfig();
    flashNotice = name + " alarm on";
  }
  else if (line.indexOf("GET /ALARM_RESTORE") >= 0) {
    if (ov.active) {
      releaseAlarmOverride(which, nowEpoch);
      saveAlarmOverrides();
      flashNotice = name + " back to " + formatTime(sched.hour, sched.minute);
    }
  }
}

static String applySetting(const String& line) {
  String field = queryParam(line, "f");
  String valStr = queryParam(line, "v");
  if (field.length() == 0 || valStr.length() == 0) return "ERR";
  long v = valStr.toInt();

  if (field == "sld") {
    sysConfig.fallingAsleepMinutes = (int)max(0L, v);
    saveConfig();
    return "OK";
  }
  if (isScheduleLocked()) return "LOCKED";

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
  else return "ERR";

  saveConfig();
  return "OK";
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

// Returns true if the request matched an action route (so the caller should
// redirect to the clean dashboard URL instead of rendering it as the response
// to the action URL itself), false for a plain dashboard load (no route
// matched). Redirecting afterwards keeps the browser's address bar/history on
// "/?pin=..." instead of e.g. "/ARM_ONESHOT?...&osH=0&osM=20...", so a later
// reload (manual, or the dashboard's own /CHECK_LOCK polling) can never
// silently replay an already-handled action, this previously caused a
// one-shot alarm to immediately re-arm itself after firing, since
// disarming changes the lock state, which triggers the polling reload.
static bool handleRoutes(const String& request) {
  bool matched = request.indexOf("GET /TOGGLE") >= 0
    || request.indexOf("GET /ALARM_") >= 0
    || request.indexOf("GET /ARM_ONESHOT") >= 0
    || request.indexOf("GET /CANCEL_ONESHOT") >= 0
    || request.indexOf("GET /BLIND_OPEN") >= 0
    || request.indexOf("GET /BLIND_CLOSE") >= 0
    || request.indexOf("GET /BLIND_STOP") >= 0
    || request.indexOf("GET /BLIND_FORCE_POS") >= 0
    || request.indexOf("GET /OTA_CHECK") >= 0
    || request.indexOf("GET /OTA_DISMISS") >= 0;

  if (request.indexOf("GET /TOGGLE") >= 0) {
    manualOverride = !manualOverride;
    if (!manualOverride) digitalWrite(PUMP_PIN, LOW);
  }
  else if (request.indexOf("GET /ALARM_") >= 0) {
    int lineEnd = request.indexOf('\n');
    handleAlarmRoute((lineEnd > 0) ? request.substring(0, lineEnd) : request);
  }
  else if (request.indexOf("GET /ARM_ONESHOT") >= 0) {
    // !oneShot.armed guards against a stale page (e.g. a second tab still
    // showing the arm form) silently clobbering an already-armed one-shot.
    if (!isScheduleLocked() && !oneShot.armed) {
      int hoursFromNow   = parseParam(request, "osH=").toInt();
      int minutesFromNow = parseParam(request, "osM=").toInt();
      int totalMin = hoursFromNow * 60 + minutesFromNow;
      bool pE = (request.indexOf("&ospen=") >= 0);
      bool lE = (request.indexOf("&oslen=") >= 0);
      bool bE = (request.indexOf("&osben=") >= 0);
      if (totalMin > 0 && (pE || lE || bE)) {
        oneShot.armed        = true;
        oneShot.triggerEpoch = timeClient.getEpochTime() + (unsigned long)totalMin * 60UL;
        oneShot.pumpEnabled  = pE;
        oneShot.lightEnabled = lE;
        oneShot.blindEnabled = bE;
        String lLead = parseParam(request, "oslead=");
        String bLead = parseParam(request, "osblead=");
        if (lLead.length() > 0) oneShot.lightLeadMinutes = lLead.toInt();
        if (bLead.length() > 0) oneShot.blindLeadMinutes = bLead.toInt();
        oneShot.pumpDone = oneShot.lightDone = oneShot.blindDone = false;
        saveOneShot();
        flashNotice = "One-shot armed for " + formatEpochTime(oneShot.triggerEpoch);
      }
    }
  }
  else if (request.indexOf("GET /CANCEL_ONESHOT") >= 0) {
    if (oneShot.armed) {
      oneShot.armed = false;
      oneShot.pumpDone = oneShot.lightDone = oneShot.blindDone = false;
      saveOneShot();
      flashNotice = "One-shot cancelled";
    }
  }
  else if (request.indexOf("GET /BLIND_OPEN") >= 0) {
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
    } else {
      pendingAnnounceMsg   = "The blind is already open";
    }
  }
  else if (request.indexOf("GET /BLIND_CLOSE") >= 0) {
    if (isBlindClosingLocked()) {
      pendingAnnounceMsg = "Blind locked: alarm window active";
    } else {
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
      } else {
        pendingAnnounceMsg   = "The blind is already closed";
      }
    }
  }
  else if (request.indexOf("GET /BLIND_STOP") >= 0) {
    if (isBlindClosingLocked()) {
      pendingAnnounceMsg = "Blind locked: alarm window active";
    } else {
      if (blindManualActive) {
        blindPositionPct = currentBlindPosition();
        saveBlindPosition();
      }
      blindManualActive    = false;
      blindManualDirection = 0;
    }
  }
  else if (request.indexOf("GET /BLIND_FORCE_POS") >= 0) {
    if (isBlindClosingLocked()) {
      pendingAnnounceMsg = "Blind locked: alarm window active";
    } else {
      String posVal = parseParam(request, "pos=");
      if (posVal.length() > 0) {
        blindManualActive    = false;
        blindManualDirection = 0;
        blindPositionPct     = constrain(posVal.toInt(), 0, 100);
        saveBlindPosition();
      }
    }
  }
  else if (request.indexOf("GET /OTA_CHECK") >= 0) {
    if (otaCheckBusy()) {
      otaCheckNote = "Device busy (pump or blind running). Try again shortly.";
    } else {
      checkForUpdateNow(2);
    }
  }
  // NOTE: GET /OTA_APPLY is handled directly in handleWebRequest() (it must send
  // its response and close the socket BEFORE the blocking OTA), not here.
  else if (request.indexOf("GET /OTA_DISMISS") >= 0) {
    otaState = OTA_IDLE;
    otaErrorMsg = "";
    otaCheckNote = "";
  }

  return matched;
}

static const char DASHBOARD_CSS[] = R"CSS(
:root{--bg:#f2f2f7;--card:#fff;--text:#000;--sub:#6c6c70;--sep:#d1d1d6;--fill:#e9e9ee;--accent:#b4530a;--onaccent:#fff;--green:#248a3d;--red:#c9001b;--tint:#fdf1e6}
@media (prefers-color-scheme:dark){:root{--bg:#000;--card:#1c1c1e;--text:#fff;--sub:#a1a1a6;--sep:#38383a;--fill:#2c2c2e;--accent:#ff9f0a;--onaccent:#000;--green:#30d158;--red:#ff6961;--tint:#2b2112}}
*{box-sizing:border-box}
body{margin:0;background:var(--bg);color:var(--text);font-family:-apple-system,BlinkMacSystemFont,system-ui,sans-serif;-webkit-font-smoothing:antialiased;-webkit-tap-highlight-color:transparent}
button,input{font:inherit;color:inherit}
:disabled{opacity:.4;cursor:not-allowed}
.wrap{max-width:480px;margin:0 auto;padding:20px 16px 64px}
h1{margin:0;font-size:34px;font-weight:700;letter-spacing:-.5px}
.date{margin:2px 0 16px;font-size:15px;color:var(--sub)}
.banner{display:flex;gap:12px;align-items:flex-start;background:var(--tint);border-radius:12px;padding:12px 14px;margin-bottom:12px;font-size:15px;line-height:1.35}
.banner svg{color:var(--accent);flex-shrink:0;margin-top:1px}
.muted{color:var(--sub)}
.hero{background:var(--card);border-radius:16px;padding:18px 20px 20px}
.cap{font-size:13px;font-weight:600;letter-spacing:.04em;color:var(--sub)}
.day{font-size:17px;font-weight:600;margin-top:6px}
.big{font-size:76px;font-weight:200;letter-spacing:-2px;line-height:1;margin:6px 0 4px;font-variant-numeric:tabular-nums}
.big.changed{color:var(--accent)}
.chips{display:flex;flex-wrap:wrap;gap:6px;margin-top:12px}
.chip{font-size:13px;padding:5px 10px;border-radius:999px;background:var(--fill)}
.note{display:flex;align-items:center;justify-content:space-between;gap:12px;background:var(--tint);border-radius:10px;padding:2px 4px 2px 12px;margin-top:10px;font-size:14px}
.link{border:0;background:none;color:var(--accent);font-weight:600;font-size:15px;padding:8px;min-height:44px;cursor:pointer}
.btns{display:flex;gap:10px;margin-top:16px}
.btn{flex:1;width:100%;min-height:46px;border:0;border-radius:12px;background:var(--fill);color:var(--accent);font-size:17px;font-weight:600;cursor:pointer}
.btn.pri{background:var(--accent);color:var(--onaccent)}
.btn.dng{color:var(--red)}
.btn.stop{background:var(--red);color:#fff}
.glabel{margin:26px 16px 6px;font-size:13px;font-weight:400;letter-spacing:.04em;color:var(--sub)}
.foot{margin:6px 16px 0;font-size:13px;color:var(--sub)}
.card{background:var(--card);border-radius:12px;overflow:hidden}
.rows>*+*{border-top:.5px solid var(--sep)}
.sched{display:flex;align-items:center;gap:12px;padding:8px 16px 8px 0;margin-left:16px}
.sbtn{flex:1;min-width:0;border:0;background:none;text-align:left;padding:4px 0;cursor:pointer}
.stime{display:block;font-size:44px;font-weight:300;letter-spacing:-1px;line-height:1.1;font-variant-numeric:tabular-nums}
.sname{display:block;font-size:15px}
.off .stime,.off .sname{color:var(--sub)}
.snote{display:block;font-size:14px;color:var(--accent);margin-top:2px}
.sw{appearance:none;-webkit-appearance:none;width:51px;height:31px;border-radius:31px;background:var(--fill);position:relative;margin:0;cursor:pointer;transition:background .2s;flex-shrink:0}
.sw::after{content:"";position:absolute;top:2px;left:2px;width:27px;height:27px;border-radius:50%;background:#fff;box-shadow:0 2px 4px rgba(0,0,0,.25);transition:transform .2s}
.sw:checked{background:var(--green)}
.sw:checked::after{transform:translateX(20px)}
.sec{width:100%;display:flex;align-items:center;gap:12px;padding:10px 16px;min-height:52px;background:none;border:0;text-align:left;cursor:pointer}
.ico{width:30px;height:30px;border-radius:8px;display:flex;align-items:center;justify-content:center;flex-shrink:0}
.sec .t{flex:1;font-size:17px}
.sum{font-size:15px;color:var(--sub);text-align:right}
.badge{font-size:13px;font-weight:600;color:#fff;background:#d70015;border-radius:999px;padding:3px 9px}
.chev{transition:transform .2s;color:var(--sub);flex-shrink:0}
.sect.open .chev{transform:rotate(90deg)}
.body{display:none;padding:0 16px 16px}
.sect.open>.body{display:block}
.fr{display:flex;align-items:center;justify-content:space-between;gap:8px;min-height:48px;font-size:16px}
.fr.dep{padding-left:16px;font-size:15px;color:var(--sub)}
.num{width:76px;padding:8px 10px;font-size:16px;text-align:right;border:0;border-radius:8px;background:var(--fill)}
.tin{font-size:16px;padding:6px 10px;border:0;border-radius:8px;background:var(--fill)}
.hint{font-size:13px;color:var(--sub);margin:12px 0 6px}
.bar{height:8px;border-radius:4px;background:var(--fill);overflow:hidden}
.bar>i{display:block;height:100%;border-radius:4px;background:var(--accent)}
.g3{display:grid;grid-template-columns:repeat(3,minmax(0,1fr));gap:8px;margin-top:14px}
.g2{display:grid;grid-template-columns:repeat(2,minmax(0,1fr));gap:8px}
.tile{background:var(--fill);border-radius:10px;padding:10px 12px}
.tile b{display:block;font-size:22px;font-variant-numeric:tabular-nums}
.tile span{font-size:13px;color:var(--sub)}
.prow{display:flex;align-items:center;gap:10px;min-height:40px}
.prow label{width:40px;font-size:13px;color:var(--sub);text-align:right}
.prow input{flex:1;min-width:0;accent-color:var(--accent)}
.prow output{width:44px;text-align:right;font-weight:600;font-variant-numeric:tabular-nums}
.oscd{text-align:center;padding:16px 0 8px}
.oscd b{display:block;font-size:44px;font-weight:300;font-variant-numeric:tabular-nums;color:var(--accent)}
.errbox{background:var(--tint);color:var(--red);border-radius:10px;padding:10px 12px;margin:10px 0;font-size:15px}
#toast{position:fixed;left:50%;bottom:28px;transform:translateX(-50%);z-index:30;background:rgba(40,40,42,.94);color:#fff;font-size:15px;padding:10px 18px;border-radius:999px;max-width:90%;text-align:center;opacity:0;transition:opacity .2s;pointer-events:none}
#toast.on{opacity:1}
#ov{position:fixed;inset:0;z-index:20;display:none;flex-direction:column;justify-content:flex-end;align-items:center;background:rgba(0,0,0,.45)}
#ov.on{display:flex}
#sh{width:100%;max-width:480px;max-height:92vh;overflow:auto;background:var(--bg);border-radius:16px 16px 0 0;padding:8px 16px 28px}
.grab{width:36px;height:5px;border-radius:3px;background:var(--sep);margin:0 auto 12px}
.sht{font-size:19px;font-weight:600;text-align:center}
.shm{font-size:15px;color:var(--sub);text-align:center;margin:6px 12px 0}
.tpick{display:block;width:100%;font-size:46px;font-weight:300;text-align:center;padding:10px;border:0;border-radius:14px;background:var(--card);font-variant-numeric:tabular-nums}
.terr{color:var(--red);font-size:15px;margin:8px 4px 0}
.ch{display:block;width:100%;margin-top:10px;padding:12px 16px;min-height:58px;border:0;border-radius:14px;text-align:left;cursor:pointer;background:var(--card);color:var(--accent)}
.ch b{display:block;font-size:17px}
.ch span{display:block;font-size:14px;margin-top:2px;color:var(--sub)}
.ch.pri{background:var(--accent);color:var(--onaccent)}
.ch.pri span{color:var(--onaccent)}
.ch.dng{color:var(--red)}
.ch.cancel{color:var(--text);text-align:center;font-size:17px;font-weight:600;min-height:52px}
)CSS";

static const char DASHBOARD_JS[] = R"JS(
var T0=Date.now();
function nowEp(){return NOW+Math.floor((Date.now()-T0)/1000);}
function p2(n){return(n<10?'0':'')+n;}
function hm(sec){sec=((sec%86400)+86400)%86400;return p2(Math.floor(sec/3600))+':'+p2(Math.floor(sec%3600/60));}
function keepScroll(){try{sessionStorage.setItem('sy',String(scrollY));}catch(e){}}
function go(u){keepScroll();location.href=u+(u.indexOf('?')<0?'?':'&')+P;}
function el(t,c,x){var e=document.createElement(t);if(c)e.className=c;if(x!=null)e.textContent=x;return e;}
function toast(m){var t=document.getElementById('toast');t.textContent=m;t.classList.add('on');clearTimeout(window.tt);window.tt=setTimeout(function(){t.classList.remove('on');},2600);}
function closeSheet(){document.getElementById('ov').classList.remove('on');}
function sheet(title,msg,choices,cancel,extra){var sh=document.getElementById('sh');sh.innerHTML='';sh.appendChild(el('div','grab'));sh.appendChild(el('div','sht',title));if(msg)sh.appendChild(el('p','shm',msg));if(extra)sh.appendChild(extra);choices.forEach(function(c){var b=el('button','ch '+(c.k||''));b.type='button';b.appendChild(el('b',null,c.l));if(c.s)b.appendChild(el('span',null,c.s));b.onclick=c.f;sh.appendChild(b);});var x=el('button','ch cancel',cancel||'Cancel');x.type='button';x.onclick=closeSheet;sh.appendChild(x);document.getElementById('ov').classList.add('on');}
function ask(t,m,l,u,d){sheet(t,m,[{l:l,k:d?'dng':'pri',f:function(){go(u);}}]);}
function editTime(w,hero){if(LOCK)return;var s=S[w],box=el('div'),lb=el('label','hint','ALARM TIME'),inp=el('input','tpick'),er=el('p','terr');lb.htmlFor='tp';lb.style.display='block';inp.type='time';inp.id='tp';inp.value=s.cur;er.style.display='none';box.appendChild(lb);box.appendChild(inp);box.appendChild(er);box.appendChild(el('p','hint','APPLY TO'));
function val(){var p=inp.value.split(':');return p.length<2?null:[parseInt(p[0],10),parseInt(p[1],10)];}
function all(){var v=val();if(v)go('/ALARM_SET?w='+w+'&s=all&h='+v[0]+'&m='+v[1]);}
function next(){var v=val();if(!v)return;if(s.nd*86400+v[0]*3600+v[1]*60<=nowEp()){er.textContent=p2(v[0])+':'+p2(v[1])+' has already passed. Pick a later time.';er.style.display='block';return;}go('/ALARM_SET?w='+w+'&s=next&h='+v[0]+'&m='+v[1]);}
var c=[],msg,single=s.on&&s.nx&&!s.sk;
if(!s.on){msg='Off, '+s.l;c.push({l:'Save and turn on',s:s.every,k:'pri',f:all});}
else{msg='Usually '+s.t+', '+s.l;var ac={l:s.every,s:'Changes the repeating schedule'+(s.ch?' and drops the one-time change':''),k:hero&&single?'':'pri',f:all};
if(single){var nc={l:'Only '+s.nx,s:'Back to '+s.t+' after that',k:hero?'pri':'',f:next};if(hero)c.push(nc,ac);else c.push(ac,nc);}
else{c.push(ac);if(s.sk)msg+='. '+s.nx+' is skipped: undo the skip to change a single day.';}}
sheet(s.n+' alarm',msg,c,'Cancel',box);}
function turnOff(w){if(LOCK)return;var s=S[w],c=[],msg='';
if(s.nx&&!s.sk)c.push({l:'Skip only '+s.nx,s:s.ag?'Rings again '+s.ag+' at '+s.t:'',k:'pri',f:function(){go('/ALARM_SKIP?w='+w);}});
else if(s.sk)msg=s.nx+' is already skipped. Only one day per alarm can be skipped at a time.';
c.push({l:s.off,s:'Stays off until you turn it back on',k:'dng',f:function(){go('/ALARM_OFF?w='+w);}});
sheet('Turn off the '+s.k+' alarm?',msg,c,'Keep it on');}
function sw(w,cb){if(cb.checked){go('/ALARM_ON?w='+w);}else{cb.checked=true;turnOff(w);}}
function readOpen(){try{return JSON.parse(localStorage.getItem('open')||'{}');}catch(e){return{};}}
function tg(id){var e=document.getElementById(id),o=e.classList.toggle('open'),st=readOpen();e.querySelector('.sec').setAttribute('aria-expanded',o?'true':'false');st[id]=o;try{localStorage.setItem('open',JSON.stringify(st));}catch(x){}}
function setv(f,v){fetch('/SET?f='+f+'&v='+v+'&'+P,{cache:'no-store'}).then(function(r){return r.text();}).then(function(t){if(t==='OK')toast('Saved');else if(t==='LOCKED'){toast('Locked: an alarm is less than 1 hour away');setTimeout(function(){keepScroll();location.reload();},1500);}else toast('Not saved');}).catch(function(){toast('Not saved: device unreachable');});}
function setNum(i){var v=parseInt(i.value,10);if(isNaN(v)){toast('Enter a number');return;}setv(i.name,v);}
function showDep(i,dep){var d=document.getElementById(dep);if(d)d.style.display=i.checked?'':'none';}
function setSw(i,dep){setv(i.name,i.checked?1:0);showDep(i,dep);}
function tick(){var n=nowEp(),cd=document.getElementById('cd'),oc=document.getElementById('oscd');if(cd){var t=Math.max(0,Math.ceil((parseInt(cd.getAttribute('data-t'),10)-n)/60)),h=Math.floor(t/60),m=t%60;cd.textContent='Rings in '+(h>0?h+' h '+m+' min':m+' min');}if(oc){var r=Math.max(0,parseInt(oc.getAttribute('data-t'),10)-n);oc.textContent=Math.floor(r/3600)+':'+p2(Math.floor(r%3600/60))+':'+p2(r%60);}}
function osTotal(f){return(parseInt(f.osH.value,10)||0)*60+(parseInt(f.osM.value,10)||0);}
function osLabel(){var f=document.getElementById('osf'),b=document.getElementById('osb');if(!f||!b)return;var t=osTotal(f);b.textContent=t>0?'Arm for '+hm(nowEp()+t*60):'Arm one-shot';}
function osCheck(f){if(osTotal(f)<=0){toast('Set a delay first');return false;}if(!f.ospen.checked&&!f.oslen.checked&&!f.osben.checked){toast('Turn on at least one action');return false;}keepScroll();return true;}
function fill(id,rows){var g=document.getElementById(id);if(!g)return;g.innerHTML='';rows.forEach(function(r){var d=el('div','tile');d.appendChild(el('b',null,r[0]));d.appendChild(el('span',null,r[1]));g.appendChild(d);});}
function sleepCalc(){var l=document.getElementById('sld'),w=document.getElementById('wk');if(!l||!w)return;var lat=parseInt(l.value,10)||0,p=w.value.split(':'),wm=p.length<2?0:parseInt(p[0],10)*60+parseInt(p[1],10),o=[10.5,9,7.5,6],n=nowEp();
fill('bed',o.map(function(h){return[hm((wm-h*60-lat)*60),h+' h, '+Math.round(h/1.5)+' cycles'];}));
fill('wake',o.map(function(h){return[hm(n+(h*60+lat)*60),h+' h, '+Math.round(h/1.5)+' cycles'];}));}
function init(){var st=readOpen();Object.keys(st).forEach(function(id){var e=document.getElementById(id);if(e&&st[id]){e.classList.add('open');e.querySelector('.sec').setAttribute('aria-expanded','true');}});
var y=null;try{y=sessionStorage.getItem('sy');sessionStorage.removeItem('sy');}catch(x){}if(y)scrollTo(0,parseInt(y,10));
document.getElementById('ov').addEventListener('click',function(e){if(e.target===this)closeSheet();});
tick();setInterval(tick,1000);osLabel();sleepCalc();if(FLASH)toast(FLASH);
setInterval(function(){fetch('/CHECK_LOCK',{cache:'no-store'}).then(function(r){return r.text();}).then(function(s){if((s==='1')!==LOCK){keepScroll();location.reload();}});},5000);}
)JS";

static const char ICON_ALARM[]    = R"(<circle cx="12" cy="13" r="7"/><path d="M12 10v3l2 2M5 3L2 6M19 3l3 3"/>)";
static const char ICON_BLIND[]    = R"(<path d="M3 4h18M5 4v11h14V4M5 8h14M5 12h14M12 15v5"/>)";
static const char ICON_DROP[]     = R"(<path d="M12 3s6 6.5 6 11a6 6 0 0 1-12 0c0-4.5 6-11 6-11z"/>)";
static const char ICON_BULB[]     = R"(<path d="M9 18h6M10 21h4M12 3a6 6 0 0 0-3.5 10.9c.6.5 1 1.1 1 1.9V16h5v-.2c0-.8.4-1.4 1-1.9A6 6 0 0 0 12 3z"/>)";
static const char ICON_GEAR[]     = R"(<circle cx="12" cy="12" r="3"/><path d="M12 2v3M12 19v3M2 12h3M19 12h3M5 5l2 2M17 17l2 2M5 19l2-2M17 7l2-2"/>)";
static const char ICON_MOON[]     = R"(<path d="M20 14.5A8 8 0 1 1 9.5 4a6.5 6.5 0 0 0 10.5 10.5z"/>)";
static const char ICON_DOWNLOAD[] = R"(<path d="M12 4v11M7 10l5 5 5-5M5 20h14"/>)";
static const char ICON_LOCK[]     = R"(<svg aria-hidden="true" width="20" height="20" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2" stroke-linecap="round"><rect x="5" y="11" width="14" height="9" rx="2"/><path d="M8 11V8a4 4 0 0 1 8 0v3"/></svg>)";
static const char CHEVRON[]       = R"(<svg class="chev" aria-hidden="true" width="14" height="14" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2.5" stroke-linecap="round"><path d="M9 6l6 6-6 6"/></svg>)";

static const char COLOR_ALARM[]  = "var(--accent)";
static const char COLOR_DEVICE[] = "#0a7ea4";
static const char COLOR_SYSTEM[] = "#636366";
static const char COLOR_SLEEP[]  = "#5e5ce6";

static String disabledIf(bool disabled) {
  return disabled ? " disabled" : "";
}

static String toggleSwitch(const String& name, bool isChecked, bool disabled, const String& extraAttrs = "") {
  return "<input type=\"checkbox\" class=\"sw\" role=\"switch\" id=\"" + name + "\" name=\"" + name + "\""
    + (isChecked ? " checked" : "") + disabledIf(disabled) + extraAttrs + ">";
}

static String summarySpan(const String& text) {
  return "<span class=\"sum\">" + text + "</span>";
}

static void sectionStart(BufferedClient& client, const char* id, const char* title, const char* iconColor, const char* iconSvg, const String& summaryHtml) {
  client.print(String("<div class=\"sect\" id=\"") + id + "\"><button type=\"button\" class=\"sec\" aria-expanded=\"false\" onclick=\"tg('" + id + "')\">"
    + "<span class=\"ico\" style=\"background:" + iconColor + "\"><svg aria-hidden=\"true\" width=\"18\" height=\"18\" viewBox=\"0 0 24 24\" fill=\"none\" stroke=\"#fff\" stroke-width=\"2\" stroke-linecap=\"round\" stroke-linejoin=\"round\">"
    + iconSvg + "</svg></span><span class=\"t\">" + title + "</span>" + summaryHtml + CHEVRON + "</button><div class=\"body\">");
}

static void sectionEnd(BufferedClient& client) {
  client.println("</div></div>");
}

static String numberRow(const String& name, const String& label, int value, int minVal, bool disabled, bool dependent = false, const String& rowId = "", bool visible = true, const String& onchange = "setNum(this)") {
  return "<div class=\"fr" + String(dependent ? " dep" : "") + "\"" + (rowId.length() > 0 ? " id=\"" + rowId + "\"" : "")
    + (visible ? "" : " style=\"display:none\"") + "><label for=\"" + name + "\">" + label + "</label>"
    + "<input class=\"num\" type=\"number\" inputmode=\"numeric\" id=\"" + name + "\" name=\"" + name + "\" min=\"" + String(minVal) + "\" value=\"" + String(value) + "\""
    + (onchange.length() > 0 ? " onchange=\"" + onchange + "\"" : "") + disabledIf(disabled) + "></div>";
}

static String relativeDayLabel(long dayNumber, long today) {
  if (dayNumber == today) return "Today";
  if (dayNumber == today + 1) return "Tomorrow";
  return daysOfWeek[dayOfWeekFromDayNumber(dayNumber)];
}

static void renderLockBanner(BufferedClient& client, bool scheduleLocked) {
  if (!scheduleLocked) return;
  client.println(String("<div class=\"banner\" role=\"status\">") + ICON_LOCK + "<div><b>" + scheduleErrorMsg
    + "</b><br><span class=\"muted\">Alarms and settings are locked until it has rung.</span></div></div>");
}

static void renderHeroCard(BufferedClient& client, unsigned long nowEpoch, bool scheduleLocked) {
  long today = epochDayNumber(nowEpoch);
  String dis = disabledIf(scheduleLocked);
  AlarmOccurrence next;
  bool hasNext = nextAlarm(nowEpoch, next);

  client.print("<section class=\"hero\" aria-label=\"Next alarm\"><div class=\"cap\">NEXT ALARM</div>");
  if (hasNext) {
    client.print("<div class=\"day\">" + relativeDayLabel(next.dayNumber, today) + ", " + shortDate(next.dayNumber) + "</div>");
    client.print("<div class=\"big" + String(next.changed ? " changed" : "") + "\">" + formatTime(next.hour, next.minute) + "</div>");
    client.print("<div class=\"muted\"><span id=\"cd\" data-t=\"" + String(next.epoch) + "\"></span>, " + SCHEDULE_NAMES[next.which] + "</div>");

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
    client.print("<div class=\"chips\">");
    for (int i = 0; i < count; i++) {
      client.print(String("<span class=\"chip\">") + labels[i] + " <b>" + formatEpochTime(times[i]) + "</b></span>");
    }
    client.print("</div>");

    if (next.changed) {
      const AlarmSchedule& sched = alarmSchedule(next.which);
      client.print("<div class=\"note\"><span>This time only. Usually " + formatTime(sched.hour, sched.minute) + ".</span>"
        + "<button type=\"button\" class=\"link\" onclick=\"go('/ALARM_RESTORE?w=" + String(next.which) + "')\"" + dis + ">Restore</button></div>");
    }
  } else {
    client.print("<div style=\"font-size:28px;font-weight:300;margin:10px 0 4px\">No alarm set</div><div class=\"muted\">Turn on Weekdays or Weekend below.</div>");
  }

  for (int w = 0; w < SCHEDULE_COUNT; w++) {
    if (!alarmSchedule(w).enabled) continue;
    AlarmOccurrence target;
    if (nextOccurrence(w, nowEpoch, true, target) && target.skipped) {
      client.print("<div class=\"note\"><span>" + shortDate(target.dayNumber) + " skipped (" + SCHEDULE_KINDS[w] + ")</span>"
        + "<button type=\"button\" class=\"link\" onclick=\"go('/ALARM_RESTORE?w=" + String(w) + "')\"" + dis + ">Undo</button></div>");
    }
  }

  if (hasNext) {
    client.print("<div class=\"btns\"><button type=\"button\" class=\"btn\" onclick=\"editTime(" + String(next.which) + ",1)\"" + dis + ">Change</button>"
      + "<button type=\"button\" class=\"btn\" onclick=\"turnOff(" + String(next.which) + ")\"" + dis + ">Skip</button></div>");
  }
  client.println("</section>");
}

static void renderScheduleCard(BufferedClient& client, unsigned long nowEpoch, bool scheduleLocked) {
  String dis = disabledIf(scheduleLocked);
  client.println("<h2 class=\"glabel\">SCHEDULE</h2><div class=\"card rows\">");
  for (int w = 0; w < SCHEDULE_COUNT; w++) {
    const AlarmSchedule& sched = alarmSchedule(w);
    String time = formatTime(sched.hour, sched.minute);
    String note = "";
    AlarmOccurrence target;
    if (sched.enabled && nextOccurrence(w, nowEpoch, true, target)) {
      if (target.skipped) note = "Skipping " + shortDate(target.dayNumber);
      else if (target.changed) note = shortDate(target.dayNumber) + " at " + formatTime(target.hour, target.minute) + " only";
    }
    client.println("<div class=\"sched" + String(sched.enabled ? "" : " off") + "\">"
      + "<button type=\"button\" class=\"sbtn\" onclick=\"editTime(" + String(w) + ",0)\" aria-label=\"Change " + SCHEDULE_NAMES[w] + " alarm, " + time + "\"" + dis + ">"
      + "<span class=\"stime\">" + time + "</span><span class=\"sname\">" + SCHEDULE_NAMES[w] + ", " + SCHEDULE_DAYS[w] + "</span>"
      + (note.length() > 0 ? "<span class=\"snote\">" + note + "</span>" : "") + "</button>"
      + toggleSwitch("a" + String(w), sched.enabled, scheduleLocked, " aria-label=\"" + String(SCHEDULE_NAMES[w]) + " alarm\" onchange=\"sw(" + String(w) + ",this)\"")
      + "</div>");
  }
  client.println("</div><p class=\"foot\">Tap a time to change it. Light, blind and pump follow every alarm.</p>");
}

static void renderOneShotSection(BufferedClient& client, bool scheduleLocked, const String& hp) {
  client.println("<div class=\"card\" style=\"margin-top:22px\">");
  sectionStart(client, "s-oneshot", "One-shot alarm", COLOR_ALARM, ICON_ALARM,
    summarySpan(oneShot.armed ? "At " + formatEpochTime(oneShot.triggerEpoch) : String("Off")));
  if (oneShot.armed) {
    String acts = "";
    if (oneShot.pumpEnabled) acts += "Pump";
    if (oneShot.lightEnabled) acts += String(acts.length() > 0 ? ", " : "") + "Light " + String(oneShot.lightLeadMinutes) + " min before";
    if (oneShot.blindEnabled) acts += String(acts.length() > 0 ? ", " : "") + "Blind " + String(oneShot.blindLeadMinutes) + " min before";
    String at = formatEpochTime(oneShot.triggerEpoch);
    client.println("<div class=\"oscd\"><span class=\"muted\">Rings at " + at + "</span><b id=\"oscd\" data-t=\"" + String(oneShot.triggerEpoch) + "\"></b>"
      + "<span class=\"muted\" style=\"font-size:14px\">" + acts + "</span></div>");
    client.println("<button type=\"button\" class=\"btn dng\" onclick=\"ask('Cancel the one-shot alarm?','It will not ring at " + at + ".','Cancel one-shot','/CANCEL_ONESHOT',1)\">Cancel one-shot</button>");
  } else {
    client.println("<p class=\"hint\">Rings once, then turns itself off.</p>");
    client.println("<form id=\"osf\" action=\"/ARM_ONESHOT\" method=\"GET\" onsubmit=\"return osCheck(this)\">" + hp + "<div class=\"rows\">");
    client.println("<div class=\"fr\"><span>Ring in</span><span style=\"display:flex;align-items:center;gap:6px\">"
      + String("<input class=\"num\" type=\"number\" inputmode=\"numeric\" name=\"osH\" min=\"0\" max=\"23\" value=\"0\" aria-label=\"Hours\" oninput=\"osLabel()\"") + disabledIf(scheduleLocked) + "> h "
      + "<input class=\"num\" type=\"number\" inputmode=\"numeric\" name=\"osM\" min=\"0\" max=\"59\" value=\"25\" aria-label=\"Minutes\" oninput=\"osLabel()\"" + disabledIf(scheduleLocked) + "> min</span></div>");
    client.println("<div class=\"fr\"><label for=\"ospen\">Pump</label>" + toggleSwitch("ospen", oneShot.pumpEnabled, scheduleLocked) + "</div>");
    client.println("<div class=\"fr\"><label for=\"oslen\">Light</label>" + toggleSwitch("oslen", oneShot.lightEnabled, scheduleLocked, " onchange=\"showDep(this,'r-oslead')\"") + "</div>");
    client.println(numberRow("oslead", "Light, minutes before", oneShot.lightLeadMinutes, 0, scheduleLocked, true, "r-oslead", oneShot.lightEnabled, ""));
    client.println("<div class=\"fr\"><label for=\"osben\">Blind</label>" + toggleSwitch("osben", oneShot.blindEnabled, scheduleLocked, " onchange=\"showDep(this,'r-osblead')\"") + "</div>");
    client.println(numberRow("osblead", "Blind, minutes before", oneShot.blindLeadMinutes, 0, scheduleLocked, true, "r-osblead", oneShot.blindEnabled, ""));
    client.println("</div><button type=\"submit\" id=\"osb\" class=\"btn pri\" style=\"margin-top:10px\"" + disabledIf(scheduleLocked) + ">Arm one-shot</button></form>");
  }
  sectionEnd(client);
  client.println("</div>");
}

static void renderBlindSection(BufferedClient& client) {
  int pos = currentBlindPosition();
  bool closeLocked = isBlindClosingLocked();
  String state = "Stopped";
  if (blindManualActive && blindManualDirection == 1) state = "Opening";
  else if (blindManualActive && blindManualDirection == -1) state = "Closing";
  String posText = (pos < 0) ? String("Position unknown") : String(pos) + "% open";
  String summary = (state == "Stopped") ? posText : state;

  sectionStart(client, "s-blind", "Blind", COLOR_DEVICE, ICON_BLIND, summarySpan(summary));
  client.println("<div class=\"fr\" style=\"min-height:32px\"><span class=\"muted\">" + state + "</span><b>" + posText + "</b></div>");
  client.println("<div class=\"bar\" aria-hidden=\"true\"><i style=\"width:" + String(pos < 0 ? 0 : pos) + "%\"></i></div>");
  client.println(String("<div class=\"g3\">")
    + "<button type=\"button\" class=\"btn\" onclick=\"go('/BLIND_OPEN')\">Open</button>"
    + "<button type=\"button\" class=\"btn\" onclick=\"go('/BLIND_STOP')\"" + disabledIf(closeLocked) + ">Stop</button>"
    + "<button type=\"button\" class=\"btn\" onclick=\"go('/BLIND_CLOSE')\"" + disabledIf(closeLocked) + ">Close</button></div>");
  if (closeLocked) {
    client.println("<p class=\"hint\">Stop and Close are locked for 30 minutes around the alarm.</p>");
  }
  client.println(String("<button type=\"button\" class=\"link\" style=\"padding-left:0;margin-top:6px\" onclick=\"var c=document.getElementById('calib');c.style.display=c.style.display==='none'?'':'none'\">Position is wrong?</button>")
    + "<div id=\"calib\" style=\"display:none\"><p class=\"hint\" style=\"margin-top:0\">Fixes the stored position. The motor does not move.</p><div class=\"g2\">"
    + "<button type=\"button\" class=\"btn\" style=\"font-size:15px\" onclick=\"ask('Mark the blind as closed?','The motor does not move. Use this only if the stored position is wrong.','Mark as closed','/BLIND_FORCE_POS?pos=0')\"" + disabledIf(closeLocked) + ">Mark as closed</button>"
    + "<button type=\"button\" class=\"btn\" style=\"font-size:15px\" onclick=\"ask('Mark the blind as open?','The motor does not move. Use this only if the stored position is wrong.','Mark as open','/BLIND_FORCE_POS?pos=100')\"" + disabledIf(closeLocked) + ">Mark as open</button>"
    + "</div></div>");
  sectionEnd(client);
}

static void renderPumpSection(BufferedClient& client) {
  String status = manualOverride ? "Manual on" : (digitalRead(PUMP_PIN) ? "Running" : "Idle");
  sectionStart(client, "s-pump", "Pump", COLOR_DEVICE, ICON_DROP,
    manualOverride ? "<span class=\"sum\" style=\"color:var(--red)\">" + status + "</span>" : summarySpan(status));
  if (manualOverride) {
    client.println("<button type=\"button\" class=\"btn stop\" onclick=\"go('/TOGGLE')\">Stop pump</button>");
  } else {
    client.println("<button type=\"button\" class=\"btn\" onclick=\"ask('Start the pump?','It keeps running until you stop it.','Start pump','/TOGGLE')\">Start pump</button>");
  }
  sectionEnd(client);
}

static void renderActionsSection(BufferedClient& client, bool scheduleLocked) {
  String enabled = "";
  if (sysConfig.pumpEnabled) enabled += "Pump";
  if (sysConfig.lightEnabled) enabled += String(enabled.length() > 0 ? ", " : "") + "Light";
  if (sysConfig.blindEnabled) enabled += String(enabled.length() > 0 ? ", " : "") + "Blind";
  if (enabled.length() == 0) enabled = "None";

  sectionStart(client, "s-actions", "Wake-up actions", COLOR_ALARM, ICON_BULB, summarySpan(enabled));
  client.println("<div class=\"rows\">");
  client.println("<div class=\"fr\"><label for=\"pen\">Pump</label>" + toggleSwitch("pen", sysConfig.pumpEnabled, scheduleLocked, " onchange=\"setSw(this,'r-dur')\"") + "</div>");
  client.println(numberRow("dur", "Runs for (seconds)", sysConfig.runDuration, 1, scheduleLocked, true, "r-dur", sysConfig.pumpEnabled));
  client.println("<div class=\"fr\"><label for=\"len\">Light</label>" + toggleSwitch("len", sysConfig.lightEnabled, scheduleLocked, " onchange=\"setSw(this,'r-lead')\"") + "</div>");
  client.println(numberRow("lead", "Turns on, minutes before", sysConfig.lightLeadMinutes, 0, scheduleLocked, true, "r-lead", sysConfig.lightEnabled));
  client.println("<div class=\"fr\"><label for=\"ben\">Blind</label>" + toggleSwitch("ben", sysConfig.blindEnabled, scheduleLocked, " onchange=\"setSw(this,'r-blead')\"") + "</div>");
  client.println(numberRow("blead", "Opens, minutes before", sysConfig.blindLeadMinutes, 0, scheduleLocked, true, "r-blead", sysConfig.blindEnabled));
  client.println("</div>");
  sectionEnd(client);
}

static void renderMotorSection(BufferedClient& client, bool scheduleLocked) {
  sectionStart(client, "s-motor", "Blind motor", COLOR_SYSTEM, ICON_GEAR,
    summarySpan(String(sysConfig.blindOpenDuration) + " s / " + String(sysConfig.blindCloseDuration) + " s"));
  client.println("<div class=\"rows\">");
  client.println(numberRow("bopen", "Full open (seconds)", sysConfig.blindOpenDuration, 1, scheduleLocked));
  client.println(numberRow("bclose", "Full close (seconds)", sysConfig.blindCloseDuration, 1, scheduleLocked));
  client.println("</div><p style=\"font-size:15px;font-weight:600;margin:14px 0 2px\">Slowdown near the end</p>"
    "<p class=\"hint\" style=\"margin-top:0\">Motor power in the last 30% of travel. The first 70% always runs at full power. At 0% the motor stops.</p>");
  const char* pctLabels[6] = {"70%", "75%", "80%", "85%", "90%", "95%"};
  for (int i = 0; i < 6; i++) {
    String iStr = String(i);
    String val = String(sysConfig.motorSlowdown[i]);
    client.println("<div class=\"prow\"><label for=\"p" + iStr + "\">" + pctLabels[i] + "</label>"
      + "<input type=\"range\" id=\"p" + iStr + "\" name=\"p" + iStr + "\" min=\"0\" max=\"100\" value=\"" + val + "\""
      + " oninput=\"document.getElementById('pv" + iStr + "').textContent=this.value+'%'\" onchange=\"setNum(this)\"" + disabledIf(scheduleLocked) + ">"
      + "<output id=\"pv" + iStr + "\">" + val + "%</output></div>");
  }
  sectionEnd(client);
}

static void renderSleepSection(BufferedClient& client, unsigned long nowEpoch) {
  AlarmOccurrence next;
  String wake = nextAlarm(nowEpoch, next) ? formatTime(next.hour, next.minute) : formatTime(sysConfig.weekday.hour, sysConfig.weekday.minute);
  int wakeMin = wake.substring(0, 2).toInt() * 60 + wake.substring(3, 5).toInt();
  int bedMin = ((wakeMin - 450 - sysConfig.fallingAsleepMinutes) % 1440 + 1440) % 1440;

  sectionStart(client, "s-sleep", "Sleep cycles", COLOR_SLEEP, ICON_MOON, summarySpan("Bed " + formatTime(bedMin / 60, bedMin % 60)));
  client.println("<div class=\"rows\">");
  client.println(numberRow("sld", "Time to fall asleep (min)", sysConfig.fallingAsleepMinutes, 0, false, false, "", true, "setNum(this);sleepCalc()"));
  client.println("<div class=\"fr\"><label for=\"wk\">Wake up at</label><input class=\"tin\" type=\"time\" id=\"wk\" value=\"" + wake + "\" onchange=\"sleepCalc()\"></div>");
  client.println("</div><p class=\"hint\">Go to bed at</p><div class=\"g2\" id=\"bed\"></div>"
    "<p class=\"hint\" style=\"margin-top:16px\">If you go to sleep now, wake up at</p><div class=\"g2\" id=\"wake\"></div>");
  sectionEnd(client);
}

static void renderFirmwareSection(BufferedClient& client, bool scheduleLocked) {
  String summary;
  if (otaState == OTA_ERROR) summary = "<span class=\"badge\">Error</span>";
  else if (otaUpdateAvailable) summary = "<span class=\"badge\">Update</span>";
  else summary = summarySpan("Up to date");

  sectionStart(client, "s-firmware", "Firmware", COLOR_SYSTEM, ICON_DOWNLOAD, summary);
  client.println("<div class=\"rows\"><div class=\"fr\"><span>Installed</span><span class=\"muted\">" + String(FIRMWARE_VERSION) + "</span></div>");
  if (otaUpdateAvailable && otaState != OTA_ERROR) {
    client.println("<div class=\"fr\"><span>Available</span><b style=\"color:var(--green)\">" + otaLatestVersion + "</b></div>");
  }
  if (otaLastCheckEpoch > 0) {
    client.println("<div class=\"fr\"><span>Last check</span><span class=\"muted\">" + formatEpochTime(otaLastCheckEpoch) + "</span></div>");
  }
  client.println("</div>");

  if (otaState == OTA_ERROR) {
    client.println("<div class=\"errbox\">" + otaErrorMsg + "</div>");
    client.println("<button type=\"button\" class=\"btn\" onclick=\"go('/OTA_DISMISS')\">Dismiss</button>");
  } else if (otaUpdateAvailable) {
    client.println("<button type=\"button\" class=\"btn pri\" style=\"margin-top:8px\" onclick=\"ask('Update firmware now?','The device reboots and may be unreachable for a few minutes. The page returns to the dashboard automatically.','Update now','/OTA_APPLY')\""
      + disabledIf(scheduleLocked || blindManualActive) + ">Update now</button>");
  }
  if (otaCheckNote.length() > 0) {
    client.println("<p class=\"hint\" style=\"color:var(--accent)\">" + otaCheckNote + "</p>");
  }
  client.println("<button type=\"button\" class=\"btn\" style=\"margin-top:8px;font-size:16px\" onclick=\"go('/OTA_CHECK')\">Check for updates</button>");
  sectionEnd(client);
}

static void renderScheduleScriptData(BufferedClient& client, unsigned long nowEpoch, bool scheduleLocked, const String& pinParam) {
  String js = "var NOW=" + String(nowEpoch) + ",P='" + pinParam + "',LOCK=" + String(scheduleLocked ? "true" : "false")
    + ",FLASH='" + flashNotice + "',S=[";
  for (int w = 0; w < SCHEDULE_COUNT; w++) {
    const AlarmSchedule& sched = alarmSchedule(w);
    AlarmOccurrence target;
    bool hasTarget = sched.enabled && nextOccurrence(w, nowEpoch, true, target);
    AlarmOccurrence after;
    bool hasAfter = hasTarget && nextOccurrence(w, target.epoch, false, after);
    String t = formatTime(sched.hour, sched.minute);
    js += String(w > 0 ? "," : "") + "{n:'" + SCHEDULE_NAMES[w] + "',l:'" + SCHEDULE_DAYS[w] + "',k:'" + SCHEDULE_KINDS[w]
      + "',every:'" + SCHEDULE_EVERY[w] + "',off:'" + SCHEDULE_OFF_ALL[w] + "',t:'" + t
      + "',cur:'" + (hasTarget && target.changed ? formatTime(target.hour, target.minute) : t)
      + "',on:" + String(sched.enabled ? 1 : 0)
      + ",nx:'" + (hasTarget ? shortDate(target.dayNumber) : String("")) + "',nd:" + String(hasTarget ? target.dayNumber : 0L)
      + ",sk:" + String(hasTarget && target.skipped ? 1 : 0) + ",ch:" + String(hasTarget && target.changed ? 1 : 0)
      + ",ag:'" + (hasAfter ? shortDate(after.dayNumber) : String("")) + "'}";
  }
  js += "];";
  client.println("<script>" + js + "</script>");
  flashNotice = "";
}

static void renderDashboard(BufferedClient& client, const String& hp, const String& pinParam, bool scheduleLocked) {
  unsigned long nowEpoch = timeClient.getEpochTime();

  client.println("HTTP/1.1 200 OK");
  client.println("Content-type:text/html");
  client.println("Cache-Control: no-store");
  client.println(authCookieHeader());
  client.println("Connection: close");
  client.println();
  client.println("<!DOCTYPE html><html lang=\"en\"><head><meta charset=\"UTF-8\"><meta name=\"viewport\" content=\"width=device-width, initial-scale=1, viewport-fit=cover\">"
    "<meta name=\"color-scheme\" content=\"light dark\"><link rel=\"icon\" href=\"data:,\"><title>ClockHub</title><style>");
  client.print(DASHBOARD_CSS);
  client.println("</style>");
  renderScheduleScriptData(client, nowEpoch, scheduleLocked, pinParam);
  client.print("<script>");
  client.print(DASHBOARD_JS);
  client.println("</script></head><body><div class=\"wrap\">");

  client.println("<header><h1>ClockHub</h1><p class=\"date\">" + longDate(epochDayNumber(nowEpoch)) + ", " + formatEpochTime(nowEpoch) + "</p></header>");
  renderLockBanner(client, scheduleLocked);
  renderHeroCard(client, nowEpoch, scheduleLocked);
  renderScheduleCard(client, nowEpoch, scheduleLocked);
  renderOneShotSection(client, scheduleLocked, hp);

  client.println("<h2 class=\"glabel\">DEVICES</h2><div class=\"card rows\">");
  renderBlindSection(client);
  renderPumpSection(client);
  client.println("</div>");

  client.println("<h2 class=\"glabel\">SETTINGS</h2><div class=\"card rows\">");
  renderActionsSection(client, scheduleLocked);
  renderMotorSection(client, scheduleLocked);
  renderSleepSection(client, nowEpoch);
  renderFirmwareSection(client, scheduleLocked);
  client.println("</div><p class=\"foot\">Changes are saved as you make them.</p></div>");

  client.println("<div id=\"toast\" role=\"status\" aria-live=\"polite\"></div>"
    "<div id=\"ov\"><div id=\"sh\" role=\"dialog\" aria-modal=\"true\"></div></div>"
    "<script>init();</script></body></html>");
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
          String hp = "<input type=\"hidden\" name=\"pin\" value=\"" + String(access_pin) + "\">";

          if (request.indexOf("GET /CHECK_LOCK") >= 0) {
            out.println("HTTP/1.1 200 OK");
            out.println("Content-type:text/plain");
            out.println("Connection: close");
            out.println();
            out.print(isScheduleLocked() ? "1" : "0");
            out.flush();
            break;
          }

          if (requestLine.indexOf("GET /SET?") >= 0) {
            String result = applySetting(requestLine);
            out.println("HTTP/1.1 200 OK");
            out.println("Content-type:text/plain");
            out.println("Cache-Control: no-store");
            out.println("Connection: close");
            out.println();
            out.print(result);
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

          bool actionHandled = handleRoutes(request);
          if (actionHandled) {
            // Redirect to the clean dashboard URL so the browser's address bar
            // (and any later reload, e.g. the dashboard's /CHECK_LOCK polling)
            // never points at an action URL with stale query params, see the
            // comment on handleRoutes() for why that matters.
            out.println("HTTP/1.1 302 Found");
            out.println("Location: /?" + pinParam);
            out.println("Connection: close");
            out.println();
          } else {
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
              checkForUpdateNow(1);
            }
            bool scheduleLocked = isScheduleLocked();
            renderDashboard(out, hp, pinParam, scheduleLocked);
          }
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
}
