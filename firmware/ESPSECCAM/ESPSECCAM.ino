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
//
// Public repo version: keep the placeholder below.
// Before flashing, replace it locally with your own bot token.
// Never commit a real Telegram token.
// ======================================================
const char* TELEGRAM_BOT_TOKEN = "PASTE_YOUR_TELEGRAM_BOT_TOKEN_HERE";

// ======================================================
// Wi-Fi setup portal
// ======================================================
const char* WIFI_SETUP_AP_NAME = "ESPSECCAM-Setup";

// Must be at least 8 characters.
// Change this locally before real use.
const char* WIFI_SETUP_AP_PASSWORD = "CHANGE_ME_SETUP_AP_PASSWORD";

// ======================================================
// Time zone
//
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
//
// The stored value is loaded from Preferences. It can be
// changed through the setup portal or via Telegram.
// Default: Zurich, Switzerland.
// ======================================================
const double DEFAULT_LOCATION_LATITUDE = 47.3769;
const double DEFAULT_LOCATION_LONGITUDE = 8.5417;

// Safety margins for AUTO flash.
// Usable daylight is treated as: sunrise + margin to sunset - margin.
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

// ======================================================
// Global state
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
// Telegram bot setup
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
    Serial.println("Telegram Bot Token fehlt. Telegram bleibt deaktiviert.");
    return;
  }

  bot = new UniversalTelegramBot(TELEGRAM_BOT_TOKEN, secured_client);
  bot->longPoll = 5;

  Serial.println("Telegram Bot initialisiert.");
}

bool telegramReady() {
  return bot != nullptr && telegramConfigured();
}

// ======================================================
// Time helpers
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
//
// Approximation based on the common NOAA-style formula.
// This is accurate enough for deciding whether the flash is needed.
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
    return "unbekannt";
  }

  if (!getUsableDaylightWindowMinutes(daylightStartMin, daylightEndMin)) {
    return "unbekannt";
  }

  String label;
  label += "Sonnenaufgang: ";
  label += formatMinutesHHMM(sunriseMin);
  label += ", Sonnenuntergang: ";
  label += formatMinutesHHMM(sunsetMin);
  label += ", nutzbares Licht: ";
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
    case FLASH_MODE_ON: return "EIN";
    case FLASH_MODE_OFF: return "AUS";
    default: return "AUTO";
  }
}

bool effectiveFlashEnabled() {
  switch (flashMode) {
    case FLASH_MODE_ON:
      return true;

    case FLASH_MODE_OFF:
      return false;

    case FLASH_MODE_AUTO:
      // AUTO flash uses the calculated daylight window.
      // If time or sun data is missing, fall back to flash ON.
      return !isUsableDaylightNow();

    default:
      return false;
  }
}

String effectiveFlashLabel() {
  return effectiveFlashEnabled() ? "EIN" : "AUS";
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

  Serial.print("Verbinde mit gespeichertem WLAN");

  // Without arguments, WiFi.begin() uses the credentials stored by the ESP32.
  WiFi.begin();

  if (waitForWiFi(timeoutMs)) {
    Serial.print("Verbunden. IP: ");
    Serial.println(WiFi.localIP());
    return true;
  }

  Serial.println("Gespeichertes WLAN nicht erreichbar.");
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
  Serial.println("Starte WiFi Setup Portal...");
  Serial.print("AP Name: ");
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

    Serial.print("WLAN ueber Setup Portal verbunden. IP: ");
    Serial.println(WiFi.localIP());
    return true;
  }

  Serial.println("WiFi Setup Portal beendet ohne Verbindung.");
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
    Serial.println("WiFi Setup Portal wurde explizit angefordert.");
  } else {
    Serial.println("WLAN fehlgeschlagen. Setup Portal wird als Fallback gestartet.");
  }

  connected = startWiFiSetupPortal();

  if (portalWasOneShotRequested) {
    clearWiFiSetupRequest();
  }

  if (connected) {
    clearWiFiSetupRequest();
    return true;
  }

  // If the portal times out, the old credentials may still be valid.
  // Try them once more before giving up.
  connected = connectStoredWiFi(connectTimeoutMs);

  return connected;
}

bool ensureWiFiConnected(unsigned long timeoutMs = 10000) {
  if (WiFi.status() == WL_CONNECTED) return true;

  Serial.println("WLAN weg, verbinde neu...");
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
    Serial.printf("Kamera-Init fehlgeschlagen, Fehler: 0x%x\n", err);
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

  if (nextEpoch == 0) return "unbekannt";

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
      return "Sonstiger Neustart";
  }
}

