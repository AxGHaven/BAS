#pragma once

// =============================================================
//  BAS — BUSINESS ATTENDANCE SYSTEM
//  Terminal (ESP32-CYD) config
//  Edit all values below before flashing.
// =============================================================

// ── DEVICE IDENTITY ──────────────────────────────────────────
// Unique name for this terminal (shown on display + logs)
#define CFG_TERMINAL_NAME   "MAIN DOOR"

// ── ESP-NOW ──────────────────────────────────────────────────
// MAC address of the ESP32-S3 server.
// Find it by running Serial.println(WiFi.macAddress()) on the S3.
// Format: {0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0xFF}
#define CFG_S3_MAC          {0x82, 0xB5, 0x4E, 0xC3, 0xF5, 0x0C}

// ── ESP-NOW CHANNEL ──────────────────────────────────────────
// Must match the WiFi channel the S3 is running on (1–13).
// If S3 has WiFi AP: check its channel. If STA: check router.
#define CFG_ESPNOW_CHANNEL  1

// ── TIMING ───────────────────────────────────────────────────
// How long to block the same employee from scanning again (ms)
#define CFG_COOLDOWN_MS     30000UL

// How long to wait for ESP-NOW ACK before retrying (ms)
#define CFG_ACK_TIMEOUT_MS  1500UL

// How many times to retry a send before queuing offline
#define CFG_SEND_RETRIES    3

// Heartbeat interval to S3 (ms) — detects connection loss
#define CFG_HEARTBEAT_MS    5000UL

// Enrollment mode timeout (ms) — returns to idle if no scan
#define CFG_ENROLL_TIMEOUT_MS 60000UL

// ── BRANDING ─────────────────────────────────────────────────
#define CFG_MAKER_BRAND     "AxG Haven-Labs"
#define CFG_FW_VERSION      "v1.0-BAS"
