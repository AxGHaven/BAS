#pragma once
#include <ArduinoJson.h>
#include <LittleFS.h>
#include <SD.h>
#include <RTClib.h>
#include "config.h"

// =============================================================
//  STORAGE.H — LittleFS + SD card data layer
//  LittleFS: live data (employees, schedules, payroll rules, fp map)
//  SD:       logs, CSV exports, backups
// =============================================================

extern RTC_DS3231 rtc;
extern bool       rtcAvailable;
extern bool       sdAvailable;

// =============================================================
//  HELPERS
// =============================================================
static String _storageTimestamp() {
  if (!rtcAvailable) return "0000-00-00 00:00:00";
  DateTime n = rtc.now();
  char b[20];
  sprintf(b, "%04d-%02d-%02d %02d:%02d:%02d",
    n.year(), n.month(), n.day(), n.hour(), n.minute(), n.second());
  return String(b);
}

static String _monthTag() {
  if (!rtcAvailable) return "0000-00";
  DateTime n = rtc.now();
  char b[8]; sprintf(b, "%04d-%02d", n.year(), n.month());
  return String(b);
}

// =============================================================
//  EVENT LOGGING (SD)
// =============================================================
void logEvent(const char* tag, const char* msg) {
  if (!sdAvailable) return;
  if (SD.exists(CFG_SD_EVENT_LOG)) {
    File chk = SD.open(CFG_SD_EVENT_LOG, FILE_READ);
    if (chk) { uint32_t sz = chk.size(); chk.close(); if (sz > CFG_SD_MAX_EVENT_BYTES) SD.remove(CFG_SD_EVENT_LOG); }
  }
  File f = SD.open(CFG_SD_EVENT_LOG, FILE_APPEND);
  if (!f) return;
  char line[200];
  snprintf(line, sizeof(line), "%s,[%s] %s\n", _storageTimestamp().c_str(), tag, msg);
  f.print(line); f.close();
}

// =============================================================
//  LITTLEFS HELPERS
// =============================================================

// Read entire file to String
String lfsRead(const char* path) {
  if (!LittleFS.exists(path)) return "";
  File f = LittleFS.open(path, "r");
  if (!f) return "";
  String out = f.readString();
  f.close();
  return out;
}

// Atomic write: write to .tmp then rename
bool lfsWrite(const char* path, const String& data) {
  String tmp = String(path) + ".tmp";
  File f = LittleFS.open(tmp.c_str(), "w");
  if (!f) { logEvent("LFS","Write open failed"); return false; }
  f.print(data); f.close();
  if (LittleFS.exists(path)) LittleFS.remove(path);
  if (!LittleFS.rename(tmp.c_str(), path)) { logEvent("LFS","Rename failed"); return false; }
  return true;
}

// =============================================================
//  EMPLOYEE RECORD
// =============================================================
struct Employee {
  char   userId[36];
  char   name[48];
  char   position[32];
  float  dailyRate;
  char   scheduleId[16];
  bool   active;
};

#define MAX_EMPLOYEES 64
Employee employees[MAX_EMPLOYEES];
int      employeeCount = 0;

bool loadEmployees() {
  String raw = lfsRead(CFG_PATH_EMPLOYEES);
  if (raw.length() == 0) { logEvent("STOR","No employees file"); return false; }
  JsonDocument doc;
  if (deserializeJson(doc, raw) != DeserializationError::Ok) { logEvent("STOR","employees.json parse error"); return false; }
  JsonArray arr = doc["employees"].as<JsonArray>();
  employeeCount = 0;
  for (JsonObject e : arr) {
    if (employeeCount >= MAX_EMPLOYEES) break;
    Employee& emp = employees[employeeCount++];
    strncpy(emp.userId,     e["userId"]   | "", 35);
    strncpy(emp.name,       e["name"]     | "", 47);
    strncpy(emp.position,   e["position"] | "", 31);
    strncpy(emp.scheduleId, e["scheduleId"]|"",15);
    emp.dailyRate = e["dailyRate"] | CFG_DEFAULT_DAILY_RATE;
    emp.active    = e["active"]   | true;
  }
  char buf[32]; snprintf(buf, sizeof(buf), "Loaded %d employees", employeeCount);
  logEvent("STOR", buf);
  return true;
}