String buildUsersListMessage() {
  String msg = "User-Konfiguration:\n";

  msg += "Command IDs: ";
  msg += commandChatIdsCsv.length() ? commandChatIdsCsv : "-";
  msg += "\n";

  msg += "Notify IDs: ";
  msg += notifyChatIdsCsv.length() ? notifyChatIdsCsv : "-";
  msg += "\n";

  msg += "Audit IDs: ";
  msg += auditChatIdsCsv.length() ? auditChatIdsCsv : "-";
  msg += "\n";

  return msg;
}

String buildStatusMessage() {
  String msg = "Systemstatus:\n";

  msg += "Wakeup: " + wakeCauseLabel() + "\n";

  struct tm ti;
  if (getLocalTm(ti, 100)) {
    msg += "Zeit: " + formatTm(ti) + "\n";
  } else {
    msg += "Zeit: unbekannt\n";
  }

  msg += "WLAN: ";
  msg += (WiFi.status() == WL_CONNECTED) ? "verbunden\n" : "getrennt\n";

  msg += "IP: ";
  msg += (WiFi.status() == WL_CONNECTED) ? WiFi.localIP().toString() : "-";
  msg += "\n";

  msg += "Telegram: ";
  msg += telegramConfigured() ? "konfiguriert\n" : "nicht konfiguriert\n";

  msg += "WiFi Setup vorgemerkt: ";
  msg += wifiSetupRequested ? "JA\n" : "NEIN\n";

  msg += "Command User: ";
  msg += String(countCsvIds(commandChatIdsCsv)) + "\n";

  msg += "Notify User: ";
  msg += String(countCsvIds(notifyChatIdsCsv)) + "\n";

  msg += "Audit User: ";
  msg += String(countCsvIds(auditChatIdsCsv)) + "\n";

  msg += "Kamera: aktiv\n";
  msg += "PIR: aktiv\n";

  msg += "Blitzmodus: ";
  msg += flashModeLabel();
  msg += "\n";

  msg += "Blitz effektiv: ";
  msg += effectiveFlashLabel();
  msg += "\n";

  msg += "Standort: ";
  msg += String(locationLatitude, 6);
  msg += ", ";
  msg += String(locationLongitude, 6);
  msg += "\n";

  msg += "Auto-Lichtfenster: ";
  msg += daylightWindowLabel();
  msg += "\n";

  msg += "Schlafmodus: ";
  msg += sleepEnabled ? "EIN" : "AUS";
  msg += "\n";

  if (sleepArmPending) {
    long remain =
      (long)((sleepArmDeadlineMs > millis()) ?
      ((sleepArmDeadlineMs - millis()) / 1000UL) : 0);

    msg += "Sleep-Countdown: " + String(remain) + " s\n";
  }

  if (sleepEnabled) {
    msg += "Naechstes Online-Fenster: " + nextWindowLabel();
  } else {
    msg += "Naechstes Online-Fenster: deaktiviert (Sleep AUS)";
  }

  return msg;
}

// ======================================================
// Telegram sending helpers
// ======================================================
void sendTelegramTextToOne(const String &chatId, const String &msg) {
  if (!telegramReady()) {
    Serial.println("Telegram nicht bereit, Nachricht wird nicht gesendet.");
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
  return "Chat-ID " + chatId;
}

void announceSettingChangeToAll(const String &changeText, const String &actorChatId) {
  String msg = "Einstellung geaendert:\n";
  msg += changeText;
  msg += "\nGeaendert von: ";
  msg += actorLabel(actorChatId);

  sendTelegramTextToAll(msg);
}

void reportUnauthorizedAttempt(const String &chatId, const String &cmdText) {
  if (millis() - lastUnauthorizedAuditMs < UNAUTHORIZED_AUDIT_THROTTLE_MS) {
    return;
  }

  lastUnauthorizedAuditMs = millis();

  String msg = "Unberechtigter Zugriffsversuch:\n";
  msg += "Von: " + actorLabel(chatId) + "\n";
  msg += "Befehl: " + cmdText;

  sendTelegramTextToAudit(msg);
}

void sendPhotoToOne(const String &chatId, const String &caption = "") {
  if (!telegramReady()) return;

  if (!ensureWiFiConnected()) {
    Serial.println("Kein WLAN, Foto konnte nicht gesendet werden.");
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
    bot->sendMessage(chatId, "Fotoaufnahme fehlgeschlagen.", "");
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
    bot->sendMessage(chatId, "Foto konnte nicht gesendet werden.", "");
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
      "Schlafmodus wurde auf EIN gesetzt. Deep-Sleep startet in 5 Minuten.",
      actorChatId
    );
  } else {
    sendTelegramTextToOne(
      actorChatId,
      "Deep-Sleep wird in 5 Minuten aktiviert. "
      "Du kannst in dieser Zeit noch Einstellungen aendern oder mit /sleep off abbrechen."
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
      "Schlafmodus wurde auf AUS gesetzt. Die Kamera bleibt dauerhaft online.",
      actorChatId
    );
  } else {
    sendTelegramTextToOne(actorChatId, "Schlafmodus ist bereits AUS.");
  }
}

