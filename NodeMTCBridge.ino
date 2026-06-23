#include <ESP8266WiFi.h>
#include <WiFiUdp.h>
#include <ESP8266WebServer.h>
#include <ESP8266mDNS.h>
#include <LittleFS.h>
#include <SPI.h>

#include <Adafruit_GFX.h>
#include <Adafruit_ST7735.h>
#include <Fonts/FreeMono9pt7b.h>
#include <Fonts/FreeMonoBold9pt7b.h>
#include <Fonts/FreeSans9pt7b.h>
 
#include <DNSServer.h>
#include <WiFiManager.h>
 
#include <AppleMIDI.h>
#include <MIDI.h>

#ifndef D0
#define D0 16
#endif
#ifndef D1
#define D1 5
#endif
#ifndef D2
#define D2 4
#endif
#ifndef D3
#define D3 0
#endif
#ifndef D5
#define D5 14
#endif
#ifndef D6
#define D6 12
#endif
#ifndef D7
#define D7 13
#endif
 
// ─────────────────────────────────────────────────────────────────────────────
//  NodeMTCBridge (ESP8266 / NodeMCU)
//  RTP-MIDI (AppleMIDI) -> forward only MTC Quarter Frame -> DIN MIDI OUT
//  - Auto captive portal when no known Wi-Fi available
//  - Portal lets you set Wi-Fi + device name (persistent)
//  - After connect: rich status web UI + JSON API
// ─────────────────────────────────────────────────────────────────────────────
 
// MIDI OUT: ESP8266 UART1 is TX-only on GPIO2 (NodeMCU: D4)
static constexpr uint32_t MIDI_BAUD = 31250;
 
static const char* CONFIG_PATH = "/config.json";
static constexpr size_t DEVICE_NAME_MAX = 32;
static constexpr size_t DISPLAY_TAB_MAX = 8;
static constexpr uint8_t DISPLAY_INFO_SLOT_COUNT = 3;

enum DisplayAlign : uint8_t {
  DISPLAY_ALIGN_LEFT = 0,
  DISPLAY_ALIGN_CENTER = 1,
  DISPLAY_ALIGN_RIGHT = 2,
};

enum DisplayFontId : uint8_t {
  DISPLAY_FONT_BITMAP = 0,
  DISPLAY_FONT_MONO = 1,
  DISPLAY_FONT_MONO_BOLD = 2,
  DISPLAY_FONT_SANS = 3,
};

enum DisplayColorId : uint8_t {
  DISPLAY_COLOR_WHITE = 0,
  DISPLAY_COLOR_CYAN = 1,
  DISPLAY_COLOR_GREEN = 2,
  DISPLAY_COLOR_YELLOW = 3,
  DISPLAY_COLOR_RED = 4,
  DISPLAY_COLOR_MAGENTA = 5,
  DISPLAY_COLOR_BLUE = 6,
  DISPLAY_COLOR_ORANGE = 7,
  DISPLAY_COLOR_GRAY = 8,
};

enum DisplayInfoSource : uint8_t {
  DISPLAY_SOURCE_FPS = 0,
  DISPLAY_SOURCE_AGE = 1,
  DISPLAY_SOURCE_IP = 2,
  DISPLAY_SOURCE_SSID = 3,
  DISPLAY_SOURCE_RSSI = 4,
  DISPLAY_SOURCE_CHANNEL = 5,
  DISPLAY_SOURCE_UPTIME = 6,
  DISPLAY_SOURCE_QF = 7,
  DISPLAY_SOURCE_QF_RATE = 8,
  DISPLAY_SOURCE_FORWARDED = 9,
  DISPLAY_SOURCE_RESET = 10,
  DISPLAY_SOURCE_MDNS = 11,
  DISPLAY_SOURCE_HEALTH = 12,
  DISPLAY_SOURCE_MTC_STATE = 13,
  DISPLAY_SOURCE_SESSIONS = 14,
  DISPLAY_SOURCE_GATEWAY = 15,
  DISPLAY_SOURCE_DNS = 16,
  DISPLAY_SOURCE_MAC = 17,
  DISPLAY_SOURCE_HEAP = 18,
  DISPLAY_SOURCE_FLASH = 19,
  DISPLAY_SOURCE_CHIP = 20,
};

static char g_deviceName[DEVICE_NAME_MAX + 1] = "NodeMTC";
static bool g_shouldSaveConfig = false;

struct DisplayLayoutConfig {
  bool showHeader = true;
  bool showWifiLine = true;
  bool showStats = true;
  int16_t timecodeX = -1; // -1 = auto center
  int16_t timecodeY = 52;
  uint8_t timecodeScaleX = 2;
  uint8_t timecodeScaleY = 2;
  uint8_t timecodeFont = DISPLAY_FONT_BITMAP;
  uint8_t timecodeColor = DISPLAY_COLOR_WHITE;
  uint8_t timecodeAlign = DISPLAY_ALIGN_CENTER;
  int16_t headerX = 4;
  int16_t headerY = 4;
  int16_t wifiX = 4;
  int16_t wifiY = 16;
  int16_t dividerY = 76;
  int16_t statusStartY = 84;
  int16_t statusSpacing = 10;
  bool infoEnabled[DISPLAY_INFO_SLOT_COUNT] = {true, true, true};
  uint8_t infoSource[DISPLAY_INFO_SLOT_COUNT] = {
    DISPLAY_SOURCE_FPS,
    DISPLAY_SOURCE_AGE,
    DISPLAY_SOURCE_IP,
  };
  int16_t infoX[DISPLAY_INFO_SLOT_COUNT] = {4, 4, 4};
  int16_t infoY[DISPLAY_INFO_SLOT_COUNT] = {84, 94, 104};
  uint8_t infoFont[DISPLAY_INFO_SLOT_COUNT] = {
    DISPLAY_FONT_BITMAP,
    DISPLAY_FONT_BITMAP,
    DISPLAY_FONT_BITMAP,
  };
  uint8_t infoColor[DISPLAY_INFO_SLOT_COUNT] = {
    DISPLAY_COLOR_YELLOW,
    DISPLAY_COLOR_YELLOW,
    DISPLAY_COLOR_CYAN,
  };
  uint8_t infoAlign[DISPLAY_INFO_SLOT_COUNT] = {
    DISPLAY_ALIGN_LEFT,
    DISPLAY_ALIGN_LEFT,
    DISPLAY_ALIGN_LEFT,
  };
};

struct DisplayConfig {
  bool enabled = false;
  char type[12] = "st7735s";
  char tab[DISPLAY_TAB_MAX + 1] = "black";
  char mode[8] = "fast";
  int8_t rotation = 1; // landscape by default
  int8_t sdaPin = D7;
  int8_t sclPin = D5;
  int8_t csPin = D2;
  int8_t dcPin = D1;
  int8_t rstPin = -1;
  int8_t blPin = D6;
  uint8_t blLevel = 255;
  bool blInvert = false;
  bool blAlwaysOn = false;
  DisplayLayoutConfig layout;
};

struct AppConfig {
  DisplayConfig display;
};

static AppConfig g_config;
 
static ESP8266WebServer g_server(80);
static bool g_mdnsOk = false;
static bool g_displayReady = false;
static bool g_displayDirty = true;
static bool g_timecodeDirty = true;
static uint32_t g_lastDisplayDrawMs = 0;
static String g_lastDisplayTc;
static String g_lastDisplayInfo[DISPLAY_INFO_SLOT_COUNT];
static bool g_lastDisplayWifiOk = false;
static bool g_lastDisplayMtcOk = false;
static bool g_displayFrameDrawn = false;
static uint32_t g_lastAgeUpdateMs = 0;
static bool g_displayStartPending = false;
static uint32_t g_displayStartAtMs = 0;
static constexpr uint32_t DISPLAY_AUTO_START_DELAY_MS = 8000;
static Adafruit_ST7735* g_display = nullptr;
static uint32_t g_lastLoopMs = 0;
static uint32_t g_maxLoopGapMs = 0;
static uint32_t g_httpRequestCount = 0;
static uint32_t g_lastHttpMs = 0;
static bool g_pwmConfigured = false;
static constexpr size_t LOG_LINE_MAX = 96;
static constexpr size_t LOG_LINES_MAX = 120;
static constexpr size_t LOG_FILE_MAX_BYTES = 32768;
static const char* LOG_PATH = "/echo.log";
static const char* LAYOUT_PROFILE_PATHS[3] = {"/layout_profile_1.json", "/layout_profile_2.json", "/layout_profile_3.json"};
static String g_logLines[LOG_LINES_MAX];
static size_t g_logStart = 0;
static size_t g_logCount = 0;
static bool g_logFsReady = false;

static uint8_t backlightDutyFor(bool on) {
  const bool forceOn = g_config.display.blAlwaysOn && g_config.display.blLevel > 0;
  const bool active = on || forceOn;
  if (!active || g_config.display.blLevel == 0) {
    return g_config.display.blInvert ? 255 : 0;
  }
  return g_config.display.blInvert ? (uint8_t)(255 - g_config.display.blLevel) : g_config.display.blLevel;
}

static bool displayModeFast() {
  return strcmp(g_config.display.mode, "stable") != 0;
}

struct DisplayDiagState {
  bool active = false;
  bool success = false;
  uint8_t phase = 0;
  uint32_t nextMs = 0;
  String message;
} g_displayDiag;
 
// Note: AppleMIDI session name is fixed at compile time by this macro.
// The user-configurable "device name" is used for web UI + mDNS hostname.
APPLEMIDI_CREATE_INSTANCE(WiFiUDP, MIDI, "NodeMTC", DEFAULT_CONTROL_PORT);
 
struct MTCState {
  uint8_t frame = 0, sec = 0, min = 0, hour = 0;
  uint8_t rateBits = 0; // 0..3
  bool valid = false;
  uint32_t lastUpdateMs = 0;
  uint32_t qfCount = 0;
} g_mtc;
 
static uint8_t g_qf[8] = {0};
static bool g_qfSeen[8] = {false};
 
static uint32_t g_midiTotalIn = 0;
static uint32_t g_midiTotalForwarded = 0;
static uint32_t g_bootMs = 0;
static bool g_logStorageDirty = false;
static uint32_t g_logStorageLastFlushMs = 0;
static const char* rateLabel(uint8_t rb) {
  switch (rb & 0x03) {
    case 0: return "24";
    case 1: return "25";
    case 2: return "29.97d";
    case 3: return "30";
  }
  return "?";
}
 
static String two(uint8_t v) { return (v < 10 ? "0" : "") + String(v); }

static String padRight(const String& value, size_t width) {
  if (value.length() >= width) return value;
  String out = value;
  out.reserve(width);
  while (out.length() < width) out += ' ';
  return out;
}

static String logPrefix(const char* tag) {
  char buf[20];
  snprintf(buf, sizeof(buf), "[%lus][%s] ", (unsigned long)(millis() / 1000UL), tag ? tag : "general");
  return String(buf);
}

static void resetLogBuffer() {
  g_logStart = 0;
  g_logCount = 0;
}

static void pushLogLine(const String& entry) {
  g_logLines[(g_logStart + g_logCount) % LOG_LINES_MAX] = entry;
  if (g_logCount < LOG_LINES_MAX) {
    g_logCount++;
  } else {
    g_logStart = (g_logStart + 1) % LOG_LINES_MAX;
  }
  g_logStorageDirty = true;
}

static void appendLogLine(const String& rawLine, const char* tag) {
  String line = rawLine;
  line.trim();
  if (!line.length()) return;
  if (line.length() > LOG_LINE_MAX) line.remove(LOG_LINE_MAX);
  String entry = logPrefix(tag) + line;
  pushLogLine(entry);
}

static void flushLogStorage(bool force = false) {
  if (!g_logFsReady || !g_logStorageDirty) return;
  const uint32_t now = millis();
  if (!force && g_logStorageLastFlushMs && (now - g_logStorageLastFlushMs) < 2000) return;
  File out = LittleFS.open(LOG_PATH, "w");
  if (!out) return;
  for (size_t i = 0; i < g_logCount; i++) {
    out.println(g_logLines[(g_logStart + i) % LOG_LINES_MAX]);
  }
  out.close();
  g_logStorageLastFlushMs = now;
  g_logStorageDirty = false;
}

static void logTagged(const char* tag, const String& line) {
  Serial.println(line);
  String entry = logPrefix(tag) + line;
  pushLogLine(entry);
}

static void logLine(const String& line) {
  logTagged("general", line);
}

static void logBoot(const String& line) { logTagged("boot", line); }
static void logSystem(const String& line) { logTagged("system", line); }
static void logNetwork(const String& line) { logTagged("network", line); }
static void logUi(const String& line) { logTagged("ui", line); }
static void logDisplay(const String& line) { logTagged("display", line); }
static void logDiag(const String& line) { logTagged("diag", line); }

static void logInline(const String& line) {
  Serial.print(line);
}

static bool logMatchesFilter(const String& entry, const String& filter) {
  String f = filter;
  f.toLowerCase();
  if (!f.length() || f == "all") return true;
  String needle = String("[") + f + "]";
  return entry.indexOf(needle) >= 0;
}

static size_t currentSessionStartIndex() {
  for (size_t offset = 0; offset < g_logCount; offset++) {
    const size_t idx = (g_logStart + g_logCount - 1 - offset) % LOG_LINES_MAX;
    const String& entry = g_logLines[idx];
    if (entry.indexOf("[boot] NodeMTCBridge booting...") >= 0) {
      return idx;
    }
  }
  return g_logStart;
}

static String buildLogText(const String& filter = String("all")) {
  String out;
  out.reserve(g_logCount * 24 + 16);
  const String f = filter;
  const bool currentSession = f.equalsIgnoreCase("current") || f.equalsIgnoreCase("session");
  const size_t start = currentSession ? currentSessionStartIndex() : g_logStart;
  const size_t offset = (start + LOG_LINES_MAX - g_logStart) % LOG_LINES_MAX;
  const size_t count = currentSession ? (g_logCount - offset) : g_logCount;
  for (size_t i = 0; i < count; i++) {
    const size_t idx = currentSession ? ((start + i) % LOG_LINES_MAX) : ((g_logStart + i) % LOG_LINES_MAX);
    const String& entry = g_logLines[idx];
    if (!currentSession && !logMatchesFilter(entry, filter)) continue;
    if (out.length()) out += '\n';
    out += entry;
  }
  return out;
}

static void clearLogStorage() {
  resetLogBuffer();
  if (g_logFsReady) {
    File f = LittleFS.open(LOG_PATH, "w");
    if (f) f.close();
  }
  g_logStorageDirty = false;
}

static void loadLogStorage() {
  resetLogBuffer();
  if (!g_logFsReady || !LittleFS.exists(LOG_PATH)) return;

  File f = LittleFS.open(LOG_PATH, "r");
  if (!f) return;

  while (f.available()) {
    String line = f.readStringUntil('\n');
    line.trim();
    if (!line.length()) continue;
    if (line.length() > LOG_LINE_MAX + 24) line.remove(LOG_LINE_MAX + 24);
    pushLogLine(line);
  }
  f.close();
  g_logStorageDirty = false;
}

static void initLogStorage() {
  if (!g_logFsReady) {
    g_logFsReady = LittleFS.begin();
  }
  if (g_logFsReady) {
    loadLogStorage();
  }
}

static String sanitizeHostname(const char* name) {
  String out;
  out.reserve(32);
  for (size_t i = 0; name[i] && out.length() < 24; i++) {
    char c = name[i];
    if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')) {
      out += (char)tolower(c);
    } else if (c == ' ' || c == '_' || c == '-') {
      if (out.length() && out[out.length() - 1] != '-') out += '-';
    }
  }
  if (!out.length()) out = "nodemtc";
  return out;
}

static bool extractJsonString(const String& s, const char* key, String& out) {
  String needle = String("\"") + key + "\"";
  int keyPos = s.indexOf(needle);
  if (keyPos < 0) return false;
  int colon = s.indexOf(':', keyPos);
  if (colon < 0) return false;
  int q1 = s.indexOf('"', colon + 1);
  if (q1 < 0) return false;
  int q2 = s.indexOf('"', q1 + 1);
  if (q2 < 0) return false;
  out = s.substring(q1 + 1, q2);
  return true;
}

static bool extractJsonInt(const String& s, const char* key, int& out) {
  String needle = String("\"") + key + "\"";
  int keyPos = s.indexOf(needle);
  if (keyPos < 0) return false;
  int colon = s.indexOf(':', keyPos);
  if (colon < 0) return false;
  int start = colon + 1;
  while (start < (int)s.length() && (s[start] == ' ' || s[start] == '\t' || s[start] == '\r' || s[start] == '\n')) start++;
  int end = start;
  while (end < (int)s.length()) {
    char c = s[end];
    if (!((c >= '0' && c <= '9') || c == '-')) break;
    end++;
  }
  if (end <= start) return false;
  out = s.substring(start, end).toInt();
  return true;
}

static bool extractJsonBool(const String& s, const char* key, bool& out) {
  String needle = String("\"") + key + "\"";
  int keyPos = s.indexOf(needle);
  if (keyPos < 0) return false;
  int colon = s.indexOf(':', keyPos);
  if (colon < 0) return false;
  int start = colon + 1;
  while (start < (int)s.length() && (s[start] == ' ' || s[start] == '\t' || s[start] == '\r' || s[start] == '\n')) start++;
  if (s.startsWith("true", start)) {
    out = true;
    return true;
  }
  if (s.startsWith("false", start)) {
    out = false;
    return true;
  }
  return false;
}

static void configureBacklightPwm() {
  if (g_pwmConfigured) return;
  analogWriteRange(255);
  analogWriteFreq(1000);
  g_pwmConfigured = true;
}

static void applyDisplayPower(bool on) {
  if (g_config.display.blPin >= 0) {
    pinMode(g_config.display.blPin, OUTPUT);
    configureBacklightPwm();
    analogWrite(g_config.display.blPin, backlightDutyFor(on));
  }
}

static void destroyDisplay() {
  if (g_display) {
    delete g_display;
    g_display = nullptr;
  }
  applyDisplayPower(false);
  g_displayReady = false;
}

static uint8_t displayInitTab(const char* tab) {
  if (!strcmp(tab, "green")) return INITR_GREENTAB;
  if (!strcmp(tab, "red")) return INITR_REDTAB;
  return INITR_BLACKTAB;
}

static String displayTypeLabel(const char* type) {
  if (!strcmp(type, "st7735s")) return "ST7735S";
  return "disabled";
}

static void noteHttpActivity() {
  g_httpRequestCount++;
  g_lastHttpMs = millis();
}

static const char* displayPhaseLabel(uint8_t phase) {
  switch (phase) {
    case 0: return "black";
    case 1: return "red";
    case 2: return "green";
    case 3: return "blue";
    case 4: return "white";
    case 5: return "checkerboard";
    case 6: return "result";
    default: return "idle";
  }
}

static String displayPinModeLabel() {
  return (g_config.display.sdaPin == D7 && g_config.display.sclPin == D5)
    ? String("hardware SPI")
    : String("software SPI");
}

static String displayPinSummary() {
  String s;
  s.reserve(192);
  s += "SDA=" + String(g_config.display.sdaPin);
  s += " SCL=" + String(g_config.display.sclPin);
  s += " CS=" + String(g_config.display.csPin);
  s += " DC=" + String(g_config.display.dcPin);
  s += " RST=" + String(g_config.display.rstPin);
  s += " BLK=" + String(g_config.display.blPin);
  s += " level=" + String(g_config.display.blLevel);
  s += g_config.display.blInvert ? " invert=1" : " invert=0";
  s += g_config.display.blAlwaysOn ? " always-on=1" : " always-on=0";
  return s;
}

static uint16_t displayColorFromId(uint8_t id) {
  switch (id) {
    case DISPLAY_COLOR_CYAN: return ST77XX_CYAN;
    case DISPLAY_COLOR_GREEN: return ST77XX_GREEN;
    case DISPLAY_COLOR_YELLOW: return ST77XX_YELLOW;
    case DISPLAY_COLOR_RED: return ST77XX_RED;
    case DISPLAY_COLOR_MAGENTA: return ST77XX_MAGENTA;
    case DISPLAY_COLOR_BLUE: return ST77XX_BLUE;
    case DISPLAY_COLOR_ORANGE: return ST77XX_ORANGE;
    case DISPLAY_COLOR_GRAY: return 0xC618;
    default: return ST77XX_WHITE;
  }
}

static const GFXfont* displayFontFromId(uint8_t id) {
  switch (id) {
    case DISPLAY_FONT_MONO: return &FreeMono9pt7b;
    case DISPLAY_FONT_MONO_BOLD: return &FreeMonoBold9pt7b;
    case DISPLAY_FONT_SANS: return &FreeSans9pt7b;
    default: return nullptr;
  }
}

static const char* displayAlignLabel(uint8_t align) {
  switch (align) {
    case DISPLAY_ALIGN_CENTER: return "center";
    case DISPLAY_ALIGN_RIGHT: return "right";
    default: return "left";
  }
}

static const char* displayFontLabel(uint8_t font) {
  switch (font) {
    case DISPLAY_FONT_MONO: return "mono";
    case DISPLAY_FONT_MONO_BOLD: return "mono-bold";
    case DISPLAY_FONT_SANS: return "sans";
    default: return "bitmap";
  }
}

static const char* displayInfoSourceLabel(uint8_t source) {
  switch (source) {
    case DISPLAY_SOURCE_AGE: return "Age";
    case DISPLAY_SOURCE_IP: return "IP";
    case DISPLAY_SOURCE_SSID: return "SSID";
    case DISPLAY_SOURCE_RSSI: return "RSSI";
    case DISPLAY_SOURCE_CHANNEL: return "Channel";
    case DISPLAY_SOURCE_UPTIME: return "Uptime";
    case DISPLAY_SOURCE_QF: return "QF";
    case DISPLAY_SOURCE_QF_RATE: return "QF rate";
    case DISPLAY_SOURCE_FORWARDED: return "Forwarded";
    case DISPLAY_SOURCE_RESET: return "Reset";
    case DISPLAY_SOURCE_MDNS: return "mDNS";
    case DISPLAY_SOURCE_HEALTH: return "Health";
    case DISPLAY_SOURCE_MTC_STATE: return "MTC state";
    case DISPLAY_SOURCE_SESSIONS: return "Sessions";
    case DISPLAY_SOURCE_GATEWAY: return "Gateway";
    case DISPLAY_SOURCE_DNS: return "DNS";
    case DISPLAY_SOURCE_MAC: return "MAC";
    case DISPLAY_SOURCE_HEAP: return "Heap free";
    case DISPLAY_SOURCE_FLASH: return "Flash";
    case DISPLAY_SOURCE_CHIP: return "Chip ID";
    default: return "FPS";
  }
}

