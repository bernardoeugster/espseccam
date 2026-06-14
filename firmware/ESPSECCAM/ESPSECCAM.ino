#include <Arduino.h>

#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <WiFiManager.h>

#include <UniversalTelegramBot.h>
#include <ArduinoJson.h>
#include <Preferences.h>
#include <time.h>
#include <math.h>

#include "driver/rtc_io.h"
#include "esp_camera.h"

// ======================================================
// Telegram bot token
// Public repository version uses a placeholder.
// Insert the real token locally before flashing.
// Never commit a real Telegram bot token.
// ======================================================
const char* TELEGRAM_BOT_TOKEN = "PASTE_YOUR_TELEGRAM_BOT_TOKEN_HERE";

// ======================================================
// Wi-Fi setup portal
// ======================================================
const char* WIFI_SETUP_AP_NAME = "ESPSECCAM-Setup";

// Must be at least 8 characters.
// Public repository version uses a placeholder.
// Change this locally before real use.
const char* WIFI_SETUP_AP_PASSWORD = "CHANGE_ME_SETUP_AP_PASSWORD";

// ======================================================
// Time zone
// Zurich / CET-CEST.
// ======================================================
const char* TZ_INFO = "CET-1CEST,M3.5.0/2,M10.5.0/3";

// ======================================================
// NTP servers
// ======================================================
const char* NTP_1 = "pool.ntp.org";
const char* NTP_2 = "time.nist.gov";

// ======================================================
// Default location for sunrise/sunset flash control
// The stored value is loaded from Preferences. It can be
// changed through the setup portal or via Telegram.
// Default: Zurich, Switzerland.
// ======================================================
const double DEFAULT_LOCATION_LATITUDE = 47.3769;
const double DEFAULT_LOCATION_LONGITUDE = 8.5417;

// AUTO flash safety margins
// Usable daylight is treated as sunrise + margin to sunset - margin.
const int AUTO_FLASH_AFTER_SUNRISE_MIN = 30;
const int AUTO_FLASH_BEFORE_SUNSET_MIN = 45;

// ======================================================
// ESP32-CAM AI Thinker Pinout
// ======================================================
#define PWDN_GPIO_NUM 32
#define RESET_GPIO_NUM -1
#define XCLK_GPIO_NUM 0
#define SIOD_GPIO_NUM 26
#define SIOC_GPIO_NUM 27

#define Y9_GPIO_NUM 35
#define Y8_GPIO_NUM 34
#define Y7_GPIO_NUM 39
#define Y6_GPIO_NUM 36
#define Y5_GPIO_NUM 21
#define Y4_GPIO_NUM 19
#define Y3_GPIO_NUM 18
#define Y2_GPIO_NUM 5
#define VSYNC_GPIO_NUM 25
#define HREF_GPIO_NUM 23
#define PCLK_GPIO_NUM 22

#define FLASH_LED_PIN 4
#define PIR_PIN 14

// ======================================================
// Runtime behavior
// ======================================================
const unsigned long BOT_POLL_MS = 1200;


// Prevents repeated photo bursts if the PIR output stays HIGH
// or if the sensor is adjusted very sensitively.
const unsigned long MOTION_COOLDOWN_MS = 5UL * 1000UL;

const int DAY_START_HOUR = 9;
const int NIGHT_START_HOUR = 21;

const unsigned long BOOT_WINDOW_MS = 5UL * 60UL * 1000UL;
const unsigned long SCHEDULED_WINDOW_MS = 5UL * 60UL * 1000UL;
const unsigned long MOTION_WINDOW_MS = 60UL * 1000UL;
const unsigned long SLEEP_ARM_DELAY_MS = 5UL * 60UL * 1000UL;

const unsigned long FLASH_PREPARE_MS = 120;

const unsigned long WIFI_CONNECT_TIMEOUT_NORMAL_MS = 20000;
const unsigned long WIFI_CONNECT_TIMEOUT_PIR_MS = 15000;
const unsigned long WIFI_PORTAL_TIMEOUT_S = 5UL * 60UL;

const unsigned long WIFI_FORGET_CONFIRM_WINDOW_MS = 60UL * 1000UL;

// Battery note:
// Keep this false so a temporary Wi-Fi problem does not open
// the setup portal after every motion wake. The portal should
// only open on reset, explicit request, or a controlled setup flow.
const bool AUTO_PORTAL_ON_WIFI_FAIL = false;

const unsigned long UNAUTHORIZED_AUDIT_THROTTLE_MS = 60UL * 1000UL;

// ======================================================
// Persistent modes
// ======================================================
enum FlashMode : uint8_t {
  FLASH_MODE_AUTO = 0,
  FLASH_MODE_ON = 1,
  FLASH_MODE_OFF = 2
};

// Telegram user-interface language.
// Code comments and serial logs stay English. Telegram user text
// can be switched between English, German and Spanish.
enum UiLanguage : uint8_t {
  LANG_EN = 0,
  LANG_DE = 1,
  LANG_ES = 2
};

// ======================================================
// Globals
// ======================================================
WiFiClientSecure secured_client;
UniversalTelegramBot* bot = nullptr;
Preferences prefs;

String notifyChatIdsCsv = "";
String commandChatIdsCsv = "";
String auditChatIdsCsv = "";

double locationLatitude = DEFAULT_LOCATION_LATITUDE;
double locationLongitude = DEFAULT_LOCATION_LONGITUDE;

bool sleepEnabled = true;
FlashMode flashMode = FLASH_MODE_AUTO;
UiLanguage uiLanguage = LANG_EN;
long lastProcessedUpdateId = 0;

bool wifiSetupRequested = false;
bool wifiForgetConfirmPending = false;
unsigned long wifiForgetConfirmDeadlineMs = 0;

bool sleepArmPending = false;
unsigned long sleepArmDeadlineMs = 0;
unsigned long awakeUntilMs = 0;
unsigned long botLastTime = 0;
unsigned long lastMotionTime = 0;

unsigned long lastUnauthorizedAuditMs = 0;

esp_sleep_wakeup_cause_t wakeCause;

camera_fb_t *fb = nullptr;
bool dataAvailable = false;

// ======================================================
// CSV / User-ID Utilities
// ======================================================
String trimCopy(String s) {
  s.trim();
  return s;
}

String normalizeCsvIds(String csv) {
  String result = "";
  int start = 0;

  while (start < csv.length()) {
    int comma = csv.indexOf(',', start);
    if (comma < 0) comma = csv.length();

    String token = csv.substring(start, comma);
    token.trim();

    if (token.length() > 0) {
      bool duplicate = false;

      int checkStart = 0;
      while (checkStart < result.length()) {
        int checkComma = result.indexOf(',', checkStart);
        if (checkComma < 0) checkComma = result.length();

        String existing = result.substring(checkStart, checkComma);
        existing.trim();

        if (existing == token) {
          duplicate = true;
          break;
        }

        checkStart = checkComma + 1;
      }

      if (!duplicate) {
        if (result.length() > 0) result += ",";
        result += token;
      }
    }

    start = comma + 1;
  }

  return result;
}

int countCsvIds(const String &csv) {
  String norm = normalizeCsvIds(csv);
  if (norm.length() == 0) return 0;

  int count = 1;
  for (int i = 0; i < norm.length(); i++) {
    if (norm[i] == ',') count++;
  }

  return count;
}

bool chatIdInCsvList(const String &chatId, const String &csv) {
  String norm = normalizeCsvIds(csv);
  int start = 0;

  while (start < norm.length()) {
    int comma = norm.indexOf(',', start);
    if (comma < 0) comma = norm.length();

    String token = norm.substring(start, comma);
    token.trim();

    if (token == chatId) return true;

    start = comma + 1;
  }

  return false;
}

String addIdToCsv(String csv, const String &chatId) {
  String id = chatId;
  id.trim();

  csv = normalizeCsvIds(csv);

  if (id.length() == 0) return csv;
  if (chatIdInCsvList(id, csv)) return csv;

  if (csv.length() > 0) csv += ",";
  csv += id;

  return normalizeCsvIds(csv);
}

String removeIdFromCsv(String csv, const String &chatId) {
  String id = chatId;
  id.trim();

  csv = normalizeCsvIds(csv);

  String result = "";
  int start = 0;

  while (start < csv.length()) {
    int comma = csv.indexOf(',', start);
    if (comma < 0) comma = csv.length();

    String token = csv.substring(start, comma);
    token.trim();

    if (token.length() > 0 && token != id) {
      if (result.length() > 0) result += ",";
      result += token;
    }

    start = comma + 1;
  }

  return result;
}

String normalizeRole(String role) {
  role.trim();
  role.toLowerCase();

  if (role == "notify" || role == "notification" || role == "notifications") {
    return "notify";
  }

  if (role == "command" || role == "commands" || role == "cmd" || role == "admin" || role == "admins") {
    return "command";
  }

  if (role == "audit" || role == "audits" || role == "log" || role == "logs") {
    return "audit";
  }

  return "";
}

