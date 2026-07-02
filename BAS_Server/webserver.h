#pragma once
#include <ESPAsyncWebServer.h>
#include <ArduinoJson.h>
#include <LittleFS.h>
#include <SD.h>
#include "config.h"
#include "storage.h"
#include "payroll.h"
#include "espnow_handler.h"

// =============================================================
//  WEBSERVER.H — AsyncWebServer routes for BAS admin dashboard
//  All routes are JSON REST APIs consumed by index.html (LittleFS)
//  Base URL: http://192.168.4.1
// =============================================================

AsyncWebServer server(CFG_WEB_PORT);

// =============================================================
//  AUTH MIDDLEWARE
// =============================================================
static bool _isAuthorized(AsyncWebServerRequest* req) {
  if (!req->authenticate(CFG_ADMIN_USER, CFG_ADMIN_PASS)) {
    req->requestAuthentication();
    return false;
  }
  return true;
}

// =============================================================
//  CORS + JSON HELPERS
// =============================================================
static AsyncWebServerResponse* _jsonResponse(AsyncWebServerRequest* req,
                                              const String& json,
                                              int code = 200) {
  AsyncWebServerResponse* res = req->beginResponse(code, "application/json", json);
  res->addHeader("Access-Control-Allow-Origin", "*");
  return res;
}

static void _ok(AsyncWebServerRequest* req, const String& msg = "OK") {
  req->send(_jsonResponse(req, "{\"status\":\"ok\",\"msg\":\"" + msg + "\"}"));
}

static void _err(AsyncWebServerRequest* req, const String& msg, int code = 400) {
  req->send(_jsonResponse(req,
    "{\"status\":\"error\",\"msg\":\"" + msg + "\"}", code));
}