static String displayInfoSourceValue(uint8_t source, const String& tc, const String& fps, const String& net, const String& age,
                                     const String& uptime, const String& qfRate, const String& health, const String& mtcState,
                                     bool wifiOk, const String& ssid, const String& ip, const String& gw, const String& dns,
                                     const String& mdns, const String& mac, int rssi, int channel, uint32_t qfCount,
                                     uint32_t forwarded, uint32_t sessions, uint32_t heapFree, uint32_t flashSize,
                                     const String& chipId, uint32_t nowMs) {
  switch (source) {
    case DISPLAY_SOURCE_AGE: return age;
    case DISPLAY_SOURCE_IP: return wifiOk ? ip : String("offline");
    case DISPLAY_SOURCE_SSID: return wifiOk ? ssid : String("offline");
    case DISPLAY_SOURCE_RSSI: return wifiOk ? String(rssi) + " dBm" : String("offline");
    case DISPLAY_SOURCE_CHANNEL: return wifiOk ? String("ch ") + String(channel) : String("offline");
    case DISPLAY_SOURCE_UPTIME: return uptime;
    case DISPLAY_SOURCE_QF: return String(qfCount);
    case DISPLAY_SOURCE_QF_RATE: return qfRate;
    case DISPLAY_SOURCE_FORWARDED: return String(forwarded);
    case DISPLAY_SOURCE_RESET: return ESP.getResetReason();
    case DISPLAY_SOURCE_MDNS: return mdns;
    case DISPLAY_SOURCE_HEALTH: return health;
    case DISPLAY_SOURCE_MTC_STATE: return mtcState;
    case DISPLAY_SOURCE_SESSIONS: return String(sessions);
    case DISPLAY_SOURCE_GATEWAY: return wifiOk ? gw : String("offline");
    case DISPLAY_SOURCE_DNS: return wifiOk ? dns : String("offline");
    case DISPLAY_SOURCE_MAC: return mac;
    case DISPLAY_SOURCE_HEAP: return String(heapFree) + " bytes";
    case DISPLAY_SOURCE_FLASH: return String(flashSize) + " bytes";
    case DISPLAY_SOURCE_CHIP: return chipId;
    case DISPLAY_SOURCE_FPS:
    default:
      (void)tc;
      return fps;
  }
}

static void configureDisplayText(uint8_t fontId, uint8_t scaleX, uint8_t scaleY) {
  if (!g_display) return;
  const GFXfont* font = displayFontFromId(fontId);
  g_display->setFont(font);
  g_display->setTextSize(scaleX, scaleY);
  g_display->setTextWrap(false);
}

static void measureDisplayText(const String& text, uint8_t fontId, uint8_t scaleX, uint8_t scaleY, int16_t& w, int16_t& h) {
  if (!g_display) {
    w = h = 0;
    return;
  }
  const GFXfont* font = displayFontFromId(fontId);
  g_display->setFont(font);
  g_display->setTextSize(scaleX, scaleY);
  int16_t x1 = 0, y1 = 0;
  uint16_t uw = 0, uh = 0;
  g_display->getTextBounds(text.c_str(), 0, 0, &x1, &y1, &uw, &uh);
  w = (int16_t)uw;
  h = (int16_t)uh;
  if (!font) {
    const int16_t minW = 6 * scaleX;
    const int16_t minH = 8 * scaleY;
    if (w <= 0) w = minW;
    if (h <= 0) h = minH;
  }
}

static int16_t resolveAlignedX(int16_t anchorX, uint8_t align, int16_t textW, int16_t displayW) {
  int16_t x = anchorX;
  if (align == DISPLAY_ALIGN_CENTER) {
    x = anchorX - (textW / 2);
  } else if (align == DISPLAY_ALIGN_RIGHT) {
    x = anchorX - textW;
  }
  if (x < 0) x = 0;
  if (x + textW > displayW) x = ((displayW - textW) > 0) ? (displayW - textW) : 0;
  return x;
}

static void drawAlignedText(int16_t anchorX, int16_t y, uint8_t align, uint8_t fontId, uint8_t size, uint16_t color, const String& text, bool clearBackground) {
  if (!g_display) return;
  int16_t textW = 0, textH = 0;
  measureDisplayText(text, fontId, size, size, textW, textH);
  const int16_t x = resolveAlignedX(anchorX, align, textW, g_display->width());
  if (clearBackground) {
    const int16_t clearY = (y > 2) ? (y - 2) : 0;
    const int16_t clearH = ((g_display->height() - clearY) < (textH + 6)) ? (g_display->height() - clearY) : (textH + 6);
    const int16_t clearX = (x - 2 > 0) ? (x - 2) : 0;
    const int16_t clearW = ((g_display->width() - clearX) < (textW + 6)) ? (g_display->width() - clearX) : (textW + 6);
    g_display->fillRect(clearX, clearY, clearW, clearH, ST77XX_BLACK);
  }
  configureDisplayText(fontId, size, size);
  g_display->setTextColor(color, ST77XX_BLACK);
  g_display->setCursor(x, y);
  g_display->print(text);
}

static String displayInfoValue(uint8_t source, const String& tc, const String& fps, const String& net, const String& age,
                               const String& uptime, const String& qfRate, const String& health, const String& mtcState,
                               bool wifiOk, const String& ssid, const String& ip, const String& gw, const String& dns,
                               const String& mdns, const String& mac, int rssi, int channel, uint32_t qfCount,
                               uint32_t forwarded, uint32_t sessions, uint32_t heapFree, uint32_t flashSize,
                               const String& chipId, uint32_t nowMs) {
  return displayInfoSourceValue(source, tc, fps, net, age, uptime, qfRate, health, mtcState,
                                wifiOk, ssid, ip, gw, dns, mdns, mac, rssi, channel, qfCount,
                                forwarded, sessions, heapFree, flashSize, chipId, nowMs);
}

static String buildDisplayDiagDetail() {
  String out;
  out.reserve(360);
  out += "Type=";
  out += displayTypeLabel(g_config.display.type);
  out += "; mode=";
  out += displayPinModeLabel();
  out += "; update=";
  out += (displayModeFast() ? "fast" : "stable");
  out += "; pins: ";
  out += displayPinSummary();
  out += "; phase=";
  out += displayPhaseLabel(g_displayDiag.phase);
  out += "; duty=";
  out += String(backlightDutyFor(true));
  out += "; layout=";
  out += (g_config.display.layout.showHeader ? "H" : "-");
  out += (g_config.display.layout.showWifiLine ? "W" : "-");
  out += (g_config.display.layout.showStats ? "S" : "-");
  out += "; tc=(";
  out += String(g_config.display.layout.timecodeX);
  out += ",";
  out += String(g_config.display.layout.timecodeY);
  out += ")x";
  out += String(g_config.display.layout.timecodeScaleX);
  out += "x";
  out += String(g_config.display.layout.timecodeScaleY);
  out += "/";
  out += displayFontLabel(g_config.display.layout.timecodeFont);
  out += "/";
  out += displayAlignLabel(g_config.display.layout.timecodeAlign);
  out += "/";
  out += String(g_config.display.layout.timecodeColor);
  out += "; header=(";
  out += String(g_config.display.layout.headerX);
  out += ",";
  out += String(g_config.display.layout.headerY);
  out += ")";
  out += "; wifi=(";
  out += String(g_config.display.layout.wifiX);
  out += ",";
  out += String(g_config.display.layout.wifiY);
  out += ")";
  out += "; dividerY=";
  out += String(g_config.display.layout.dividerY);
  out += "; stats=(";
  out += String(g_config.display.layout.statusStartY);
  out += "+";
  out += String(g_config.display.layout.statusSpacing);
  out += ")";
  for (uint8_t i = 0; i < DISPLAY_INFO_SLOT_COUNT; i++) {
    out += "; i";
    out += String(i + 1);
    out += "=";
    out += (g_config.display.layout.infoEnabled[i] ? "on" : "off");
    out += ":";
    out += displayInfoSourceLabel(g_config.display.layout.infoSource[i]);
    out += "@(";
    out += String(g_config.display.layout.infoX[i]);
    out += ",";
    out += String(g_config.display.layout.infoY[i]);
    out += ")";
    out += "/";
    out += displayFontLabel(g_config.display.layout.infoFont[i]);
    out += "/";
    out += displayAlignLabel(g_config.display.layout.infoAlign[i]);
    out += "/";
    out += String(g_config.display.layout.infoColor[i]);
  }
  out += "; ready=";
  out += (g_displayReady ? "1" : "0");
  out += "; diag=";
  out += (g_displayDiag.active ? "running" : "idle");
  return out;
}

static void renderDisplay();
static void runDisplayDiagnostics();
static String jsonEscape(const String& value);

static void scheduleDisplayStart(uint32_t delayMs) {
  if (!g_config.display.enabled || strcmp(g_config.display.type, "st7735s") != 0) return;
  g_displayStartPending = true;
  g_displayStartAtMs = millis() + delayMs;
}

static void initDisplay(bool force = false) {
  destroyDisplay();
  applyDisplayPower(false);

  logDisplay("Stage: display init start");
  if (!force && !g_config.display.enabled) return;
  if (strcmp(g_config.display.type, "st7735s") != 0) return;

  const bool useHardwareSpi = (g_config.display.sdaPin == D7 && g_config.display.sclPin == D5);
  logDisplay(String("Stage: display SPI mode = ") + (useHardwareSpi ? "hardware" : "soft"));
  if (useHardwareSpi) {
    SPI.begin();
    yield();
    g_display = new Adafruit_ST7735(g_config.display.csPin, g_config.display.dcPin, g_config.display.rstPin);
  } else {
    g_display = new Adafruit_ST7735(
      g_config.display.csPin,
      g_config.display.dcPin,
      g_config.display.sdaPin,
      g_config.display.sclPin,
      g_config.display.rstPin
    );
  }
  if (!g_display) return;
  logDisplay("Stage: display object ready");

  g_display->initR(displayInitTab(g_config.display.tab));
  yield();
  logDisplay("Stage: display initR done");
  g_display->setRotation((uint8_t)(g_config.display.rotation & 0x03));
  yield();
  logDisplay("Stage: display rotation set");
  g_display->setTextWrap(false);
  applyDisplayPower(true);

  g_displayReady = true;
  g_displayDirty = true;
  g_timecodeDirty = true;
  g_lastDisplayTc = "";
  for (uint8_t i = 0; i < DISPLAY_INFO_SLOT_COUNT; i++) {
    g_lastDisplayInfo[i] = "";
  }
  g_lastDisplayWifiOk = false;
  g_lastDisplayMtcOk = false;
  g_displayFrameDrawn = false;
  g_lastAgeUpdateMs = 0;
  if (g_display) {
    g_display->fillScreen(ST77XX_BLACK);
  }
  logDisplay("Stage: display init complete");
}

static void stopDisplayDiagnostics() {
  g_displayDiag.active = false;
}

static void startDisplayDiagnostics() {
  g_displayStartPending = false;
  g_displayDiag.success = false;
  if (strcmp(g_config.display.type, "st7735s") != 0) {
    g_displayDiag.active = false;
    g_displayDiag.success = false;
    g_displayDiag.message = "Display type is not ST7735S";
    return;
  }
  g_displayDiag.active = true;
  g_displayDiag.success = false;
  g_displayDiag.phase = 0;
  g_displayDiag.nextMs = millis();
  g_displayDiag.message = "Starting display diagnostics";
}

static String buildDisplayDiagWarnings() {
  String out = "[";
  bool first = true;
  auto add = [&](const String& msg) {
    if (!first) out += ",";
    first = false;
    out += "\"";
    out += jsonEscape(msg);
    out += "\"";
  };

  if (!g_config.display.enabled) add("Display is disabled in config");
  if (strcmp(g_config.display.type, "st7735s") != 0) add("Display type is not ST7735S");
  if (g_config.display.csPin < 0 || g_config.display.dcPin < 0 || g_config.display.sdaPin < 0 || g_config.display.sclPin < 0) {
    add("One or more signal pins are not set");
  }
  if (g_config.display.csPin == g_config.display.dcPin ||
      g_config.display.csPin == g_config.display.sdaPin ||
      g_config.display.csPin == g_config.display.sclPin ||
      g_config.display.dcPin == g_config.display.sdaPin ||
      g_config.display.dcPin == g_config.display.sclPin ||
      g_config.display.sdaPin == g_config.display.sclPin) {
    add("Two or more display signal pins are identical");
  }
  if (g_config.display.blPin == D6) add("BLK on D6/GPIO12 is a safer backlight pin");
  if (g_config.display.blPin == D3) add("BLK on D3/GPIO0 can affect boot if pulled down");
  if (g_config.display.blPin == D0) add("BLK on D0 can affect boot if pulled down");
  if (g_config.display.blLevel == 0) add("Backlight brightness is set to 0; the panel will stay dark");
  if (g_config.display.blInvert) add("Backlight invert is enabled");
  if (g_config.display.blAlwaysOn) add("Backlight always-on is enabled");
  if (displayModeFast()) add("Display mode: fast");
  else add("Display mode: stable");
  if (g_config.display.rstPin == D0 || g_config.display.rstPin == D1 || g_config.display.rstPin == D2 ||
      g_config.display.rstPin == D5 || g_config.display.rstPin == D7) {
    add("RST is on a boot strap pin; make sure it does not force a bad level during boot");
  }
  if (g_config.display.blPin < 0) add("Backlight pin disabled; panel may stay dark if BLK is not tied to 3V3");
  if (g_config.display.sdaPin == D7 && g_config.display.sclPin == D5) {
    add("Hardware SPI mapping detected");
  } else {
    add("Software SPI mapping in use");
  }
  if (!g_displayReady && !g_displayDiag.active) add("Display is not currently initialized");

  out += "]";
  return out;
}

static void loadDefaultConfig() {
  g_config.display = DisplayConfig();
}

static void saveConfigIfNeeded(const char* deviceName);

static bool layoutProfileSlotValid(uint8_t slot) {
  return slot >= 1 && slot <= 3;
}

static const char* layoutProfilePath(uint8_t slot) {
  return layoutProfileSlotValid(slot) ? LAYOUT_PROFILE_PATHS[slot - 1] : nullptr;
}

static void writeLayoutProfileJson(File& f) {
  f.print("{\"version\":1");
  f.print(",\"display_layout_header\":");
  f.print(g_config.display.layout.showHeader ? "true" : "false");
  f.print(",\"display_layout_wifi\":");
  f.print(g_config.display.layout.showWifiLine ? "true" : "false");
  f.print(",\"display_layout_stats\":");
  f.print(g_config.display.layout.showStats ? "true" : "false");
  f.print(",\"display_layout_tc_x\":");
  f.print(g_config.display.layout.timecodeX);
  f.print(",\"display_layout_tc_y\":");
  f.print(g_config.display.layout.timecodeY);
  f.print(",\"display_layout_tc_size_x\":");
  f.print(g_config.display.layout.timecodeScaleX);
  f.print(",\"display_layout_tc_size_y\":");
  f.print(g_config.display.layout.timecodeScaleY);
  f.print(",\"display_layout_tc_font\":");
  f.print(g_config.display.layout.timecodeFont);
  f.print(",\"display_layout_tc_color\":");
  f.print(g_config.display.layout.timecodeColor);
  f.print(",\"display_layout_tc_align\":");
  f.print(g_config.display.layout.timecodeAlign);
  f.print(",\"display_layout_header_x\":");
  f.print(g_config.display.layout.headerX);
  f.print(",\"display_layout_header_y\":");
  f.print(g_config.display.layout.headerY);
  f.print(",\"display_layout_wifi_x\":");
  f.print(g_config.display.layout.wifiX);
  f.print(",\"display_layout_wifi_y\":");
  f.print(g_config.display.layout.wifiY);
  f.print(",\"display_layout_divider_y\":");
  f.print(g_config.display.layout.dividerY);
  f.print(",\"display_layout_status_y\":");
  f.print(g_config.display.layout.statusStartY);
  f.print(",\"display_layout_status_gap\":");
  f.print(g_config.display.layout.statusSpacing);
  for (uint8_t i = 0; i < DISPLAY_INFO_SLOT_COUNT; i++) {
    f.print(",\"display_layout_info");
    f.print(i + 1);
    f.print("_enabled\":");
    f.print(g_config.display.layout.infoEnabled[i] ? "true" : "false");
    f.print(",\"display_layout_info");
    f.print(i + 1);
    f.print("_source\":");
    f.print(g_config.display.layout.infoSource[i]);
    f.print(",\"display_layout_info");
    f.print(i + 1);
    f.print("_x\":");
    f.print(g_config.display.layout.infoX[i]);
    f.print(",\"display_layout_info");
    f.print(i + 1);
    f.print("_y\":");
    f.print(g_config.display.layout.infoY[i]);
    f.print(",\"display_layout_info");
    f.print(i + 1);
    f.print("_font\":");
    f.print(g_config.display.layout.infoFont[i]);
    f.print(",\"display_layout_info");
    f.print(i + 1);
    f.print("_color\":");
    f.print(g_config.display.layout.infoColor[i]);
    f.print(",\"display_layout_info");
    f.print(i + 1);
    f.print("_align\":");
    f.print(g_config.display.layout.infoAlign[i]);
  }
  f.print("}\n");
}

static bool applyLayoutProfileJson(const String& s) {
  bool showHeader = g_config.display.layout.showHeader;
  if (extractJsonBool(s, "display_layout_header", showHeader)) g_config.display.layout.showHeader = showHeader;
  bool showWifi = g_config.display.layout.showWifiLine;
  if (extractJsonBool(s, "display_layout_wifi", showWifi)) g_config.display.layout.showWifiLine = showWifi;
  bool showStats = g_config.display.layout.showStats;
  if (extractJsonBool(s, "display_layout_stats", showStats)) g_config.display.layout.showStats = showStats;
  int tcX = g_config.display.layout.timecodeX;
  if (extractJsonInt(s, "display_layout_tc_x", tcX)) g_config.display.layout.timecodeX = (int16_t)constrain(tcX, -1, 240);
  int tcY = g_config.display.layout.timecodeY;
  if (extractJsonInt(s, "display_layout_tc_y", tcY)) g_config.display.layout.timecodeY = (int16_t)constrain(tcY, 0, 240);
  int tcSizeX = g_config.display.layout.timecodeScaleX;
  if (extractJsonInt(s, "display_layout_tc_size_x", tcSizeX)) g_config.display.layout.timecodeScaleX = (uint8_t)constrain(tcSizeX, 1, 5);
  int tcSizeY = g_config.display.layout.timecodeScaleY;
  if (extractJsonInt(s, "display_layout_tc_size_y", tcSizeY)) g_config.display.layout.timecodeScaleY = (uint8_t)constrain(tcSizeY, 1, 5);
  int tcFont = g_config.display.layout.timecodeFont;
  if (extractJsonInt(s, "display_layout_tc_font", tcFont)) g_config.display.layout.timecodeFont = (uint8_t)constrain(tcFont, 0, 3);
  int tcColor = g_config.display.layout.timecodeColor;
  if (extractJsonInt(s, "display_layout_tc_color", tcColor)) g_config.display.layout.timecodeColor = (uint8_t)constrain(tcColor, 0, 8);
  int tcAlign = g_config.display.layout.timecodeAlign;
  if (extractJsonInt(s, "display_layout_tc_align", tcAlign)) g_config.display.layout.timecodeAlign = (uint8_t)constrain(tcAlign, 0, 2);
  int headerX = g_config.display.layout.headerX;
  if (extractJsonInt(s, "display_layout_header_x", headerX)) g_config.display.layout.headerX = (int16_t)constrain(headerX, -1, 240);
  int headerY = g_config.display.layout.headerY;
  if (extractJsonInt(s, "display_layout_header_y", headerY)) g_config.display.layout.headerY = (int16_t)constrain(headerY, 0, 240);
  int wifiX = g_config.display.layout.wifiX;
  if (extractJsonInt(s, "display_layout_wifi_x", wifiX)) g_config.display.layout.wifiX = (int16_t)constrain(wifiX, -1, 240);
  int wifiY = g_config.display.layout.wifiY;
  if (extractJsonInt(s, "display_layout_wifi_y", wifiY)) g_config.display.layout.wifiY = (int16_t)constrain(wifiY, 0, 240);
  int dividerY = g_config.display.layout.dividerY;
  if (extractJsonInt(s, "display_layout_divider_y", dividerY)) g_config.display.layout.dividerY = (int16_t)constrain(dividerY, 0, 240);
  int statusY = g_config.display.layout.statusStartY;
  if (extractJsonInt(s, "display_layout_status_y", statusY)) g_config.display.layout.statusStartY = (int16_t)constrain(statusY, 0, 240);
  int statusGap = g_config.display.layout.statusSpacing;
  if (extractJsonInt(s, "display_layout_status_gap", statusGap)) g_config.display.layout.statusSpacing = (int16_t)constrain(statusGap, 4, 24);
  for (uint8_t i = 0; i < DISPLAY_INFO_SLOT_COUNT; i++) {
    String base = String("display_layout_info") + String(i + 1) + "_";
    char keyBuf[48];
    bool enabled = g_config.display.layout.infoEnabled[i];
    (base + "enabled").toCharArray(keyBuf, sizeof(keyBuf));
    if (extractJsonBool(s, keyBuf, enabled)) g_config.display.layout.infoEnabled[i] = enabled;
    int source = g_config.display.layout.infoSource[i];
    (base + "source").toCharArray(keyBuf, sizeof(keyBuf));
    if (extractJsonInt(s, keyBuf, source)) g_config.display.layout.infoSource[i] = (uint8_t)constrain(source, 0, 20);
    int x = g_config.display.layout.infoX[i];
    (base + "x").toCharArray(keyBuf, sizeof(keyBuf));
    if (extractJsonInt(s, keyBuf, x)) g_config.display.layout.infoX[i] = (int16_t)constrain(x, -1, 240);
    int y = g_config.display.layout.infoY[i];
    (base + "y").toCharArray(keyBuf, sizeof(keyBuf));
    if (extractJsonInt(s, keyBuf, y)) g_config.display.layout.infoY[i] = (int16_t)constrain(y, 0, 240);
    int font = g_config.display.layout.infoFont[i];
    (base + "font").toCharArray(keyBuf, sizeof(keyBuf));
    if (extractJsonInt(s, keyBuf, font)) g_config.display.layout.infoFont[i] = (uint8_t)constrain(font, 0, 3);
    int color = g_config.display.layout.infoColor[i];
    (base + "color").toCharArray(keyBuf, sizeof(keyBuf));
    if (extractJsonInt(s, keyBuf, color)) g_config.display.layout.infoColor[i] = (uint8_t)constrain(color, 0, 8);
    int align = g_config.display.layout.infoAlign[i];
    (base + "align").toCharArray(keyBuf, sizeof(keyBuf));
    if (extractJsonInt(s, keyBuf, align)) g_config.display.layout.infoAlign[i] = (uint8_t)constrain(align, 0, 2);
  }
  return true;
}