String roleLabel(const String &role) {
  if (role == "notify") return "Notify";
  if (role == "command") return "Command";
  if (role == "audit") return "Audit";
  return "Unbekannt";
}

String* roleListPointer(const String &role) {
  if (role == "notify") return &notifyChatIdsCsv;
  if (role == "command") return &commandChatIdsCsv;
  if (role == "audit") return &auditChatIdsCsv;
  return nullptr;
}

void saveRoleList(const String &role) {
  if (role == "notify") {
    prefs.putString("notifyIds", notifyChatIdsCsv);
  } else if (role == "command") {
    prefs.putString("commandIds", commandChatIdsCsv);
  } else if (role == "audit") {
    prefs.putString("auditIds", auditChatIdsCsv);
  }
}

bool parseRoleAndIdCommand(const String &cmd, const String &prefix, String &roleOut, String &idOut) {
  if (!cmd.startsWith(prefix + " ")) return false;

  String rest = cmd.substring(prefix.length() + 1);
  rest.trim();

  int space = rest.indexOf(' ');
  if (space < 0) return false;

  String role = rest.substring(0, space);
  String id = rest.substring(space + 1);

  role.trim();
  id.trim();

  roleOut = normalizeRole(role);
  idOut = id;

  return roleOut.length() > 0 && idOut.length() > 0;
}

bool isAllowedCommandChat(const String &chatId) {
  return chatIdInCsvList(chatId, commandChatIdsCsv);
}

// ======================================================
// Language / Telegram UI text
// ======================================================
String uiLanguageCode() {
  switch (uiLanguage) {
    case LANG_DE: return "de";
    case LANG_ES: return "es";
    case LANG_EN:
    default:
      return "en";
  }
}

String uiLanguageLabel() {
  switch (uiLanguage) {
    case LANG_DE: return "Deutsch";
    case LANG_ES: return "Español";
    case LANG_EN:
    default:
      return "English";
  }
}

UiLanguage parseUiLanguageCode(String code) {
  code.trim();
  code.toLowerCase();

  if (code == "de" || code == "deutsch" || code == "german") {
    return LANG_DE;
  }

  if (code == "es" || code == "esp" || code == "espanol" || code == "español" || code == "spanish") {
    return LANG_ES;
  }

  return LANG_EN;
}

String tr(const char* en, const char* de, const char* es) {
  switch (uiLanguage) {
    case LANG_DE: return String(de);
    case LANG_ES: return String(es);
    case LANG_EN:
    default:
      return String(en);
  }
}

void saveUiLanguage() {
  prefs.putString("uiLang", uiLanguageCode());
}

bool commandMatches(const String &cmd, const char* a, const char* b = "", const char* c = "", const char* d = "") {
  if (cmd == a) return true;
  if (strlen(b) > 0 && cmd == b) return true;
  if (strlen(c) > 0 && cmd == c) return true;
  if (strlen(d) > 0 && cmd == d) return true;
  return false;
}

bool commandStartsWithAny(const String &cmd, const char* a, const char* b = "", const char* c = "") {
  if (cmd.startsWith(a)) return true;
  if (strlen(b) > 0 && cmd.startsWith(b)) return true;
  if (strlen(c) > 0 && cmd.startsWith(c)) return true;
  return false;
}


// ======================================================
// Telegram Bot Init
// ======================================================
bool telegramConfigured() {
  String token = String(TELEGRAM_BOT_TOKEN);
  token.trim();

  return token.length() > 10 && !token.startsWith("PASTE_");
}

void initTelegramBot() {
  if (bot != nullptr) {
    delete bot;
    bot = nullptr;
  }

  if (!telegramConfigured()) {
    Serial.println("Telegram bot token missing. Telegram stays disabled.");
    return;
  }

  bot = new UniversalTelegramBot(TELEGRAM_BOT_TOKEN, secured_client);
  bot->longPoll = 5;

  Serial.println("Telegram bot initialized.");
}

bool telegramReady() {
  return bot != nullptr && telegramConfigured();
}

// ======================================================
// Time utilities
// ======================================================
bool timeLooksValid() {
  time_t now = time(nullptr);
  return now > 1700000000;
}

bool syncTimeIfNeeded(uint32_t timeoutMs = 15000) {
  if (timeLooksValid()) return true;

  if (WiFi.status() != WL_CONNECTED) return false;

  configTzTime(TZ_INFO, NTP_1, NTP_2);

  unsigned long start = millis();
  struct tm timeinfo;

  while (millis() - start < timeoutMs) {
    if (getLocalTime(&timeinfo, 1000)) {
      return true;
    }
  }

  return false;
}

bool getLocalTm(struct tm &timeinfo, uint32_t timeoutMs = 1000) {
  return getLocalTime(&timeinfo, timeoutMs);
}

String formatTm(const struct tm &ti) {
  char buf[32];
  strftime(buf, sizeof(buf), "%d.%m %H:%M", &ti);
  return String(buf);
}

String formatMinutesHHMM(int minutes) {
  minutes = ((minutes % 1440) + 1440) % 1440;

  int h = minutes / 60;
  int m = minutes % 60;

  char buf[8];
  snprintf(buf, sizeof(buf), "%02d:%02d", h, m);
  return String(buf);
}

// ======================================================
// Sunrise / sunset calculation
// Based on a NOAA-style equation.
// Good enough for the AUTO flash decision.
// ======================================================
const double DEG2RAD_CONST = 0.017453292519943295;
const double RAD2DEG_CONST = 57.29577951308232;

double sinDeg(double deg) {
  return sin(deg * DEG2RAD_CONST);
}

double cosDeg(double deg) {
  return cos(deg * DEG2RAD_CONST);
}

double tanDeg(double deg) {
  return tan(deg * DEG2RAD_CONST);
}

double acosDeg(double value) {
  return acos(value) * RAD2DEG_CONST;
}

double atanDeg(double value) {
  return atan(value) * RAD2DEG_CONST;
}

double normalizeRange(double value, double range) {
  while (value < 0) value += range;
  while (value >= range) value -= range;
  return value;
}

bool isLeapYear(int year) {
  if (year % 400 == 0) return true;
  if (year % 100 == 0) return false;
  return year % 4 == 0;
}

int dayOfYear(int year, int month, int day) {
  static const int daysBeforeMonth[] = {
    0,
    0,
    31,
    59,
    90,
    120,
    151,
    181,
    212,
    243,
    273,
    304,
    334
  };

  int n = daysBeforeMonth[month] + day;

  if (month > 2 && isLeapYear(year)) {
    n += 1;
  }

  return n;
}

int currentUtcOffsetMinutes(time_t now) {
  struct tm localTm;
  struct tm utcTm;

  localtime_r(&now, &localTm);
  gmtime_r(&now, &utcTm);

  time_t localAsEpoch = mktime(&localTm);
  time_t utcAsLocalEpoch = mktime(&utcTm);

  return (int)(difftime(localAsEpoch, utcAsLocalEpoch) / 60.0);
}

int normalizeMinutes(int minutes) {
  return ((minutes % 1440) + 1440) % 1440;
}

bool calcSunEventUtcMinutes(
  int year,
  int month,
  int day,
  double latitude,
  double longitude,
  bool sunrise,
  double &utcMinutesOut
) {
  int n = dayOfYear(year, month, day);

  double lngHour = longitude / 15.0;
  double t = n + (((sunrise ? 6.0 : 18.0) - lngHour) / 24.0);

  double m = (0.9856 * t) - 3.289;

  double l = m + (1.916 * sinDeg(m)) + (0.020 * sinDeg(2.0 * m)) + 282.634;
  l = normalizeRange(l, 360.0);

  double ra = atanDeg(0.91764 * tanDeg(l));
  ra = normalizeRange(ra, 360.0);

  double lQuadrant = floor(l / 90.0) * 90.0;
  double raQuadrant = floor(ra / 90.0) * 90.0;
  ra = ra + (lQuadrant - raQuadrant);
  ra = ra / 15.0;

  double sinDec = 0.39782 * sinDeg(l);
  double cosDec = cos(asin(sinDec));

  double cosH =
    (cosDeg(90.833) - (sinDec * sinDeg(latitude))) /
    (cosDec * cosDeg(latitude));

  if (cosH > 1.0 || cosH < -1.0) {
    return false;
  }

  double h;
  if (sunrise) {
    h = 360.0 - acosDeg(cosH);
  } else {
    h = acosDeg(cosH);
  }

  h = h / 15.0;

  double localMeanTime = h + ra - (0.06571 * t) - 6.622;
  double utcHour = localMeanTime - lngHour;
  utcHour = normalizeRange(utcHour, 24.0);

  utcMinutesOut = utcHour * 60.0;
  return true;
}