bool saveEmployees() {
  JsonDocument doc;
  JsonArray arr = doc["employees"].to<JsonArray>();
  for (int i = 0; i < employeeCount; i++) {
    JsonObject e = arr.add<JsonObject>();
    e["userId"]     = employees[i].userId;
    e["name"]       = employees[i].name;
    e["position"]   = employees[i].position;
    e["dailyRate"]  = employees[i].dailyRate;
    e["scheduleId"] = employees[i].scheduleId;
    e["active"]     = employees[i].active;
  }
  String out; serializeJson(doc, out);
  return lfsWrite(CFG_PATH_EMPLOYEES, out);
}

Employee* findEmployee(const char* userId) {
  for (int i = 0; i < employeeCount; i++)
    if (strcmp(employees[i].userId, userId) == 0) return &employees[i];
  return nullptr;
}

Employee* findEmployeeByName(const char* name) {
  for (int i = 0; i < employeeCount; i++)
    if (strcmp(employees[i].name, name) == 0) return &employees[i];
  return nullptr;
}

// =============================================================
//  SCHEDULE RECORD
// =============================================================
struct Schedule {
  char   scheduleId[16];
  char   name[32];
  int    startHour, startMin;
  int    endHour,   endMin;
  int    workDays[7]; // 0=Sun..6=Sat, 1=workday 0=off
};

#define MAX_SCHEDULES 16
Schedule schedules[MAX_SCHEDULES];
int      scheduleCount = 0;

bool loadSchedules() {
  String raw = lfsRead(CFG_PATH_SCHEDULES);
  if (raw.length() == 0) { logEvent("STOR","No schedules file"); return false; }
  JsonDocument doc;
  if (deserializeJson(doc, raw) != DeserializationError::Ok) { logEvent("STOR","schedules.json parse error"); return false; }
  JsonArray arr = doc["schedules"].as<JsonArray>();
  scheduleCount = 0;
  for (JsonObject s : arr) {
    if (scheduleCount >= MAX_SCHEDULES) break;
    Schedule& sc = schedules[scheduleCount++];
    strncpy(sc.scheduleId, s["scheduleId"]|"", 15);
    strncpy(sc.name,       s["name"]       |"", 31);
    sc.startHour = s["startHour"] | 8;
    sc.startMin  = s["startMin"]  | 0;
    sc.endHour   = s["endHour"]   | 17;
    sc.endMin    = s["endMin"]    | 0;
    JsonArray wd = s["workDays"].as<JsonArray>();
    for (int i = 0; i < 7 && i < (int)wd.size(); i++) sc.workDays[i] = wd[i] | 0;
  }
  return true;
}

bool saveSchedules() {
  JsonDocument doc;
  JsonArray arr = doc["schedules"].to<JsonArray>();
  for (int i = 0; i < scheduleCount; i++) {
    JsonObject s = arr.add<JsonObject>();
    s["scheduleId"] = schedules[i].scheduleId;
    s["name"]       = schedules[i].name;
    s["startHour"]  = schedules[i].startHour;
    s["startMin"]   = schedules[i].startMin;
    s["endHour"]    = schedules[i].endHour;
    s["endMin"]     = schedules[i].endMin;
    JsonArray wd = s["workDays"].to<JsonArray>();
    for (int d = 0; d < 7; d++) wd.add(schedules[i].workDays[d]);
  }
  String out; serializeJson(doc, out);
  return lfsWrite(CFG_PATH_SCHEDULES, out);
}