static bool saveLayoutProfile(uint8_t slot) {
  const char* path = layoutProfilePath(slot);
  if (!path) return false;
  if (!LittleFS.begin()) return false;
  File f = LittleFS.open(path, "w");
  if (!f) return false;
  writeLayoutProfileJson(f);
  f.close();
  return true;
}

static bool loadLayoutProfile(uint8_t slot) {
  const char* path = layoutProfilePath(slot);
  if (!path) return false;
  if (!LittleFS.begin() || !LittleFS.exists(path)) return false;
  File f = LittleFS.open(path, "r");
  if (!f) return false;
  String s = f.readString();
  f.close();
  if (!s.length()) return false;
  if (!applyLayoutProfileJson(s)) return false;
  g_shouldSaveConfig = true;
  saveConfigIfNeeded(g_deviceName);
  g_displayDirty = true;
  g_timecodeDirty = true;
  return true;
}
 
static void saveConfigIfNeeded(const char* deviceName) {
  if (!g_shouldSaveConfig) return;
  g_shouldSaveConfig = false;
 
  if (!LittleFS.begin()) return;
 
  File f = LittleFS.open(CONFIG_PATH, "w");
  if (!f) return;
 
  // Minimal JSON; keep it simple to avoid extra deps.
  f.print("{\"device_name\":\"");
  for (size_t i = 0; deviceName[i]; i++) {
    char c = deviceName[i];
    if (c == '\\' || c == '"') f.print('\\');
    f.print(c);
  }
  f.print("\",");
  f.print("\"display_enabled\":");
  f.print(g_config.display.enabled ? "true" : "false");
  f.print(",\"display_type\":\"");
  f.print(g_config.display.type);
  f.print("\",\"display_tab\":\"");
  f.print(g_config.display.tab);
  f.print("\",\"display_mode\":\"");
  f.print(g_config.display.mode);
  f.print("\",\"display_rotation\":");
  f.print(g_config.display.rotation);
  f.print(",\"display_sda\":");
  f.print(g_config.display.sdaPin);
  f.print(",\"display_scl\":");
  f.print(g_config.display.sclPin);
  f.print(",\"display_cs\":");
  f.print(g_config.display.csPin);
  f.print(",\"display_dc\":");
  f.print(g_config.display.dcPin);
  f.print(",\"display_rst\":");
  f.print(g_config.display.rstPin);
  f.print(",\"display_bl\":");
  f.print(g_config.display.blPin);
  f.print(",\"display_bl_level\":");
  f.print(g_config.display.blLevel);
  f.print(",\"display_bl_invert\":");
  f.print(g_config.display.blInvert ? "true" : "false");
  f.print(",\"display_bl_always_on\":");
  f.print(g_config.display.blAlwaysOn ? "true" : "false");
  f.print(",\"display_layout_header\":");
  f.print(g_config.display.layout.showHeader ? "true" : "false");
  f.print(",\"display_layout_wifi\":");
  f.print(g_config.display.layout.showWifiLine ? "true" : "false");
  f.print(",\"display_layout_stats\":");
  f.print(g_config.display.layout.showStats ? "true" : "false");
  f.print(",\"display_layout_tc_x\":");
  f.print(g_config.display.layout.timecodeX);
  f.print(",\"display_layout_tc_y\":");
  f.print(g_config.display.layout.timecodeY);
  f.print(",\"display_layout_tc_size_x\":");
  f.print(g_config.display.layout.timecodeScaleX);
  f.print(",\"display_layout_tc_size_y\":");
  f.print(g_config.display.layout.timecodeScaleY);
  f.print(",\"display_layout_tc_font\":");
  f.print(g_config.display.layout.timecodeFont);
  f.print(",\"display_layout_tc_color\":");
  f.print(g_config.display.layout.timecodeColor);
  f.print(",\"display_layout_tc_align\":");
  f.print(g_config.display.layout.timecodeAlign);
  f.print(",\"display_layout_header_x\":");
  f.print(g_config.display.layout.headerX);
  f.print(",\"display_layout_header_y\":");
  f.print(g_config.display.layout.headerY);
  f.print(",\"display_layout_wifi_x\":");
  f.print(g_config.display.layout.wifiX);
  f.print(",\"display_layout_wifi_y\":");
  f.print(g_config.display.layout.wifiY);
  f.print(",\"display_layout_divider_y\":");
  f.print(g_config.display.layout.dividerY);
  f.print(",\"display_layout_status_y\":");
  f.print(g_config.display.layout.statusStartY);
  f.print(",\"display_layout_status_gap\":");
  f.print(g_config.display.layout.statusSpacing);
  for (uint8_t i = 0; i < DISPLAY_INFO_SLOT_COUNT; i++) {
    f.print(",\"display_layout_info");
    f.print(i + 1);
    f.print("_enabled\":");
    f.print(g_config.display.layout.infoEnabled[i] ? "true" : "false");
    f.print(",\"display_layout_info");
    f.print(i + 1);
    f.print("_source\":");
    f.print(g_config.display.layout.infoSource[i]);
    f.print(",\"display_layout_info");
    f.print(i + 1);
    f.print("_x\":");
    f.print(g_config.display.layout.infoX[i]);
    f.print(",\"display_layout_info");
    f.print(i + 1);
    f.print("_y\":");
    f.print(g_config.display.layout.infoY[i]);
    f.print(",\"display_layout_info");
    f.print(i + 1);
    f.print("_font\":");
    f.print(g_config.display.layout.infoFont[i]);
    f.print(",\"display_layout_info");
    f.print(i + 1);
    f.print("_color\":");
    f.print(g_config.display.layout.infoColor[i]);
    f.print(",\"display_layout_info");
    f.print(i + 1);
    f.print("_align\":");
    f.print(g_config.display.layout.infoAlign[i]);
  }
  f.print("}\n");
  f.close();
}
 
static void loadConfig() {
  loadDefaultConfig();
  if (!LittleFS.begin()) return;
  if (!LittleFS.exists(CONFIG_PATH)) return;
 
  File f = LittleFS.open(CONFIG_PATH, "r");
  if (!f) return;
 
  String s = f.readString();
  f.close();
 
  String name;
  if (extractJsonString(s, "device_name", name)) {
    name.trim();
    if (name.length()) name.toCharArray(g_deviceName, sizeof(g_deviceName));
  }

  bool enabled = g_config.display.enabled;
  if (extractJsonBool(s, "display_enabled", enabled)) g_config.display.enabled = enabled;

  String type;
  if (extractJsonString(s, "display_type", type)) {
    type.toLowerCase();
    if (type == "st7735s" || type == "none") {
      strlcpy(g_config.display.type, type.c_str(), sizeof(g_config.display.type));
    }
  }

  String tab;
  if (extractJsonString(s, "display_tab", tab)) {
    tab.toLowerCase();
    if (tab == "green" || tab == "red" || tab == "black") {
      strlcpy(g_config.display.tab, tab.c_str(), sizeof(g_config.display.tab));
    }
  }

  String mode;
  if (extractJsonString(s, "display_mode", mode)) {
    mode.toLowerCase();
    if (mode == "fast" || mode == "stable") {
      strlcpy(g_config.display.mode, mode.c_str(), sizeof(g_config.display.mode));
    }
  }

  int rotation = g_config.display.rotation;
  if (extractJsonInt(s, "display_rotation", rotation)) g_config.display.rotation = (int8_t)(rotation & 0x03);

  int sda = g_config.display.sdaPin;
  if (extractJsonInt(s, "display_sda", sda)) g_config.display.sdaPin = (int8_t)sda;

  int scl = g_config.display.sclPin;
  if (extractJsonInt(s, "display_scl", scl)) g_config.display.sclPin = (int8_t)scl;

  int cs = g_config.display.csPin;
  if (extractJsonInt(s, "display_cs", cs)) g_config.display.csPin = (int8_t)cs;

  int dc = g_config.display.dcPin;
  if (extractJsonInt(s, "display_dc", dc)) g_config.display.dcPin = (int8_t)dc;

  int rst = g_config.display.rstPin;
  if (extractJsonInt(s, "display_rst", rst)) g_config.display.rstPin = (int8_t)rst;

  int bl = g_config.display.blPin;
  if (extractJsonInt(s, "display_bl", bl)) g_config.display.blPin = (int8_t)bl;

  int blLevel = g_config.display.blLevel;
  if (extractJsonInt(s, "display_bl_level", blLevel)) {
    g_config.display.blLevel = (uint8_t)constrain(blLevel, 0, 255);
  }

  bool blInvert = g_config.display.blInvert;
  if (extractJsonBool(s, "display_bl_invert", blInvert)) g_config.display.blInvert = blInvert;

  bool blAlwaysOn = g_config.display.blAlwaysOn;
  if (extractJsonBool(s, "display_bl_always_on", blAlwaysOn)) g_config.display.blAlwaysOn = blAlwaysOn;

  bool showHeader = g_config.display.layout.showHeader;
  if (extractJsonBool(s, "display_layout_header", showHeader)) g_config.display.layout.showHeader = showHeader;

  bool showWifi = g_config.display.layout.showWifiLine;
  if (extractJsonBool(s, "display_layout_wifi", showWifi)) g_config.display.layout.showWifiLine = showWifi;

  bool showStats = g_config.display.layout.showStats;
  if (extractJsonBool(s, "display_layout_stats", showStats)) g_config.display.layout.showStats = showStats;

  int tcX = g_config.display.layout.timecodeX;
  if (extractJsonInt(s, "display_layout_tc_x", tcX)) g_config.display.layout.timecodeX = (int16_t)constrain(tcX, -1, 240);

  int tcY = g_config.display.layout.timecodeY;
  if (extractJsonInt(s, "display_layout_tc_y", tcY)) g_config.display.layout.timecodeY = (int16_t)constrain(tcY, 0, 240);

  int tcSizeX = g_config.display.layout.timecodeScaleX;
  if (extractJsonInt(s, "display_layout_tc_size_x", tcSizeX)) g_config.display.layout.timecodeScaleX = (uint8_t)constrain(tcSizeX, 1, 5);

  int tcSizeY = g_config.display.layout.timecodeScaleY;
  if (extractJsonInt(s, "display_layout_tc_size_y", tcSizeY)) g_config.display.layout.timecodeScaleY = (uint8_t)constrain(tcSizeY, 1, 5);

  int tcFont = g_config.display.layout.timecodeFont;
  if (extractJsonInt(s, "display_layout_tc_font", tcFont)) g_config.display.layout.timecodeFont = (uint8_t)constrain(tcFont, 0, 3);

  int tcColor = g_config.display.layout.timecodeColor;
  if (extractJsonInt(s, "display_layout_tc_color", tcColor)) g_config.display.layout.timecodeColor = (uint8_t)constrain(tcColor, 0, 8);

  int tcAlign = g_config.display.layout.timecodeAlign;
  if (extractJsonInt(s, "display_layout_tc_align", tcAlign)) g_config.display.layout.timecodeAlign = (uint8_t)constrain(tcAlign, 0, 2);

  int headerX = g_config.display.layout.headerX;
  if (extractJsonInt(s, "display_layout_header_x", headerX)) g_config.display.layout.headerX = (int16_t)constrain(headerX, -1, 240);
  int headerY = g_config.display.layout.headerY;
  if (extractJsonInt(s, "display_layout_header_y", headerY)) g_config.display.layout.headerY = (int16_t)constrain(headerY, 0, 240);
  int wifiX = g_config.display.layout.wifiX;
  if (extractJsonInt(s, "display_layout_wifi_x", wifiX)) g_config.display.layout.wifiX = (int16_t)constrain(wifiX, -1, 240);
  int wifiY = g_config.display.layout.wifiY;
  if (extractJsonInt(s, "display_layout_wifi_y", wifiY)) g_config.display.layout.wifiY = (int16_t)constrain(wifiY, 0, 240);
  int dividerY = g_config.display.layout.dividerY;
  if (extractJsonInt(s, "display_layout_divider_y", dividerY)) g_config.display.layout.dividerY = (int16_t)constrain(dividerY, 0, 240);

  int statusY = g_config.display.layout.statusStartY;
  if (extractJsonInt(s, "display_layout_status_y", statusY)) g_config.display.layout.statusStartY = (int16_t)constrain(statusY, 0, 240);

  int statusGap = g_config.display.layout.statusSpacing;
  if (extractJsonInt(s, "display_layout_status_gap", statusGap)) g_config.display.layout.statusSpacing = (int16_t)constrain(statusGap, 4, 24);

  for (uint8_t i = 0; i < DISPLAY_INFO_SLOT_COUNT; i++) {
    String base = String("display_layout_info") + String(i + 1) + "_";
    char keyBuf[48];
    bool enabled = g_config.display.layout.infoEnabled[i];
    (base + "enabled").toCharArray(keyBuf, sizeof(keyBuf));
    if (extractJsonBool(s, keyBuf, enabled)) g_config.display.layout.infoEnabled[i] = enabled;

    int source = g_config.display.layout.infoSource[i];
    (base + "source").toCharArray(keyBuf, sizeof(keyBuf));
    if (extractJsonInt(s, keyBuf, source)) g_config.display.layout.infoSource[i] = (uint8_t)constrain(source, 0, 20);

    int x = g_config.display.layout.infoX[i];
    (base + "x").toCharArray(keyBuf, sizeof(keyBuf));
    if (extractJsonInt(s, keyBuf, x)) g_config.display.layout.infoX[i] = (int16_t)constrain(x, -1, 240);

    int y = g_config.display.layout.infoY[i];
    (base + "y").toCharArray(keyBuf, sizeof(keyBuf));
    if (extractJsonInt(s, keyBuf, y)) g_config.display.layout.infoY[i] = (int16_t)constrain(y, 0, 240);

    int font = g_config.display.layout.infoFont[i];
    (base + "font").toCharArray(keyBuf, sizeof(keyBuf));
    if (extractJsonInt(s, keyBuf, font)) g_config.display.layout.infoFont[i] = (uint8_t)constrain(font, 0, 3);

    int color = g_config.display.layout.infoColor[i];
    (base + "color").toCharArray(keyBuf, sizeof(keyBuf));
    if (extractJsonInt(s, keyBuf, color)) g_config.display.layout.infoColor[i] = (uint8_t)constrain(color, 0, 8);

    int align = g_config.display.layout.infoAlign[i];
    (base + "align").toCharArray(keyBuf, sizeof(keyBuf));
    if (extractJsonInt(s, keyBuf, align)) g_config.display.layout.infoAlign[i] = (uint8_t)constrain(align, 0, 2);
  }
}
 
static void onSaveConfig() { g_shouldSaveConfig = true; }

static String argOrEmpty(const char* name) {
  return g_server.hasArg(name) ? g_server.arg(name) : String();
}

static void applyConfigFromRequest() {
  String name = argOrEmpty("device_name");
  name.trim();
  if (name.length()) name.toCharArray(g_deviceName, sizeof(g_deviceName));

  g_config.display.enabled = (argOrEmpty("display_enabled") == "1");

  String type = argOrEmpty("display_type");
  type.toLowerCase();
  if (type == "st7735s" || type == "none") {
    strlcpy(g_config.display.type, type.c_str(), sizeof(g_config.display.type));
  }

  String tab = argOrEmpty("display_tab");
  tab.toLowerCase();
  if (tab == "black" || tab == "green" || tab == "red") {
    strlcpy(g_config.display.tab, tab.c_str(), sizeof(g_config.display.tab));
  }

  String mode = argOrEmpty("display_mode");
  mode.toLowerCase();
  if (mode == "fast" || mode == "stable") {
    strlcpy(g_config.display.mode, mode.c_str(), sizeof(g_config.display.mode));
  }

  if (g_server.hasArg("display_rotation")) {
    g_config.display.rotation = (int8_t)(g_server.arg("display_rotation").toInt() & 0x03);
  }
  if (g_server.hasArg("display_sda")) {
    g_config.display.sdaPin = (int8_t)g_server.arg("display_sda").toInt();
  }
  if (g_server.hasArg("display_scl")) {
    g_config.display.sclPin = (int8_t)g_server.arg("display_scl").toInt();
  }
  if (g_server.hasArg("display_cs")) {
    g_config.display.csPin = (int8_t)g_server.arg("display_cs").toInt();
  }
  if (g_server.hasArg("display_dc")) {
    g_config.display.dcPin = (int8_t)g_server.arg("display_dc").toInt();
  }
  if (g_server.hasArg("display_rst")) {
    g_config.display.rstPin = (int8_t)g_server.arg("display_rst").toInt();
  }
  if (g_server.hasArg("display_bl")) {
    g_config.display.blPin = (int8_t)g_server.arg("display_bl").toInt();
  }
  if (g_server.hasArg("display_bl_level")) {
    g_config.display.blLevel = (uint8_t)constrain(g_server.arg("display_bl_level").toInt(), 0, 255);
  }
  if (g_server.hasArg("display_bl_invert")) {
    g_config.display.blInvert = (g_server.arg("display_bl_invert") == "1");
  }
  if (g_server.hasArg("display_bl_always_on")) {
    g_config.display.blAlwaysOn = (g_server.arg("display_bl_always_on") == "1");
  }

  if (g_server.hasArg("display_layout_header")) {
    g_config.display.layout.showHeader = (g_server.arg("display_layout_header") == "1");
  }
  if (g_server.hasArg("display_layout_wifi")) {
    g_config.display.layout.showWifiLine = (g_server.arg("display_layout_wifi") == "1");
  }
  if (g_server.hasArg("display_layout_stats")) {
    g_config.display.layout.showStats = (g_server.arg("display_layout_stats") == "1");
  }
  if (g_server.hasArg("display_layout_tc_x")) {
    g_config.display.layout.timecodeX = (int16_t)constrain(g_server.arg("display_layout_tc_x").toInt(), -1, 240);
  }
  if (g_server.hasArg("display_layout_tc_y")) {
    g_config.display.layout.timecodeY = (int16_t)constrain(g_server.arg("display_layout_tc_y").toInt(), 0, 240);
  }
  if (g_server.hasArg("display_layout_tc_size")) {
    uint8_t legacy = (uint8_t)constrain(g_server.arg("display_layout_tc_size").toInt(), 1, 5);
    g_config.display.layout.timecodeScaleX = legacy;
    g_config.display.layout.timecodeScaleY = legacy;
  }
  if (g_server.hasArg("display_layout_tc_size_x")) {
    g_config.display.layout.timecodeScaleX = (uint8_t)constrain(g_server.arg("display_layout_tc_size_x").toInt(), 1, 5);
  }
  if (g_server.hasArg("display_layout_tc_size_y")) {
    g_config.display.layout.timecodeScaleY = (uint8_t)constrain(g_server.arg("display_layout_tc_size_y").toInt(), 1, 5);
  }
  if (g_server.hasArg("display_layout_tc_font")) {
    g_config.display.layout.timecodeFont = (uint8_t)constrain(g_server.arg("display_layout_tc_font").toInt(), 0, 3);
  }
  if (g_server.hasArg("display_layout_tc_color")) {
    g_config.display.layout.timecodeColor = (uint8_t)constrain(g_server.arg("display_layout_tc_color").toInt(), 0, 8);
  }
  if (g_server.hasArg("display_layout_tc_align")) {
    g_config.display.layout.timecodeAlign = (uint8_t)constrain(g_server.arg("display_layout_tc_align").toInt(), 0, 2);
  }
  if (g_server.hasArg("display_layout_header_x")) {
    g_config.display.layout.headerX = (int16_t)constrain(g_server.arg("display_layout_header_x").toInt(), -1, 240);
  }
  if (g_server.hasArg("display_layout_header_y")) {
    g_config.display.layout.headerY = (int16_t)constrain(g_server.arg("display_layout_header_y").toInt(), 0, 240);
  }
  if (g_server.hasArg("display_layout_wifi_x")) {
    g_config.display.layout.wifiX = (int16_t)constrain(g_server.arg("display_layout_wifi_x").toInt(), -1, 240);
  }
  if (g_server.hasArg("display_layout_wifi_y")) {
    g_config.display.layout.wifiY = (int16_t)constrain(g_server.arg("display_layout_wifi_y").toInt(), 0, 240);
  }
  if (g_server.hasArg("display_layout_divider_y")) {
    g_config.display.layout.dividerY = (int16_t)constrain(g_server.arg("display_layout_divider_y").toInt(), 0, 240);
  }
  if (g_server.hasArg("display_layout_status_y")) {
    g_config.display.layout.statusStartY = (int16_t)constrain(g_server.arg("display_layout_status_y").toInt(), 0, 240);
  }
  if (g_server.hasArg("display_layout_status_gap")) {
    g_config.display.layout.statusSpacing = (int16_t)constrain(g_server.arg("display_layout_status_gap").toInt(), 4, 24);
  }
  for (uint8_t i = 0; i < DISPLAY_INFO_SLOT_COUNT; i++) {
    String prefix = String("display_layout_info") + String(i + 1) + "_";
    if (g_server.hasArg(prefix + "enabled")) {
      g_config.display.layout.infoEnabled[i] = (g_server.arg(prefix + "enabled") == "1");
    }
    if (g_server.hasArg(prefix + "source")) {
      g_config.display.layout.infoSource[i] = (uint8_t)constrain(g_server.arg(prefix + "source").toInt(), 0, 20);
    }
    if (g_server.hasArg(prefix + "x")) {
      g_config.display.layout.infoX[i] = (int16_t)constrain(g_server.arg(prefix + "x").toInt(), -1, 240);
    }
    if (g_server.hasArg(prefix + "y")) {
      g_config.display.layout.infoY[i] = (int16_t)constrain(g_server.arg(prefix + "y").toInt(), 0, 240);
    }
    if (g_server.hasArg(prefix + "font")) {
      g_config.display.layout.infoFont[i] = (uint8_t)constrain(g_server.arg(prefix + "font").toInt(), 0, 3);
    }
    if (g_server.hasArg(prefix + "color")) {
      g_config.display.layout.infoColor[i] = (uint8_t)constrain(g_server.arg(prefix + "color").toInt(), 0, 8);
    }
    if (g_server.hasArg(prefix + "align")) {
      g_config.display.layout.infoAlign[i] = (uint8_t)constrain(g_server.arg(prefix + "align").toInt(), 0, 2);
    }
  }

  g_shouldSaveConfig = true;
}
 