bool getSunTimesLocalMinutes(int &sunriseLocalMin, int &sunsetLocalMin) {
  if (!timeLooksValid()) return false;

  time_t now = time(nullptr);

  struct tm localNow;
  localtime_r(&now, &localNow);

  int year = localNow.tm_year + 1900;
  int month = localNow.tm_mon + 1;
  int day = localNow.tm_mday;

  double sunriseUtcMin;
  double sunsetUtcMin;

  bool sunriseOk = calcSunEventUtcMinutes(
    year,
    month,
    day,
    locationLatitude,
    locationLongitude,
    true,
    sunriseUtcMin
  );

  bool sunsetOk = calcSunEventUtcMinutes(
    year,
    month,
    day,
    locationLatitude,
    locationLongitude,
    false,
    sunsetUtcMin
  );

  if (!sunriseOk || !sunsetOk) return false;

  int offsetMin = currentUtcOffsetMinutes(now);

  sunriseLocalMin = normalizeMinutes((int)round(sunriseUtcMin) + offsetMin);
  sunsetLocalMin = normalizeMinutes((int)round(sunsetUtcMin) + offsetMin);

  return true;
}

bool getUsableDaylightWindowMinutes(int &daylightStartMin, int &daylightEndMin) {
  int sunriseMin;
  int sunsetMin;

  if (!getSunTimesLocalMinutes(sunriseMin, sunsetMin)) {
    return false;
  }

  daylightStartMin = normalizeMinutes(sunriseMin + AUTO_FLASH_AFTER_SUNRISE_MIN);
  daylightEndMin = normalizeMinutes(sunsetMin - AUTO_FLASH_BEFORE_SUNSET_MIN);

  return true;
}

bool isUsableDaylightNow() {
  if (!timeLooksValid()) {
    return false;
  }

  struct tm localNow;
  if (!getLocalTm(localNow, 100)) {
    return false;
  }

  int daylightStartMin;
  int daylightEndMin;

  if (!getUsableDaylightWindowMinutes(daylightStartMin, daylightEndMin)) {
    return false;
  }

  int nowMin = localNow.tm_hour * 60 + localNow.tm_min;

  if (daylightStartMin <= daylightEndMin) {
    return nowMin >= daylightStartMin && nowMin <= daylightEndMin;
  }

  return nowMin >= daylightStartMin || nowMin <= daylightEndMin;
}

String daylightWindowLabel() {
  int sunriseMin;
  int sunsetMin;
  int daylightStartMin;
  int daylightEndMin;

  if (!getSunTimesLocalMinutes(sunriseMin, sunsetMin)) {
    return tr("unknown", "unbekannt", "desconocido");
  }

  if (!getUsableDaylightWindowMinutes(daylightStartMin, daylightEndMin)) {
    return tr("unknown", "unbekannt", "desconocido");
  }

  String label;
  label += tr("sunrise: ", "Sonnenaufgang: ", "amanecer: ");
  label += formatMinutesHHMM(sunriseMin);
  label += tr(", sunset: ", ", Sonnenuntergang: ", ", atardecer: ");
  label += formatMinutesHHMM(sunsetMin);
  label += tr(", usable daylight: ", ", nutzbares Licht: ", ", luz util: ");
  label += formatMinutesHHMM(daylightStartMin);
  label += "-";
  label += formatMinutesHHMM(daylightEndMin);

  return label;
}


// ======================================================
// Flash
// ======================================================
const char* flashModeLabel() {
  switch (flashMode) {
    case FLASH_MODE_AUTO: return "AUTO";
    case FLASH_MODE_ON:
      return (uiLanguage == LANG_DE) ? "EIN" : ((uiLanguage == LANG_ES) ? "ENCENDIDO" : "ON");
    case FLASH_MODE_OFF:
      return (uiLanguage == LANG_DE) ? "AUS" : ((uiLanguage == LANG_ES) ? "APAGADO" : "OFF");
    default:
      return "AUTO";
  }
}


bool effectiveFlashEnabled() {
  switch (flashMode) {
    case FLASH_MODE_ON:
      return true;

    case FLASH_MODE_OFF:
      return false;

    case FLASH_MODE_AUTO:
      // AUTO flash is based on sunrise/sunset with safety margins.
      // If time or daylight calculation is unavailable, flash ON is safer.
      return !isUsableDaylightNow();

    default:
      return false;
  }
}

String effectiveFlashLabel() {
  if (effectiveFlashEnabled()) {
    return tr("ON", "EIN", "ENCENDIDO");
  }

  return tr("OFF", "AUS", "APAGADO");
}


void initFlashLED() {
  pinMode(FLASH_LED_PIN, OUTPUT);
  digitalWrite(FLASH_LED_PIN, LOW);
}

void flashOn() {
  digitalWrite(FLASH_LED_PIN, HIGH);
}

void flashOff() {
  digitalWrite(FLASH_LED_PIN, LOW);
}

// ======================================================
// Preferences
// ======================================================
void loadPrefs() {
  prefs.begin("camcfg", false);

  sleepEnabled = prefs.getBool("sleepOn", true);
  flashMode = (FlashMode)prefs.getUInt("flashMd", FLASH_MODE_AUTO);
  uiLanguage = parseUiLanguageCode(prefs.getString("uiLang", "en"));
  lastProcessedUpdateId = prefs.getLong("lastUpd", 0);
  wifiSetupRequested = prefs.getBool("wifiSetupReq", false);

  notifyChatIdsCsv = normalizeCsvIds(prefs.getString("notifyIds", ""));
  commandChatIdsCsv = normalizeCsvIds(prefs.getString("commandIds", ""));
  auditChatIdsCsv = normalizeCsvIds(prefs.getString("auditIds", ""));

  String latStr = prefs.getString("lat", String(DEFAULT_LOCATION_LATITUDE, 6));
  String lonStr = prefs.getString("lon", String(DEFAULT_LOCATION_LONGITUDE, 6));

  locationLatitude = latStr.toDouble();
  locationLongitude = lonStr.toDouble();

  if (!isfinite(locationLatitude) || locationLatitude < -90.0 || locationLatitude > 90.0) {
    locationLatitude = DEFAULT_LOCATION_LATITUDE;
  }

  if (!isfinite(locationLongitude) || locationLongitude < -180.0 || locationLongitude > 180.0) {
    locationLongitude = DEFAULT_LOCATION_LONGITUDE;
  }
}

void saveSleepEnabled() {
  prefs.putBool("sleepOn", sleepEnabled);
}

void saveFlashMode() {
  prefs.putUInt("flashMd", (uint32_t)flashMode);
}

void saveLastUpdateId() {
  prefs.putLong("lastUpd", lastProcessedUpdateId);
}

void saveWiFiSetupRequested() {
  prefs.putBool("wifiSetupReq", wifiSetupRequested);
}

void clearWiFiSetupRequest() {
  wifiSetupRequested = false;
  saveWiFiSetupRequested();
}

void saveTelegramAndDeviceConfig() {
  notifyChatIdsCsv = normalizeCsvIds(notifyChatIdsCsv);
  commandChatIdsCsv = normalizeCsvIds(commandChatIdsCsv);
  auditChatIdsCsv = normalizeCsvIds(auditChatIdsCsv);

  prefs.putString("notifyIds", notifyChatIdsCsv);
  prefs.putString("commandIds", commandChatIdsCsv);
  prefs.putString("auditIds", auditChatIdsCsv);

  prefs.putString("lat", String(locationLatitude, 6));
  prefs.putString("lon", String(locationLongitude, 6));
}

// ======================================================
// Wi-Fi / WiFiManager
// ======================================================
bool waitForWiFi(unsigned long timeoutMs = 15000) {
  unsigned long start = millis();

  while (WiFi.status() != WL_CONNECTED && millis() - start < timeoutMs) {
    delay(300);
    Serial.print(".");
  }

  Serial.println();
  return WiFi.status() == WL_CONNECTED;
}

bool connectStoredWiFi(unsigned long timeoutMs) {
  WiFi.mode(WIFI_STA);

  Serial.print("Connecting to stored Wi-Fi");

  // WiFi.begin() without SSID/password uses stored credentials.
  WiFi.begin();

  if (waitForWiFi(timeoutMs)) {
    Serial.print("Connected. IP: ");
    Serial.println(WiFi.localIP());
    return true;
  }

  Serial.println("Stored Wi-Fi is not reachable.");
  return false;
}

void saveConfigFromPortal(
  WiFiManagerParameter &pNotify,
  WiFiManagerParameter &pCommand,
  WiFiManagerParameter &pAudit,
  WiFiManagerParameter &pLat,
  WiFiManagerParameter &pLon
) {
  notifyChatIdsCsv = normalizeCsvIds(String(pNotify.getValue()));
  commandChatIdsCsv = normalizeCsvIds(String(pCommand.getValue()));
  auditChatIdsCsv = normalizeCsvIds(String(pAudit.getValue()));

  String latStr = String(pLat.getValue());
  String lonStr = String(pLon.getValue());

  latStr.trim();
  lonStr.trim();

  double newLat = latStr.toDouble();
  double newLon = lonStr.toDouble();

  if (isfinite(newLat) && newLat >= -90.0 && newLat <= 90.0) {
    locationLatitude = newLat;
  }

  if (isfinite(newLon) && newLon >= -180.0 && newLon <= 180.0) {
    locationLongitude = newLon;
  }

  saveTelegramAndDeviceConfig();
}

