// =============================================================
//  BAS — BUSINESS ATTENDANCE SYSTEM
//  Server v1.0  (ESP32-S3)
//  Hardware: SD card module + DS3231 RTC
//  Comms:    WiFi AP + ESP-NOW receiver
//  Storage:  LittleFS (data) + SD (logs/exports)
//  Branding: AxG Haven-Labs
// =============================================================

#include "config.h"
#include <WiFi.h>
#include <esp_now.h>
#include <esp_wifi.h>
#include <LittleFS.h>
#include <SD.h>
#include <SPI.h>
#include <Wire.h>
#include <RTClib.h>
#include <ESPAsyncWebServer.h>
#include <ArduinoJson.h>

// =============================================================
//  DEBUG
// =============================================================
#define BAS_DEBUG 1
#if BAS_DEBUG
  #define DBG(tag,msg)     Serial.printf("[%7lu][%-8s] %s\n",  millis(), tag, String(msg).c_str())
  #define DBG2(tag,k,v)   Serial.printf("[%7lu][%-8s] %-22s %s\n", millis(), tag, (String(k)+":").c_str(), String(v).c_str())
#else
  #define DBG(tag,msg)
  #define DBG2(tag,k,v)
#endif

// =============================================================
//  GLOBALS (used across headers)
// =============================================================
RTC_DS3231 rtc;
bool       rtcAvailable = false;
bool       sdAvailable  = false;

// =============================================================
//  INCLUDE HEADERS (after globals)
// =============================================================
#include "storage.h"
#include "payroll.h"
#include "espnow_handler.h"
#include "webserver.h"

// =============================================================
//  HEALTH CHECK
// =============================================================
unsigned long lastHealthCheck = 0;
#define HEALTH_INTERVAL_MS 30000UL

void runHealthCheck() {
  char buf[64];
  snprintf(buf, sizeof(buf), "HEAP:%lu,SD:%d,RTC:%d",
    (unsigned long)ESP.getFreeHeap(), sdAvailable, rtcAvailable);
  logEvent("HEALTH", buf);
  DBG("HEALTH", buf);

  // Re-init SD if lost
  if (!sdAvailable) {
    if (SD.begin(CFG_SD_CS_PIN)) {
      sdAvailable = true;
      sdEnsureDirs();
      logEvent("HEALTH","SD_REINIT_OK");
    }
  }
  // Re-init RTC if lost
  if (!rtcAvailable) {
    if (rtc.begin()) {
      rtcAvailable = true;
      logEvent("HEALTH","RTC_REINIT_OK");
    }
  }
}

// =============================================================
//  SETUP
// =============================================================
void setup() {
  Serial.begin(115200);
  delay(300);
  Serial.println("\n========================================");
  Serial.println("  BAS SERVER " CFG_FW_VERSION " — " CFG_MAKER_BRAND);
  Serial.println("========================================");

  // ── RTC ────────────────────────────────────────────────────
  Wire.begin(CFG_RTC_SDA, CFG_RTC_SCL);
  if (rtc.begin()) {
    rtcAvailable = true;
    if (rtc.lostPower()) {
      DBG("RTC","Lost power — set time via /api/time");
      rtc.adjust(DateTime(2025, 1, 1, 8, 0, 0)); // safe default
    }
    DBG2("RTC","Temperature", rtc.getTemperature());
  } else {
    DBG("RTC","NOT FOUND");
  }

  // ── SD ─────────────────────────────────────────────────────
  // Init SPI2 with assigned pins before SD
  SPI.begin(CFG_SD_SCK, CFG_SD_MISO, CFG_SD_MOSI, CFG_SD_CS_PIN);
  for (int i = 0; i < 5 && !sdAvailable; i++) {
    if (i > 0) delay(500);
    if (SD.begin(CFG_SD_CS_PIN, SPI)) sdAvailable = true;
  }
  if (sdAvailable) {
    sdEnsureDirs();
    DBG("SD","Ready");
  } else {
    DBG("SD","NOT FOUND — logs will be skipped");
  }

  // ── LittleFS ───────────────────────────────────────────────
  if (!LittleFS.begin(false)) {  // false = don't auto-format
    DBG("LFS","Mount failed — force formatting...");
    LittleFS.format();
    delay(500);
    if (!LittleFS.begin(false)) {
      DBG("LFS","CRITICAL: LittleFS failed after format!");
    } else {
      DBG("LFS","Formatted and mounted OK");
    }
  }
  seedDefaultData();
  DBG("LFS","Ready");
  // Debug: check if index.html exists
  if (LittleFS.exists("/index.html")) {
    DBG("LFS","index.html FOUND");
  } else {
    DBG("LFS","index.html NOT FOUND — upload via LittleFS tool");
  }

  // ── Load data ──────────────────────────────────────────────
  loadEmployees();
  loadSchedules();
  loadFpMap();
  loadPayrollRules();
  DBG2("DATA","Employees", employeeCount);
  DBG2("DATA","Schedules", scheduleCount);
  DBG2("DATA","FP entries", fpMapCount);

  // ── WiFi AP ────────────────────────────────────────────────
  WiFi.mode(WIFI_AP);
  IPAddress apIP, gw, sn;
  apIP.fromString(CFG_AP_IP);
  gw  = apIP;
  sn.fromString("255.255.255.0");
  WiFi.softAPConfig(apIP, gw, sn);
  WiFi.softAP(CFG_AP_SSID,
              strlen(CFG_AP_PASS) > 0 ? CFG_AP_PASS : nullptr,
              CFG_AP_CHANNEL,
              0,
              CFG_AP_MAX_CONN);

  DBG2("WIFI","AP SSID",    CFG_AP_SSID);
  DBG2("WIFI","AP IP",      WiFi.softAPIP().toString());
  DBG2("WIFI","AP Channel", CFG_AP_CHANNEL);
  DBG2("WIFI","S3 MAC",     WiFi.softAPmacAddress());

  // ── ESP-NOW (must be after WiFi.softAP) ─────────────────────
  // Force the AP to stay on channel CFG_AP_CHANNEL
  esp_wifi_set_channel(CFG_AP_CHANNEL, WIFI_SECOND_CHAN_NONE);

  if (initEspNow()) {
    DBG("ESPNOW","Ready");
  } else {
    DBG("ESPNOW","Init FAILED");
  }

  // ── AsyncWebServer ──────────────────────────────────────────
  initWebServer();
  DBG2("WEB","Dashboard at", "http://" + String(CFG_AP_IP));

  logEvent("BOOT","BAS Server started");
  Serial.println("======== BOOT COMPLETE ========");
  Serial.printf("Dashboard: http://%s\n", CFG_AP_IP);
  Serial.printf("WiFi SSID: %s\n", CFG_AP_SSID);
}

// =============================================================
//  LOOP
// =============================================================
void loop() {
  unsigned long now = millis();

  // Health check every 30s
  if (now - lastHealthCheck > HEALTH_INTERVAL_MS) {
    lastHealthCheck = now;
    runHealthCheck();
  }

  // Terminal timeout check every 5s
  static unsigned long lastTermCheck = 0;
  if (now - lastTermCheck > 5000UL) {
    lastTermCheck = now;
    checkTerminalTimeouts();
  }

  // AsyncWebServer is non-blocking — no poll needed here.
  // ESP-NOW callbacks fire via WiFi interrupt — no poll needed.
  // Keep loop light.
  delay(10);
}