// AppleMIDI session events (optional but nice for the UI)
static uint32_t g_sessions = 0;
static uint32_t g_sessionDisconnects = 0;
static void onAppleMidiConnected(const APPLEMIDI_NAMESPACE::ssrc_t& ssrc, const char* name) {
  (void)ssrc; (void)name;
  g_sessions++;
}
static void onAppleMidiDisconnected(const APPLEMIDI_NAMESPACE::ssrc_t& ssrc) {
  (void)ssrc;
  g_sessionDisconnects++;
}
 
static void onMTCQuarterFrame(byte data) {
  g_midiTotalIn++;
  g_mtc.qfCount++;
 
  // Forward only MTC Quarter Frame to DIN MIDI OUT
  Serial1.write(0xF1);
  Serial1.write(data);
  g_midiTotalForwarded++;
 
  uint8_t msg = (data >> 4) & 0x07;
  uint8_t val = data & 0x0F;
 
  g_qf[msg] = val;
  g_qfSeen[msg] = true;
 
  // When type 7 arrives, we likely have a whole frame's worth.
  if (msg == 7) {
    bool complete = true;
    for (int i = 0; i < 8; i++) complete &= g_qfSeen[i];
    if (!complete) return;
 
    uint8_t frame = (uint8_t)(((g_qf[1] & 0x01) << 4) | (g_qf[0] & 0x0F));
    uint8_t sec   = (uint8_t)(((g_qf[3] & 0x03) << 4) | (g_qf[2] & 0x0F));
    uint8_t min   = (uint8_t)(((g_qf[5] & 0x03) << 4) | (g_qf[4] & 0x0F));
    uint8_t hour  = (uint8_t)(((g_qf[7] & 0x01) << 4) | (g_qf[6] & 0x0F));
    uint8_t rateB = (uint8_t)((g_qf[7] >> 1) & 0x03);
 
    g_mtc.frame = frame;
    g_mtc.sec = sec;
    g_mtc.min = min;
    g_mtc.hour = hour;
    g_mtc.rateBits = rateB;
    g_mtc.valid = true;
    g_mtc.lastUpdateMs = millis();
    g_timecodeDirty = true;

    for (int i = 0; i < 8; i++) g_qfSeen[i] = false;
  }
}

static void drawTimecodeDigits(const String& tc, bool fullRedraw) {
  if (!g_display) return;
  const uint8_t scaleX = constrain(g_config.display.layout.timecodeScaleX, 1, 5);
  const uint8_t scaleY = constrain(g_config.display.layout.timecodeScaleY, 1, 5);
  const uint8_t fontId = g_config.display.layout.timecodeFont;
  const uint16_t color = displayColorFromId(g_config.display.layout.timecodeColor);
  const uint8_t align = g_config.display.layout.timecodeAlign;
  const int16_t y = constrain(g_config.display.layout.timecodeY, 0, (int16_t)g_display->height() - 1);
  const uint8_t digitPos[8] = {0, 1, 3, 4, 6, 7, 9, 10};
  int16_t widths[11] = {0};
  int16_t heights[11] = {0};
  int16_t totalW = 0;
  int16_t maxH = 0;
  if (fontId == DISPLAY_FONT_BITMAP) {
    const int16_t charW = 6 * scaleX;
    const int16_t charH = 8 * scaleY;
    for (uint8_t i = 0; i < tc.length() && i < 11; i++) {
      widths[i] = charW;
      heights[i] = charH;
      totalW += charW;
      if (charH > maxH) maxH = charH;
    }
  } else {
    for (uint8_t i = 0; i < tc.length() && i < 11; i++) {
      String ch = String(tc[i]);
      measureDisplayText(ch, fontId, scaleX, scaleY, widths[i], heights[i]);
      if (widths[i] <= 0) widths[i] = 8;
      if (heights[i] <= 0) heights[i] = 12;
      totalW += widths[i];
      if (heights[i] > maxH) maxH = heights[i];
    }
  }

  int16_t anchorX = g_config.display.layout.timecodeX;
  if (anchorX < 0) anchorX = g_display->width() / 2;
  const int16_t x = resolveAlignedX(anchorX, align, totalW, g_display->width());
  const int16_t clearY = (y > 2) ? (y - 2) : 0;
  int16_t clearH = maxH + 6;
  const int16_t maxClearH = g_display->height() - clearY;
  if (clearH > maxClearH) clearH = maxClearH;

  if (fullRedraw) {
    g_display->fillRect(0, clearY, g_display->width(), clearH, ST77XX_BLACK);
  }

  configureDisplayText(fontId, scaleX, scaleY);
  g_display->setTextColor(color, ST77XX_BLACK);

  int16_t cursorX = x;
  for (uint8_t i = 0; i < 11 && i < tc.length(); i++) {
    const char next = tc[i];
    const char prev = (i < g_lastDisplayTc.length()) ? g_lastDisplayTc[i] : '\0';
    const bool changed = fullRedraw || next != prev;
    const int16_t cw = widths[i];
    const int16_t ch = heights[i];
    if (changed) {
      g_display->fillRect(cursorX, clearY, cw, clearH, ST77XX_BLACK);
      g_display->setCursor(cursorX, y);
      g_display->print(next);
    }
    cursorX += cw;
  }
}

static void drawInfoSlot(uint8_t slot, const String& value, bool fullRedraw) {
  if (!g_display || slot >= DISPLAY_INFO_SLOT_COUNT) return;
  if (!g_config.display.layout.showStats || !g_config.display.layout.infoEnabled[slot]) return;
  const uint16_t color = displayColorFromId(g_config.display.layout.infoColor[slot]);
  const uint8_t fontId = g_config.display.layout.infoFont[slot];
  const uint8_t align = g_config.display.layout.infoAlign[slot];
  const int16_t x = g_config.display.layout.infoX[slot];
  const int16_t y = g_config.display.layout.infoY[slot];
  const bool changed = fullRedraw || g_lastDisplayInfo[slot] != value;
  if (!changed) return;
  drawAlignedText(x, y, align, fontId, 1, color, value, true);
}

static void renderDisplay() {
  if (g_displayDiag.active) return;
  if (!g_displayReady || !g_display) return;
  const uint32_t now = millis();
  const bool fastMode = displayModeFast();

  const bool wifiOk = (WiFi.status() == WL_CONNECTED);
  const bool mtcOk = g_mtc.valid && (millis() - g_mtc.lastUpdateMs) < 2000;

  String tc = g_mtc.valid
    ? (two(g_mtc.hour) + ":" + two(g_mtc.min) + ":" + two(g_mtc.sec) + ":" + two(g_mtc.frame))
    : "--:--:--:--";

  const String ssid = wifiOk ? WiFi.SSID() : String("");
  const String ip = wifiOk ? WiFi.localIP().toString() : String("offline");
  const String gw = wifiOk ? WiFi.gatewayIP().toString() : String("offline");
  const String dns = wifiOk ? WiFi.dnsIP().toString() : String("offline");
  const String mac = WiFi.macAddress();
  const String net = wifiOk ? WiFi.localIP().toString() : String("AP / offline");
  const String age = g_mtc.valid ? String(now - g_mtc.lastUpdateMs) + " ms" : String("-");
  const String uptime = formatUptime(now);
  const uint32_t uptimeSec = ((now / 1000UL) > 0) ? (now / 1000UL) : 1;
  const String qfRate = String((float)g_mtc.qfCount / (float)uptimeSec, 1) + " /s";
  const String health = String("HTTP ") + String(g_httpRequestCount) + " | loop " + String(g_lastLoopMs) + " ms | max " + String(g_maxLoopGapMs) + " ms";
  const String mtcState = g_mtc.valid ? (mtcOk ? "running" : "stale") : "none";
  const int rssi = wifiOk ? WiFi.RSSI() : 0;
  const int channel = wifiOk ? WiFi.channel() : 0;
  const uint32_t heapFree = ESP.getFreeHeap();
  const uint32_t flashSize = ESP.getFlashChipRealSize();
  const String chipId = String(ESP.getChipId(), HEX);
  const String fps = String(rateLabel(g_mtc.rateBits));
  const bool uiNeedsRedraw = !g_displayFrameDrawn || g_displayDirty;
  const bool statusChanged = uiNeedsRedraw ||
    g_lastDisplayWifiOk != wifiOk ||
    g_lastDisplayMtcOk != mtcOk;
  const bool tcChanged = uiNeedsRedraw || g_timecodeDirty || g_lastDisplayTc != tc;
  const bool ageNeedsUpdate = g_config.display.layout.showStats && (!fastMode) &&
    (uiNeedsRedraw || !g_lastAgeUpdateMs || (now - g_lastAgeUpdateMs) > 1000);
  const bool frameDirty = uiNeedsRedraw || statusChanged || tcChanged || ageNeedsUpdate;
  if (!frameDirty) return;

  const String infoValues[DISPLAY_INFO_SLOT_COUNT] = {
    displayInfoValue(g_config.display.layout.infoSource[0], tc, fps, net, age, uptime, qfRate, health, mtcState, wifiOk, ssid, ip, gw, dns, String(g_mdnsOk ? (sanitizeHostname(g_deviceName) + ".local") : String("")), mac, rssi, channel, g_mtc.qfCount, g_midiTotalForwarded, g_sessions, heapFree, flashSize, chipId, now),
    displayInfoValue(g_config.display.layout.infoSource[1], tc, fps, net, age, uptime, qfRate, health, mtcState, wifiOk, ssid, ip, gw, dns, String(g_mdnsOk ? (sanitizeHostname(g_deviceName) + ".local") : String("")), mac, rssi, channel, g_mtc.qfCount, g_midiTotalForwarded, g_sessions, heapFree, flashSize, chipId, now),
    displayInfoValue(g_config.display.layout.infoSource[2], tc, fps, net, age, uptime, qfRate, health, mtcState, wifiOk, ssid, ip, gw, dns, String(g_mdnsOk ? (sanitizeHostname(g_deviceName) + ".local") : String("")), mac, rssi, channel, g_mtc.qfCount, g_midiTotalForwarded, g_sessions, heapFree, flashSize, chipId, now),
  };

  g_display->startWrite();
  g_display->setTextWrap(false);

  if (uiNeedsRedraw) {
    g_display->fillScreen(ST77XX_BLACK);
    if (g_config.display.layout.showHeader) {
      drawAlignedText(g_config.display.layout.headerX, g_config.display.layout.headerY, DISPLAY_ALIGN_LEFT, DISPLAY_FONT_BITMAP, 1, ST77XX_CYAN, g_deviceName, false);
    }
    if (g_config.display.layout.showWifiLine) {
      drawAlignedText(g_config.display.layout.wifiX, g_config.display.layout.wifiY, DISPLAY_ALIGN_LEFT, DISPLAY_FONT_BITMAP, 1, ST77XX_GREEN, "Wi-Fi", false);
    }
    if (g_config.display.layout.showHeader || g_config.display.layout.showWifiLine) {
      g_display->drawFastHLine(4, g_config.display.layout.dividerY, g_display->width() - 8, ST77XX_BLUE);
    }
    g_displayFrameDrawn = true;
  }

  if (statusChanged && g_config.display.layout.showWifiLine) {
    drawAlignedText(g_config.display.layout.wifiX, g_config.display.layout.wifiY, DISPLAY_ALIGN_LEFT, DISPLAY_FONT_BITMAP, 1, mtcOk ? ST77XX_GREEN : ST77XX_RED, padRight(wifiOk ? "Wi-Fi connected" : "Wi-Fi offline", 18), true);
  }

  if (tcChanged) {
    drawTimecodeDigits(tc, uiNeedsRedraw);
  }

  if (g_config.display.layout.showStats) {
    for (uint8_t i = 0; i < DISPLAY_INFO_SLOT_COUNT; i++) {
      drawInfoSlot(i, infoValues[i], uiNeedsRedraw);
      g_lastDisplayInfo[i] = infoValues[i];
    }
    if (ageNeedsUpdate) {
      g_lastAgeUpdateMs = now;
    }
  }
  g_display->endWrite();

  g_displayDirty = false;
  g_timecodeDirty = false;
  g_lastDisplayTc = tc;
  g_lastDisplayWifiOk = wifiOk;
  g_lastDisplayMtcOk = mtcOk;
}

static void drawDiagScreen(uint16_t bg, uint16_t fg, const char* title, const char* subtitle) {
  if (!g_display) return;
  g_display->fillScreen(bg);
  g_display->setTextWrap(false);
  g_display->setTextColor(fg, bg);

  g_display->setTextSize(2);
  g_display->setCursor(6, 10);
  g_display->print(title);

  g_display->setTextSize(1);
  g_display->setCursor(6, 42);
  g_display->print(subtitle);
}

static void drawCheckerPattern() {
  if (!g_display) return;
  const uint16_t c1 = ST77XX_WHITE;
  const uint16_t c2 = ST77XX_BLACK;
  const int cell = 16;
  for (int y = 0; y < g_display->height(); y += cell) {
    for (int x = 0; x < g_display->width(); x += cell) {
      bool on = ((x / cell) + (y / cell)) % 2 == 0;
      g_display->fillRect(x, y, cell, cell, on ? c1 : c2);
    }
  }
  g_display->drawRect(0, 0, g_display->width(), g_display->height(), ST77XX_RED);
  g_display->setTextSize(1);
  g_display->setTextColor(ST77XX_RED, ST77XX_WHITE);
  g_display->setCursor(8, 54);
  g_display->print("CHECKER");
}

static void runDisplayDiagnostics() {
  if (!g_displayDiag.active) return;
  if ((int32_t)(millis() - g_displayDiag.nextMs) < 0) return;

  if (!g_displayReady || !g_display) {
    initDisplay(true);
    if (!g_displayReady || !g_display) {
      g_displayDiag.message = "Display init failed";
      g_displayDiag.success = false;
      g_displayDiag.active = false;
      return;
    }
  }

  switch (g_displayDiag.phase) {
    case 0:
      drawDiagScreen(ST77XX_BLACK, ST77XX_WHITE, "DIAG", "Black screen");
      g_displayDiag.message = "Phase 0: black";
      logDiag(String("Display diag phase 0: ") + buildDisplayDiagDetail());
      break;
    case 1:
      drawDiagScreen(ST77XX_RED, ST77XX_WHITE, "DIAG", "Red screen");
      g_displayDiag.message = "Phase 1: red";
      logDiag(String("Display diag phase 1: ") + buildDisplayDiagDetail());
      break;
    case 2:
      drawDiagScreen(ST77XX_GREEN, ST77XX_BLACK, "DIAG", "Green screen");
      g_displayDiag.message = "Phase 2: green";
      logDiag(String("Display diag phase 2: ") + buildDisplayDiagDetail());
      break;
    case 3:
      drawDiagScreen(ST77XX_BLUE, ST77XX_WHITE, "DIAG", "Blue screen");
      g_displayDiag.message = "Phase 3: blue";
      logDiag(String("Display diag phase 3: ") + buildDisplayDiagDetail());
      break;
    case 4:
      drawDiagScreen(ST77XX_WHITE, ST77XX_BLACK, "DIAG", "White screen");
      g_displayDiag.message = "Phase 4: white";
      logDiag(String("Display diag phase 4: ") + buildDisplayDiagDetail());
      break;
    case 5:
      drawCheckerPattern();
      g_displayDiag.message = "Phase 5: checkerboard";
      logDiag(String("Display diag phase 5: ") + buildDisplayDiagDetail());
      break;
    case 6:
      g_display->fillScreen(ST77XX_BLACK);
      g_display->setTextColor(ST77XX_GREEN, ST77XX_BLACK);
      g_display->setTextSize(2);
      g_display->setCursor(8, 22);
      g_display->print("OK");
      g_display->setTextSize(1);
      g_display->setCursor(8, 52);
      g_display->print("If all colors were visible,");
      g_display->setCursor(8, 64);
      g_display->print("wiring + panel are OK.");
      g_displayDiag.message = "Diagnostic complete";
      g_displayDiag.success = true;
      logDiag(String("Display diag complete: ") + buildDisplayDiagDetail());
      g_displayDiag.active = false;
      g_displayDirty = true;
      return;
    default:
      g_displayDiag.active = false;
      return;
  }

  g_displayDiag.phase++;
  g_displayDiag.nextMs = millis() + 1200;
  g_displayDirty = false;
}
 
static String formatUptime(uint32_t ms) {
  uint32_t s = ms / 1000;
  uint32_t days = s / 86400; s %= 86400;
  uint32_t hours = s / 3600; s %= 3600;
  uint32_t mins = s / 60; s %= 60;
  char buf[48];
  if (days) {
    snprintf(buf, sizeof(buf), "%lud %02lu:%02lu:%02lu", (unsigned long)days, (unsigned long)hours,
             (unsigned long)mins, (unsigned long)s);
  } else {
    snprintf(buf, sizeof(buf), "%02lu:%02lu:%02lu", (unsigned long)hours, (unsigned long)mins, (unsigned long)s);
  }
  return String(buf);
}
 