void enterDeepSleepNow() {
  flashOff();

  sleepArmPending = false;
  sleepArmDeadlineMs = 0;

  uint64_t wakeDelayUs = nextWakeDelayUs();

  Serial.println("Gehe jetzt in Deep-Sleep...");
  Serial.print("Naechster Timer-Wakeup in Sekunden: ");
  Serial.println((unsigned long)(wakeDelayUs / 1000000ULL));

  WiFi.disconnect();
  WiFi.mode(WIFI_OFF);
  delay(100);

  esp_sleep_enable_ext0_wakeup((gpio_num_t)PIR_PIN, 1);
  esp_sleep_enable_timer_wakeup(wakeDelayUs);

  esp_deep_sleep_start();
}

// ======================================================
// Telegram command handling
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
      sendTelegramTextToOne(chat_id, "Unbekannte Rolle. Nutze notify, command oder audit.");
      return;
    }

    *list = addIdToCsv(*list, id);
    saveRoleList(role);

    String msg = "User hinzugefuegt:\n";
    msg += "Rolle: " + roleLabel(role) + "\n";
    msg += "Chat-ID: " + id;

    sendTelegramTextToOne(chat_id, msg);
    sendTelegramTextToAudit("User-Liste geaendert:\n" + msg + "\nVon: " + actorLabel(chat_id));
    return;
  }

  if (parseRoleAndIdCommand(cmd, "/users remove", role, id)) {
    String* list = roleListPointer(role);

    if (!list) {
      sendTelegramTextToOne(chat_id, "Unbekannte Rolle. Nutze notify, command oder audit.");
      return;
    }

    *list = removeIdFromCsv(*list, id);
    saveRoleList(role);

    String msg = "User entfernt:\n";
    msg += "Rolle: " + roleLabel(role) + "\n";
    msg += "Chat-ID: " + id;

    sendTelegramTextToOne(chat_id, msg);
    sendTelegramTextToAudit("User-Liste geaendert:\n" + msg + "\nVon: " + actorLabel(chat_id));
    return;
  }

  sendTelegramTextToOne(
    chat_id,
    "User-Befehl nicht erkannt.\n\n"
    "Beispiele:\n"
    "/users list\n"
    "/users add notify 123456789\n"
    "/users add command 123456789\n"
    "/users add audit 123456789\n"
    "/users remove notify 123456789"
  );
}

void handleLocationCommand(const String &chat_id, const String &cmd) {
  if (cmd == "/location show") {
    String msg = "Standort:\n";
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
      sendTelegramTextToOne(chat_id, "Ungueltiger Standort. Latitude -90..90, Longitude -180..180.");
      return;
    }

    locationLatitude = newLat;
    locationLongitude = newLon;
    saveTelegramAndDeviceConfig();

    String msg = "Standort aktualisiert:\n";
    msg += "Latitude: " + String(locationLatitude, 6) + "\n";
    msg += "Longitude: " + String(locationLongitude, 6);

    announceSettingChangeToAll(msg, chat_id);
    return;
  }

  sendTelegramTextToOne(
    chat_id,
    "Location-Befehl nicht erkannt.\n\n"
    "Beispiele:\n"
    "/location show\n"
    "/location set 47.3769 8.5417"
  );
}

