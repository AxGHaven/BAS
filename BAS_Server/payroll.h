#pragma once
#include <ArduinoJson.h>
#include "config.h"
#include "storage.h"

// =============================================================
//  PAYROLL.H — Salary computation, late detection, deductions
// =============================================================

// =============================================================
//  PAYROLL RULES (loaded from LittleFS)
// =============================================================
struct PayrollRules {
  float overtimeMultiplier;
  float lateDeductionPerMin;
  int   gracePeriodMin;
  float sssRate;
  float philhealthRate;
  float pagibigRate;
};

PayrollRules payrollRules = {
  CFG_OVERTIME_MULTIPLIER,
  CFG_LATE_DEDUCTION_PER_MIN,
  CFG_GRACE_PERIOD_MIN,
  0.045f,  // SSS default
  0.02f,   // PhilHealth default
  0.02f    // Pag-IBIG default
};

bool loadPayrollRules() {
  String raw = lfsRead(CFG_PATH_PAYROLL_RULES);
  if (raw.length() == 0) return false;
  JsonDocument doc;
  if (deserializeJson(doc, raw) != DeserializationError::Ok) return false;
  payrollRules.overtimeMultiplier  = doc["overtimeMultiplier"]  | CFG_OVERTIME_MULTIPLIER;
  payrollRules.lateDeductionPerMin = doc["lateDeductionPerMin"] | CFG_LATE_DEDUCTION_PER_MIN;
  payrollRules.gracePeriodMin      = doc["gracePeriodMin"]      | CFG_GRACE_PERIOD_MIN;
  payrollRules.sssRate             = doc["sssRate"]             | 0.045f;
  payrollRules.philhealthRate      = doc["philhealthRate"]      | 0.02f;
  payrollRules.pagibigRate         = doc["pagibigRate"]         | 0.02f;
  return true;
}

// =============================================================
//  LATE DETECTION
// =============================================================
struct LateResult {
  bool isLate;
  int  lateMinutes;      // 0 if not late
  bool isWorkday;
  char shiftStr[24];     // "08:00 AM - 05:00 PM"
};

// Format hour/min to "HH:MM AM/PM"
static void _fmtTime(int h, int m, char* out, int len) {
  int h12 = (h == 0) ? 12 : (h > 12 ? h - 12 : h);
  snprintf(out, len, "%02d:%02d %s", h12, m, h >= 12 ? "PM" : "AM");
}

LateResult checkLate(const char* userId, const DateTime& now) {
  LateResult result = {false, 0, false, ""};

  Employee* emp = findEmployee(userId);
  if (!emp) return result;

  Schedule* sc = findSchedule(emp->scheduleId);
  if (!sc) return result;

  // Check if today is a workday (0=Sun, 1=Mon .. 6=Sat)
  int dow = now.dayOfTheWeek(); // RTClib: 0=Sun
  if (!sc->workDays[dow]) { result.isWorkday = false; return result; }
  result.isWorkday = true;

  // Build shift string
  char startBuf[12], endBuf[12];
  _fmtTime(sc->startHour, sc->startMin, startBuf, sizeof(startBuf));
  _fmtTime(sc->endHour,   sc->endMin,   endBuf,   sizeof(endBuf));
  snprintf(result.shiftStr, sizeof(result.shiftStr), "%s - %s", startBuf, endBuf);

  // Compare current time vs schedule start + grace period
  int nowTotalMin  = now.hour()      * 60 + now.minute();
  int startTotalMin = sc->startHour  * 60 + sc->startMin;
  int graceMin     = startTotalMin + payrollRules.gracePeriodMin;

  if (nowTotalMin > graceMin) {
    result.isLate      = true;
    result.lateMinutes = nowTotalMin - startTotalMin;
  }

  return result;
}

// =============================================================
//  WORKED HOURS COMPUTATION
// =============================================================
struct WorkedResult {
  float regularHours;
  float overtimeHours;
  float totalHours;
};

// Parse "YYYY-MM-DD HH:MM:SS" timestamp to total minutes since midnight
static int _tsToMinutes(const char* ts) {
  // ts format: "YYYY-MM-DD HH:MM:SS"
  int h = 0, m = 0;
  if (strlen(ts) >= 16) { h = atoi(ts + 11); m = atoi(ts + 14); }
  return h * 60 + m;
}

WorkedResult computeWorkedHours(const char* userId,
                                 const char* timeInTs,
                                 const char* timeOutTs) {
  WorkedResult result = {0, 0, 0};
  Employee* emp = findEmployee(userId);
  if (!emp) return result;

  Schedule* sc = findSchedule(emp->scheduleId);
  if (!sc) return result;

  int inMin  = _tsToMinutes(timeInTs);
  int outMin = _tsToMinutes(timeOutTs);
  if (outMin <= inMin) return result;

  int workedMin    = outMin - inMin;
  int scheduledMin = (sc->endHour * 60 + sc->endMin) - (sc->startHour * 60 + sc->startMin);

  result.totalHours    = workedMin / 60.0f;
  result.regularHours  = min((float)workedMin, (float)scheduledMin) / 60.0f;
  result.overtimeHours = max(0.0f, (workedMin - scheduledMin) / 60.0f);

  return result;
}