Schedule* findSchedule(const char* scheduleId) {
  for (int i = 0; i < scheduleCount; i++)
    if (strcmp(schedules[i].scheduleId, scheduleId) == 0) return &schedules[i];
  return nullptr;
}

// =============================================================
//  FINGERPRINT SLOT MAP
// =============================================================
struct FpEntry {
  uint8_t slot;
  char    userId[36];
  char    terminalId[16];
};

#define MAX_FP_ENTRIES 127
FpEntry  fpMap[MAX_FP_ENTRIES];
int      fpMapCount = 0;

bool loadFpMap() {
  String raw = lfsRead(CFG_PATH_FP_MAP);
  if (raw.length() == 0) return true; // empty is fine on first boot
  JsonDocument doc;
  if (deserializeJson(doc, raw) != DeserializationError::Ok) { logEvent("STOR","fp_map parse error"); return false; }
  JsonArray arr = doc["map"].as<JsonArray>();
  fpMapCount = 0;
  for (JsonObject e : arr) {
    if (fpMapCount >= MAX_FP_ENTRIES) break;
    FpEntry& fp = fpMap[fpMapCount++];
    fp.slot = e["slot"] | 0;
    strncpy(fp.userId,     e["userId"]     |"", 35);
    strncpy(fp.terminalId, e["terminalId"] |"", 15);
  }
  return true;
}

bool saveFpMap() {
  JsonDocument doc;
  JsonArray arr = doc["map"].to<JsonArray>();
  for (int i = 0; i < fpMapCount; i++) {
    JsonObject e = arr.add<JsonObject>();
    e["slot"]       = fpMap[i].slot;
    e["userId"]     = fpMap[i].userId;
    e["terminalId"] = fpMap[i].terminalId;
  }
  String out; serializeJson(doc, out);
  return lfsWrite(CFG_PATH_FP_MAP, out);
}

String fpGetUserId(uint8_t slot, const char* terminalId) {
  for (int i = 0; i < fpMapCount; i++)
    if (fpMap[i].slot == slot && strcmp(fpMap[i].terminalId, terminalId) == 0)
      return String(fpMap[i].userId);
  return "";
}

bool fpSetSlot(uint8_t slot, const char* userId, const char* terminalId) {
  for (int i = 0; i < fpMapCount; i++) {
    if (fpMap[i].slot == slot && strcmp(fpMap[i].terminalId, terminalId) == 0) {
      strncpy(fpMap[i].userId, userId, 35);
      return saveFpMap();
    }
  }
  if (fpMapCount >= MAX_FP_ENTRIES) return false;
  fpMap[fpMapCount].slot = slot;
  strncpy(fpMap[fpMapCount].userId,     userId,     35);
  strncpy(fpMap[fpMapCount].terminalId, terminalId, 15);
  fpMapCount++;
  return saveFpMap();
}

bool fpRemoveSlot(uint8_t slot, const char* terminalId) {
  for (int i = 0; i < fpMapCount; i++) {
    if (fpMap[i].slot == slot && strcmp(fpMap[i].terminalId, terminalId) == 0) {
      fpMap[i] = fpMap[--fpMapCount];
      return saveFpMap();
    }
  }
  return false;
}

// =============================================================
//  ATTENDANCE LOG (SD — append only, monthly CSV)
// =============================================================
struct AttendanceRecord {
  char   userId[36];
  char   name[48];
  char   terminalId[16];
  char   method[16];     // "nfc" or "fingerprint"
  char   timestamp[20];
  char   type[8];        // "IN" or "OUT"
  bool   isLate;
  int    lateMinutes;
};

// Returns path like /logs/attendance_2025-06.csv
static String _attendancePath() {
  return String(CFG_SD_LOGS_DIR) + "/attendance_" + _monthTag() + ".csv";
}