static void handleRoot() {
  noteHttpActivity();
  static const char PAGE[] PROGMEM =
    "<!doctype html><html><head>"
    "<meta charset='utf-8'/>"
    "<meta name='viewport' content='width=device-width,initial-scale=1'/>"
    "<title>NodeMTC</title>"
    "<style>"
    ":root{--bg:#0b1020;--card:#121a33;--muted:#9fb0ff;--text:#eef2ff;--ok:#3ddc97;--bad:#ff5c7a;--warn:#ffc857}"
    "body{margin:0;font-family:ui-sans-serif,system-ui,-apple-system,Segoe UI,Roboto,Helvetica,Arial;background:radial-gradient(1200px 800px at 10% 0%,#17214a 0%,var(--bg) 55%);color:var(--text)}"
    ".wrap{max-width:980px;margin:0 auto;padding:18px}"
    ".top{display:flex;gap:12px;align-items:center;justify-content:space-between;flex-wrap:wrap}"
    ".brand{display:flex;flex-direction:column;gap:2px}"
    ".title{font-size:18px;font-weight:700;letter-spacing:.3px}"
    ".sub{font-size:12px;color:var(--muted)}"
    ".grid{display:grid;grid-template-columns:repeat(12,1fr);gap:12px;margin-top:14px}"
    ".card{grid-column:span 12;background:rgba(18,26,51,.72);border:1px solid rgba(159,176,255,.18);backdrop-filter: blur(10px);border-radius:14px;padding:14px}"
    ".card h3{margin:0 0 10px 0;font-size:13px;color:var(--muted);font-weight:700;text-transform:uppercase;letter-spacing:.08em}"
    ".row{display:flex;justify-content:space-between;gap:10px;padding:7px 0;border-bottom:1px solid rgba(159,176,255,.12)}"
    ".row:last-child{border-bottom:none}"
    ".k{color:var(--muted);font-size:12px}"
    ".v{font-size:12px;word-break:break-word}"
    ".pill{display:inline-flex;align-items:center;gap:8px;padding:6px 10px;border-radius:999px;border:1px solid rgba(159,176,255,.18);background:rgba(11,16,32,.35);font-size:12px}"
    "select{appearance:none;-webkit-appearance:none;-moz-appearance:none;padding:4px 28px 4px 10px;border-radius:10px;"
    "border:1px solid rgba(159,176,255,.22);background:rgba(11,16,32,.70);color:var(--text);}"
    "select:focus{outline:none;border-color:rgba(159,176,255,.55)}"
    "option{background:var(--card);color:var(--text)}"
    ".dot{width:8px;height:8px;border-radius:50%}"
    ".btns{display:flex;gap:8px;flex-wrap:wrap}"
    "button,a.btn{cursor:pointer;appearance:none;border:1px solid rgba(159,176,255,.22);background:rgba(11,16,32,.55);color:var(--text);padding:8px 10px;border-radius:10px;font-size:12px;text-decoration:none}"
    "button:hover,a.btn:hover{border-color:rgba(159,176,255,.45)}"
    "input{appearance:none;padding:8px 10px;border-radius:10px;border:1px solid rgba(159,176,255,.22);background:rgba(11,16,32,.70);color:var(--text);font-size:12px}"
    "input:focus{outline:none;border-color:rgba(159,176,255,.55)}"
    "textarea{appearance:none;width:100%;min-height:220px;padding:10px;border-radius:12px;border:1px solid rgba(159,176,255,.22);background:rgba(8,12,24,.9);color:var(--text);font-size:11px;line-height:1.45;resize:vertical;box-sizing:border-box}"
    "textarea:focus{outline:none;border-color:rgba(159,176,255,.55)}"
    ".big{font-size:30px;font-weight:800;letter-spacing:.04em}"
    ".tc-small .big{font-size:22px}"
    ".tc-medium .big{font-size:30px}"
    ".tc-large .big{font-size:44px}"
    ".tc-huge .big{font-size:64px}"
    ".style-mono .big{font-family:ui-monospace,SFMono-Regular,Menlo,Monaco,Consolas,monospace}"
    ".style-rounded .big{font-family:ui-rounded,system-ui,-apple-system,Segoe UI,Roboto,Helvetica,Arial}"
    ".style-digital .big{font-family:ui-monospace,SFMono-Regular,Menlo,Monaco,Consolas,monospace;text-shadow:0 0 10px rgba(159,176,255,.35),0 0 22px rgba(61,220,151,.18);letter-spacing:.08em}"
    ".mono{font-family:ui-monospace,SFMono-Regular,Menlo,Monaco,Consolas,monospace}"
    ".field{display:flex;flex-direction:column;gap:6px}"
    ".field label{font-size:11px;color:var(--muted);text-transform:uppercase;letter-spacing:.08em}"
    ".fieldrow{display:grid;grid-template-columns:repeat(2,minmax(0,1fr));gap:10px}"
    ".preview-actions{display:flex;gap:8px;flex-wrap:wrap;margin-bottom:10px}"
    ".preview-item{position:absolute;touch-action:none;user-select:none;cursor:grab}"
    ".preview-item.dragging{cursor:grabbing;outline:1px dashed rgba(110,216,255,.8);outline-offset:4px}"
    ".preview-tc{font-weight:700;color:#f7fbff;text-shadow:0 0 8px rgba(255,255,255,.15)}"
    ".preview-stats{display:flex;flex-direction:column;gap:3px}"
    ".tabs{grid-column:1/-1;display:flex;gap:8px;flex-wrap:wrap;align-items:center;margin:14px 0 8px}"
    ".tab-btn{border:1px solid rgba(159,176,255,.22);background:rgba(11,16,32,.55);color:var(--text);padding:9px 12px;border-radius:999px;font-size:12px;cursor:pointer}"
    ".tab-btn.active{background:rgba(110,136,255,.18);border-color:rgba(110,136,255,.55)}"
    ".tab-panel{display:none}"
    ".tab-panel.active{display:block}"
    ".layout-shell{display:grid;grid-template-columns:minmax(0,1fr);gap:12px}"
    ".layout-preview-card{margin-top:0;order:-1}"
    ".layout-preview-card #displayPreview{width:100%;max-width:640px;aspect-ratio:160/128;background-image:linear-gradient(180deg,rgba(11,18,36,.96),rgba(5,7,13,.98)),repeating-linear-gradient(0deg,rgba(255,255,255,.035) 0 1px,transparent 1px 4px),repeating-linear-gradient(90deg,rgba(255,255,255,.035) 0 1px,transparent 1px 4px),repeating-linear-gradient(0deg,rgba(255,255,255,.015) 0 16px,transparent 16px 32px),repeating-linear-gradient(90deg,rgba(255,255,255,.015) 0 16px,transparent 16px 32px);image-rendering:pixelated;box-shadow:inset 0 0 0 1px rgba(255,255,255,.04),0 10px 30px rgba(0,0,0,.24)}"
    "@media(min-width:840px){.card.w6{grid-column:span 6}.card.w4{grid-column:span 4}.card.w8{grid-column:span 8}}"
    "@media(min-width:1100px){.layout-shell{grid-template-columns:minmax(0,1.25fr) minmax(300px,380px);align-items:start}.layout-controls{grid-column:1}.layout-preview-card{grid-column:2;position:sticky;top:16px;order:0}}"
    "</style></head><body><div class='wrap'>"
    "<div class='top'>"
    "<div class='brand'><div class='title' id='devName'>NodeMTC</div><div class='sub'>RTP-MIDI → MTC → DIN MIDI OUT</div></div>"
    "<div class='btns'>"
    "<a class='btn' href='/wifi'>Wi‑Fi setup</a>"
    "<a class='btn' href='/api/status' target='_blank'>JSON</a>"
    "<a class='btn' href='#peripherals'>Periferie</a>"
    "<button onclick='reboot()'>Reboot</button>"
    "<button onclick='wipe()'>Wi‑Fi reset</button>"
    "</div>"
    "</div>"
    "<div style='margin-top:12px;display:flex;gap:10px;flex-wrap:wrap;align-items:center'>"
    "<div class='pill'>Timecode size:"
    "<select id='tcSize' style='margin-left:8px;background:transparent;color:var(--text);border:none;outline:none'>"
    "<option value='tc-small'>Small</option>"
    "<option value='tc-medium' selected>Medium</option>"
    "<option value='tc-large'>Large</option>"
    "<option value='tc-huge'>Huge</option>"
    "</select></div>"
    "<div class='pill'>Style:"
    "<select id='tcStyle' style='margin-left:8px;background:transparent;color:var(--text);border:none;outline:none'>"
    "<option value='style-mono' selected>Mono</option>"
    "<option value='style-rounded'>Rounded</option>"
    "<option value='style-digital'>Digital</option>"
    "</select></div>"
    "<div class='pill'>Refresh:"
    "<select id='tcHz' style='margin-left:8px;background:transparent;color:var(--text);border:none;outline:none'>"
    "<option value='100'>100ms</option>"
    "<option value='250' selected>250ms</option>"
    "<option value='500'>500ms</option>"
    "<option value='1000'>1000ms</option>"
    "</select></div>"
    "</div>"
    "<div style='margin-top:10px;display:flex;gap:10px;flex-wrap:wrap'>"
    "<div class='pill'><span class='dot' id='wifiDot' style='background:var(--bad)'></span><span id='wifiPill'>Wi‑Fi: -</span></div>"
    "<div class='pill'><span class='dot' id='mtcDot' style='background:var(--warn)'></span><span id='mtcPill'>MTC: --:--:--:--</span></div>"
    "<div class='pill'><span class='dot' id='rtpDot' style='background:var(--warn)'></span><span id='rtpPill'>RTP-MIDI: -</span></div>"
    "</div>"
    "<div class='grid'>"
    "<div class='card w8'><h3>Timecode</h3>"
    "<div class='big mono' id='mtcBig'>--:--:--:--</div>"
    "<div style='margin-top:10px' class='row'><div class='k'>FPS</div><div class='v mono' id='fps'>-</div></div>"
    "<div class='row'><div class='k'>Last update</div><div class='v mono' id='age'>-</div></div>"
    "<div class='row'><div class='k'>Quarter frames</div><div class='v mono' id='qf'>-</div></div>"
    "<div class='row'><div class='k'>QF rate</div><div class='v mono' id='qfr'>-</div></div>"
    "<div class='row'><div class='k'>Forwarded</div><div class='v mono' id='fwd'>-</div></div>"
    "</div>"
    "<div class='card w4'><h3>System</h3>"
    "<div class='row'><div class='k'>Uptime</div><div class='v mono' id='up'>-</div></div>"
    "<div class='row'><div class='k'>Heap free</div><div class='v mono' id='heap'>-</div></div>"
    "<div class='row'><div class='k'>Flash</div><div class='v mono' id='flash'>-</div></div>"
    "<div class='row'><div class='k'>SDK / Core</div><div class='v mono' id='sdk'>-</div></div>"
    "<div class='row'><div class='k'>Chip ID</div><div class='v mono' id='chip'>-</div></div>"
    "</div>"
    "<div class='card w6'><h3>Network</h3>"
    "<div class='row'><div class='k'>SSID</div><div class='v mono' id='ssid'>-</div></div>"
    "<div class='row'><div class='k'>IP</div><div class='v mono' id='ip'>-</div></div>"
    "<div class='row'><div class='k'>Gateway</div><div class='v mono' id='gw'>-</div></div>"
    "<div class='row'><div class='k'>DNS</div><div class='v mono' id='dns'>-</div></div>"
    "<div class='row'><div class='k'>MAC</div><div class='v mono' id='mac'>-</div></div>"
    "<div class='row'><div class='k'>RSSI / Channel</div><div class='v mono' id='rssi'>-</div></div>"
    "<div class='row'><div class='k'>mDNS</div><div class='v mono' id='mdns'>-</div></div>"
    "<div class='row'><div class='k'>HTTP health</div><div class='v mono' id='health'>-</div></div>"
    "</div>"
    "<div class='card w6'><h3>RTP-MIDI</h3>"
    "<div class='row'><div class='k'>Session name</div><div class='v mono' id='sess'>-</div></div>"
    "<div class='row'><div class='k'>Connect events</div><div class='v mono' id='conn'>-</div></div>"
    "<div class='row'><div class='k'>Disconnect events</div><div class='v mono' id='disc'>-</div></div>"
    "</div>"
    "<div class='tabs'>"
    "<button type='button' class='tab-btn active' data-tab-btn='setup' onclick='showPanel(\"setup\")'>Setup periferie</button>"
    "<button type='button' class='tab-btn' data-tab-btn='layout' onclick='showPanel(\"layout\")'>Display Layout setup</button>"
    "<button type='button' class='tab-btn' data-tab-btn='diag' onclick='showPanel(\"diag\")'>Log and Diag</button>"
    "</div>"
    "<div class='card w12 tab-panel active' data-tab='setup' id='peripherals'><h3>Setup periferie</h3>"
    "<form id='cfgForm'>"
    "<div class='fieldrow'>"
    "<div class='field'><label for='device_name'>Device name</label><input id='device_name' name='device_name' maxlength='32' /></div>"
    "<div class='field'><label for='display_enabled'>Display enabled</label><select id='display_enabled' name='display_enabled'><option value='0'>No</option><option value='1'>Yes</option></select></div>"
    "</div>"
    "<div class='fieldrow' style='margin-top:10px'>"
    "<div class='field'><label for='display_type'>Display type</label><select id='display_type' name='display_type'><option value='st7735s'>ST7735S</option><option value='none'>Disabled</option></select></div>"
    "<div class='field'><label for='display_tab'>ST7735 tab</label><select id='display_tab' name='display_tab'><option value='black'>Black tab</option><option value='green'>Green tab</option><option value='red'>Red tab</option></select></div>"
    "</div>"
    "<div class='fieldrow' style='margin-top:10px'>"
    "<div class='field'><label for='display_rotation'>Rotation</label><select id='display_rotation' name='display_rotation'><option value='0'>0</option><option value='1'>1 landscape</option><option value='2'>2</option><option value='3'>3 landscape</option></select></div>"
    "<div class='field'><label for='display_mode'>Update mode</label><select id='display_mode' name='display_mode'><option value='fast'>Fast</option><option value='stable'>Stable</option></select></div>"
    "</div>"
    "<div class='fieldrow' style='margin-top:10px'>"
    "<div class='field'><label for='display_bl'>BLK / backlight pin</label><input id='display_bl' name='display_bl' type='number' min='-1' max='16' /></div>"
    "<div class='field'><label>&nbsp;</label><div class='sub'>Fast = only redraw changes, Stable = refresh helper fields more often.</div></div>"
    "</div>"
    "<div class='fieldrow' style='margin-top:10px'>"
    "<div class='field'><label for='display_sda'>SDA / MOSI</label><input id='display_sda' name='display_sda' type='number' min='-1' max='16' /></div>"
    "<div class='field'><label for='display_scl'>SCL / SCK</label><input id='display_scl' name='display_scl' type='number' min='-1' max='16' /></div>"
    "</div>"
    "<div class='fieldrow' style='margin-top:10px'>"
    "<div class='field'><label for='display_cs'>CS</label><input id='display_cs' name='display_cs' type='number' min='-1' max='16' /></div>"
    "<div class='field'><label for='display_dc'>DC</label><input id='display_dc' name='display_dc' type='number' min='-1' max='16' /></div>"
    "</div>"
    "<div class='fieldrow' style='margin-top:10px'>"
    "<div class='field'><label for='display_rst'>RST</label><input id='display_rst' name='display_rst' type='number' min='-1' max='16' /></div>"
    "<div class='field'><label>&nbsp;</label><button type='submit'>Save peripheral settings</button></div>"
    "</div>"
    "<div class='fieldrow' style='margin-top:10px'>"
    "<div class='field'><label for='display_bl_level'>Backlight level</label><input id='display_bl_level' name='display_bl_level' type='range' min='0' max='255' step='1' /></div>"
    "<div class='field'><label>&nbsp;</label><div class='sub' id='blLevelText'>255</div></div>"
    "</div>"
    "<div class='fieldrow' style='margin-top:10px'>"
    "<div class='field'><label for='display_bl_invert'>Backlight invert</label><select id='display_bl_invert' name='display_bl_invert'><option value='0'>No</option><option value='1'>Yes</option></select></div>"
    "<div class='field'><label for='display_bl_always_on'>Always-on backlight</label><select id='display_bl_always_on' name='display_bl_always_on'><option value='0'>No</option><option value='1'>Yes</option></select></div>"
    "</div>"
    "</div>"
    "<div class='card w12 tab-panel' data-tab='layout'><h3>Display Layout setup</h3>"
    "<div class='layout-shell'>"
    "<div class='layout-controls'>"
    "<div class='sub' style='margin-top:12px;font-weight:600'>Layout</div>"
    "<div class='preview-actions' style='margin-top:10px'>"
    "<button type='button' onclick='applyLayoutPreset(\"default\")'>Default</button>"
    "<button type='button' onclick='applyLayoutPreset(\"compact\")'>Compact</button>"
    "<button type='button' onclick='applyLayoutPreset(\"clockstats\")'>Clock + stats compact</button>"
    "<button type='button' onclick='applyLayoutPreset(\"timecode\")'>Timecode only</button>"
    "</div>"
    "<div class='fieldrow' style='margin-top:10px'>"
    "<div class='field'><label for='display_layout_header'>Show header</label><select id='display_layout_header' name='display_layout_header'><option value='1'>Yes</option><option value='0'>No</option></select></div>"
    "<div class='field'><label for='display_layout_wifi'>Show Wi-Fi line</label><select id='display_layout_wifi' name='display_layout_wifi'><option value='1'>Yes</option><option value='0'>No</option></select></div>"
    "</div>"
    "<div class='fieldrow' style='margin-top:10px'>"
    "<div class='field'><label for='display_layout_stats'>Show stats</label><select id='display_layout_stats' name='display_layout_stats'><option value='1'>Yes</option><option value='0'>No</option></select></div>"
    "<div class='field'><label for='display_layout_tc_align'>Timecode align</label><select id='display_layout_tc_align' name='display_layout_tc_align'><option value='0'>Left</option><option value='1'>Center</option><option value='2'>Right</option></select></div>"
    "</div>"
    "<div class='field' style='display:none'><label for='display_layout_tc_x'>Timecode X</label><input id='display_layout_tc_x' name='display_layout_tc_x' type='number' min='-1' max='240' /></div>"
    "<div class='fieldrow' style='margin-top:10px'>"
    "<div class='field'><label for='display_layout_tc_y'>Timecode Y</label><input id='display_layout_tc_y' name='display_layout_tc_y' type='number' min='0' max='240' /></div>"
    "<div class='field'><label for='display_layout_tc_size_x'>Timecode size X</label><input id='display_layout_tc_size_x' name='display_layout_tc_size_x' type='range' min='1' max='5' step='1' /></div>"
    "</div>"
    "<div class='fieldrow' style='margin-top:10px'>"
    "<div class='field'><label for='display_layout_tc_size_y'>Timecode size Y</label><input id='display_layout_tc_size_y' name='display_layout_tc_size_y' type='range' min='1' max='5' step='1' /></div>"
    "<div class='field'><label>&nbsp;</label><div class='sub'>Timecode scaling uses two faders so you can stretch X and Y independently.</div></div>"
    "</div>"
    "<div class='sub' style='margin-top:12px;font-weight:600'>Typography</div>"
    "<div class='fieldrow' style='margin-top:10px'>"
    "<div class='field'><label for='display_layout_tc_font'>Timecode font</label><select id='display_layout_tc_font' name='display_layout_tc_font'><option value='0'>Bitmap</option><option value='1'>Mono</option><option value='2'>Mono bold</option><option value='3'>Sans</option></select></div>"
    "<div class='field'><label for='display_layout_tc_color'>Timecode color</label><select id='display_layout_tc_color' name='display_layout_tc_color'><option value='0'>White</option><option value='1'>Cyan</option><option value='2'>Green</option><option value='3'>Yellow</option><option value='4'>Red</option><option value='5'>Magenta</option><option value='6'>Blue</option><option value='7'>Orange</option><option value='8'>Gray</option></select></div>"
    "</div>"
    "<div class='fieldrow' style='margin-top:10px'>"
    "<div class='field'><label for='display_layout_header_x'>Header X</label><input id='display_layout_header_x' name='display_layout_header_x' type='number' min='-1' max='240' /></div>"
    "<div class='field'><label for='display_layout_header_y'>Header Y</label><input id='display_layout_header_y' name='display_layout_header_y' type='number' min='0' max='240' /></div>"
    "</div>"
    "<div class='fieldrow' style='margin-top:10px'>"
    "<div class='field'><label for='display_layout_wifi_x'>Wi-Fi X</label><input id='display_layout_wifi_x' name='display_layout_wifi_x' type='number' min='-1' max='240' /></div>"
    "<div class='field'><label for='display_layout_wifi_y'>Wi-Fi Y</label><input id='display_layout_wifi_y' name='display_layout_wifi_y' type='number' min='0' max='240' /></div>"
    "</div>"
    "<div class='fieldrow' style='margin-top:10px'>"
    "<div class='field'><label for='display_layout_divider_y'>Divider Y</label><input id='display_layout_divider_y' name='display_layout_divider_y' type='number' min='0' max='240' /></div>"
    "<div class='field'><label>&nbsp;</label><div class='sub'>Header, Wi-Fi line, and divider can also be repositioned by dragging them in the preview.</div></div>"
    "</div>"
    "<div class='sub' style='margin-top:12px;font-weight:600'>Info rows</div>"
    "<div class='sub' style='margin-bottom:8px'>Each row can show a different data source with its own font, color, and alignment.</div>"
    "<div class='card' style='padding:10px;margin-top:10px;background:rgba(8,12,24,.45)'>"
    "<div class='fieldrow'>"
    "<div class='field'><label for='display_layout_info1_enabled'>Row 1 enabled</label><select id='display_layout_info1_enabled' name='display_layout_info1_enabled'><option value='1'>Yes</option><option value='0'>No</option></select></div>"
    "<div class='field'><label for='display_layout_info1_source'>Row 1 source</label><select id='display_layout_info1_source' name='display_layout_info1_source'><option value='0'>FPS</option><option value='1'>Age</option><option value='2'>IP</option><option value='3'>SSID</option><option value='4'>RSSI</option><option value='5'>Channel</option><option value='6'>Uptime</option><option value='7'>QF count</option><option value='8'>QF rate</option><option value='9'>Forwarded</option><option value='10'>Reset reason</option><option value='11'>mDNS</option><option value='12'>Health</option><option value='13'>MTC state</option><option value='14'>Sessions</option><option value='15'>Gateway</option><option value='16'>DNS</option><option value='17'>MAC</option><option value='18'>Heap free</option><option value='19'>Flash</option><option value='20'>Chip ID</option></select></div>"
    "</div>"
    "<div class='fieldrow' style='margin-top:8px'>"
    "<div class='field' style='display:none'><label for='display_layout_info1_x'>Row 1 X</label><input id='display_layout_info1_x' name='display_layout_info1_x' type='number' min='-1' max='240' /></div>"
    "<div class='field'><label for='display_layout_info1_y'>Row 1 Y</label><input id='display_layout_info1_y' name='display_layout_info1_y' type='number' min='0' max='240' /></div>"
    "</div>"
    "<div class='fieldrow' style='margin-top:8px'>"
    "<div class='field'><label for='display_layout_info1_font'>Row 1 font</label><select id='display_layout_info1_font' name='display_layout_info1_font'><option value='0'>Bitmap</option><option value='1'>Mono</option><option value='2'>Mono bold</option><option value='3'>Sans</option></select></div>"
    "<div class='field'><label for='display_layout_info1_color'>Row 1 color</label><select id='display_layout_info1_color' name='display_layout_info1_color'><option value='0'>White</option><option value='1'>Cyan</option><option value='2'>Green</option><option value='3'>Yellow</option><option value='4'>Red</option><option value='5'>Magenta</option><option value='6'>Blue</option><option value='7'>Orange</option><option value='8'>Gray</option></select></div>"
    "</div>"
    "<div class='fieldrow' style='margin-top:8px'>"
    "<div class='field'><label for='display_layout_info1_align'>Row 1 align</label><select id='display_layout_info1_align' name='display_layout_info1_align'><option value='0'>Left</option><option value='1'>Center</option><option value='2'>Right</option></select></div>"
    "<div class='field'><label>&nbsp;</label><div class='sub'>Drag row 1 in the preview to change X/Y live.</div></div>"
    "</div>"
    "</div>"
    "<div class='card' style='padding:10px;margin-top:10px;background:rgba(8,12,24,.45)'>"
    "<div class='fieldrow'>"
    "<div class='field'><label for='display_layout_info2_enabled'>Row 2 enabled</label><select id='display_layout_info2_enabled' name='display_layout_info2_enabled'><option value='1'>Yes</option><option value='0'>No</option></select></div>"
    "<div class='field'><label for='display_layout_info2_source'>Row 2 source</label><select id='display_layout_info2_source' name='display_layout_info2_source'><option value='0'>FPS</option><option value='1'>Age</option><option value='2'>IP</option><option value='3'>SSID</option><option value='4'>RSSI</option><option value='5'>Channel</option><option value='6'>Uptime</option><option value='7'>QF count</option><option value='8'>QF rate</option><option value='9'>Forwarded</option><option value='10'>Reset reason</option><option value='11'>mDNS</option><option value='12'>Health</option><option value='13'>MTC state</option><option value='14'>Sessions</option><option value='15'>Gateway</option><option value='16'>DNS</option><option value='17'>MAC</option><option value='18'>Heap free</option><option value='19'>Flash</option><option value='20'>Chip ID</option></select></div>"
    "</div>"
    "<div class='fieldrow' style='margin-top:8px'>"
    "<div class='field' style='display:none'><label for='display_layout_info2_x'>Row 2 X</label><input id='display_layout_info2_x' name='display_layout_info2_x' type='number' min='-1' max='240' /></div>"
    "<div class='field'><label for='display_layout_info2_y'>Row 2 Y</label><input id='display_layout_info2_y' name='display_layout_info2_y' type='number' min='0' max='240' /></div>"
    "</div>"
    "<div class='fieldrow' style='margin-top:8px'>"
    "<div class='field'><label for='display_layout_info2_font'>Row 2 font</label><select id='display_layout_info2_font' name='display_layout_info2_font'><option value='0'>Bitmap</option><option value='1'>Mono</option><option value='2'>Mono bold</option><option value='3'>Sans</option></select></div>"
    "<div class='field'><label for='display_layout_info2_color'>Row 2 color</label><select id='display_layout_info2_color' name='display_layout_info2_color'><option value='0'>White</option><option value='1'>Cyan</option><option value='2'>Green</option><option value='3'>Yellow</option><option value='4'>Red</option><option value='5'>Magenta</option><option value='6'>Blue</option><option value='7'>Orange</option><option value='8'>Gray</option></select></div>"
    "</div>"
    "<div class='fieldrow' style='margin-top:8px'>"
    "<div class='field'><label for='display_layout_info2_align'>Row 2 align</label><select id='display_layout_info2_align' name='display_layout_info2_align'><option value='0'>Left</option><option value='1'>Center</option><option value='2'>Right</option></select></div>"
    "<div class='field'><label>&nbsp;</label><div class='sub'>Use this row for the second most important metric.</div></div>"
    "</div>"
    "</div>"
    "<div class='card' style='padding:10px;margin-top:10px;background:rgba(8,12,24,.45)'>"
    "<div class='fieldrow'>"
    "<div class='field'><label for='display_layout_info3_enabled'>Row 3 enabled</label><select id='display_layout_info3_enabled' name='display_layout_info3_enabled'><option value='1'>Yes</option><option value='0'>No</option></select></div>"
    "<div class='field'><label for='display_layout_info3_source'>Row 3 source</label><select id='display_layout_info3_source' name='display_layout_info3_source'><option value='0'>FPS</option><option value='1'>Age</option><option value='2'>IP</option><option value='3'>SSID</option><option value='4'>RSSI</option><option value='5'>Channel</option><option value='6'>Uptime</option><option value='7'>QF count</option><option value='8'>QF rate</option><option value='9'>Forwarded</option><option value='10'>Reset reason</option><option value='11'>mDNS</option><option value='12'>Health</option><option value='13'>MTC state</option><option value='14'>Sessions</option><option value='15'>Gateway</option><option value='16'>DNS</option><option value='17'>MAC</option><option value='18'>Heap free</option><option value='19'>Flash</option><option value='20'>Chip ID</option></select></div>"
    "</div>"
    "<div class='fieldrow' style='margin-top:8px'>"
    "<div class='field' style='display:none'><label for='display_layout_info3_x'>Row 3 X</label><input id='display_layout_info3_x' name='display_layout_info3_x' type='number' min='-1' max='240' /></div>"
    "<div class='field'><label for='display_layout_info3_y'>Row 3 Y</label><input id='display_layout_info3_y' name='display_layout_info3_y' type='number' min='0' max='240' /></div>"
    "</div>"
    "<div class='fieldrow' style='margin-top:8px'>"
    "<div class='field'><label for='display_layout_info3_font'>Row 3 font</label><select id='display_layout_info3_font' name='display_layout_info3_font'><option value='0'>Bitmap</option><option value='1'>Mono</option><option value='2'>Mono bold</option><option value='3'>Sans</option></select></div>"
    "<div class='field'><label for='display_layout_info3_color'>Row 3 color</label><select id='display_layout_info3_color' name='display_layout_info3_color'><option value='0'>White</option><option value='1'>Cyan</option><option value='2'>Green</option><option value='3'>Yellow</option><option value='4'>Red</option><option value='5'>Magenta</option><option value='6'>Blue</option><option value='7'>Orange</option><option value='8'>Gray</option></select></div>"
    "</div>"
    "<div class='fieldrow' style='margin-top:8px'>"
    "<div class='field'><label for='display_layout_info3_align'>Row 3 align</label><select id='display_layout_info3_align' name='display_layout_info3_align'><option value='0'>Left</option><option value='1'>Center</option><option value='2'>Right</option></select></div>"
    "<div class='field'><label>&nbsp;</label><div class='sub'>This row is handy for IP, uptime, or sessions.</div></div>"
    "</div>"
    "</div>"
    "<div class='btns' style='margin-top:6px'>"
    "<button type='button' onclick='setBacklight(255)'>100%</button>"
    "<button type='button' onclick='setBacklight(128)'>50%</button>"
    "<button type='button' onclick='setBacklight(32)'>Dim</button>"
    "<button type='button' onclick='setBacklight(0)'>Off</button>"
    "</div>"
    "<div class='btns' style='margin-top:10px'>"
    "<button type='button' onclick='startDisplay()'>Test display</button>"
    "<button type='button' onclick='stopDisplay()'>Stop display</button>"
    "<button type='button' onclick='runDisplayDiag()'>Run diagnostics</button>"
    "</div>"
    "<div class='sub' id='cfgMsg' style='margin-top:8px'>Settings load from the device and save to LittleFS.</div>"
    "<div class='sub' id='diagSummary' style='margin-top:4px'>Diag summary pending.</div>"
    "<div class='sub' id='diagMsg' style='margin-top:4px'>Diagnostics idle.</div>"
    "</form>"
    "</div>"
    "<div class='card w12 layout-preview-card'><h3>Display Preview</h3>"
    "<div class='sub' style='margin-bottom:8px'>Live náhled toho, co a kam se má na displeji kreslit.</div>"
    "<div id='displayPreview' style='position:relative;width:100%;max-width:640px;aspect-ratio:160/128;background:transparent;border:1px solid rgba(120,160,255,.35);border-radius:10px;overflow:hidden;box-shadow:inset 0 0 0 1px rgba(255,255,255,.04),0 10px 30px rgba(0,0,0,.24);font-family:monospace;image-rendering:pixelated'>"
    "<div style='position:absolute;top:8px;right:8px;padding:4px 7px;border-radius:999px;background:rgba(7,10,18,.72);border:1px solid rgba(120,160,255,.18);color:#b8c6ff;font-size:10px;letter-spacing:.08em;pointer-events:none'>160x128</div>"
    "<div id='pvName' class='preview-item' style='left:8px;top:6px;color:#4ec0ff;font-size:15px;line-height:1'>NodeMTC</div>"
    "<div id='pvWifi' class='preview-item' style='left:8px;top:22px;color:#55ff7a;font-size:14px;line-height:1'>Wi-Fi connected</div>"
    "<div id='pvDivider' class='preview-item' style='left:8px;right:8px;top:76px;height:1px;background:#315eff;opacity:.8'></div>"
    "<div id='pvTc' class='preview-item preview-tc' style='left:50%;top:41%;transform:translateX(-50%);font-size:34px;line-height:1'>00:00:00:00</div>"
    "<div id='pvInfo1' class='preview-item preview-info' style='left:8px;top:66%;color:#f5e56a;font-size:14px;line-height:1'>FPS</div>"
    "<div id='pvInfo2' class='preview-item preview-info' style='left:8px;top:76%;color:#f5e56a;font-size:14px;line-height:1'>Age</div>"
    "<div id='pvInfo3' class='preview-item preview-info' style='left:8px;top:86%;color:#6ed8ff;font-size:14px;line-height:1'>IP</div>"
    "</div>"
    "<div class='preview-actions' style='margin-top:10px'>"
    "<button type='button' onclick='applyPreviewToDevice()'>Apply preview to device</button>"
    "<button type='button' onclick='resetLayoutToLive()'>Reset preview from device</button>"
    "</div>"
    "<div class='sub' style='margin-top:12px;font-weight:600'>User profiles</div>"
    "<div class='btns' style='margin-top:8px'>"
    "<button type='button' onclick='saveLayoutProfile(1)'>Save P1</button>"
    "<button type='button' onclick='saveLayoutProfile(2)'>Save P2</button>"
    "<button type='button' onclick='saveLayoutProfile(3)'>Save P3</button>"
    "</div>"
    "<div class='btns' style='margin-top:8px'>"
    "<button type='button' onclick='loadLayoutProfile(1)'>Load P1</button>"
    "<button type='button' onclick='loadLayoutProfile(2)'>Load P2</button>"
    "<button type='button' onclick='loadLayoutProfile(3)'>Load P3</button>"
    "</div>"
    "<div class='sub' id='profileMsg' style='margin-top:8px'>Profiles are stored in LittleFS as layout snapshots.</div>"
    "</div>"
    "</div>"
    "<div class='card w12 tab-panel' data-tab='diag'><h3>Log and Diag</h3>"
    "<div class='sub' style='margin-bottom:8px'>Detailed firmware log from boot, config changes, display actions, and diagnostics.</div>"
    "<div class='fieldrow' style='margin-bottom:8px'>"
    "<div class='field'><label for='logFilter'>Log filter</label><select id='logFilter'><option value='current'>Current session</option><option value='all'>All</option><option value='boot'>Boot</option><option value='network'>Network</option><option value='display'>Display</option><option value='ui'>UI</option><option value='diag'>Diagnostics</option><option value='system'>System</option><option value='general'>General</option></select></div>"
    "<div class='field'><label>&nbsp;</label><div class='sub'>Filter applies to refresh and live polling.</div></div>"
    "</div>"
    "<textarea id='echoLog' readonly spellcheck='false'></textarea>"
    "<div class='btns' style='margin-top:8px'>"
    "<button type='button' onclick='refreshLog(true)'>Refresh log</button>"
    "<button type='button' onclick='clearLogView()'>Clear view</button>"
    "<button type='button' onclick='clearLogBuffer()'>Clear buffer</button>"
    "</div>"
    "</div>"
    "</div>"
    "<script>"
    "async function api(path,method){return fetch(path,{method:method||'GET'});}"
    "function dot(el,ok){el.style.background=ok?'var(--ok)':'var(--bad)';}"
    "async function reboot(){await api('/api/reboot','POST');}"
    "async function wipe(){if(!confirm('Reset Wi-Fi credentials?'))return;await api('/api/wifi_reset','POST');}"
    "function applyPrefs(){"
    " const size=localStorage.getItem('tcSize')||'tc-medium';"
    " const style=localStorage.getItem('tcStyle')||'style-mono';"
    " document.body.classList.remove('tc-small','tc-medium','tc-large','tc-huge');"
    " document.body.classList.remove('style-mono','style-rounded','style-digital');"
    " document.body.classList.add(size);"
    " document.body.classList.add(style);"
    " const s=document.getElementById('tcSize'); const st=document.getElementById('tcStyle');"
    " if(s) s.value=size; if(st) st.value=style;"
    "}"
    "let tickTimer=null;"
    "function setRefresh(){"
    " const ms=parseInt(localStorage.getItem('tcHz')||'250',10);"
    " const sel=document.getElementById('tcHz'); if(sel) sel.value=String(ms);"
    " if(tickTimer) clearInterval(tickTimer);"
    " tickTimer=setInterval(tick,ms);"
    "}"
    "function bindPrefs(){"
    " document.getElementById('tcSize').addEventListener('change',e=>{localStorage.setItem('tcSize',e.target.value);applyPrefs();});"
    " document.getElementById('tcStyle').addEventListener('change',e=>{localStorage.setItem('tcStyle',e.target.value);applyPrefs();});"
    " document.getElementById('tcHz').addEventListener('change',e=>{localStorage.setItem('tcHz',e.target.value);setRefresh();});"
    " applyPrefs(); setRefresh();"
    "}"
    "function showPanel(name){"
    " document.querySelectorAll('.tab-panel').forEach(el=>{el.classList.toggle('active',el.dataset.tab===name);});"
    " document.querySelectorAll('[data-tab-btn]').forEach(el=>{el.classList.toggle('active',el.dataset.tabBtn===name);});"
    "}"
    "async function loadConfig(){"
    " const r=await fetch('/api/config'); const j=await r.json();"
    " document.getElementById('device_name').value=j.device_name||'';"
    " document.getElementById('display_enabled').value=j.display_enabled?'1':'0';"
    " document.getElementById('display_type').value=j.display_type||'st7735s';"
    " document.getElementById('display_tab').value=j.display_tab||'black';"
    " document.getElementById('display_mode').value=j.display_mode||'fast';"
    " document.getElementById('display_rotation').value=String(j.display_rotation??1);"
    " document.getElementById('display_sda').value=String(j.display_sda??13);"
    " document.getElementById('display_scl').value=String(j.display_scl??14);"
    " document.getElementById('display_cs').value=String(j.display_cs??4);"
    " document.getElementById('display_dc').value=String(j.display_dc??5);"
    " document.getElementById('display_rst').value=String(j.display_rst??-1);"
    " document.getElementById('display_bl').value=String(j.display_bl??12);"
    " document.getElementById('display_bl_level').value=String(j.display_bl_level??255);"
    " document.getElementById('blLevelText').textContent=String(j.display_bl_level??255);"
    " document.getElementById('display_bl_invert').value=(j.display_bl_invert?'1':'0');"
    " document.getElementById('display_bl_always_on').value=(j.display_bl_always_on?'1':'0');"
    " document.getElementById('display_layout_header').value=(j.display_layout_header?'1':'0');"
    " document.getElementById('display_layout_wifi').value=(j.display_layout_wifi?'1':'0');"
    " document.getElementById('display_layout_stats').value=(j.display_layout_stats?'1':'0');"
    " document.getElementById('display_layout_tc_y').value=String(j.display_layout_tc_y??52);"
    " document.getElementById('display_layout_tc_size_x').value=String(j.display_layout_tc_size_x??j.display_layout_tc_size??2);"
    " document.getElementById('display_layout_tc_size_y').value=String(j.display_layout_tc_size_y??j.display_layout_tc_size??2);"
    " document.getElementById('display_layout_tc_font').value=String(j.display_layout_tc_font??0);"
    " document.getElementById('display_layout_tc_color').value=String(j.display_layout_tc_color??0);"
    " document.getElementById('display_layout_tc_align').value=String(j.display_layout_tc_align??1);"
    " document.getElementById('display_layout_header_x').value=String(j.display_layout_header_x??4);"
    " document.getElementById('display_layout_header_y').value=String(j.display_layout_header_y??4);"
    " document.getElementById('display_layout_wifi_x').value=String(j.display_layout_wifi_x??4);"
    " document.getElementById('display_layout_wifi_y').value=String(j.display_layout_wifi_y??16);"
    " document.getElementById('display_layout_divider_y').value=String(j.display_layout_divider_y??76);"
    " for(let i=1;i<=3;i++){"
    "  document.getElementById('display_layout_info'+i+'_enabled').value=(j['display_layout_info'+i+'_enabled']?'1':'0');"
    "  document.getElementById('display_layout_info'+i+'_source').value=String(j['display_layout_info'+i+'_source']??(i-1));"
    "  document.getElementById('display_layout_info'+i+'_x').value=String(j['display_layout_info'+i+'_x']??4);"
    "  document.getElementById('display_layout_info'+i+'_y').value=String(j['display_layout_info'+i+'_y']??(84+((i-1)*10)));"
    "  document.getElementById('display_layout_info'+i+'_font').value=String(j['display_layout_info'+i+'_font']??0);"
    "  document.getElementById('display_layout_info'+i+'_color').value=String(j['display_layout_info'+i+'_color']??(i===3?1:3));"
    "  document.getElementById('display_layout_info'+i+'_align').value=String(j['display_layout_info'+i+'_align']??0);"
    " }"
    " updateDisplayPreview(j);"
    "}"
    "function setBacklight(v){"
    " const slider=document.getElementById('display_bl_level');"
    " slider.value=String(v);"
    " document.getElementById('blLevelText').textContent=String(v);"
    " fetch('/api/display/backlight',{method:'POST',body:new URLSearchParams({level:String(v)})}).catch(()=>{});"
    "}"
    "document.addEventListener('input',e=>{"
    " if(e.target&&e.target.id==='display_bl_level'){"
    "  document.getElementById('blLevelText').textContent=e.target.value;"
    "  clearTimeout(window._blSaveTimer);"
    "  window._blSaveTimer=setTimeout(()=>{fetch('/api/display/backlight',{method:'POST',body:new URLSearchParams({level:String(e.target.value)})}).catch(()=>{});},120);"
    " }"
    "});"
    "async function saveConfig(ev){"
    " ev.preventDefault();"
    " await submitConfig();"
    "}"
    "async function submitConfig(){"
    " const form=document.getElementById('cfgForm');"
    " const msg=document.getElementById('cfgMsg');"
    " msg.textContent='Saving...';"
    " const r=await fetch('/api/config',{method:'POST',body:new URLSearchParams(new FormData(form))});"
    " const j=await r.json();"
    " msg.textContent=j.ok?'Saved.':'Save failed.';"
    " await loadConfig();"
    "}"
    "async function applyPreviewToDevice(){await submitConfig();}"
    "async function resetLayoutToLive(){await loadConfig(); updateDisplayPreview(window._statusCache||{});}"
    "async function saveLayoutProfile(slot){"
    " const msg=document.getElementById('profileMsg');"
    " if(msg) msg.textContent='Saving profile '+slot+'...';"
    " await submitConfig();"
    " const r=await fetch('/api/display/profile/save?slot='+encodeURIComponent(slot),{method:'POST'}); const j=await r.json();"
    " if(msg) msg.textContent=j.ok?'Saved profile '+slot+'.':'Profile save failed.';"
    "}"
    "async function loadLayoutProfile(slot){"
    " const msg=document.getElementById('profileMsg');"
    " if(msg) msg.textContent='Loading profile '+slot+'...';"
    " const r=await fetch('/api/display/profile/load?slot='+encodeURIComponent(slot),{method:'POST'}); const j=await r.json();"
    " if(msg) msg.textContent=j.ok?'Loaded profile '+slot+'.':'Profile load failed.';"
    " await loadConfig();"
    " updateDisplayPreview(window._statusCache||{});"
    "}"
    "function setLayoutValue(id,value){const el=document.getElementById(id); if(el){el.value=String(value);}}"
    "function applyLayoutPreset(name){"
    " if(name==='compact'){"
    "  setLayoutValue('display_layout_header','1');"
    "  setLayoutValue('display_layout_wifi','1');"
    "  setLayoutValue('display_layout_stats','1');"
    "  setLayoutValue('display_layout_tc_size_x','2');"
    "  setLayoutValue('display_layout_tc_size_y','2');"
    "  setLayoutValue('display_layout_tc_font','1');"
    "  setLayoutValue('display_layout_tc_color','0');"
    "  setLayoutValue('display_layout_tc_align','1');"
    "  setLayoutValue('display_layout_tc_x','-1');"
    "  setLayoutValue('display_layout_tc_y','46');"
    "  setLayoutValue('display_layout_header_x','4');"
    "  setLayoutValue('display_layout_header_y','4');"
    "  setLayoutValue('display_layout_wifi_x','4');"
    "  setLayoutValue('display_layout_wifi_y','16');"
    "  setLayoutValue('display_layout_divider_y','76');"
    "  setLayoutValue('display_layout_status_y','78');"
    "  setLayoutValue('display_layout_status_gap','8');"
    "  setLayoutValue('display_layout_info1_enabled','1');"
    "  setLayoutValue('display_layout_info1_source','0');"
    "  setLayoutValue('display_layout_info1_y','78');"
    "  setLayoutValue('display_layout_info2_enabled','1');"
    "  setLayoutValue('display_layout_info2_source','1');"
    "  setLayoutValue('display_layout_info2_y','88');"
    "  setLayoutValue('display_layout_info3_enabled','1');"
    "  setLayoutValue('display_layout_info3_source','2');"
    "  setLayoutValue('display_layout_info3_y','98');"
    " } else if(name==='timecode'){"
    "  setLayoutValue('display_layout_header','0');"
    "  setLayoutValue('display_layout_wifi','0');"
    "  setLayoutValue('display_layout_stats','0');"
    "  setLayoutValue('display_layout_tc_size_x','3');"
    "  setLayoutValue('display_layout_tc_size_y','3');"
    "  setLayoutValue('display_layout_tc_font','2');"
    "  setLayoutValue('display_layout_tc_color','0');"
    "  setLayoutValue('display_layout_tc_align','1');"
    "  setLayoutValue('display_layout_tc_x','-1');"
    "  setLayoutValue('display_layout_tc_y','44');"
    "  setLayoutValue('display_layout_status_y','84');"
    "  setLayoutValue('display_layout_status_gap','10');"
    "  setLayoutValue('display_layout_info1_enabled','0');"
    "  setLayoutValue('display_layout_info2_enabled','0');"
    "  setLayoutValue('display_layout_info3_enabled','0');"
    " } else if(name==='clockstats'){"
    "  setLayoutValue('display_layout_header','0');"
    "  setLayoutValue('display_layout_wifi','0');"
    "  setLayoutValue('display_layout_stats','1');"
    "  setLayoutValue('display_layout_tc_size_x','3');"
    "  setLayoutValue('display_layout_tc_size_y','3');"
    "  setLayoutValue('display_layout_tc_font','1');"
    "  setLayoutValue('display_layout_tc_color','0');"
    "  setLayoutValue('display_layout_tc_align','1');"
    "  setLayoutValue('display_layout_tc_x','-1');"
    "  setLayoutValue('display_layout_tc_y','40');"
    "  setLayoutValue('display_layout_status_y','80');"
    "  setLayoutValue('display_layout_status_gap','8');"
    "  setLayoutValue('display_layout_info1_enabled','1');"
    "  setLayoutValue('display_layout_info1_source','0');"
    "  setLayoutValue('display_layout_info1_y','80');"
    "  setLayoutValue('display_layout_info2_enabled','1');"
    "  setLayoutValue('display_layout_info2_source','8');"
    "  setLayoutValue('display_layout_info2_y','90');"
    "  setLayoutValue('display_layout_info3_enabled','1');"
    "  setLayoutValue('display_layout_info3_source','2');"
    "  setLayoutValue('display_layout_info3_y','100');"
    " } else {"
    "  setLayoutValue('display_layout_header','1');"
    "  setLayoutValue('display_layout_wifi','1');"
    "  setLayoutValue('display_layout_stats','1');"
    "  setLayoutValue('display_layout_tc_size_x','2');"
    "  setLayoutValue('display_layout_tc_size_y','2');"
    "  setLayoutValue('display_layout_tc_font','0');"
    "  setLayoutValue('display_layout_tc_color','0');"
    "  setLayoutValue('display_layout_tc_align','1');"
    "  setLayoutValue('display_layout_tc_x','-1');"
    "  setLayoutValue('display_layout_tc_y','52');"
    "  setLayoutValue('display_layout_header_x','4');"
    "  setLayoutValue('display_layout_header_y','4');"
    "  setLayoutValue('display_layout_wifi_x','4');"
    "  setLayoutValue('display_layout_wifi_y','16');"
    "  setLayoutValue('display_layout_divider_y','76');"
    "  setLayoutValue('display_layout_status_y','84');"
    "  setLayoutValue('display_layout_status_gap','10');"
    "  setLayoutValue('display_layout_info1_enabled','1');"
    "  setLayoutValue('display_layout_info1_source','0');"
    "  setLayoutValue('display_layout_info1_y','84');"
    "  setLayoutValue('display_layout_info2_enabled','1');"
    "  setLayoutValue('display_layout_info2_source','1');"
    "  setLayoutValue('display_layout_info2_y','94');"
    "  setLayoutValue('display_layout_info3_enabled','1');"
    "  setLayoutValue('display_layout_info3_source','2');"
    "  setLayoutValue('display_layout_info3_y','104');"
    " }"
    " updateDisplayPreview(window._statusCache||{});"
    "}"
    "async function startDisplay(){"
    " const msg=document.getElementById('cfgMsg');"
    " msg.textContent='Starting display...';"
    " const r=await fetch('/api/display/start',{method:'POST'}); const j=await r.json();"
    " msg.textContent=j.ok?'Display start requested.':'Display start failed.';"
    "}"
    "async function stopDisplay(){"
    " const msg=document.getElementById('cfgMsg');"
    " msg.textContent='Stopping display...';"
    " const r=await fetch('/api/display/stop',{method:'POST'}); const j=await r.json();"
    " msg.textContent=j.ok?'Display stopped.':'Display stop failed.';"
    "}"
    "let diagTimer=null;"
    "let logTimer=null;"
    "let lastLogText='';"
    "function layoutInt(id,fallback){const el=document.getElementById(id); if(!el)return fallback; const v=parseInt(el.value,10); return Number.isFinite(v)?v:fallback;}"
    "function layoutBool(id,fallback=true){const el=document.getElementById(id); if(!el)return fallback; return el.value==='1';}"
    "function paletteColor(id){return ['#f4f7fb','#6ed8ff','#55ff7a','#f5e56a','#ff667d','#ff72d9','#6f8dff','#ffb65c','#a7b0bd'][Math.max(0,Math.min(8,id))]||'#f4f7fb';}"
    "function fontFamily(id){return ['monospace','ui-monospace,monospace','ui-monospace,monospace','ui-sans-serif,system-ui,sans-serif'][Math.max(0,Math.min(3,id))]||'monospace';}"
    "function alignMode(id){return ['left','center','right'][Math.max(0,Math.min(2,id))]||'left';}"
    "function displaySourceLabel(id){return ['FPS','Age','IP','SSID','RSSI','Channel','Uptime','QF count','QF rate','Forwarded','Reset reason','mDNS','Health','MTC state','Sessions','Gateway','DNS','MAC','Heap free','Flash','Chip ID'][Math.max(0,Math.min(20,id))]||'FPS';}"
    "function displaySourceValue(id,st){"
    " const wifiOk=!!st.wifi_connected;"
    " const ageText=(typeof st.mtc_age_ms==='number'&&st.mtc_age_ms>=0)?(st.mtc_age_ms+' ms'):'-';"
    " const qfRate=(st.qf_rate||st.qfr||'-');"
    " const health=st.health||('HTTP '+(st.http_requests||0)+' | loop '+(st.loop_gap_ms||0)+' ms | max '+(st.loop_max_gap_ms||0)+' ms');"
    " switch(id){"
    "  case 1: return ageText;"
    "  case 2: return st.ip||'-';"
    "  case 3: return st.ssid||'offline';"
    "  case 4: return wifiOk?((st.rssi||0)+' dBm'):'offline';"
    "  case 5: return wifiOk?('ch '+(st.channel||0)):'offline';"
    "  case 6: return st.uptime||'-';"
    "  case 7: return String(st.mtc_qf??'-');"
    "  case 8: return qfRate;"
    "  case 9: return String(st.midi_forwarded??'-');"
    "  case 10: return st.reset_reason||'-';"
    "  case 11: return st.mdns||'-';"
    "  case 12: return health;"
    "  case 13: return st.mtc_state||'-';"
    "  case 14: return String(st.rtp_connects??0);"
    "  case 15: return st.gw||'-';"
    "  case 16: return st.dns||'-';"
    "  case 17: return st.mac||'-';"
    "  case 18: return (st.heap_free!=null)?(st.heap_free+' bytes'):'-';"
    "  case 19: return (st.flash_size!=null)?(st.flash_size+' bytes'):'-';"
    "  case 20: return st.chip_id||'-';"
    "  default: return st.fps||'-';"
    " }"
    "}"
    "function slotY(i){return layoutInt('display_layout_info'+i+'_y',84+((i-1)*10));}"
    "function previewPlace(el,x,y,align,anchorX,anchorY){"
    " const px=((anchorX>=0?anchorX:80)/160)*100;"
    " const py=(anchorY/128)*100;"
    " el.style.left=px+'%';"
    " el.style.top=py+'%';"
    " el.style.transform=align==='center'?'translateX(-50%)':(align==='right'?'translateX(-100%)':'none');"
    "}"
    "function updateDisplayPreview(status){"
    " const st=status||window._statusCache||{};"
    " const header=layoutBool('display_layout_header',true);"
    " const wifi=layoutBool('display_layout_wifi',true);"
    " const stats=layoutBool('display_layout_stats',true);"
    " const tcx=layoutInt('display_layout_tc_x',-1);"
    " const tcy=layoutInt('display_layout_tc_y',52);"
    " const tcsx=layoutInt('display_layout_tc_size_x',2);"
    " const tcsy=layoutInt('display_layout_tc_size_y',2);"
    " const tcf=layoutInt('display_layout_tc_font',0);"
    " const tcc=layoutInt('display_layout_tc_color',0);"
    " const tca=layoutInt('display_layout_tc_align',1);"
    " const headerX=layoutInt('display_layout_header_x',4);"
    " const headerY=layoutInt('display_layout_header_y',4);"
    " const wifiX=layoutInt('display_layout_wifi_x',4);"
    " const wifiY=layoutInt('display_layout_wifi_y',16);"
    " const dividerY=layoutInt('display_layout_divider_y',76);"
    " const preview=document.getElementById('displayPreview');"
    " const nameEl=document.getElementById('pvName');"
    " const wifiEl=document.getElementById('pvWifi');"
    " const divEl=document.getElementById('pvDivider');"
    " const tcEl=document.getElementById('pvTc');"
    " const infoEls=[document.getElementById('pvInfo1'),document.getElementById('pvInfo2'),document.getElementById('pvInfo3')];"
    " if(nameEl){nameEl.style.display=header?'block':'none'; nameEl.textContent=st.device_name||'NodeMTC'; nameEl.style.fontFamily='ui-sans-serif,system-ui,sans-serif'; previewPlace(nameEl,headerX,headerY,'left',headerX,headerY);}"
    " if(wifiEl){wifiEl.style.display=wifi?'block':'none'; wifiEl.textContent='Wi-Fi: '+(st.wifi_connected?(st.ssid||'connected'):'offline'); wifiEl.style.fontFamily='ui-sans-serif,system-ui,sans-serif'; previewPlace(wifiEl,wifiX,wifiY,'left',wifiX,wifiY);}"
    " if(divEl){divEl.style.display=(header||wifi)?'block':'none'; divEl.style.left='8px'; divEl.style.right='8px'; divEl.style.top=(dividerY/128*100)+'%';}"
    " if(tcEl){const tc=st.mtc||'--:--:--:--'; tcEl.textContent=tc; tcEl.style.fontFamily=fontFamily(tcf); tcEl.style.color=paletteColor(tcc); tcEl.style.fontSize=Math.max(16,Math.max(tcsx,tcsy)*10)+'px'; tcEl.style.lineHeight='1'; previewPlace(tcEl,tcx>=0?tcx:80,tcy,alignMode(tca),tcx>=0?tcx:80,tcy);}"
    " const infoDefs=[1,2,3];"
    " infoDefs.forEach((idx, n)=>{"
    "  const el=infoEls[n];"
    "  if(!el)return;"
    "  const enabled=layoutBool('display_layout_info'+idx+'_enabled',true);"
    "  const source=layoutInt('display_layout_info'+idx+'_source',n);"
    "  const font=layoutInt('display_layout_info'+idx+'_font',0);"
    "  const color=layoutInt('display_layout_info'+idx+'_color',n===2?1:3);"
    "  const align=layoutInt('display_layout_info'+idx+'_align',0);"
    "  const x=layoutInt('display_layout_info'+idx+'_x',4);"
    "  const y=slotY(idx);"
    "  const value=displaySourceValue(source,st);"
    "  el.style.display=(stats&&enabled)?'block':'none';"
    "  el.textContent=displaySourceLabel(source)+': '+value;"
    "  el.style.fontFamily=fontFamily(font);"
    "  el.style.color=paletteColor(color);"
    "  el.style.fontSize=['13px','13px','14px','14px'][Math.max(0,Math.min(3,font))];"
    "  previewPlace(el,x,y,alignMode(align),x,y);"
    " });"
    " if(preview){preview.dataset.header=header?'1':'0'; preview.dataset.wifi=wifi?'1':'0'; preview.dataset.stats=stats?'1':'0';}"
    "}"
    "function getLogFilter(){const el=document.getElementById('logFilter'); return el?el.value:'current';}"
    "function setLogFilter(value){const el=document.getElementById('logFilter'); if(el){el.value=value;}}"
    "async function refreshLog(force){"
    " const filter=getLogFilter();"
    " const r=await fetch('/api/log?filter='+encodeURIComponent(filter)); const t=await r.text();"
    " if(force || t!==lastLogText){"
    "  lastLogText=t;"
    "  const el=document.getElementById('echoLog');"
    "  if(el){el.value=t; el.scrollTop=el.scrollHeight;}"
    " }"
    "}"
    "function clearLogView(){"
    " lastLogText='';"
    " const el=document.getElementById('echoLog'); if(el){el.value='';}"
    "}"
    "async function clearLogBuffer(){"
    " await fetch('/api/log/clear',{method:'POST'}).catch(()=>{});"
    " lastLogText='';"
    " await refreshLog(true);"
    "}"
    "async function pollDisplayDiag(){"
    " const r=await fetch('/api/display/diag'); const j=await r.json();"
    " const diag=document.getElementById('diagMsg');"
    " const summary=document.getElementById('diagSummary');"
    " const warnings=(j.warnings||[]).length?(j.warnings.join(' | ')):'No config warnings';"
    " const detail=j.detail||'';"
    " const phase=j.phase_label||('phase '+j.phase);"
    " if(summary){summary.textContent='Mode: '+detail+'; warnings: '+warnings;}"
    " diag.textContent=(j.active?'Running '+phase+' - ':'Idle - ')+j.message+'; '+detail+'; '+warnings;"
    " if(!j.active && diagTimer){clearInterval(diagTimer); diagTimer=null;}"
    "}"
    "async function runDisplayDiag(){"
    " const msg=document.getElementById('cfgMsg');"
    " msg.textContent='Starting diagnostics...';"
    " const r=await fetch('/api/display/diag',{method:'POST'}); const j=await r.json();"
    " msg.textContent=j.ok?'Diagnostics started.':'Diagnostics start failed.';"
    " await pollDisplayDiag();"
    " if(!diagTimer){diagTimer=setInterval(pollDisplayDiag,1000);}"
    "}"
    "let lastQf=0; let lastT=0; let lastHealthFetch=0;"
    "async function tick(){"
    " const r=await fetch('/api/status'); const j=await r.json();"
    " window._statusCache=j;"
    " document.getElementById('devName').textContent=j.device_name;"
    " const wifiOk=j.wifi_connected;"
    " dot(document.getElementById('wifiDot'),wifiOk);"
    " document.getElementById('wifiPill').textContent='Wi‑Fi: '+(wifiOk?j.ssid:'disconnected');"
    " const mtcOk=(j.mtc_state==='running');"
    " document.getElementById('mtcBig').textContent=j.mtc;"
    " document.getElementById('mtcPill').textContent='MTC: '+j.mtc+' @'+j.fps;"
    " document.getElementById('mtcDot').style.background=(j.mtc_state==='running')?'var(--ok)':((j.mtc_state==='stale')?'var(--warn)':'var(--bad)');"
    " document.getElementById('rtpDot').style.background=(j.rtp_connects>0)?'var(--ok)':'var(--warn)';"
    " document.getElementById('rtpPill').textContent='RTP-MIDI: '+(j.rtp_connects>0?'active':'waiting');"
    " document.getElementById('fps').textContent=j.fps;"
    " document.getElementById('age').textContent=(j.mtc_age_ms<0?'-':(j.mtc_age_ms+' ms'));"
    " document.getElementById('qf').textContent=j.mtc_qf;"
    " const now=Date.now();"
    " const prevT=lastT; const prevQf=lastQf;"
    " if(prevT){"
    "  const dt=(now-prevT)/1000.0; const dq=j.mtc_qf-prevQf; const rate=(dt>0)?(dq/dt):0;"
    "  document.getElementById('qfr').textContent=rate.toFixed(1)+' /s';"
    " } else { document.getElementById('qfr').textContent='-'; }"
    " lastT=now; lastQf=j.mtc_qf;"
    " document.getElementById('fwd').textContent=j.midi_forwarded;"
    " document.getElementById('up').textContent=j.uptime;"
    " document.getElementById('heap').textContent=j.heap_free+' bytes';"
    " document.getElementById('flash').textContent=j.flash_size+' bytes';"
    " document.getElementById('sdk').textContent=j.sdk+' / '+j.core;"
    " document.getElementById('chip').textContent=j.chip_id;"
    " document.getElementById('ssid').textContent=j.ssid||'-';"
    " document.getElementById('ip').textContent=j.ip||'-';"
    " document.getElementById('gw').textContent=j.gw||'-';"
    " document.getElementById('dns').textContent=j.dns||'-';"
    " document.getElementById('mac').textContent=j.mac||'-';"
    " document.getElementById('rssi').textContent=j.rssi+' dBm / ch '+j.channel;"
    " document.getElementById('mdns').textContent=j.mdns||'-';"
    " const nowHealth=Date.now();"
    " if(!lastHealthFetch || (nowHealth-lastHealthFetch)>5000){"
    "  lastHealthFetch=nowHealth;"
    "  fetch('/api/health').then(r=>r.json()).then(h=>{document.getElementById('health').textContent='HTTP '+h.http_requests+' | loop '+h.loop_gap_ms+' ms | max '+h.loop_max_gap_ms+' ms'; window._statusCache.health='HTTP '+h.http_requests+' | loop '+h.loop_gap_ms+' ms | max '+h.loop_max_gap_ms+' ms'; window._statusCache.loop_gap_ms=h.loop_gap_ms; window._statusCache.loop_max_gap_ms=h.loop_max_gap_ms; window._statusCache.http_requests=h.http_requests; updateDisplayPreview(window._statusCache||{});}).catch(()=>{});"
    " }"
    " document.getElementById('sess').textContent=j.session_name;"
    " document.getElementById('conn').textContent=j.rtp_connects;"
    " document.getElementById('disc').textContent=j.rtp_disconnects;"
    " window._statusCache.qf_rate=(prevT&&j.mtc_qf>=prevQf)?(((j.mtc_qf-prevQf)/Math.max((now-prevT),1))*1000).toFixed(1)+' /s':'-';"
    " updateDisplayPreview(j);"
    "} "
    "function initPreviewDragging(){"
    " const preview=document.getElementById('displayPreview');"
    " if(!preview)return;"
    " const name=document.getElementById('pvName');"
    " const wifi=document.getElementById('pvWifi');"
    " const divider=document.getElementById('pvDivider');"
    " const tc=document.getElementById('pvTc');"
    " const info1=document.getElementById('pvInfo1');"
    " const info2=document.getElementById('pvInfo2');"
    " const info3=document.getElementById('pvInfo3');"
    " let drag=null;"
    " const clamp=(v,min,max)=>Math.max(min,Math.min(max,v));"
    " const previewToX=(clientX,offsetX)=>{const r=preview.getBoundingClientRect(); return clamp(Math.round(((clientX-r.left-offsetX)/r.width)*160),-1,240);};"
    " const previewToY=(clientY,offsetY)=>{const r=preview.getBoundingClientRect(); return clamp(Math.round(((clientY-r.top-offsetY)/r.height)*128),0,240);};"
    " const begin=(kind,el,ev)=>{"
    "  const er=el.getBoundingClientRect();"
    "  drag={kind,offsetX:ev.clientX-er.left,offsetY:ev.clientY-er.top};"
    "  el.classList.add('dragging');"
    "  el.setPointerCapture(ev.pointerId);"
    "  ev.preventDefault();"
    " };"
    " const move=(ev)=>{"
    "  if(!drag)return;"
    "  if(drag.kind==='name'){"
    "    setLayoutValue('display_layout_header_x',String(previewToX(ev.clientX,drag.offsetX)));"
    "    setLayoutValue('display_layout_header_y',String(previewToY(ev.clientY,drag.offsetY)));"
    "  } else if(drag.kind==='wifi'){"
    "    setLayoutValue('display_layout_wifi_x',String(previewToX(ev.clientX,drag.offsetX)));"
    "    setLayoutValue('display_layout_wifi_y',String(previewToY(ev.clientY,drag.offsetY)));"
    "  } else if(drag.kind==='divider'){"
    "    setLayoutValue('display_layout_divider_y',String(previewToY(ev.clientY,drag.offsetY)));"
    "  } else if(drag.kind==='tc'){"
    "    setLayoutValue('display_layout_tc_x',String(previewToX(ev.clientX,drag.offsetX)));"
    "    setLayoutValue('display_layout_tc_y',String(previewToY(ev.clientY,drag.offsetY)));"
    "  } else if(drag.kind.startsWith('info')){"
    "    const idx=drag.kind.slice(4);"
    "    setLayoutValue('display_layout_info'+idx+'_x',String(previewToX(ev.clientX,drag.offsetX)));"
    "    setLayoutValue('display_layout_info'+idx+'_y',String(previewToY(ev.clientY,drag.offsetY)));"
    "  }"
    "  updateDisplayPreview(window._statusCache||{});"
    " };"
    " const end=(el,ev)=>{"
    "  if(!drag)return;"
    "  el.classList.remove('dragging');"
    "  try{el.releasePointerCapture(ev.pointerId);}catch(e){}"
    "  drag=null;"
    " };"
    " if(name){name.addEventListener('pointerdown',ev=>begin('name',name,ev)); name.addEventListener('pointermove',move); name.addEventListener('pointerup',ev=>end(name,ev)); name.addEventListener('pointercancel',ev=>end(name,ev));}"
    " if(wifi){wifi.addEventListener('pointerdown',ev=>begin('wifi',wifi,ev)); wifi.addEventListener('pointermove',move); wifi.addEventListener('pointerup',ev=>end(wifi,ev)); wifi.addEventListener('pointercancel',ev=>end(wifi,ev));}"
    " if(divider){divider.addEventListener('pointerdown',ev=>begin('divider',divider,ev)); divider.addEventListener('pointermove',move); divider.addEventListener('pointerup',ev=>end(divider,ev)); divider.addEventListener('pointercancel',ev=>end(divider,ev));}"
    " if(tc){tc.addEventListener('pointerdown',ev=>begin('tc',tc,ev)); tc.addEventListener('pointermove',move); tc.addEventListener('pointerup',ev=>end(tc,ev)); tc.addEventListener('pointercancel',ev=>end(tc,ev));}"
    " if(info1){info1.addEventListener('pointerdown',ev=>begin('info1',info1,ev)); info1.addEventListener('pointermove',move); info1.addEventListener('pointerup',ev=>end(info1,ev)); info1.addEventListener('pointercancel',ev=>end(info1,ev));}"
    " if(info2){info2.addEventListener('pointerdown',ev=>begin('info2',info2,ev)); info2.addEventListener('pointermove',move); info2.addEventListener('pointerup',ev=>end(info2,ev)); info2.addEventListener('pointercancel',ev=>end(info2,ev));}"
    " if(info3){info3.addEventListener('pointerdown',ev=>begin('info3',info3,ev)); info3.addEventListener('pointermove',move); info3.addEventListener('pointerup',ev=>end(info3,ev)); info3.addEventListener('pointercancel',ev=>end(info3,ev));}"
    " document.addEventListener('pointermove',move);"
    "}"
    "window.addEventListener('load',()=>{bindPrefs(); showPanel('setup'); document.getElementById('cfgForm').addEventListener('submit',saveConfig); const lf=document.getElementById('logFilter'); if(lf){lf.value=localStorage.getItem('logFilter')||'current'; lf.addEventListener('change',e=>{localStorage.setItem('logFilter',e.target.value); refreshLog(true);});} document.querySelectorAll('[id^=\"display_layout_\"]').forEach(el=>{el.addEventListener('input',()=>updateDisplayPreview(window._statusCache||{})); el.addEventListener('change',()=>updateDisplayPreview(window._statusCache||{}));}); document.querySelectorAll('#device_name,#display_enabled,#display_type,#display_tab,#display_mode,#display_rotation,#display_bl_level,#display_bl_invert,#display_bl_always_on').forEach(el=>{el.addEventListener('input',()=>updateDisplayPreview(window._statusCache||{})); el.addEventListener('change',()=>updateDisplayPreview(window._statusCache||{}));}); initPreviewDragging(); loadConfig(); tick(); refreshLog(true); logTimer=setInterval(()=>refreshLog(false),1000);});"
    "</script>"
    "</div></body></html>";
 
  g_server.send_P(200, "text/html", PAGE);
}