bool startWiFiSetupPortal() {
  Serial.println("Starting Wi-Fi setup portal...");
  Serial.print("AP name: ");
  Serial.println(WIFI_SETUP_AP_NAME);

  char notifyBuffer[256];
  char commandBuffer[256];
  char auditBuffer[256];
  char latBuffer[24];
  char lonBuffer[24];

  notifyChatIdsCsv.toCharArray(notifyBuffer, sizeof(notifyBuffer));
  commandChatIdsCsv.toCharArray(commandBuffer, sizeof(commandBuffer));
  auditChatIdsCsv.toCharArray(auditBuffer, sizeof(auditBuffer));
  String(locationLatitude, 6).toCharArray(latBuffer, sizeof(latBuffer));
  String(locationLongitude, 6).toCharArray(lonBuffer, sizeof(lonBuffer));

  WiFiManagerParameter pCommand(
    "cmdids",
    "Command Chat IDs, comma separated",
    commandBuffer,
    sizeof(commandBuffer)
  );

  WiFiManagerParameter pNotify(
    "notifyids",
    "Notify Chat IDs, comma separated",
    notifyBuffer,
    sizeof(notifyBuffer)
  );

  WiFiManagerParameter pAudit(
    "auditids",
    "Audit Chat IDs, comma separated",
    auditBuffer,
    sizeof(auditBuffer)
  );

  WiFiManagerParameter pLat(
    "lat",
    "Latitude",
    latBuffer,
    sizeof(latBuffer)
  );

  WiFiManagerParameter pLon(
    "lon",
    "Longitude",
    lonBuffer,
    sizeof(lonBuffer)
  );

  WiFiManager wm;
  wm.setConfigPortalTimeout(WIFI_PORTAL_TIMEOUT_S);

  wm.addParameter(&pCommand);
  wm.addParameter(&pNotify);
  wm.addParameter(&pAudit);
  wm.addParameter(&pLat);
  wm.addParameter(&pLon);

  bool connected = wm.startConfigPortal(WIFI_SETUP_AP_NAME, WIFI_SETUP_AP_PASSWORD);

  if (connected && WiFi.status() == WL_CONNECTED) {
    saveConfigFromPortal(pNotify, pCommand, pAudit, pLat, pLon);

    Serial.print("Wi-Fi connected through setup portal. IP: ");
    Serial.println(WiFi.localIP());
    return true;
  }

  Serial.println("Wi-Fi setup portal ended without connection.");
  return false;
}

bool connectWiFiManaged(
  bool forcePortal,
  bool allowPortal,
  unsigned long connectTimeoutMs
) {
  bool connected = false;

  if (!forcePortal) {
    connected = connectStoredWiFi(connectTimeoutMs);
    if (connected) return true;
  }

  if (!allowPortal) {
    return false;
  }

  bool portalWasOneShotRequested = forcePortal;

  if (forcePortal) {
    Serial.println("Wi-Fi setup portal was explicitly requested.");
  } else {
    Serial.println("Wi-Fi failed. Starting setup portal as fallback.");
  }

  connected = startWiFiSetupPortal();

  if (portalWasOneShotRequested) {
    clearWiFiSetupRequest();
  }

  if (connected) {
    clearWiFiSetupRequest();
    return true;
  }

  // If the portal timed out and old credentials are still valid,
  // try the stored Wi-Fi one more time.
  connected = connectStoredWiFi(connectTimeoutMs);

  return connected;
}

bool ensureWiFiConnected(unsigned long timeoutMs = 10000) {
  if (WiFi.status() == WL_CONNECTED) return true;

  Serial.println("Wi-Fi lost, reconnecting...");
  return connectStoredWiFi(timeoutMs);
}

void resetStoredWiFiCredentials() {
  WiFiManager wm;
  wm.resetSettings();

  WiFi.disconnect(true, true);
  delay(300);
}

// ======================================================
// Telegram photo callbacks
// ======================================================
bool isMoreDataAvailable() {
  if (dataAvailable) {
    dataAvailable = false;
    return true;
  }

  return false;
}

byte *getNextBuffer() {
  if (fb) return fb->buf;
  return nullptr;
}

int getNextBufferLen() {
  if (fb) return fb->len;
  return 0;
}

// ======================================================
// Camera
// ======================================================
bool initCamera() {
  camera_config_t config;

  config.ledc_channel = LEDC_CHANNEL_0;
  config.ledc_timer = LEDC_TIMER_0;

  config.pin_d0 = Y2_GPIO_NUM;
  config.pin_d1 = Y3_GPIO_NUM;
  config.pin_d2 = Y4_GPIO_NUM;
  config.pin_d3 = Y5_GPIO_NUM;
  config.pin_d4 = Y6_GPIO_NUM;
  config.pin_d5 = Y7_GPIO_NUM;
  config.pin_d6 = Y8_GPIO_NUM;
  config.pin_d7 = Y9_GPIO_NUM;

  config.pin_xclk = XCLK_GPIO_NUM;
  config.pin_pclk = PCLK_GPIO_NUM;
  config.pin_vsync = VSYNC_GPIO_NUM;
  config.pin_href = HREF_GPIO_NUM;

  config.pin_sccb_sda = SIOD_GPIO_NUM;
  config.pin_sccb_scl = SIOC_GPIO_NUM;

  config.pin_pwdn = PWDN_GPIO_NUM;
  config.pin_reset = RESET_GPIO_NUM;

  config.xclk_freq_hz = 20000000;
  config.pixel_format = PIXFORMAT_JPEG;

  config.frame_size = FRAMESIZE_QVGA;
  config.jpeg_quality = 10;
  config.fb_count = 2;
  config.fb_location = CAMERA_FB_IN_PSRAM;
  config.grab_mode = CAMERA_GRAB_LATEST;

  esp_err_t err = esp_camera_init(&config);

  if (err != ESP_OK) {
    Serial.printf("Camera init failed, error: 0x%x\n", err);
    return false;
  }

  sensor_t *s = esp_camera_sensor_get();

  if (s) {
    s->set_brightness(s, 0);
    s->set_contrast(s, 0);
    s->set_saturation(s, 0);
  }

  return true;
}

// ======================================================
// Status / Wake Windows
// ======================================================
time_t nextScheduledEpochLocal() {
  if (!syncTimeIfNeeded(5000)) return 0;

  time_t now = time(nullptr);

  struct tm localNow;
  localtime_r(&now, &localNow);

  struct tm target = localNow;
  target.tm_sec = 0;
  target.tm_min = 0;

  if (localNow.tm_hour < DAY_START_HOUR) {
    target.tm_hour = DAY_START_HOUR;
  } else if (localNow.tm_hour < NIGHT_START_HOUR) {
    target.tm_hour = NIGHT_START_HOUR;
  } else {
    target.tm_mday += 1;
    target.tm_hour = DAY_START_HOUR;
  }

  return mktime(&target);
}

String nextWindowLabel() {
  time_t nextEpoch = nextScheduledEpochLocal();

  if (nextEpoch == 0) {
    return tr("unknown", "unbekannt", "desconocido");
  }

  struct tm nextTm;
  localtime_r(&nextEpoch, &nextTm);

  return formatTm(nextTm);
}


uint64_t nextWakeDelayUs() {
  time_t nextEpoch = nextScheduledEpochLocal();
  time_t now = time(nullptr);

  if (nextEpoch == 0 || now <= 0 || nextEpoch <= now) {
    return 30ULL * 60ULL * 1000000ULL;
  }

  uint64_t sec = (uint64_t)(nextEpoch - now);
  return sec * 1000000ULL;
}

String wakeCauseLabel() {
  switch (wakeCause) {
    case ESP_SLEEP_WAKEUP_TIMER:
      return "Timer";

    case ESP_SLEEP_WAKEUP_EXT0:
      return "PIR";

    case ESP_SLEEP_WAKEUP_UNDEFINED:
      return "Power-On/Reset";

    default:
      return tr("Other restart", "Sonstiger Neustart", "Otro reinicio");
  }
}


String buildUsersListMessage() {
  String msg = tr("User configuration:\n", "User-Konfiguration:\n", "Configuracion de usuarios:\n");

  msg += "Command IDs: ";
  msg += commandChatIdsCsv.length() ? commandChatIdsCsv : "-";
  msg += "\n";

  msg += "Notify IDs: ";
  msg += notifyChatIdsCsv.length() ? notifyChatIdsCsv : "-";
  msg += "\n";

  msg += "Audit IDs: ";
  msg += auditChatIdsCsv.length() ? auditChatIdsCsv : "-";
  msg += "\n";

  msg += tr("Language: ", "Sprache: ", "Idioma: ");
  msg += uiLanguageLabel();
  msg += "\n";

  return msg;
}