void handleNewMessages(int numNewMessages) {
  for (int i = 0; i < numNewMessages; i++) {
    String chat_id = String(bot->messages[i].chat_id);
    String text = bot->messages[i].text;

    text.trim();

    String cmd = text;
    cmd.toLowerCase();

    // Allow /whoami for everyone so a new user can find their chat ID.
    if (cmd == "/whoami" || cmd == "whoami") {
      bot->sendMessage(chat_id, "Deine Chat-ID ist:\n" + chat_id, "");
      continue;
    }

    if (!isAllowedCommandChat(chat_id)) {
      bot->sendMessage(chat_id, "Dieser Bot ist nicht freigeschaltet. Sende /whoami, um deine Chat-ID zu sehen.", "");
      reportUnauthorizedAttempt(chat_id, text);
      continue;
    }

    if (cmd == "/start" || cmd == "/help") {
      String welcome;

      welcome += "Hallo! Ich bin die Kamera.\n\n";
      welcome += "Befehle:\n";
      welcome += "/whoami - eigene Chat-ID anzeigen\n";
      welcome += "/foto - aktuelles Foto senden\n";
      welcome += "/status - Systemstatus anzeigen\n";
      welcome += "/blitz auto - Auto-Blitz nach Sonnenstand\n";
      welcome += "/blitz ein - Blitz immer ein\n";
      welcome += "/blitz aus - Blitz immer aus\n";
      welcome += "/sleep on - Deep-Sleep aktivieren\n";
      welcome += "/sleep off - dauerhaft online bleiben\n";
      welcome += "/wifi setup - WiFi Setup beim naechsten passenden Wake vormerken\n";
      welcome += "/wifi portal - sofort ins WiFi Setup Portal neu starten\n";
      welcome += "/wifi cancel - vorgemerkten WiFi Setup abbrechen\n";
      welcome += "/wifi forget - WLAN-Daten nach Bestaetigung loeschen\n";
      welcome += "/users list - User anzeigen\n";
      welcome += "/users add notify <chat_id>\n";
      welcome += "/users add command <chat_id>\n";
      welcome += "/users add audit <chat_id>\n";
      welcome += "/users remove notify <chat_id>\n";
      welcome += "/location show\n";
      welcome += "/location set <lat> <lon>\n";

      sendTelegramTextToOne(chat_id, welcome);
    }

    else if (
      cmd == "/foto" ||
      cmd == "mache ein foto" ||
      cmd == "mach ein foto" ||
      cmd == "foto"
    ) {
      sendPhotoToOne(chat_id, "Hier ist das aktuelle Foto.");
    }

    else if (cmd == "/status" || cmd == "status") {
      sendStatusToOne(chat_id);
    }

    else if (cmd == "/blitz auto" || cmd == "blitz auto") {
      if (flashMode != FLASH_MODE_AUTO) {
        flashMode = FLASH_MODE_AUTO;
        saveFlashMode();

        announceSettingChangeToAll(
          "Blitzmodus wurde auf AUTO gesetzt. "
          "Auto verwendet Sonnenaufgang/Sonnenuntergang mit Sicherheitsmarge.",
          chat_id
        );
      } else {
        sendTelegramTextToOne(chat_id, "Blitzmodus ist bereits AUTO.");
      }
    }

    else if (cmd == "/blitz ein" || cmd == "blitz ein") {
      if (flashMode != FLASH_MODE_ON) {
        flashMode = FLASH_MODE_ON;
        saveFlashMode();

        announceSettingChangeToAll("Blitzmodus wurde auf EIN gesetzt.", chat_id);
      } else {
        sendTelegramTextToOne(chat_id, "Blitzmodus ist bereits EIN.");
      }
    }

    else if (cmd == "/blitz aus" || cmd == "blitz aus") {
      if (flashMode != FLASH_MODE_OFF) {
        flashMode = FLASH_MODE_OFF;
        saveFlashMode();
        flashOff();

        announceSettingChangeToAll("Blitzmodus wurde auf AUS gesetzt.", chat_id);
      } else {
        sendTelegramTextToOne(chat_id, "Blitzmodus ist bereits AUS.");
      }
    }

    else if (cmd == "/sleep on" || cmd == "sleep on") {
      if (sleepEnabled && !sleepArmPending && awakeUntilMs > 0) {
        sendTelegramTextToOne(
          chat_id,
          "Deep-Sleep ist bereits aktiv. "
          "Ich gehe nach diesem Online-Fenster wieder schlafen."
        );
      } else if (sleepArmPending) {
        sendTelegramTextToOne(chat_id, "Deep-Sleep-Countdown laeuft bereits.");
      } else {
        armSleepCountdown(chat_id);
      }
    }

    else if (cmd == "/sleep off" || cmd == "sleep off") {
      disableSleepNow(chat_id);
    }

    else if (cmd == "/wifi setup" || cmd == "wifi setup") {
      wifiSetupRequested = true;
      saveWiFiSetupRequested();

      sendTelegramTextToOne(
        chat_id,
        "WiFi Setup wurde vorgemerkt. "
        "Beim naechsten Power-On oder geplanten Online-Fenster wird das Setup Portal gestartet. "
        "Alte WLAN-Daten werden erst ersetzt, wenn ein neues WLAN erfolgreich konfiguriert wird."
      );
    }

    else if (cmd == "/wifi cancel" || cmd == "wifi cancel") {
      clearWiFiSetupRequest();

      sendTelegramTextToOne(
        chat_id,
        "Vorgemerkter WiFi Setup wurde abgebrochen."
      );
    }

    else if (cmd == "/wifi portal" || cmd == "wifi portal") {
      wifiSetupRequested = true;
      saveWiFiSetupRequested();

      sendTelegramTextToOne(
        chat_id,
        "Ich starte jetzt neu und oeffne fuer 5 Minuten das WiFi Setup Portal."
      );

      delay(1000);
      ESP.restart();
    }

    else if (cmd == "/wifi forget" || cmd == "wifi forget") {
      wifiForgetConfirmPending = true;
      wifiForgetConfirmDeadlineMs = millis() + WIFI_FORGET_CONFIRM_WINDOW_MS;

      sendTelegramTextToOne(
        chat_id,
        "Achtung: Das loescht die gespeicherten WLAN-Daten. "
        "Sende innerhalb von 60 Sekunden /confirm_wifi_forget zum Bestaetigen."
      );
    }

    else if (cmd == "/confirm_wifi_forget") {
      if (
        wifiForgetConfirmPending &&
        millis() <= wifiForgetConfirmDeadlineMs
      ) {
        sendTelegramTextToOne(
          chat_id,
          "WLAN-Daten werden geloescht. Ich starte danach ins WiFi Setup Portal neu."
        );

        delay(1000);

        resetStoredWiFiCredentials();

        wifiSetupRequested = true;
        saveWiFiSetupRequested();

        ESP.restart();
      } else {
        sendTelegramTextToOne(
          chat_id,
          "Keine gueltige WiFi-Forget-Bestaetigung aktiv. Sende zuerst /wifi forget."
        );
      }
    }

    else if (cmd.startsWith("/users ")) {
      handleUsersCommand(chat_id, cmd);
    }

    else if (cmd.startsWith("/location ")) {
      handleLocationCommand(chat_id, cmd);
    }

    else {
      sendTelegramTextToOne(chat_id, "Befehl nicht erkannt. Bitte /help senden.");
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
// Startup behavior by wake cause
// ======================================================
void handleWakeStartup() {
  if (wakeCause == ESP_SLEEP_WAKEUP_TIMER) {
    awakeUntilMs = millis() + SCHEDULED_WINDOW_MS;

    if (telegramReady()) {
      sendTelegramTextToAll("Geplantes Online-Fenster gestartet.");
      sendStatusToAll();
    } else {
      Serial.println("Telegram nicht bereit. Geplantes Online-Fenster ohne Telegram.");
    }
  }

  else if (wakeCause == ESP_SLEEP_WAKEUP_EXT0) {
    awakeUntilMs = millis() + MOTION_WINDOW_MS;
    lastMotionTime = millis();

    if (telegramReady()) {
      sendPhotoToAll("Bewegung erkannt. Ich sende ein Foto.");
    } else {
      Serial.println("Telegram nicht bereit. PIR-Wake ohne Foto-Versand.");
    }
  }

  else {
    if (sleepEnabled) {
      awakeUntilMs = millis() + BOOT_WINDOW_MS;

      if (telegramReady()) {
        sendTelegramTextToAll(
          "Hallo. Ich wurde gerade eingeschaltet und bleibe 5 Minuten wach fuer Einstellungen."
        );

        sendStatusToAll();
      } else {
        Serial.println("Telegram nicht bereit. Boot-Fenster ohne Telegram.");
      }
    } else {
      awakeUntilMs = 0;

      if (telegramReady()) {
        sendTelegramTextToAll(
          "Kamera gestartet. Schlafmodus ist AUS, ich bleibe dauerhaft online."
        );

        sendStatusToAll();
      } else {
        Serial.println("Telegram nicht bereit. Dauerbetrieb ohne Telegram.");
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
    Serial.println("Kamera konnte nicht initialisiert werden.");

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
    Serial.println("Keine WLAN-Verbindung verfuegbar.");

    if (sleepEnabled) {
      Serial.println("Schlafmodus aktiv: gehe ohne lange Wartezeit schlafen.");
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
    sendPhotoToAll("Bewegung erkannt. Ich sende ein Foto.");
  }

  processSleepLogicTick();
}