static void handleStatus() {
  noteHttpActivity();
  const bool wifiOk = (WiFi.status() == WL_CONNECTED);
  const uint32_t now = millis();
  const int32_t age = g_mtc.valid ? (int32_t)(now - g_mtc.lastUpdateMs) : -1;
  const char* mtcState =
    (!g_mtc.valid || age < 0) ? "none" :
    (age < 400) ? "running" :
    (age < 2000) ? "stale" : "stopped";
 
  const String mtcStr = g_mtc.valid
    ? (two(g_mtc.hour) + ":" + two(g_mtc.min) + ":" + two(g_mtc.sec) + ":" + two(g_mtc.frame))
    : "--:--:--:--";
 
  const String ssid = wifiOk ? WiFi.SSID() : "";
  const String ip = wifiOk ? WiFi.localIP().toString() : "";
  const String gw = wifiOk ? WiFi.gatewayIP().toString() : "";
  const String dns = wifiOk ? WiFi.dnsIP().toString() : "";
  const String mac = WiFi.macAddress();
 
  String json;
  json.reserve(520);
  json += "{";
  json += "\"device_name\":\"" + jsonEscape(String(g_deviceName)) + "\",";
  json += "\"session_name\":\"NodeMTC\",";
  json += "\"display_enabled\":" + String(g_config.display.enabled ? "true" : "false") + ",";
  json += "\"display_type\":\"" + String(g_config.display.type) + "\",";
  json += "\"display_tab\":\"" + String(g_config.display.tab) + "\",";
  json += "\"display_mode\":\"" + String(g_config.display.mode) + "\",";
  json += "\"display_rotation\":" + String(g_config.display.rotation) + ",";
  json += "\"display_sda\":" + String(g_config.display.sdaPin) + ",";
  json += "\"display_scl\":" + String(g_config.display.sclPin) + ",";
  json += "\"display_bl_level\":" + String(g_config.display.blLevel) + ",";
  json += "\"display_bl_invert\":" + String(g_config.display.blInvert ? "true" : "false") + ",";
  json += "\"display_bl_always_on\":" + String(g_config.display.blAlwaysOn ? "true" : "false") + ",";
  json += "\"display_layout_header\":" + String(g_config.display.layout.showHeader ? "true" : "false") + ",";
  json += "\"display_layout_wifi\":" + String(g_config.display.layout.showWifiLine ? "true" : "false") + ",";
  json += "\"display_layout_stats\":" + String(g_config.display.layout.showStats ? "true" : "false") + ",";
  json += "\"display_layout_tc_x\":" + String(g_config.display.layout.timecodeX) + ",";
  json += "\"display_layout_tc_y\":" + String(g_config.display.layout.timecodeY) + ",";
  json += "\"display_layout_tc_size_x\":" + String(g_config.display.layout.timecodeScaleX) + ",";
  json += "\"display_layout_tc_size_y\":" + String(g_config.display.layout.timecodeScaleY) + ",";
  json += "\"display_layout_header_x\":" + String(g_config.display.layout.headerX) + ",";
  json += "\"display_layout_header_y\":" + String(g_config.display.layout.headerY) + ",";
  json += "\"display_layout_wifi_x\":" + String(g_config.display.layout.wifiX) + ",";
  json += "\"display_layout_wifi_y\":" + String(g_config.display.layout.wifiY) + ",";
  json += "\"display_layout_divider_y\":" + String(g_config.display.layout.dividerY) + ",";
  json += "\"display_layout_status_y\":" + String(g_config.display.layout.statusStartY) + ",";
  json += "\"display_layout_status_gap\":" + String(g_config.display.layout.statusSpacing) + ",";
  json += "\"wifi_connected\":" + String(wifiOk ? "true" : "false") + ",";
  json += "\"ssid\":\"" + ssid + "\",";
  json += "\"ip\":\"" + ip + "\",";
  json += "\"gw\":\"" + gw + "\",";
  json += "\"dns\":\"" + dns + "\",";
  json += "\"mac\":\"" + mac + "\",";
  json += "\"rssi\":" + String(wifiOk ? WiFi.RSSI() : 0) + ",";
  json += "\"channel\":" + String(wifiOk ? WiFi.channel() : 0) + ",";
  json += "\"mdns\":\"" + String(g_mdnsOk ? (sanitizeHostname(g_deviceName) + ".local") : String("")) + "\",";
  json += "\"mtc\":\"" + mtcStr + "\",";
  json += "\"fps\":\"" + String(rateLabel(g_mtc.rateBits)) + "\",";
  json += "\"mtc_valid\":" + String(g_mtc.valid ? "true" : "false") + ",";
  json += "\"mtc_age_ms\":" + String(age) + ",";
  json += "\"mtc_state\":\"" + String(mtcState) + "\",";
  json += "\"mtc_qf\":" + String(g_mtc.qfCount) + ",";
  json += "\"midi_in\":" + String(g_midiTotalIn) + ",";
  json += "\"midi_forwarded\":" + String(g_midiTotalForwarded) + ",";
  json += "\"rtp_connects\":" + String(g_sessions) + ",";
  json += "\"rtp_disconnects\":" + String(g_sessionDisconnects) + ",";
  json += "\"uptime\":\"" + formatUptime(now - g_bootMs) + "\",";
  json += "\"heap_free\":" + String(ESP.getFreeHeap()) + ",";
  json += "\"flash_size\":" + String(ESP.getFlashChipRealSize()) + ",";
  json += "\"sdk\":\"" + String(ESP.getSdkVersion()) + "\",";
  json += "\"core\":\"" + String(ESP.getCoreVersion()) + "\",";
  json += "\"chip_id\":\"" + String(ESP.getChipId(), HEX) + "\",";
  json += "\"reset_reason\":\"" + jsonEscape(ESP.getResetReason()) + "\"";
  json += "}";
 
  g_server.send(200, "application/json", json);
}