String buildStatusMessage() {
  String msg = tr("System status:\n", "Systemstatus:\n", "Estado del sistema:\n");

  msg += "Wakeup: " + wakeCauseLabel() + "\n";

  struct tm ti;
  if (getLocalTm(ti, 100)) {
    msg += tr("Time: ", "Zeit: ", "Hora: ") + formatTm(ti) + "\n";
  } else {
    msg += tr("Time: unknown\n", "Zeit: unbekannt\n", "Hora: desconocida\n");
  }

  msg += "Wi-Fi: ";
  msg += (WiFi.status() == WL_CONNECTED) ? tr("connected\n", "verbunden\n", "conectado\n") : tr("disconnected\n", "getrennt\n", "desconectado\n");

  msg += "IP: ";
  msg += (WiFi.status() == WL_CONNECTED) ? WiFi.localIP().toString() : "-";
  msg += "\n";

  msg += "Telegram: ";
  msg += telegramConfigured() ? tr("configured\n", "konfiguriert\n", "configurado\n") : tr("not configured\n", "nicht konfiguriert\n", "no configurado\n");

  msg += tr("Wi-Fi setup requested: ", "Wi-Fi Setup vorgemerkt: ", "Configuracion Wi-Fi pendiente: ");
  msg += wifiSetupRequested ? tr("YES\n", "JA\n", "SI\n") : tr("NO\n", "NEIN\n", "NO\n");

  msg += "Command users: ";
  msg += String(countCsvIds(commandChatIdsCsv)) + "\n";

  msg += "Notify users: ";
  msg += String(countCsvIds(notifyChatIdsCsv)) + "\n";

  msg += "Audit users: ";
  msg += String(countCsvIds(auditChatIdsCsv)) + "\n";

  msg += tr("Camera: active\n", "Kamera: aktiv\n", "Camara: activa\n");
  msg += tr("PIR: active\n", "PIR: aktiv\n", "PIR: activo\n");

  msg += tr("Flash mode: ", "Blitzmodus: ", "Modo de luz: ");
  msg += flashModeLabel();
  msg += "\n";

  msg += tr("Effective flash: ", "Blitz effektiv: ", "Luz efectiva: ");
  msg += effectiveFlashLabel();
  msg += "\n";

  msg += tr("Location: ", "Standort: ", "Ubicacion: ");
  msg += String(locationLatitude, 6);
  msg += ", ";
  msg += String(locationLongitude, 6);
  msg += "\n";

  msg += tr("Auto light window: ", "Auto-Lichtfenster: ", "Ventana de luz auto: ");
  msg += daylightWindowLabel();
  msg += "\n";

  msg += tr("Sleep mode: ", "Schlafmodus: ", "Modo dormir: ");
  msg += sleepEnabled ? tr("ON", "EIN", "ACTIVO") : tr("OFF", "AUS", "DESACTIVADO");
  msg += "\n";

  msg += tr("Language: ", "Sprache: ", "Idioma: ");
  msg += uiLanguageLabel();
  msg += "\n";

  if (sleepArmPending) {
    long remain =
      (long)((sleepArmDeadlineMs > millis()) ?
      ((sleepArmDeadlineMs - millis()) / 1000UL) : 0);

    msg += tr("Sleep countdown: ", "Sleep-Countdown: ", "Cuenta atras dormir: ") + String(remain) + " s\n";
  }

  if (sleepEnabled) {
    msg += tr("Next online window: ", "Naechstes Online-Fenster: ", "Proxima ventana online: ") + nextWindowLabel();
  } else {
    msg += tr("Next online window: disabled (sleep OFF)", "Naechstes Online-Fenster: deaktiviert (Sleep AUS)", "Proxima ventana online: desactivada (dormir OFF)");
  }

  return msg;
}


// ======================================================
// Telegram sending
// ======================================================
void sendTelegramTextToOne(const String &chatId, const String &msg) {
  if (!telegramReady()) {
    Serial.println("Telegram not ready, message not sent.");
    return;
  }

  if (ensureWiFiConnected()) {
    bot->sendMessage(chatId, msg, "");
  }
}


void sendTelegramTextToCsvList(
  const String &csv,
  const String &msg,
  unsigned long pauseMs = 150
) {
  if (!telegramReady()) return;
  if (!ensureWiFiConnected()) return;

  String norm = normalizeCsvIds(csv);
  int start = 0;

  while (start < norm.length()) {
    int comma = norm.indexOf(',', start);
    if (comma < 0) comma = norm.length();

    String chatId = norm.substring(start, comma);
    chatId.trim();

    if (chatId.length() > 0) {
      bot->sendMessage(chatId, msg, "");
      delay(pauseMs);
    }

    start = comma + 1;
  }
}

void sendTelegramTextToAll(const String &msg) {
  sendTelegramTextToCsvList(notifyChatIdsCsv, msg);
}

void sendTelegramTextToAudit(const String &msg) {
  sendTelegramTextToCsvList(auditChatIdsCsv, msg);
}

void sendStatusToOne(const String &chatId) {
  sendTelegramTextToOne(chatId, buildStatusMessage());
}

void sendStatusToAll() {
  sendTelegramTextToAll(buildStatusMessage());
}

String actorLabel(const String &chatId) {
  return "Chat ID " + chatId;
}


void announceSettingChangeToAll(const String &changeText, const String &actorChatId) {
  String msg = tr("Setting changed:\n", "Einstellung geaendert:\n", "Ajuste cambiado:\n");
  msg += changeText;
  msg += tr("\nChanged by: ", "\nGeaendert von: ", "\nCambiado por: ");
  msg += actorLabel(actorChatId);

  sendTelegramTextToAll(msg);
}


void reportUnauthorizedAttempt(const String &chatId, const String &cmdText) {
  if (millis() - lastUnauthorizedAuditMs < UNAUTHORIZED_AUDIT_THROTTLE_MS) {
    return;
  }

  lastUnauthorizedAuditMs = millis();

  String msg = tr("Unauthorized access attempt:\n", "Unberechtigter Zugriffsversuch:\n", "Intento de acceso no autorizado:\n");
  msg += tr("From: ", "Von: ", "De: ") + actorLabel(chatId) + "\n";
  msg += tr("Command: ", "Befehl: ", "Comando: ") + cmdText;

  sendTelegramTextToAudit(msg);
}


void sendPhotoToOne(const String &chatId, const String &caption = "") {
  if (!telegramReady()) return;

  if (!ensureWiFiConnected()) {
    Serial.println("No Wi-Fi, photo could not be sent.");
    return;
  }

  bool useFlash = effectiveFlashEnabled();

  if (useFlash) {
    flashOn();
    delay(FLASH_PREPARE_MS);
  }

  fb = esp_camera_fb_get();

  if (useFlash) {
    flashOff();
  }

  if (!fb) {
    bot->sendMessage(chatId, tr("Photo capture failed.", "Fotoaufnahme fehlgeschlagen.", "No se pudo tomar la foto."), "");
    return;
  }

  dataAvailable = true;

  if (caption.length() > 0) {
    bot->sendMessage(chatId, caption, "");
    delay(150);
  }

  bool sent = bot->sendPhotoByBinary(
    chatId,
    "image/jpeg",
    fb->len,
    isMoreDataAvailable,
    nullptr,
    getNextBuffer,
    getNextBufferLen
  );

  if (!sent) {
    bot->sendMessage(chatId, tr("Photo could not be sent.", "Foto konnte nicht gesendet werden.", "No se pudo enviar la foto."), "");
  }

  esp_camera_fb_return(fb);
  fb = nullptr;
}


void sendPhotoToAll(const String &caption = "") {
  String norm = normalizeCsvIds(notifyChatIdsCsv);
  int start = 0;

  while (start < norm.length()) {
    int comma = norm.indexOf(',', start);
    if (comma < 0) comma = norm.length();

    String chatId = norm.substring(start, comma);
    chatId.trim();

    if (chatId.length() > 0) {
      sendPhotoToOne(chatId, caption);
      delay(300);
    }

    start = comma + 1;
  }
}

// ======================================================
// Sleep
// ======================================================
void armSleepCountdown(const String &actorChatId) {
  bool wasOff = !sleepEnabled;

  sleepEnabled = true;
  saveSleepEnabled();

  sleepArmPending = true;
  sleepArmDeadlineMs = millis() + SLEEP_ARM_DELAY_MS;
  awakeUntilMs = sleepArmDeadlineMs;

  if (wasOff) {
    announceSettingChangeToAll(
      tr(
        "Sleep mode set to ON. Deep sleep starts in 5 minutes.",
        "Schlafmodus wurde auf EIN gesetzt. Deep Sleep startet in 5 Minuten.",
        "Modo dormir activado. Deep Sleep empieza en 5 minutos."
      ),
      actorChatId
    );
  } else {
    sendTelegramTextToOne(
      actorChatId,
      tr(
        "Deep sleep will start in 5 minutes. You can still change settings or cancel with /sleep off.",
        "Deep Sleep wird in 5 Minuten aktiviert. Du kannst noch Einstellungen aendern oder mit /sleep off abbrechen.",
        "Deep Sleep se activara en 5 minutos. Puedes cambiar ajustes o cancelar con /sleep off."
      )
    );
  }
}