// =============================================================
//  ROUTE SETUP
// =============================================================
void initWebServer() {

  // ── Explicit root handler ───────────────────────────────────
  server.on("/", HTTP_GET, [](AsyncWebServerRequest* req) {
    if (LittleFS.exists("/index.html")) {
      req->send(LittleFS, "/index.html", "text/html");
    } else {
      req->send(200, "text/plain", "BAS Server OK - Upload index.html to LittleFS");
    }
  });

  // ── OPTIONS preflight (CORS) ────────────────────────────────
  server.onNotFound([](AsyncWebServerRequest* req) {
    if (req->method() == HTTP_OPTIONS) {
      AsyncWebServerResponse* res = req->beginResponse(200);
      res->addHeader("Access-Control-Allow-Origin",  "*");
      res->addHeader("Access-Control-Allow-Methods", "GET,POST,PUT,DELETE,OPTIONS");
      res->addHeader("Access-Control-Allow-Headers", "Content-Type,Authorization");
      req->send(res);
    } else {
      req->send(404, "application/json", "{\"status\":\"error\",\"msg\":\"Not found\"}");
    }
  });

  // =============================================================
  //  SYSTEM STATUS
  // =============================================================
  server.on("/api/status", HTTP_GET, [](AsyncWebServerRequest* req) {
    if (!_isAuthorized(req)) return;
    JsonDocument doc;
    doc["serverName"]    = CFG_SERVER_NAME;
    doc["fwVersion"]     = CFG_FW_VERSION;
    doc["rtcAvailable"]  = rtcAvailable;
    doc["sdAvailable"]   = sdAvailable;
    doc["timestamp"]     = _storageTimestamp();
    doc["employeeCount"] = employeeCount;
    doc["scheduleCount"] = scheduleCount;
    doc["fpMapCount"]    = fpMapCount;

    // Terminal status
    JsonArray tArr = doc["terminals"].to<JsonArray>();
    for (int i = 0; i < CFG_TERMINAL_COUNT; i++) {
      JsonObject t = tArr.add<JsonObject>();
      t["terminalId"]   = terminals[i].terminalId;
      t["online"]       = terminals[i].online;
      t["fpOk"]         = terminals[i].fpOk;
      t["nfcOk"]        = terminals[i].nfcOk;
      t["sdOk"]         = terminals[i].sdOk;
      t["pendingCount"] = terminals[i].pendingCount;
      t["lastSeenMs"]   = terminals[i].lastSeen > 0 ?
                          (millis() - terminals[i].lastSeen) : -1;
    }

    // Free heap
    doc["freeHeap"] = ESP.getFreeHeap();

    String out; serializeJson(doc, out);
    req->send(_jsonResponse(req, out));
  });

  // =============================================================
  //  EMPLOYEES
  // =============================================================

  // GET /api/employees — list all
  server.on("/api/employees", HTTP_GET, [](AsyncWebServerRequest* req) {
    if (!_isAuthorized(req)) return;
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
      // Clock state
      ClockState* cs = getClockState(employees[i].userId);
      e["isClockedIn"]     = cs ? cs->isClockedIn   : false;
      e["lastTimestamp"]   = cs ? cs->lastTimestamp  : "";
    }
    String out; serializeJson(doc, out);
    req->send(_jsonResponse(req, out));
  });

  // POST /api/employees — add new employee
  server.on("/api/employees", HTTP_POST, [](AsyncWebServerRequest* req) {},
  nullptr, [](AsyncWebServerRequest* req, uint8_t* data, size_t len, size_t index, size_t total) {
    if (!_isAuthorized(req)) return;
    JsonDocument doc;
    if (deserializeJson(doc, data, len) != DeserializationError::Ok) { _err(req,"Invalid JSON"); return; }
    if (employeeCount >= MAX_EMPLOYEES) { _err(req,"Employee limit reached"); return; }

    Employee& emp = employees[employeeCount++];
    // Generate userId if not provided
    String uid = doc["userId"] | "";
    if (uid.length() == 0) {
      uid = "EMP" + String(millis() % 100000);
    }
    strncpy(emp.userId,     uid.c_str(),                         35);
    strncpy(emp.name,       doc["name"]       | "Unknown",       47);
    strncpy(emp.position,   doc["position"]   | "Staff",         31);
    strncpy(emp.scheduleId, doc["scheduleId"] | "SCH001",        15);
    emp.dailyRate = doc["dailyRate"] | CFG_DEFAULT_DAILY_RATE;
    emp.active    = true;

    if (!saveEmployees()) { _err(req,"Save failed"); employeeCount--; return; }
    logEvent("EMP", ("Added: " + String(emp.name)).c_str());
    _ok(req, "Employee added: " + String(emp.userId));
  });

  // PUT /api/employees/:id — update employee
  server.on("^\\/api\\/employees\\/(.+)$", HTTP_PUT, [](AsyncWebServerRequest* req) {},
  nullptr, [](AsyncWebServerRequest* req, uint8_t* data, size_t len, size_t index, size_t total) {
    if (!_isAuthorized(req)) return;
    String userId = req->pathArg(0);
    Employee* emp = findEmployee(userId.c_str());
    if (!emp) { _err(req, "Employee not found", 404); return; }

    JsonDocument doc;
    if (deserializeJson(doc, data, len) != DeserializationError::Ok) { _err(req,"Invalid JSON"); return; }

    if (doc.containsKey("name"))       strncpy(emp->name,       doc["name"],       47);
    if (doc.containsKey("position"))   strncpy(emp->position,   doc["position"],   31);
    if (doc.containsKey("scheduleId")) strncpy(emp->scheduleId, doc["scheduleId"], 15);
    if (doc.containsKey("dailyRate"))  emp->dailyRate = doc["dailyRate"];
    if (doc.containsKey("active"))     emp->active    = doc["active"];

    if (!saveEmployees()) { _err(req,"Save failed"); return; }
    logEvent("EMP", ("Updated: " + userId).c_str());
    _ok(req, "Updated");
  });

  // DELETE /api/employees/:id — deactivate (soft delete)
  server.on("^\\/api\\/employees\\/(.+)$", HTTP_DELETE, [](AsyncWebServerRequest* req) {
    if (!_isAuthorized(req)) return;
    String userId = req->pathArg(0);
    Employee* emp = findEmployee(userId.c_str());
    if (!emp) { _err(req,"Not found",404); return; }
    emp->active = false;
    if (!saveEmployees()) { _err(req,"Save failed"); return; }
    logEvent("EMP", ("Deactivated: " + userId).c_str());
    _ok(req, "Deactivated");
  });

  // =============================================================
  //  SCHEDULES
  // =============================================================
  server.on("/api/schedules", HTTP_GET, [](AsyncWebServerRequest* req) {
    if (!_isAuthorized(req)) return;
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
    req->send(_jsonResponse(req, out));
  });

  server.on("/api/schedules", HTTP_POST, [](AsyncWebServerRequest* req) {},
  nullptr, [](AsyncWebServerRequest* req, uint8_t* data, size_t len, size_t index, size_t total) {
    if (!_isAuthorized(req)) return;
    if (scheduleCount >= MAX_SCHEDULES) { _err(req,"Schedule limit reached"); return; }
    JsonDocument doc;
    if (deserializeJson(doc, data, len) != DeserializationError::Ok) { _err(req,"Invalid JSON"); return; }

    Schedule& sc = schedules[scheduleCount++];
    char sidFallback[8]; snprintf(sidFallback, sizeof(sidFallback), "SCH%03d", scheduleCount);
    const char* sidRaw = doc["scheduleId"] | sidFallback;
    strncpy(sc.scheduleId, sidRaw, 15);
    strncpy(sc.name,       doc["name"] | "Shift",  31);
    sc.startHour = doc["startHour"] | 8;
    sc.startMin  = doc["startMin"]  | 0;
    sc.endHour   = doc["endHour"]   | 17;
    sc.endMin    = doc["endMin"]    | 0;
    JsonArray wd = doc["workDays"].as<JsonArray>();
    for (int d = 0; d < 7 && d < (int)wd.size(); d++) sc.workDays[d] = wd[d] | 0;

    if (!saveSchedules()) { _err(req,"Save failed"); scheduleCount--; return; }
    _ok(req, "Schedule added");
  });

  // =============================================================
  //  ATTENDANCE LOGS
  // =============================================================

  // GET /api/attendance?month=2025-06 — returns CSV rows as JSON
  server.on("/api/attendance", HTTP_GET, [](AsyncWebServerRequest* req) {
    if (!_isAuthorized(req)) return;
    String month = req->hasParam("month") ?
                   req->getParam("month")->value() : _monthTag();
    String path = String(CFG_SD_LOGS_DIR) + "/attendance_" + month + ".csv";

    if (!sdAvailable || !SD.exists(path.c_str())) {
      req->send(_jsonResponse(req, "{\"records\":[]}"));
      return;
    }

    File f = SD.open(path.c_str(), FILE_READ);
    if (!f) { _err(req,"Cannot open log"); return; }

    JsonDocument doc;
    JsonArray arr = doc["records"].to<JsonArray>();
    f.readStringUntil('\n'); // skip header
    while (f.available()) {
      String line = f.readStringUntil('\n'); line.trim();
      if (line.length() < 5) continue;
      // timestamp,userId,name,terminalId,method,type,isLate,lateMinutes
      JsonArray row = arr.add<JsonArray>();
      int last = 0;
      for (int i = 0; i <= (int)line.length(); i++) {
        if (i == (int)line.length() || line[i] == ',') {
          row.add(line.substring(last, i));
          last = i + 1;
        }
      }
    }
    f.close();
    String out; serializeJson(doc, out);
    req->send(_jsonResponse(req, out));
  });

  // POST /api/attendance/correct — manual override
  server.on("/api/attendance/correct", HTTP_POST, [](AsyncWebServerRequest* req) {},
  nullptr, [](AsyncWebServerRequest* req, uint8_t* data, size_t len, size_t index, size_t total) {
    if (!_isAuthorized(req)) return;
    JsonDocument doc;
    if (deserializeJson(doc, data, len) != DeserializationError::Ok) { _err(req,"Invalid JSON"); return; }

    AttendanceRecord rec;
    memset(&rec, 0, sizeof(rec));
    strncpy(rec.userId,     doc["userId"]     | "", 35);
    strncpy(rec.name,       doc["name"]       | "", 47);
    strncpy(rec.terminalId, "MANUAL",              15);
    strncpy(rec.method,     "manual",              15);
    strncpy(rec.timestamp,  doc["timestamp"]  | "", 19);
    strncpy(rec.type,       doc["type"]       | "IN", 7);
    rec.isLate      = false;
    rec.lateMinutes = 0;

    if (!sdLogAttendance(rec)) { _err(req,"Log failed"); return; }
    logEvent("MANUAL", ("Override: " + String(rec.userId)).c_str());
    _ok(req, "Record added");
  });

  // =============================================================
  //  PAYROLL
  // =============================================================

  // GET /api/payroll/:userId — compute payroll for one employee
  server.on("^\\/api\\/payroll\\/(.+)$", HTTP_GET, [](AsyncWebServerRequest* req) {
    if (!_isAuthorized(req)) return;
    String userId = req->pathArg(0);
    PayrollResult pr = computePayroll(userId.c_str());

    JsonDocument doc;
    doc["userId"]               = pr.userId;
    doc["name"]                 = pr.name;
    doc["period"]               = pr.period;
    doc["totalHours"]           = pr.totalHours;
    doc["overtimeHours"]        = pr.overtimeHours;
    doc["lateDays"]             = pr.lateDays;
    doc["totalLateMinutes"]     = pr.totalLateMinutes;
    doc["grossPay"]             = pr.grossPay;
    doc["sssDeduction"]         = pr.sssDeduction;
    doc["philhealthDeduction"]  = pr.philhealthDeduction;
    doc["pagibigDeduction"]     = pr.pagibigDeduction;
    doc["lateDeduction"]        = pr.lateDeduction;
    doc["totalDeductions"]      = pr.totalDeductions;
    doc["netPay"]               = pr.netPay;

    String out; serializeJson(doc, out);
    req->send(_jsonResponse(req, out));
  });

  // GET /api/payroll — compute all employees
  server.on("/api/payroll", HTTP_GET, [](AsyncWebServerRequest* req) {
    if (!_isAuthorized(req)) return;
    JsonDocument doc;
    JsonArray arr = doc["payroll"].to<JsonArray>();
    for (int i = 0; i < employeeCount; i++) {
      if (!employees[i].active) continue;
      PayrollResult pr = computePayroll(employees[i].userId);
      JsonObject obj = arr.add<JsonObject>();
      obj["userId"]           = pr.userId;
      obj["name"]             = pr.name;
      obj["grossPay"]         = pr.grossPay;
      obj["totalDeductions"]  = pr.totalDeductions;
      obj["netPay"]           = pr.netPay;
      obj["lateDays"]         = pr.lateDays;
    }
    String out; serializeJson(doc, out);
    req->send(_jsonResponse(req, out));
  });

  // POST /api/payroll/export — write payroll CSV to SD
  server.on("/api/payroll/export", HTTP_POST, [](AsyncWebServerRequest* req) {
    if (!_isAuthorized(req)) return;
    int exported = 0;
    for (int i = 0; i < employeeCount; i++) {
      if (!employees[i].active) continue;
      PayrollResult pr = computePayroll(employees[i].userId);
      sdLogPayroll(pr);
      exported++;
    }
    _ok(req, "Exported " + String(exported) + " records");
  });

  // =============================================================
  //  FINGERPRINT ENROLLMENT
  // =============================================================

  // POST /api/enroll — trigger enrollment on terminal
  server.on("/api/enroll", HTTP_POST, [](AsyncWebServerRequest* req) {},
  nullptr, [](AsyncWebServerRequest* req, uint8_t* data, size_t len, size_t index, size_t total) {
    if (!_isAuthorized(req)) return;
    JsonDocument doc;
    if (deserializeJson(doc, data, len) != DeserializationError::Ok) { _err(req,"Invalid JSON"); return; }

    String userId     = doc["userId"]     | "";
    String terminalId = doc["terminalId"] | "";
    if (userId.length() == 0 || terminalId.length() == 0) { _err(req,"userId and terminalId required"); return; }

    Employee* emp = findEmployee(userId.c_str());
    if (!emp) { _err(req,"Employee not found",404); return; }

    if (!sendEnrollCommand(terminalId.c_str(), userId.c_str(), emp->name)) {
      _err(req,"Terminal offline or slots full"); return;
    }
    _ok(req, "Enrollment command sent to " + terminalId);
  });

  // GET /api/fpmap — list fingerprint slot map
  server.on("/api/fpmap", HTTP_GET, [](AsyncWebServerRequest* req) {
    if (!_isAuthorized(req)) return;
    JsonDocument doc;
    JsonArray arr = doc["map"].to<JsonArray>();
    for (int i = 0; i < fpMapCount; i++) {
      JsonObject e = arr.add<JsonObject>();
      e["slot"]       = fpMap[i].slot;
      e["userId"]     = fpMap[i].userId;
      e["terminalId"] = fpMap[i].terminalId;
      Employee* emp = findEmployee(fpMap[i].userId);
      e["name"] = emp ? emp->name : "Unknown";
    }
    String out; serializeJson(doc, out);
    req->send(_jsonResponse(req, out));
  });

  // DELETE /api/fpmap/:slot — remove a fingerprint slot
  server.on("^\\/api\\/fpmap\\/(.+)$", HTTP_DELETE, [](AsyncWebServerRequest* req) {
    if (!_isAuthorized(req)) return;
    uint8_t slot = (uint8_t)req->pathArg(0).toInt();
    // Remove from all terminals
    bool removed = false;
    for (int i = 0; i < CFG_TERMINAL_COUNT; i++) {
      if (fpRemoveSlot(slot, terminals[i].terminalId)) removed = true;
    }
    if (!removed) { _err(req,"Slot not found",404); return; }
    _ok(req, "Slot removed");
  });

  // =============================================================
  //  RTC — set time
  // =============================================================
  server.on("/api/time", HTTP_POST, [](AsyncWebServerRequest* req) {},
  nullptr, [](AsyncWebServerRequest* req, uint8_t* data, size_t len, size_t index, size_t total) {
    if (!_isAuthorized(req)) return;
    JsonDocument doc;
    if (deserializeJson(doc, data, len) != DeserializationError::Ok) { _err(req,"Invalid JSON"); return; }
    if (!rtcAvailable) { _err(req,"RTC not available"); return; }
    int y=doc["year"]|2025, mo=doc["month"]|1, d=doc["day"]|1;
    int h=doc["hour"]|0,    mi=doc["minute"]|0, s=doc["second"]|0;
    rtc.adjust(DateTime(y, mo, d, h, mi, s));
    logEvent("RTC","Time set via API");
    _ok(req, "Time updated");
  });

  // GET /api/time — current time
  server.on("/api/time", HTTP_GET, [](AsyncWebServerRequest* req) {
    if (!_isAuthorized(req)) return;
    JsonDocument doc;
    doc["timestamp"]    = _storageTimestamp();
    doc["rtcAvailable"] = rtcAvailable;
    if (rtcAvailable) {
      DateTime n = rtc.now();
      doc["year"]   = n.year();
      doc["month"]  = n.month();
      doc["day"]    = n.day();
      doc["hour"]   = n.hour();
      doc["minute"] = n.minute();
      doc["second"] = n.second();
      doc["temp"]   = rtc.getTemperature();
    }
    String out; serializeJson(doc, out);
    req->send(_jsonResponse(req, out));
  });

  // =============================================================
  //  CSV DOWNLOAD (direct from SD)
  // =============================================================
  server.on("^\\/api\\/download\\/(.+)$", HTTP_GET, [](AsyncWebServerRequest* req) {
    if (!_isAuthorized(req)) return;
    String filename = req->pathArg(0);
    // Only allow CSVs from /logs/
    String path = String(CFG_SD_LOGS_DIR) + "/" + filename;
    if (!filename.endsWith(".csv") || !sdAvailable || !SD.exists(path.c_str())) {
      _err(req,"File not found",404); return;
    }
    AsyncWebServerResponse* res = req->beginResponse(SD, path.c_str(),
                                                      "text/csv", true);
    res->addHeader("Content-Disposition",
                   "attachment; filename=\"" + filename + "\"");
    req->send(res);
  });

  // =============================================================
  //  PAYROLL RULES
  // =============================================================
  server.on("/api/payroll-rules", HTTP_GET, [](AsyncWebServerRequest* req) {
    if (!_isAuthorized(req)) return;
    JsonDocument doc;
    doc["overtimeMultiplier"]  = payrollRules.overtimeMultiplier;
    doc["lateDeductionPerMin"] = payrollRules.lateDeductionPerMin;
    doc["gracePeriodMin"]      = payrollRules.gracePeriodMin;
    doc["sssRate"]             = payrollRules.sssRate;
    doc["philhealthRate"]      = payrollRules.philhealthRate;
    doc["pagibigRate"]         = payrollRules.pagibigRate;
    String out; serializeJson(doc, out);
    req->send(_jsonResponse(req, out));
  });

  server.on("/api/payroll-rules", HTTP_PUT, [](AsyncWebServerRequest* req) {},
  nullptr, [](AsyncWebServerRequest* req, uint8_t* data, size_t len, size_t index, size_t total) {
    if (!_isAuthorized(req)) return;
    JsonDocument doc;
    if (deserializeJson(doc, data, len) != DeserializationError::Ok) { _err(req,"Invalid JSON"); return; }
    if (doc.containsKey("overtimeMultiplier"))  payrollRules.overtimeMultiplier  = doc["overtimeMultiplier"];
    if (doc.containsKey("lateDeductionPerMin")) payrollRules.lateDeductionPerMin = doc["lateDeductionPerMin"];
    if (doc.containsKey("gracePeriodMin"))      payrollRules.gracePeriodMin      = doc["gracePeriodMin"];
    if (doc.containsKey("sssRate"))             payrollRules.sssRate             = doc["sssRate"];
    if (doc.containsKey("philhealthRate"))       payrollRules.philhealthRate      = doc["philhealthRate"];
    if (doc.containsKey("pagibigRate"))          payrollRules.pagibigRate         = doc["pagibigRate"];

    // Persist
    JsonDocument save;
    save["overtimeMultiplier"]  = payrollRules.overtimeMultiplier;
    save["lateDeductionPerMin"] = payrollRules.lateDeductionPerMin;
    save["gracePeriodMin"]      = payrollRules.gracePeriodMin;
    save["sssRate"]             = payrollRules.sssRate;
    save["philhealthRate"]      = payrollRules.philhealthRate;
    save["pagibigRate"]         = payrollRules.pagibigRate;
    String out; serializeJson(save, out);
    lfsWrite(CFG_PATH_PAYROLL_RULES, out);
    _ok(req, "Rules updated");
  });

  // ── Serve all other static files from LittleFS (CSS, JS etc) ─
  server.serveStatic("/", LittleFS, "/");

  server.begin();
  logEvent("WEB","Server started on port 80");
}