static String jsonEscape(const String& value) {
  String out;
  out.reserve(value.length() + 8);
  for (size_t i = 0; i < value.length(); i++) {
    char c = value[i];
    if (c == '\\' || c == '"') out += '\\';
    out += c;
  }
  return out;
}

static void handleHealth() {
  noteHttpActivity();
  const uint32_t now = millis();
  const uint32_t loopGap = g_lastLoopMs ? (now - g_lastLoopMs) : 0;
  String json;
  json.reserve(240);
  json += "{";
  json += "\"ok\":true,";
  json += "\"uptime_ms\":" + String(now - g_bootMs) + ",";
  json += "\"loop_gap_ms\":" + String(loopGap) + ",";
  json += "\"loop_max_gap_ms\":" + String(g_maxLoopGapMs) + ",";
  json += "\"http_requests\":" + String(g_httpRequestCount) + ",";
  json += "\"last_http_age_ms\":" + String(g_lastHttpMs ? (now - g_lastHttpMs) : 0) + ",";
  json += "\"display_ready\":" + String(g_displayReady ? "true" : "false") + ",";
  json += "\"display_diag\":" + String(g_displayDiag.active ? "true" : "false") + ",";
  json += "\"wifi_connected\":" + String((WiFi.status() == WL_CONNECTED) ? "true" : "false");
  json += "}";
  g_server.send(200, "application/json", json);
}