void disableSleepNow(const String &actorChatId) {
  bool wasOn = sleepEnabled || sleepArmPending;

  sleepEnabled = false;
  saveSleepEnabled();

  sleepArmPending = false;
  sleepArmDeadlineMs = 0;
  awakeUntilMs = 0;

  if (wasOn) {
    announceSettingChangeToAll(
      tr(
        "Sleep mode set to OFF. The camera stays online.",
        "Schlafmodus wurde auf AUS gesetzt. Die Kamera bleibt dauerhaft online.",
        "Modo dormir desactivado. La camara queda en linea."
      ),
      actorChatId
    );
  } else {
    sendTelegramTextToOne(
      actorChatId,
      tr("Sleep mode is already OFF.", "Schlafmodus ist bereits AUS.", "El modo dormir ya esta desactivado.")
    );
  }
}


void enterDeepSleepNow() {
  flashOff();

  sleepArmPending = false;
  sleepArmDeadlineMs = 0;

  uint64_t wakeDelayUs = nextWakeDelayUs();

  Serial.println("Entering deep sleep...");
  Serial.print("Next timer wakeup in seconds: ");
  Serial.println((unsigned long)(wakeDelayUs / 1000000ULL));

  WiFi.disconnect();
  WiFi.mode(WIFI_OFF);
  delay(100);

  esp_sleep_enable_ext0_wakeup((gpio_num_t)PIR_PIN, 1);
  esp_sleep_enable_timer_wakeup(wakeDelayUs);

  esp_deep_sleep_start();
}

// ======================================================
// Telegram commands
// ======================================================
void processSleepLogicTick() {
  if (!sleepEnabled) return;
  if (awakeUntilMs == 0) return;

  if (millis() >= awakeUntilMs) {
    enterDeepSleepNow();
  }
}

void handleUsersCommand(const String &chat_id, const String &cmd) {
  if (cmd == "/users list") {
    sendTelegramTextToOne(chat_id, buildUsersListMessage());
    return;
  }

  String role;
  String id;

  if (parseRoleAndIdCommand(cmd, "/users add", role, id)) {
    String* list = roleListPointer(role);

    if (!list) {
      sendTelegramTextToOne(chat_id, tr("Unknown role. Use notify, command or audit.", "Unbekannte Rolle. Nutze notify, command oder audit.", "Rol desconocido. Usa notify, command o audit."));
      return;
    }

    *list = addIdToCsv(*list, id);
    saveRoleList(role);

    String msg = tr("User added:\n", "User hinzugefuegt:\n", "Usuario agregado:\n");
    msg += tr("Role: ", "Rolle: ", "Rol: ") + roleLabel(role) + "\n";
    msg += "Chat ID: " + id;

    sendTelegramTextToOne(chat_id, msg);
    sendTelegramTextToAudit(tr("User list changed:\n", "User-Liste geaendert:\n", "Lista de usuarios cambiada:\n") + msg + tr("\nBy: ", "\nVon: ", "\nPor: ") + actorLabel(chat_id));
    return;
  }

  if (parseRoleAndIdCommand(cmd, "/users remove", role, id)) {
    String* list = roleListPointer(role);

    if (!list) {
      sendTelegramTextToOne(chat_id, tr("Unknown role. Use notify, command or audit.", "Unbekannte Rolle. Nutze notify, command oder audit.", "Rol desconocido. Usa notify, command o audit."));
      return;
    }

    *list = removeIdFromCsv(*list, id);
    saveRoleList(role);

    String msg = tr("User removed:\n", "User entfernt:\n", "Usuario eliminado:\n");
    msg += tr("Role: ", "Rolle: ", "Rol: ") + roleLabel(role) + "\n";
    msg += "Chat ID: " + id;

    sendTelegramTextToOne(chat_id, msg);
    sendTelegramTextToAudit(tr("User list changed:\n", "User-Liste geaendert:\n", "Lista de usuarios cambiada:\n") + msg + tr("\nBy: ", "\nVon: ", "\nPor: ") + actorLabel(chat_id));
    return;
  }

  sendTelegramTextToOne(
    chat_id,
    tr(
      "User command not recognized.\n\nExamples:\n/users list\n/users add notify 123456789\n/users add command 123456789\n/users add audit 123456789\n/users remove notify 123456789",
      "User-Befehl nicht erkannt.\n\nBeispiele:\n/users list\n/users add notify 123456789\n/users add command 123456789\n/users add audit 123456789\n/users remove notify 123456789",
      "Comando de usuario no reconocido.\n\nEjemplos:\n/users list\n/users add notify 123456789\n/users add command 123456789\n/users add audit 123456789\n/users remove notify 123456789"
    )
  );
}


void handleLocationCommand(const String &chat_id, const String &cmd) {
  if (cmd == "/location show" || cmd == "/ubicacion mostrar" || cmd == "/standort anzeigen") {
    String msg = tr("Location:\n", "Standort:\n", "Ubicacion:\n");
    msg += "Latitude: " + String(locationLatitude, 6) + "\n";
    msg += "Longitude: " + String(locationLongitude, 6) + "\n";
    msg += daylightWindowLabel();

    sendTelegramTextToOne(chat_id, msg);
    return;
  }

  if (cmd.startsWith("/location set ")) {
    String rest = cmd.substring(String("/location set ").length());
    rest.trim();

    int space = rest.indexOf(' ');
    if (space < 0) {
      sendTelegramTextToOne(chat_id, "Format: /location set <latitude> <longitude>");
      return;
    }

    String latStr = rest.substring(0, space);
    String lonStr = rest.substring(space + 1);

    latStr.trim();
    lonStr.trim();

    double newLat = latStr.toDouble();
    double newLon = lonStr.toDouble();

    if (!isfinite(newLat) || newLat < -90.0 || newLat > 90.0 ||
        !isfinite(newLon) || newLon < -180.0 || newLon > 180.0) {
      sendTelegramTextToOne(chat_id, tr("Invalid location. Latitude -90..90, longitude -180..180.", "Ungueltiger Standort. Latitude -90..90, Longitude -180..180.", "Ubicacion invalida. Latitud -90..90, longitud -180..180."));
      return;
    }

    locationLatitude = newLat;
    locationLongitude = newLon;
    saveTelegramAndDeviceConfig();

    String msg = tr("Location updated:\n", "Standort aktualisiert:\n", "Ubicacion actualizada:\n");
    msg += "Latitude: " + String(locationLatitude, 6) + "\n";
    msg += "Longitude: " + String(locationLongitude, 6);

    announceSettingChangeToAll(msg, chat_id);
    return;
  }

  sendTelegramTextToOne(
    chat_id,
    tr(
      "Location command not recognized.\n\nExamples:\n/location show\n/location set 47.3769 8.5417",
      "Location-Befehl nicht erkannt.\n\nBeispiele:\n/location show\n/location set 47.3769 8.5417",
      "Comando de ubicacion no reconocido.\n\nEjemplos:\n/location show\n/location set 47.3769 8.5417"
    )
  );
}



String buildHelpMessage() {
  String msg;

  msg += tr("Hello. I am the ESPSECCAM camera.\n\n", "Hallo. Ich bin die ESPSECCAM Kamera.\n\n", "Hola. Soy la camara ESPSECCAM.\n\n");
  msg += tr("Commands:\n", "Befehle:\n", "Comandos:\n");

  msg += "/whoami - ";
  msg += tr("show your Telegram chat ID", "eigene Telegram Chat-ID anzeigen", "mostrar tu Telegram chat ID");
  msg += "\n";

  msg += "/photo, /foto - ";
  msg += tr("send a current photo", "aktuelles Foto senden", "enviar una foto actual");
  msg += "\n";

  msg += "/status, /estado - ";
  msg += tr("show system status", "Systemstatus anzeigen", "mostrar estado del sistema");
  msg += "\n";

  msg += "/flash auto, /blitz auto, /luz auto - ";
  msg += tr("automatic flash", "automatischer Blitz", "luz automatica");
  msg += "\n";

  msg += "/flash on, /blitz ein, /luz encendida - ";
  msg += tr("force flash on", "Blitz einschalten", "encender la luz");
  msg += "\n";

  msg += "/flash off, /blitz aus, /luz apagada - ";
  msg += tr("force flash off", "Blitz ausschalten", "apagar la luz");
  msg += "\n";

  msg += "/sleep on, /schlaf ein, /dormir activar - ";
  msg += tr("enable deep sleep", "Deep Sleep aktivieren", "activar Deep Sleep");
  msg += "\n";

  msg += "/sleep off, /schlaf aus, /dormir desactivar - ";
  msg += tr("keep device online", "Geraet online lassen", "mantener el dispositivo en linea");
  msg += "\n";

  msg += "/wifi setup - ";
  msg += tr("request Wi-Fi setup", "Wi-Fi Setup vormerken", "preparar configuracion Wi-Fi");
  msg += "\n";

  msg += "/wifi portal - ";
  msg += tr("restart and open the setup portal", "neu starten und Setup Portal oeffnen", "reiniciar y abrir el portal de configuracion");
  msg += "\n";

  msg += "/wifi cancel - ";
  msg += tr("cancel pending Wi-Fi setup", "vorgemerkten Wi-Fi Setup abbrechen", "cancelar configuracion Wi-Fi pendiente");
  msg += "\n";

  msg += "/wifi forget - ";
  msg += tr("delete stored Wi-Fi after confirmation", "WLAN-Daten nach Bestaetigung loeschen", "borrar Wi-Fi despues de confirmar");
  msg += "\n";

  msg += "/language en, /language de, /language es - ";
  msg += tr("change language", "Sprache aendern", "cambiar idioma");
  msg += "\n";

  msg += "/users list\n";
  msg += "/users add notify <chat_id>\n";
  msg += "/users add command <chat_id>\n";
  msg += "/users add audit <chat_id>\n";
  msg += "/users remove notify <chat_id>\n";
  msg += "/location show\n";
  msg += "/location set <lat> <lon>\n";

  return msg;
}

