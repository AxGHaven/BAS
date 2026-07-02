#pragma once

// =============================================================
//  BAS — BUSINESS ATTENDANCE SYSTEM
//  Server (ESP32-S3) config
//  Edit all values below before flashing.
// =============================================================

// ── DEVICE IDENTITY ──────────────────────────────────────────
#define CFG_SERVER_NAME     "BAS-Server"
#define CFG_FW_VERSION      "v1.0-BAS"
#define CFG_MAKER_BRAND     "AxG Haven-Labs"

// ── WIFI ACCESS POINT ────────────────────────────────────────
// Employees/admin connect to this network to access dashboard.
#define CFG_AP_SSID         "BAS-Attendance"
#define CFG_AP_PASS         "bas12345"      // min 8 chars, leave "" for open
#define CFG_AP_CHANNEL      1               // must match CFG_ESPNOW_CHANNEL
#define CFG_AP_IP           "192.168.4.1"   // fixed IP for web dashboard
#define CFG_AP_MAX_CONN     4               // max simultaneous clients

// ── ESP-NOW ──────────────────────────────────────────────────
// Channel must match CFG_AP_CHANNEL above.
#define CFG_ESPNOW_CHANNEL  1

// MAC addresses of registered CYD terminals.
// Add one entry per terminal. Format: {0xAA,0xBB,0xCC,0xDD,0xEE,0xFF}
// Get terminal MAC from Serial monitor when CYD boots.
#define CFG_TERMINAL_MACS { \
     {0x24, 0xDC, 0xC3, 0x44, 0xF4, 0xFC} \
}


#define CFG_TERMINAL_COUNT  1

// ── SD CARD (SPI2) ───────────────────────────────────────────
#define CFG_SD_CS_PIN       10    // SD chip select
#define CFG_SD_MOSI         11    // SPI2 MOSI
#define CFG_SD_MISO         13    // SPI2 MISO
#define CFG_SD_SCK          12    // SPI2 clock

// ── RTC DS3231 (I2C) ─────────────────────────────────────────
#define CFG_RTC_SDA         8     // Default I2C SDA on ESP32-S3
#define CFG_RTC_SCL         9     // Default I2C SCL on ESP32-S3

// ── TIMING ───────────────────────────────────────────────────
// How long to wait for a result before sending RES_TIMEOUT (ms)
#define CFG_RESULT_TIMEOUT_MS   3000UL

// Heartbeat ACK timeout — how long before marking terminal offline (ms)
#define CFG_TERMINAL_TIMEOUT_MS 20000UL

// ── PAYROLL DEFAULTS ─────────────────────────────────────────
// These are defaults — can be overridden per employee in employees.json
#define CFG_DEFAULT_DAILY_RATE      500.0f   // in your currency
#define CFG_OVERTIME_MULTIPLIER     1.25f    // 1.25x for overtime hours
#define CFG_LATE_DEDUCTION_PER_MIN  2.0f     // deduction per minute late
#define CFG_GRACE_PERIOD_MIN        5        // minutes before marking late

// ── STORAGE PATHS (LittleFS) ─────────────────────────────────
#define CFG_PATH_EMPLOYEES      "/employees.json"
#define CFG_PATH_SCHEDULES      "/schedules.json"
#define CFG_PATH_PAYROLL_RULES  "/payroll_rules.json"
#define CFG_PATH_FP_MAP         "/fp_map.json"

// ── STORAGE PATHS (SD) ───────────────────────────────────────
#define CFG_SD_LOGS_DIR         "/logs"
#define CFG_SD_BACKUP_DIR       "/backups"
#define CFG_SD_EVENT_LOG        "/logs/events.log"
#define CFG_SD_MAX_EVENT_BYTES  131072UL   // 128KB before rotation

// ── WEB SERVER ───────────────────────────────────────────────
#define CFG_WEB_PORT        80
#define CFG_ADMIN_USER      "admin"
#define CFG_ADMIN_PASS      "admin123"   // change before deployment!