static void handleConfig() {
  noteHttpActivity();
  String json;
  json.reserve(280);
  json += "{";
  json += "\"device_name\":\"" + jsonEscape(String(g_deviceName)) + "\",";
  json += "\"display_enabled\":" + String(g_config.display.enabled ? "true" : "false") + ",";
  json += "\"display_type\":\"" + String(g_config.display.type) + "\",";
  json += "\"display_tab\":\"" + String(g_config.display.tab) + "\",";
  json += "\"display_mode\":\"" + String(g_config.display.mode) + "\",";
  json += "\"display_rotation\":" + String(g_config.display.rotation) + ",";
  json += "\"display_sda\":" + String(g_config.display.sdaPin) + ",";
  json += "\"display_scl\":" + String(g_config.display.sclPin) + ",";
  json += "\"display_cs\":" + String(g_config.display.csPin) + ",";
  json += "\"display_dc\":" + String(g_config.display.dcPin) + ",";
  json += "\"display_rst\":" + String(g_config.display.rstPin) + ",";
  json += "\"display_bl\":" + String(g_config.display.blPin) + ",";
  json += "\"display_bl_level\":" + String(g_config.display.blLevel) + ",";
  json += "\"display_bl_invert\":" + String(g_config.display.blInvert ? "true" : "false") + ",";
  json += "\"display_bl_always_on\":" + String(g_config.display.blAlwaysOn ? "true" : "false");
  json += ",\"display_layout_header\":" + String(g_config.display.layout.showHeader ? "true" : "false");
  json += ",\"display_layout_wifi\":" + String(g_config.display.layout.showWifiLine ? "true" : "false");
  json += ",\"display_layout_stats\":" + String(g_config.display.layout.showStats ? "true" : "false");
  json += ",\"display_layout_tc_x\":" + String(g_config.display.layout.timecodeX);
  json += ",\"display_layout_tc_y\":" + String(g_config.display.layout.timecodeY);
  json += ",\"display_layout_tc_size_x\":" + String(g_config.display.layout.timecodeScaleX);
  json += ",\"display_layout_tc_size_y\":" + String(g_config.display.layout.timecodeScaleY);
  json += ",\"display_layout_tc_font\":" + String(g_config.display.layout.timecodeFont);
  json += ",\"display_layout_tc_color\":" + String(g_config.display.layout.timecodeColor);
  json += ",\"display_layout_tc_align\":" + String(g_config.display.layout.timecodeAlign);
  json += ",\"display_layout_header_x\":" + String(g_config.display.layout.headerX);
  json += ",\"display_layout_header_y\":" + String(g_config.display.layout.headerY);
  json += ",\"display_layout_wifi_x\":" + String(g_config.display.layout.wifiX);
  json += ",\"display_layout_wifi_y\":" + String(g_config.display.layout.wifiY);
  json += ",\"display_layout_divider_y\":" + String(g_config.display.layout.dividerY);
  json += ",\"display_layout_status_y\":" + String(g_config.display.layout.statusStartY);
  json += ",\"display_layout_status_gap\":" + String(g_config.display.layout.statusSpacing);
  for (uint8_t i = 0; i < DISPLAY_INFO_SLOT_COUNT; i++) {
    json += ",\"display_layout_info" + String(i + 1) + "_enabled\":" + String(g_config.display.layout.infoEnabled[i] ? "true" : "false");
    json += ",\"display_layout_info" + String(i + 1) + "_source\":" + String(g_config.display.layout.infoSource[i]);
    json += ",\"display_layout_info" + String(i + 1) + "_x\":" + String(g_config.display.layout.infoX[i]);
    json += ",\"display_layout_info" + String(i + 1) + "_y\":" + String(g_config.display.layout.infoY[i]);
    json += ",\"display_layout_info" + String(i + 1) + "_font\":" + String(g_config.display.layout.infoFont[i]);
    json += ",\"display_layout_info" + String(i + 1) + "_color\":" + String(g_config.display.layout.infoColor[i]);
    json += ",\"display_layout_info" + String(i + 1) + "_align\":" + String(g_config.display.layout.infoAlign[i]);
  }
  json += "}";
  g_server.send(200, "application/json", json);
}

static void handleConfigSave() {
  noteHttpActivity();
  applyConfigFromRequest();
  saveConfigIfNeeded(g_deviceName);
  g_displayDirty = true;
  g_timecodeDirty = true;
  logUi(String("UI config saved: ") + buildDisplayDiagDetail());
  if (g_config.display.enabled) {
    scheduleDisplayStart(DISPLAY_AUTO_START_DELAY_MS);
  } else {
    g_displayStartPending = false;
    stopDisplayDiagnostics();
    destroyDisplay();
  }
  g_server.send(200, "application/json", "{\"ok\":true}");
}

static void handleLayoutProfileSave() {
  noteHttpActivity();
  if (!g_server.hasArg("slot")) {
    g_server.send(400, "application/json", "{\"ok\":false,\"error\":\"missing slot\"}");
    return;
  }
  const uint8_t slot = (uint8_t)g_server.arg("slot").toInt();
  if (!layoutProfileSlotValid(slot)) {
    g_server.send(400, "application/json", "{\"ok\":false,\"error\":\"invalid slot\"}");
    return;
  }
  const bool ok = saveLayoutProfile(slot);
  logUi(String("UI action: save layout profile ") + String(slot) + (ok ? " ok" : " failed"));
  String json;
  json.reserve(96);
  json += "{\"ok\":";
  json += (ok ? "true" : "false");
  json += ",\"slot\":";
  json += String(slot);
  json += "}";
  g_server.send(200, "application/json", json);
}

static void handleLayoutProfileLoad() {
  noteHttpActivity();
  if (!g_server.hasArg("slot")) {
    g_server.send(400, "application/json", "{\"ok\":false,\"error\":\"missing slot\"}");
    return;
  }
  const uint8_t slot = (uint8_t)g_server.arg("slot").toInt();
  if (!layoutProfileSlotValid(slot)) {
    g_server.send(400, "application/json", "{\"ok\":false,\"error\":\"invalid slot\"}");
    return;
  }
  const bool ok = loadLayoutProfile(slot);
  if (ok) {
    g_displayDirty = true;
    g_timecodeDirty = true;
  }
  logUi(String("UI action: load layout profile ") + String(slot) + (ok ? " ok" : " failed"));
  String json;
  json.reserve(96);
  json += "{\"ok\":";
  json += (ok ? "true" : "false");
  json += ",\"slot\":";
  json += String(slot);
  json += "}";
  g_server.send(200, "application/json", json);
}

static void handleDisplayStart() {
  noteHttpActivity();
  g_displayStartPending = false;
  stopDisplayDiagnostics();
  logUi("UI action: display start");
  initDisplay(true);
  g_server.send(200, "application/json", "{\"ok\":true}");
}

static void handleDisplayStop() {
  noteHttpActivity();
  g_displayStartPending = false;
  stopDisplayDiagnostics();
  logUi("UI action: display stop");
  destroyDisplay();
  g_server.send(200, "application/json", "{\"ok\":true}");
}

static void handleDisplayBacklight() {
  noteHttpActivity();
  if (g_server.hasArg("level")) {
    g_config.display.blLevel = (uint8_t)constrain(g_server.arg("level").toInt(), 0, 255);
  } else if (g_server.hasArg("display_bl_level")) {
    g_config.display.blLevel = (uint8_t)constrain(g_server.arg("display_bl_level").toInt(), 0, 255);
  }
  applyDisplayPower(true);
  logUi(String("UI action: backlight level=") + String(g_config.display.blLevel) +
          " duty=" + String(backlightDutyFor(true)) +
          " invert=" + (g_config.display.blInvert ? "1" : "0") +
          " always_on=" + (g_config.display.blAlwaysOn ? "1" : "0"));
  String json;
  json.reserve(120);
  json += "{\"ok\":true,\"level\":" + String(g_config.display.blLevel) + ",\"duty\":" + String(backlightDutyFor(true)) + "}";
  g_server.send(200, "application/json", json);
}

static void handleDisplayDiagStart() {
  noteHttpActivity();
  startDisplayDiagnostics();
  logUi(String("UI action: display diagnostics start | ") + buildDisplayDiagDetail());
  String json;
  json.reserve(240);
  json += "{";
  json += "\"ok\":true,";
  json += "\"active\":" + String(g_displayDiag.active ? "true" : "false") + ",";
  json += "\"success\":" + String(g_displayDiag.success ? "true" : "false") + ",";
  json += "\"message\":\"" + jsonEscape(g_displayDiag.message) + "\",";
  json += "\"detail\":\"" + jsonEscape(buildDisplayDiagDetail()) + "\",";
  json += "\"warnings\":" + buildDisplayDiagWarnings();
  json += "}";
  g_server.send(200, "application/json", json);
}

static void handleDisplayDiagStatus() {
  noteHttpActivity();
  String json;
  json.reserve(320);
  json += "{";
  json += "\"active\":" + String(g_displayDiag.active ? "true" : "false") + ",";
  json += "\"success\":" + String(g_displayDiag.success ? "true" : "false") + ",";
  json += "\"phase\":" + String(g_displayDiag.phase) + ",";
  json += "\"phase_label\":\"" + String(displayPhaseLabel(g_displayDiag.phase)) + "\",";
  json += "\"message\":\"" + jsonEscape(g_displayDiag.message) + "\",";
  json += "\"detail\":\"" + jsonEscape(buildDisplayDiagDetail()) + "\",";
  json += "\"warnings\":" + buildDisplayDiagWarnings();
  json += "}";
  g_server.send(200, "application/json", json);
}

static void handleLog() {
  noteHttpActivity();
  const String filter = g_server.hasArg("filter") ? g_server.arg("filter") : String("all");
  g_server.send(200, "text/plain", buildLogText(filter));
}

static void handleLogClear() {
  noteHttpActivity();
  clearLogStorage();
  Serial.println("UI action: log buffer cleared");
  g_server.send(200, "application/json", "{\"ok\":true}");
}
 
static void handleWifi() {
  noteHttpActivity();
  logUi("UI action: Wi-Fi setup portal requested");
  g_server.send(200, "text/plain", "Starting Wi-Fi config portal... connect to AP and configure, then return to /."); 
  delay(150);
 
  WiFiManager wm;
  wm.setSaveConfigCallback(onSaveConfig);
 
  WiFiManagerParameter p_name("devname", "Device name", g_deviceName, DEVICE_NAME_MAX);
  wm.addParameter(&p_name);
 
  wm.setConfigPortalBlocking(true);
  wm.setConfigPortalTimeout(0); // keep portal running until configured
 
  const String apName = String("NodeMTC-Setup-") + String(ESP.getChipId(), HEX);
  bool ok = wm.startConfigPortal(apName.c_str());
 
  const char* newName = p_name.getValue();
  if (newName && strlen(newName)) {
    strlcpy(g_deviceName, newName, sizeof(g_deviceName));
  }
  saveConfigIfNeeded(g_deviceName);
 
  if (ok) {
    ESP.restart(); // restart so AppleMIDI + MDNS pick up new name cleanly
  }
}
 
static void handleReboot() {
  noteHttpActivity();
  logSystem("UI action: reboot");
  g_server.send(200, "text/plain", "Rebooting...");
  flushLogStorage(true);
  delay(150);
  ESP.restart();
}

static void handleWifiReset() {
  noteHttpActivity();
  logSystem("UI action: Wi-Fi reset");
  g_server.send(200, "text/plain", "Wiping Wi-Fi credentials and rebooting...");
  flushLogStorage(true);
  delay(200);
  WiFiManager wm;
  wm.resetSettings();
  ESP.restart();
}
 
static void startMdns() {
  const String host = sanitizeHostname(g_deviceName);
  g_mdnsOk = MDNS.begin(host.c_str());
  if (g_mdnsOk) {
    MDNS.addService("http", "tcp", 80);
    MDNS.addService("apple-midi", "udp", DEFAULT_CONTROL_PORT);
  }
}
 
void setup() {
  g_bootMs = millis();
 
  Serial.begin(115200);
  delay(1200);
  initLogStorage();
  logBoot("NodeMTCBridge booting...");
  logBoot("Stage: serial ready");
  logSystem(String("Reset reason: ") + ESP.getResetReason());
 
  // DIN MIDI OUT (TX-only) on GPIO2/D4
  Serial1.begin(MIDI_BAUD);
  logBoot("Stage: MIDI out ready");
 
  loadConfig();
  logBoot("Stage: config loaded");
  logBoot("Display autostart disabled for boot stability");
  yield();

  logBoot("Stage: before Wi-Fi mode");
  WiFi.mode(WIFI_STA);
  logBoot("Stage: Wi-Fi mode set");
  yield();

  // Auto-connect; if it can't connect, it starts AP portal.
  WiFiManager wm;
  logBoot("Stage: WiFiManager created");
  wm.setSaveConfigCallback(onSaveConfig);
 
  WiFiManagerParameter p_name("devname", "Device name", g_deviceName, DEVICE_NAME_MAX);
  wm.addParameter(&p_name);
 
  wm.setConfigPortalBlocking(true);
  wm.setConfigPortalTimeout(0); // requirement: portal should appear if no known Wi-Fi
 
  const String apName = String("NodeMTC-Setup-") + String(ESP.getChipId(), HEX);
  logBoot("Stage: before autoConnect");
  bool ok = wm.autoConnect(apName.c_str());
  logNetwork("Stage: Wi-Fi manager returned");
 
  const char* newName = p_name.getValue();
  if (newName && strlen(newName)) {
    strlcpy(g_deviceName, newName, sizeof(g_deviceName));
  }
  if (ok) saveConfigIfNeeded(g_deviceName);
 
  startMdns();
  logNetwork("Stage: mDNS ready");
 
  // AppleMIDI + MIDI callbacks
  MIDI.begin(MIDI_CHANNEL_OMNI);
  MIDI.setHandleTimeCodeQuarterFrame(onMTCQuarterFrame);
  AppleMIDI.setHandleConnected(onAppleMidiConnected);
  AppleMIDI.setHandleDisconnected(onAppleMidiDisconnected);
  logNetwork("Stage: MIDI callbacks ready");
 
  // Web UI
  g_server.on("/", handleRoot);
  g_server.on("/api/status", handleStatus);
  g_server.on("/api/health", handleHealth);
  g_server.on("/api/config", HTTP_GET, handleConfig);
  g_server.on("/api/config", HTTP_POST, handleConfigSave);
  g_server.on("/api/display/profile/save", HTTP_POST, handleLayoutProfileSave);
  g_server.on("/api/display/profile/load", HTTP_POST, handleLayoutProfileLoad);
  g_server.on("/api/display/start", HTTP_POST, handleDisplayStart);
  g_server.on("/api/display/stop", HTTP_POST, handleDisplayStop);
  g_server.on("/api/display/backlight", HTTP_POST, handleDisplayBacklight);
  g_server.on("/api/display/diag", HTTP_GET, handleDisplayDiagStatus);
  g_server.on("/api/display/diag", HTTP_POST, handleDisplayDiagStart);
  g_server.on("/api/log", HTTP_GET, handleLog);
  g_server.on("/api/log/clear", HTTP_POST, handleLogClear);
  g_server.on("/wifi", HTTP_GET, handleWifi);
  g_server.on("/api/reboot", HTTP_POST, handleReboot);
  g_server.on("/api/wifi_reset", HTTP_POST, handleWifiReset);
  g_server.onNotFound([]() { g_server.send(404, "text/plain", "Not found"); });
  g_server.begin();
  scheduleDisplayStart(DISPLAY_AUTO_START_DELAY_MS);
  logNetwork("Stage: web server ready");
 
  logNetwork(String("Wi-Fi: ") + (WiFi.isConnected() ? "connected" : "not connected") +
          " SSID=" + WiFi.SSID() +
          " IP=" + WiFi.localIP().toString());
}
 
void loop() {
  const uint32_t now = millis();
  if (g_lastLoopMs) {
    const uint32_t gap = now - g_lastLoopMs;
    if (gap > g_maxLoopGapMs) g_maxLoopGapMs = gap;
  }
  g_lastLoopMs = now;
  g_server.handleClient();
  MIDI.read();  // drives AppleMIDI parsing + invokes callbacks
  MDNS.update();
  if (g_displayStartPending && (int32_t)(millis() - g_displayStartAtMs) >= 0) {
    g_displayStartPending = false;
    initDisplay();
  }
  runDisplayDiagnostics();
  renderDisplay();
  flushLogStorage(false);
  yield();
}