bool parseLanguageCommand(const String &cmd, String &langOut) {
  String prefixes[] = {
    "/language ", "language ",
    "/sprache ", "sprache ",
    "/idioma ", "idioma "
  };

  for (unsigned int i = 0; i < sizeof(prefixes) / sizeof(prefixes[0]); i++) {
    if (cmd.startsWith(prefixes[i])) {
      langOut = cmd.substring(prefixes[i].length());
      langOut.trim();
      return langOut.length() > 0;
    }
  }

  return false;
}

void handleLanguageCommand(const String &chat_id, const String &cmd) {
  String requestedLang;

  if (!parseLanguageCommand(cmd, requestedLang)) {
    sendTelegramTextToOne(
      chat_id,
      "Language / Sprache / Idioma:\n/language en\n/language de\n/language es"
    );
    return;
  }

  requestedLang.trim();
  requestedLang.toLowerCase();

  if (requestedLang != "en" && requestedLang != "english" &&
      requestedLang != "de" && requestedLang != "deutsch" && requestedLang != "german" &&
      requestedLang != "es" && requestedLang != "esp" && requestedLang != "espanol" && requestedLang != "español" && requestedLang != "spanish") {
    sendTelegramTextToOne(
      chat_id,
      "Language / Sprache / Idioma:\n/language en\n/language de\n/language es"
    );
    return;
  }

  uiLanguage = parseUiLanguageCode(requestedLang);
  saveUiLanguage();

  sendTelegramTextToOne(
    chat_id,
    tr(
      "Language set to English.",
      "Sprache auf Deutsch gesetzt.",
      "Idioma cambiado a Español."
    )
  );
}

void handleNewMessages(int numNewMessages) {
  for (int i = 0; i < numNewMessages; i++) {
    String chat_id = String(bot->messages[i].chat_id);
    String text = bot->messages[i].text;

    text.trim();

    String cmd = text;
    cmd.toLowerCase();

    // Everyone may use /whoami so a new user can find their chat ID.
    if (cmd == "/whoami" || cmd == "whoami" || cmd == "/quiensoy" || cmd == "quiensoy") {
      bot->sendMessage(
        chat_id,
        tr("Your chat ID is:\n", "Deine Chat-ID ist:\n", "Tu chat ID es:\n") + chat_id,
        ""
      );
      continue;
    }

    if (!isAllowedCommandChat(chat_id)) {
      bot->sendMessage(
        chat_id,
        tr(
          "This bot is not enabled for your chat. Send /whoami to see your chat ID.",
          "Dieser Bot ist nicht fuer dich freigeschaltet. Sende /whoami, um deine Chat-ID zu sehen.",
          "Este bot no esta habilitado para este chat. Envia /whoami para ver tu chat ID."
        ),
        ""
      );
      reportUnauthorizedAttempt(chat_id, text);
      continue;
    }

    if (parseLanguageCommand(cmd, text)) {
      handleLanguageCommand(chat_id, cmd);
      continue;
    }

    if (cmd == "/start" || cmd == "start" ||
        cmd == "/help" || cmd == "help" ||
        cmd == "/hilfe" || cmd == "hilfe" ||
        cmd == "/ayuda" || cmd == "ayuda") {
      sendTelegramTextToOne(chat_id, buildHelpMessage());
    }

    else if (cmd == "/photo" || cmd == "photo" ||
             cmd == "/foto" || cmd == "foto" ||
             cmd == "mache ein foto" ||
             cmd == "mach ein foto" ||
             cmd == "tomar foto" ||
             cmd == "sacar foto") {
      sendPhotoToOne(
        chat_id,
        tr("Here is the current photo.", "Hier ist das aktuelle Foto.", "Aqui esta la foto actual.")
      );
    }

    else if (cmd == "/status" || cmd == "status" || cmd == "/estado" || cmd == "estado") {
      sendStatusToOne(chat_id);
    }

    else if (cmd == "/flash auto" || cmd == "flash auto" ||
             cmd == "/blitz auto" || cmd == "blitz auto" ||
             cmd == "/luz auto" || cmd == "luz auto") {
      if (flashMode != FLASH_MODE_AUTO) {
        flashMode = FLASH_MODE_AUTO;
        saveFlashMode();

        announceSettingChangeToAll(
          tr(
            "Flash mode set to AUTO. AUTO uses sunrise/sunset with safety margins.",
            "Blitzmodus wurde auf AUTO gesetzt. AUTO verwendet Sonnenaufgang/Sonnenuntergang mit Sicherheitsmarge.",
            "Modo de luz cambiado a AUTO. AUTO usa amanecer/atardecer con margen de seguridad."
          ),
          chat_id
        );
      } else {
        sendTelegramTextToOne(
          chat_id,
          tr("Flash mode is already AUTO.", "Blitzmodus ist bereits AUTO.", "El modo de luz ya esta en AUTO.")
        );
      }
    }

    else if (cmd == "/flash on" || cmd == "flash on" ||
             cmd == "/blitz ein" || cmd == "blitz ein" ||
             cmd == "/luz encendida" || cmd == "luz encendida" ||
             cmd == "/flash encendido" || cmd == "flash encendido") {
      if (flashMode != FLASH_MODE_ON) {
        flashMode = FLASH_MODE_ON;
        saveFlashMode();

        announceSettingChangeToAll(
          tr("Flash mode set to ON.", "Blitzmodus wurde auf EIN gesetzt.", "Luz encendida."),
          chat_id
        );
      } else {
        sendTelegramTextToOne(
          chat_id,
          tr("Flash mode is already ON.", "Blitzmodus ist bereits EIN.", "La luz ya esta encendida.")
        );
      }
    }

    else if (cmd == "/flash off" || cmd == "flash off" ||
             cmd == "/blitz aus" || cmd == "blitz aus" ||
             cmd == "/luz apagada" || cmd == "luz apagada" ||
             cmd == "/flash apagado" || cmd == "flash apagado") {
      if (flashMode != FLASH_MODE_OFF) {
        flashMode = FLASH_MODE_OFF;
        saveFlashMode();
        flashOff();

        announceSettingChangeToAll(
          tr("Flash mode set to OFF.", "Blitzmodus wurde auf AUS gesetzt.", "Luz apagada."),
          chat_id
        );
      } else {
        sendTelegramTextToOne(
          chat_id,
          tr("Flash mode is already OFF.", "Blitzmodus ist bereits AUS.", "La luz ya esta apagada.")
        );
      }
    }

    else if (cmd == "/sleep on" || cmd == "sleep on" ||
             cmd == "/sleep enable" || cmd == "sleep enable" ||
             cmd == "/schlaf ein" || cmd == "schlaf ein" ||
             cmd == "/schlaf an" || cmd == "schlaf an" ||
             cmd == "/dormir activar" || cmd == "dormir activar") {
      if (sleepEnabled && !sleepArmPending && awakeUntilMs > 0) {
        sendTelegramTextToOne(
          chat_id,
          tr(
            "Deep sleep is already active. I will sleep again after this online window.",
            "Deep Sleep ist bereits aktiv. Ich gehe nach diesem Online-Fenster wieder schlafen.",
            "Deep Sleep ya esta activo. Volvere a dormir despues de esta ventana online."
          )
        );
      } else if (sleepArmPending) {
        sendTelegramTextToOne(
          chat_id,
          tr("Deep sleep countdown is already running.", "Deep-Sleep-Countdown laeuft bereits.", "La cuenta atras de Deep Sleep ya esta activa.")
        );
      } else {
        armSleepCountdown(chat_id);
      }
    }

    else if (cmd == "/sleep off" || cmd == "sleep off" ||
             cmd == "/sleep disable" || cmd == "sleep disable" ||
             cmd == "/schlaf aus" || cmd == "schlaf aus" ||
             cmd == "/dormir desactivar" || cmd == "dormir desactivar") {
      disableSleepNow(chat_id);
    }

    else if (cmd == "/wifi setup" || cmd == "wifi setup") {
      wifiSetupRequested = true;
      saveWiFiSetupRequested();

      sendTelegramTextToOne(
        chat_id,
        tr(
          "Wi-Fi setup was requested. The setup portal will open at the next power-on or scheduled online window. Old credentials are only replaced after a new Wi-Fi network was configured successfully.",
          "Wi-Fi Setup wurde vorgemerkt. Beim naechsten Power-On oder geplanten Online-Fenster wird das Setup Portal gestartet. Alte WLAN-Daten werden erst ersetzt, wenn ein neues WLAN erfolgreich konfiguriert wird.",
          "Configuracion Wi-Fi preparada. En el proximo encendido o ventana online se abrira el portal. Los datos antiguos solo se reemplazan si una nueva red se configura correctamente."
        )
      );
    }

    else if (cmd == "/wifi cancel" || cmd == "wifi cancel") {
      clearWiFiSetupRequest();

      sendTelegramTextToOne(
        chat_id,
        tr("Pending Wi-Fi setup was canceled.", "Vorgemerkter Wi-Fi Setup wurde abgebrochen.", "Configuracion Wi-Fi pendiente cancelada.")
      );
    }

    else if (cmd == "/wifi portal" || cmd == "wifi portal") {
      wifiSetupRequested = true;
      saveWiFiSetupRequested();

      sendTelegramTextToOne(
        chat_id,
        tr(
          "Restarting now and opening the Wi-Fi setup portal for 5 minutes.",
          "Ich starte jetzt neu und oeffne fuer 5 Minuten das Wi-Fi Setup Portal.",
          "Reiniciando ahora y abriendo el portal Wi-Fi por 5 minutos."
        )
      );

      delay(1000);
      ESP.restart();
    }

    else if (cmd == "/wifi forget" || cmd == "wifi forget") {
      wifiForgetConfirmPending = true;
      wifiForgetConfirmDeadlineMs = millis() + WIFI_FORGET_CONFIRM_WINDOW_MS;

      sendTelegramTextToOne(
        chat_id,
        tr(
          "Warning: this deletes the stored Wi-Fi credentials. Send /confirm_wifi_forget within 60 seconds to confirm.",
          "Achtung: Das loescht die gespeicherten WLAN-Daten. Sende innerhalb von 60 Sekunden /confirm_wifi_forget zum Bestaetigen.",
          "Atencion: esto borra los datos Wi-Fi guardados. Envia /confirm_wifi_forget dentro de 60 segundos para confirmar."
        )
      );
    }

    else if (cmd == "/confirm_wifi_forget") {
      if (wifiForgetConfirmPending && millis() <= wifiForgetConfirmDeadlineMs) {
        sendTelegramTextToOne(
          chat_id,
          tr(
            "Wi-Fi credentials are being deleted. I will restart into the setup portal.",
            "WLAN-Daten werden geloescht. Ich starte danach ins Wi-Fi Setup Portal neu.",
            "Los datos Wi-Fi se borraran. Despues reiniciare en el portal de configuracion."
          )
        );

        delay(1000);

        resetStoredWiFiCredentials();

        wifiSetupRequested = true;
        saveWiFiSetupRequested();

        ESP.restart();
      } else {
        sendTelegramTextToOne(
          chat_id,
          tr(
            "No valid Wi-Fi forget confirmation is active. Send /wifi forget first.",
            "Keine gueltige Wi-Fi-Forget-Bestaetigung aktiv. Sende zuerst /wifi forget.",
            "No hay confirmacion activa para borrar Wi-Fi. Envia primero /wifi forget."
          )
        );
      }
    }

    else if (cmd.startsWith("/users ")) {
      handleUsersCommand(chat_id, cmd);
    }

    else if (cmd.startsWith("/location ") || cmd.startsWith("/standort ") || cmd.startsWith("/ubicacion ")) {
      handleLocationCommand(chat_id, cmd);
    }

    else {
      sendTelegramTextToOne(
        chat_id,
        tr(
          "Command not recognized. Send /help.",
          "Befehl nicht erkannt. Sende /hilfe oder /help.",
          "Comando no reconocido. Envia /ayuda o /help."
        )
      );
    }
  }

  lastProcessedUpdateId = bot->last_message_received;
  saveLastUpdateId();
}