// Ensure SD directories and CSV header exist
void sdEnsureDirs() {
  if (!sdAvailable) return;
  if (!SD.exists(CFG_SD_LOGS_DIR))   SD.mkdir(CFG_SD_LOGS_DIR);
  if (!SD.exists(CFG_SD_BACKUP_DIR)) SD.mkdir(CFG_SD_BACKUP_DIR);
  String ap = _attendancePath();
  if (!SD.exists(ap.c_str())) {
    File f = SD.open(ap.c_str(), FILE_WRITE);
    if (f) { f.println("timestamp,userId,name,terminalId,method,type,isLate,lateMinutes"); f.close(); }
  }
  String pp = String(CFG_SD_LOGS_DIR) + "/payroll_" + _monthTag() + ".csv";
  if (!SD.exists(pp.c_str())) {
    File f = SD.open(pp.c_str(), FILE_WRITE);
    if (f) { f.println("userId,name,period,totalHours,overtimeHours,lateDays,lateMinutes,grossPay,deductions,netPay"); f.close(); }
  }
}

bool sdLogAttendance(const AttendanceRecord& rec) {
  if (!sdAvailable) return false;
  String path = _attendancePath();
  File f = SD.open(path.c_str(), FILE_APPEND);
  if (!f) { logEvent("SD","Attendance open failed"); return false; }
  char line[200];
  snprintf(line, sizeof(line), "%s,%s,%s,%s,%s,%s,%d,%d",
    rec.timestamp, rec.userId, rec.name, rec.terminalId,
    rec.method, rec.type, rec.isLate ? 1 : 0, rec.lateMinutes);
  f.println(line); f.close();
  return true;
}

// =============================================================
//  IN/OUT STATE TRACKING (RAM — last known state per employee)
// =============================================================
struct ClockState {
  char   userId[36];
  bool   isClockedIn;
  char   lastTimestamp[20];
  int    todayMinutes;    // total worked minutes today
};

#define MAX_CLOCK_STATES 64
ClockState clockStates[MAX_CLOCK_STATES];
int        clockStateCount = 0;

ClockState* getClockState(const char* userId) {
  for (int i = 0; i < clockStateCount; i++)
    if (strcmp(clockStates[i].userId, userId) == 0) return &clockStates[i];
  return nullptr;
}

ClockState* getOrCreateClockState(const char* userId) {
  ClockState* s = getClockState(userId);
  if (s) return s;
  if (clockStateCount >= MAX_CLOCK_STATES) return nullptr;
  ClockState& ns = clockStates[clockStateCount++];
  memset(&ns, 0, sizeof(ns));
  strncpy(ns.userId, userId, 35);
  ns.isClockedIn = false;
  return &ns;
}

// =============================================================
//  SEED DEFAULT DATA (first boot)
// =============================================================
void seedDefaultData() {
  // Default schedule: Mon-Fri 8am-5pm
  if (!LittleFS.exists(CFG_PATH_SCHEDULES)) {
    String sc = R"({"schedules":[{"scheduleId":"SCH001","name":"Regular","startHour":8,"startMin":0,"endHour":17,"endMin":0,"workDays":[0,1,1,1,1,1,0]}]})";
    lfsWrite(CFG_PATH_SCHEDULES, sc);
  }
  // Default payroll rules
  if (!LittleFS.exists(CFG_PATH_PAYROLL_RULES)) {
    String pr = R"({"overtimeMultiplier":1.25,"lateDeductionPerMin":2.0,"gracePeriodMin":5,"sssRate":0.045,"philhealthRate":0.02,"pagibigRate":0.02})";
    lfsWrite(CFG_PATH_PAYROLL_RULES, pr);
  }
  // Empty employees and fp_map if missing
  if (!LittleFS.exists(CFG_PATH_EMPLOYEES)) lfsWrite(CFG_PATH_EMPLOYEES, R"({"employees":[]})");
  if (!LittleFS.exists(CFG_PATH_FP_MAP))    lfsWrite(CFG_PATH_FP_MAP,    R"({"map":[]})");
  logEvent("STOR","Default data seeded");
}