// =============================================================
//  PAYROLL COMPUTATION (per employee, per period)
// =============================================================
struct PayrollResult {
  char  userId[36];
  char  name[48];
  char  period[16];       // "YYYY-MM"
  float totalHours;
  float overtimeHours;
  int   lateDays;
  int   totalLateMinutes;
  float grossPay;
  float sssDeduction;
  float philhealthDeduction;
  float pagibigDeduction;
  float lateDeduction;
  float totalDeductions;
  float netPay;
};

// Compute payroll for one employee for the current month.
// Reads attendance CSV and sums up worked hours, late minutes, etc.
PayrollResult computePayroll(const char* userId) {
  PayrollResult result;
  memset(&result, 0, sizeof(result));

  Employee* emp = findEmployee(userId);
  if (!emp) return result;

  strncpy(result.userId, emp->userId, 35);
  strncpy(result.name,   emp->name,   47);
  strncpy(result.period, _monthTag().c_str(), 15);

  // Read this month's attendance CSV
  String path = String(CFG_SD_LOGS_DIR) + "/attendance_" + _monthTag() + ".csv";
  if (!sdAvailable || !SD.exists(path.c_str())) {
    // No records yet — compute from daily rate × working days only
    result.grossPay = emp->dailyRate * 22; // assume 22 working days
  } else {
    File f = SD.open(path.c_str(), FILE_READ);
    if (!f) { result.grossPay = 0; }
    else {
      // Skip header
      f.readStringUntil('\n');

      // Track per-day: last IN timestamp per employee
      struct DayEntry { char date[12]; char timeIn[20]; bool hasIn; };
      DayEntry days[31]; int dayCount = 0;
      memset(days, 0, sizeof(days));

      while (f.available()) {
        String line = f.readStringUntil('\n'); line.trim();
        if (line.length() < 10) continue;

        // CSV: timestamp,userId,name,terminalId,method,type,isLate,lateMinutes
        int c[8]; int ci = 0; c[0] = -1;
        for (int i = 0; i < (int)line.length() && ci < 7; i++)
          if (line[i] == ',') c[++ci] = i;

        if (ci < 7) continue;
        String rowUserId = line.substring(c[1]+1, c[2]);
        if (rowUserId != String(userId)) continue;

        String ts      = line.substring(0, c[1]);
        String type    = line.substring(c[5]+1, c[6]);
        bool   isLate  = line.substring(c[6]+1, c[7]).toInt() == 1;
        int    lateMin = line.substring(c[7]+1).toInt();
        String date    = ts.substring(0, 10);

        if (isLate) {
          result.lateDays++;
          result.totalLateMinutes += lateMin;
        }

        if (type == "IN") {
          // Find or create day entry
          bool found = false;
          for (int d = 0; d < dayCount; d++) {
            if (strcmp(days[d].date, date.c_str()) == 0) {
              strncpy(days[d].timeIn, ts.c_str(), 19);
              days[d].hasIn = true; found = true; break;
            }
          }
          if (!found && dayCount < 31) {
            strncpy(days[dayCount].date,   date.c_str(), 11);
            strncpy(days[dayCount].timeIn, ts.c_str(),   19);
            days[dayCount].hasIn = true;
            dayCount++;
          }
        } else if (type == "OUT") {
          for (int d = 0; d < dayCount; d++) {
            if (strcmp(days[d].date, date.c_str()) == 0 && days[d].hasIn) {
              WorkedResult wr = computeWorkedHours(userId, days[d].timeIn, ts.c_str());
              result.totalHours    += wr.totalHours;
              result.overtimeHours += wr.overtimeHours;
              break;
            }
          }
        }
      }
      f.close();

      // Gross = daily rate × days worked + overtime
      float hourlyRate    = emp->dailyRate / 8.0f;
      float regularPay    = (result.totalHours - result.overtimeHours) * hourlyRate;
      float overtimePay   = result.overtimeHours * hourlyRate * payrollRules.overtimeMultiplier;
      result.grossPay     = regularPay + overtimePay;
    }
  }

  // Deductions
  result.lateDeduction        = result.totalLateMinutes * payrollRules.lateDeductionPerMin;
  result.sssDeduction         = result.grossPay * payrollRules.sssRate;
  result.philhealthDeduction  = result.grossPay * payrollRules.philhealthRate;
  result.pagibigDeduction     = result.grossPay * payrollRules.pagibigRate;
  result.totalDeductions      = result.lateDeduction + result.sssDeduction
                              + result.philhealthDeduction + result.pagibigDeduction;
  result.netPay               = max(0.0f, result.grossPay - result.totalDeductions);

  return result;
}

// Save payroll result to SD CSV
bool sdLogPayroll(const PayrollResult& pr) {
  if (!sdAvailable) return false;
  String path = String(CFG_SD_LOGS_DIR) + "/payroll_" + _monthTag() + ".csv";
  File f = SD.open(path.c_str(), FILE_APPEND);
  if (!f) return false;
  char line[256];
  snprintf(line, sizeof(line),
    "%s,%s,%s,%.2f,%.2f,%d,%d,%.2f,%.2f,%.2f",
    pr.userId, pr.name, pr.period,
    pr.totalHours, pr.overtimeHours,
    pr.lateDays, pr.totalLateMinutes,
    pr.grossPay, pr.totalDeductions, pr.netPay);
  f.println(line); f.close();
  return true;
}