void processTelegramCommands() {
  if (!telegramReady()) return;
  if (millis() - botLastTime < BOT_POLL_MS) return;

  if (!ensureWiFiConnected()) return;

  int numNewMessages = bot->getUpdates(lastProcessedUpdateId + 1);

  while (numNewMessages) {
    handleNewMessages(numNewMessages);
    numNewMessages = bot->getUpdates(lastProcessedUpdateId + 1);
  }

  botLastTime = millis();
}

// ======================================================
// Startup behavior based on wake cause
// ======================================================
void handleWakeStartup() {
  if (wakeCause == ESP_SLEEP_WAKEUP_TIMER) {
    awakeUntilMs = millis() + SCHEDULED_WINDOW_MS;

    if (telegramReady()) {
      sendTelegramTextToAll(
        tr("Scheduled online window started.", "Geplantes Online-Fenster gestartet.", "Ventana online programada iniciada.")
      );
      sendStatusToAll();
    } else {
      Serial.println("Telegram not ready. Scheduled online window without Telegram.");
    }
  }

  else if (wakeCause == ESP_SLEEP_WAKEUP_EXT0) {
    awakeUntilMs = millis() + MOTION_WINDOW_MS;
    lastMotionTime = millis();

    if (telegramReady()) {
      sendPhotoToAll(
        tr("Motion detected. Sending photo.", "Bewegung erkannt. Ich sende ein Foto.", "Movimiento detectado. Enviando foto.")
      );
    } else {
      Serial.println("Telegram not ready. PIR wake without photo delivery.");
    }
  }

  else {
    if (sleepEnabled) {
      awakeUntilMs = millis() + BOOT_WINDOW_MS;

      if (telegramReady()) {
        sendTelegramTextToAll(
          tr(
            "Camera powered on. I will stay awake for 5 minutes for settings.",
            "Hallo. Ich wurde gerade eingeschaltet und bleibe 5 Minuten wach fuer Einstellungen.",
            "Camara encendida. Quedare despierta por 5 minutos para ajustes."
          )
        );

        sendStatusToAll();
      } else {
        Serial.println("Telegram not ready. Boot window without Telegram.");
      }
    } else {
      awakeUntilMs = 0;

      if (telegramReady()) {
        sendTelegramTextToAll(
          tr(
            "Camera started. Sleep mode is OFF, I will stay online.",
            "Kamera gestartet. Schlafmodus ist AUS, ich bleibe dauerhaft online.",
            "Camara iniciada. Modo dormir esta desactivado, quedare en linea."
          )
        );

        sendStatusToAll();
      } else {
        Serial.println("Telegram not ready. Continuous mode without Telegram.");
      }
    }
  }
}


// ======================================================
// Setup / Loop
// ======================================================
void setup() {
  Serial.begin(115200);
  delay(500);

  loadPrefs();

  wakeCause = esp_sleep_get_wakeup_cause();

  rtc_gpio_deinit((gpio_num_t)PIR_PIN);
  pinMode(PIR_PIN, INPUT);

  initFlashLED();

  if (!initCamera()) {
    Serial.println("Camera could not be initialized.");

    while (true) {
      delay(1000);
    }
  }

  secured_client.setInsecure();

  bool isPirWake = wakeCause == ESP_SLEEP_WAKEUP_EXT0;
  bool isPowerOnReset = wakeCause == ESP_SLEEP_WAKEUP_UNDEFINED;

  bool forceWiFiPortal = wifiSetupRequested && !isPirWake;

  bool allowWiFiPortal =
    !isPirWake &&
    (
      forceWiFiPortal ||
      isPowerOnReset ||
      AUTO_PORTAL_ON_WIFI_FAIL
    );

  unsigned long wifiTimeout =
    isPirWake ? WIFI_CONNECT_TIMEOUT_PIR_MS : WIFI_CONNECT_TIMEOUT_NORMAL_MS;

  bool wifiOk = connectWiFiManaged(
    forceWiFiPortal,
    allowWiFiPortal,
    wifiTimeout
  );

  if (wifiOk) {
    syncTimeIfNeeded();
  } else {
    Serial.println("No Wi-Fi connection available.");

    if (sleepEnabled) {
      Serial.println("Sleep mode active: going to sleep without long wait.");
      delay(500);
      enterDeepSleepNow();
    }
  }

  initTelegramBot();

  handleWakeStartup();
}

void loop() {
  ensureWiFiConnected();

  processTelegramCommands();

  if (
    digitalRead(PIR_PIN) == HIGH &&
    millis() - lastMotionTime > MOTION_COOLDOWN_MS
  ) {
    lastMotionTime = millis();
    sendPhotoToAll(tr("Motion detected. Sending photo.", "Bewegung erkannt. Ich sende ein Foto.", "Movimiento detectado. Enviando foto."));
  }

  processSleepLogicTick();
}
