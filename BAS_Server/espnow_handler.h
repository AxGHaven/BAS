#pragma once
#include <esp_now.h>
#include <esp_wifi.h>
#include <WiFi.h>
#include <RTClib.h>
#include "config.h"
#include "storage.h"
#include "payroll.h"

// =============================================================
//  ESPNOW_HANDLER.H — Receive packets from CYD, send replies
//  Packet types mirror BAS_Terminal exactly.
// =============================================================

extern RTC_DS3231 rtc;
extern bool       rtcAvailable;

// =============================================================
//  PACKET DEFINITIONS (must match BAS_Terminal exactly)
// =============================================================
#define PKT_ATTENDANCE   0x01
#define PKT_HEARTBEAT    0x02
#define PKT_ENROLL_DONE  0x03
#define PKT_FPMAP_SYNC   0x04   // S3 → CYD: push fp slot map
#define PKT_ACK          0x10
#define PKT_ENROLL_START 0x11
#define PKT_RESULT       0x12

#define RES_PRESENT      0x01
#define RES_LATE         0x02
#define RES_TIMEOUT      0x03
#define RES_DENIED       0x04

#pragma pack(push, 1)

struct PktAttendance {
  uint8_t  type;
  uint8_t  seq;
  char     terminalId[16];
  uint8_t  method;
  char     token[32];
  char     userId[36];
  char     timestamp[20];
};

struct PktHeartbeat {
  uint8_t  type;
  uint8_t  seq;
  char     terminalId[16];
  bool     fpOk;
  bool     nfcOk;
  bool     sdOk;
  uint8_t  pendingCount;
};

struct PktEnrollDone {
  uint8_t  type;
  uint8_t  seq;
  char     terminalId[16];
  char     userId[36];
  uint8_t  fpSlot;
  bool     success;
  char     reason[32];
};

struct PktAck {
  uint8_t  type;
  uint8_t  seq;
};

// S3 → CYD: push one fp slot entry
struct PktFpMapSync {
  uint8_t  type;       // PKT_FPMAP_SYNC
  uint8_t  seq;
  uint8_t  slot;
  char     userId[36];
  uint8_t  total;      // total entries being sent
  uint8_t  index;      // this entry's index (0-based)
};

struct PktEnrollStart {
  uint8_t  type;
  uint8_t  seq;
  char     userId[36];
  char     name[32];
  uint8_t  fpSlot;
};

struct PktResult {
  uint8_t  type;
  uint8_t  seq;
  uint8_t  status;
  char     name[32];
  char     timeStr[10];
  char     shift[24];
  char     message[48];
};

#pragma pack(pop)

// =============================================================
//  TERMINAL REGISTRY
// =============================================================
struct TerminalInfo {
  uint8_t  mac[6];
  char     terminalId[16];
  bool     online;
  bool     fpOk;
  bool     nfcOk;
  bool     sdOk;
  uint8_t  pendingCount;
  unsigned long lastSeen;
  bool     pendingFpSync;   // fp map needs to be pushed
  unsigned long connectedAt; // when it first came online
};

TerminalInfo terminals[CFG_TERMINAL_COUNT];

void initTerminals() {
  uint8_t macs[][6] = CFG_TERMINAL_MACS;
  for (int i = 0; i < CFG_TERMINAL_COUNT; i++) {
    memcpy(terminals[i].mac, macs[i], 6);
    memset(terminals[i].terminalId, 0, 16);
    terminals[i].online        = false;
    terminals[i].fpOk          = false;
    terminals[i].nfcOk         = false;
    terminals[i].sdOk          = false;
    terminals[i].pendingCount  = 0;
    terminals[i].lastSeen      = 0;
    terminals[i].pendingFpSync = false;
    terminals[i].connectedAt   = 0;
  }
}

TerminalInfo* findTerminalByMac(const uint8_t* mac) {
  for (int i = 0; i < CFG_TERMINAL_COUNT; i++)
    if (memcmp(terminals[i].mac, mac, 6) == 0) return &terminals[i];
  return nullptr;
}

// =============================================================
//  SEND HELPERS
// =============================================================
static void _ensurePeer(const uint8_t* mac) {
  if (!esp_now_is_peer_exist(mac)) {
    esp_now_peer_info_t peer;
    memset(&peer, 0, sizeof(peer));
    memcpy(peer.peer_addr, mac, 6);
    peer.channel = 0;      // 0 = use current channel
    peer.encrypt  = false;
    peer.ifidx    = WIFI_IF_AP;  // S3 is in AP mode
    esp_now_add_peer(&peer);
  }
}

static void _sendAck(const uint8_t* mac, uint8_t seq) {
  _ensurePeer(mac);
  PktAck ack = {PKT_ACK, seq};
  esp_now_send(mac, (uint8_t*)&ack, sizeof(ack));
}

static void _sendResult(const uint8_t* mac, uint8_t seq,
                         uint8_t status, const char* name,
                         const char* timeStr, const char* shift,
                         const char* message) {
  _ensurePeer(mac);
  PktResult res;
  memset(&res, 0, sizeof(res));
  res.type   = PKT_RESULT;
  res.seq    = seq;
  res.status = status;
  strncpy(res.name,    name,    31);
  strncpy(res.timeStr, timeStr,  9);
  strncpy(res.shift,   shift,   23);
  strncpy(res.message, message, 47);
  esp_now_send(mac, (uint8_t*)&res, sizeof(res));
}

// =============================================================
//  FORMAT HELPERS
// =============================================================
static void _fmtTimeStr(const DateTime& dt, char* out, int len) {
  int h = dt.hour(), m = dt.minute();
  int h12 = (h == 0) ? 12 : (h > 12 ? h - 12 : h);
  snprintf(out, len, "%02d:%02d %s", h12, m, h >= 12 ? "PM" : "AM");
}

// =============================================================
//  NEXT AVAILABLE FP SLOT
// =============================================================
static uint8_t _nextFpSlot(const char* terminalId) {
  bool used[128] = {false};
  for (int i = 0; i < fpMapCount; i++)
    if (strcmp(fpMap[i].terminalId, terminalId) == 0 && fpMap[i].slot < 128)
      used[fpMap[i].slot] = true;
  for (uint8_t s = 1; s <= 127; s++) if (!used[s]) return s;
  return 0; // full
}

// =============================================================
//  PROCESS ATTENDANCE PACKET
// =============================================================
static void _processAttendance(const uint8_t* mac, const PktAttendance* pkt) {
  // 1. ACK immediately so CYD doesn't timeout
  _sendAck(mac, pkt->seq);

  DateTime now = rtcAvailable ? rtc.now() : DateTime(2025, 1, 1, 0, 0, 0);
  char timeStr[10]; _fmtTimeStr(now, timeStr, sizeof(timeStr));

  // 2. Resolve userId
  // For NFC: userId comes in the packet from CYD (looked up from token)
  // For FP:  userId comes from fp_map on S3 side
  String userId = String(pkt->userId);

  if (userId.length() == 0) {
    // Try NFC token lookup (token = NFC uid or nfc_xxxxx tag)
    // For now: deny unknown NFC until enrolled via dashboard
    _sendResult(mac, pkt->seq, RES_DENIED,
      "Unknown", timeStr, "", "Not registered — contact admin");
    logEvent("ATT","Unknown NFC token");
    return;
  }

  // 3. Find employee
  Employee* emp = findEmployee(userId.c_str());
  if (!emp || !emp->active) {
    _sendResult(mac, pkt->seq, RES_DENIED,
      "Unknown", timeStr, "", emp ? "Account inactive" : "Not found");
    logEvent("ATT","Employee not found");
    return;
  }

  // 4. Toggle IN/OUT state
  ClockState* cs = getOrCreateClockState(userId.c_str());
  if (!cs) {
    _sendResult(mac, pkt->seq, RES_DENIED, emp->name, timeStr, "", "State error");
    return;
  }
  bool clockingIn = !cs->isClockedIn;
  cs->isClockedIn = clockingIn;
  strncpy(cs->lastTimestamp, pkt->timestamp, 19);

  // 5. Late check (only on IN)
  LateResult late = {false, 0, true, ""};
  if (clockingIn) late = checkLate(userId.c_str(), now);

  // 6. Build attendance record
  AttendanceRecord rec;
  memset(&rec, 0, sizeof(rec));
  strncpy(rec.userId,     userId.c_str(),     35);
  strncpy(rec.name,       emp->name,          47);
  strncpy(rec.terminalId, pkt->terminalId,    15);
  strncpy(rec.method,     pkt->method == 0 ? "nfc" : "fingerprint", 15);
  strncpy(rec.timestamp,  pkt->timestamp,     19);
  strncpy(rec.type,       clockingIn ? "IN" : "OUT", 7);
  rec.isLate      = late.isLate;
  rec.lateMinutes = late.lateMinutes;

  // 7. Log to SD
  sdLogAttendance(rec);

  // 8. Send result back to CYD
  uint8_t status = (clockingIn && late.isLate) ? RES_LATE : RES_PRESENT;
  char msg[48] = "";
  if (clockingIn && late.isLate)
    snprintf(msg, sizeof(msg), "%d min late", late.lateMinutes);
  else if (!clockingIn)
    snprintf(msg, sizeof(msg), "Clocked out");

  _sendResult(mac, pkt->seq, status, emp->name, timeStr, late.shiftStr, msg);

  char evbuf[80];
  snprintf(evbuf, sizeof(evbuf), "%s %s %s late=%d",
    emp->name, clockingIn ? "IN" : "OUT", pkt->timestamp, late.isLate ? 1 : 0);
  logEvent("ATT", evbuf);
}

// =============================================================
//  PUSH FP MAP TO TERMINAL
// =============================================================
void pushFpMapToTerminal(const uint8_t* mac, const char* terminalId) {
  // Count entries for this terminal
  int count = 0;
  for (int i = 0; i < fpMapCount; i++)
    if (strcmp(fpMap[i].terminalId, terminalId) == 0) count++;

  if (count == 0) return;

  int idx = 0;
  for (int i = 0; i < fpMapCount; i++) {
    if (strcmp(fpMap[i].terminalId, terminalId) != 0) continue;
    PktFpMapSync pkt;
    memset(&pkt, 0, sizeof(pkt));
    pkt.type  = PKT_FPMAP_SYNC;
    pkt.seq   = random(1, 255);
    pkt.slot  = fpMap[i].slot;
    pkt.total = (uint8_t)count;
    pkt.index = (uint8_t)idx++;
    strncpy(pkt.userId, fpMap[i].userId, 35);
    _ensurePeer(mac);
    esp_now_send(mac, (uint8_t*)&pkt, sizeof(pkt));
    delay(20); // small gap between packets
  }
  Serial.printf("[ESPNOW] Pushed %d fp slots to %s\n", count, terminalId);
}

// =============================================================
//  PROCESS HEARTBEAT
// =============================================================
static void _processHeartbeat(const uint8_t* mac, const PktHeartbeat* pkt) {
  Serial.printf("[ESPNOW] Heartbeat from %02X:%02X:%02X:%02X:%02X:%02X seq=%d\n",
    mac[0],mac[1],mac[2],mac[3],mac[4],mac[5], pkt->seq);
  _sendAck(mac, pkt->seq);
  Serial.printf("[ESPNOW] ACK sent seq=%d\n", pkt->seq);
  TerminalInfo* t = findTerminalByMac(mac);
  bool wasOffline = t ? !t->online : false;
  if (t) {
    t->online       = true;
    t->fpOk         = pkt->fpOk;
    t->nfcOk        = pkt->nfcOk;
    t->sdOk         = pkt->sdOk;
    t->pendingCount = pkt->pendingCount;
    t->lastSeen     = millis();
    strncpy(t->terminalId, pkt->terminalId, 15);
    // Schedule fp map push 15s after first connect (gives CYD time to fully boot)
    if (wasOffline && fpMapCount > 0) {
      t->pendingFpSync = true;
      t->connectedAt   = millis();
    }
  } else {
    Serial.println("[ESPNOW] WARNING: Terminal MAC not in registry!");
  }
}

// =============================================================
//  PROCESS ENROLLMENT DONE
// =============================================================
static void _processEnrollDone(const uint8_t* mac, const PktEnrollDone* pkt) {
  _sendAck(mac, pkt->seq);
  if (pkt->success) {
    fpSetSlot(pkt->fpSlot, pkt->userId, pkt->terminalId);
    char evbuf[64];
    snprintf(evbuf, sizeof(evbuf), "Slot %d = %s on %s", pkt->fpSlot, pkt->userId, pkt->terminalId);
    logEvent("ENROLL", evbuf);
  } else {
    char evbuf[64];
    snprintf(evbuf, sizeof(evbuf), "Enroll failed: %s", pkt->reason);
    logEvent("ENROLL", evbuf);
  }
}

// =============================================================
//  MAIN RECEIVE CALLBACK
// =============================================================
void onEspNowRecv(const esp_now_recv_info_t* info, const uint8_t* data, int len) {
  if (len < 1) return;
  const uint8_t* mac = info->src_addr;
  uint8_t pktType = data[0];

  switch (pktType) {
    case PKT_ATTENDANCE:
      if (len >= (int)sizeof(PktAttendance))
        _processAttendance(mac, (PktAttendance*)data);
      break;
    case PKT_HEARTBEAT:
      if (len >= (int)sizeof(PktHeartbeat))
        _processHeartbeat(mac, (PktHeartbeat*)data);
      break;
    case PKT_ENROLL_DONE:
      if (len >= (int)sizeof(PktEnrollDone))
        _processEnrollDone(mac, (PktEnrollDone*)data);
      break;
    default:
      break;
  }
}

void onEspNowSend(const wifi_tx_info_t* info, esp_now_send_status_t status) {
  // Optional: track send failures
}

// =============================================================
//  SEND ENROLLMENT COMMAND TO TERMINAL
// =============================================================
bool sendEnrollCommand(const char* terminalId, const char* userId, const char* name) {
  TerminalInfo* t = nullptr;
  for (int i = 0; i < CFG_TERMINAL_COUNT; i++) {
    if (strcmp(terminals[i].terminalId, terminalId) == 0) { t = &terminals[i]; break; }
  }
  if (!t || !t->online) return false;

  uint8_t slot = _nextFpSlot(terminalId);
  if (slot == 0) return false; // all slots full

  PktEnrollStart cmd;
  memset(&cmd, 0, sizeof(cmd));
  cmd.type   = PKT_ENROLL_START;
  cmd.seq    = random(1, 255);
  cmd.fpSlot = slot;
  strncpy(cmd.userId, userId, 35);
  strncpy(cmd.name,   name,   31);

  esp_now_send(t->mac, (uint8_t*)&cmd, sizeof(cmd));
  char evbuf[64];
  snprintf(evbuf, sizeof(evbuf), "Enroll cmd sent: %s slot %d", userId, slot);
  logEvent("ENROLL", evbuf);
  return true;
}

// =============================================================
//  INIT ESP-NOW
// =============================================================
bool initEspNow() {
  if (esp_now_init() != ESP_OK) {
    logEvent("ESPNOW","Init failed");
    return false;
  }
  esp_now_register_recv_cb(onEspNowRecv);
  esp_now_register_send_cb(onEspNowSend);

  // Register all known terminals as peers
  uint8_t macs[][6] = CFG_TERMINAL_MACS;
  for (int i = 0; i < CFG_TERMINAL_COUNT; i++) {
    esp_now_peer_info_t peer;
    memset(&peer, 0, sizeof(peer));
    memcpy(peer.peer_addr, macs[i], 6);
    peer.channel = 0;           // 0 = use current AP channel
    peer.encrypt  = false;
    peer.ifidx    = WIFI_IF_AP; // must match S3's WiFi mode
    esp_now_add_peer(&peer);
  }

  initTerminals();
  logEvent("ESPNOW","Init OK");
  return true;
}

// =============================================================
//  TERMINAL HEALTH CHECK (call in loop)
// =============================================================
void checkTerminalTimeouts() {
  unsigned long now = millis();
  for (int i = 0; i < CFG_TERMINAL_COUNT; i++) {
    // Mark offline if no heartbeat received recently
    if (terminals[i].online &&
        now - terminals[i].lastSeen > CFG_TERMINAL_TIMEOUT_MS) {
      terminals[i].online = false;
      terminals[i].pendingFpSync = false;
      char evbuf[32];
      snprintf(evbuf, sizeof(evbuf), "Terminal %s timed out", terminals[i].terminalId);
      logEvent("ESPNOW", evbuf);
    }
    // Deferred fp map push — 15s after CYD connects (bootComplete should be true by then)
    if (terminals[i].online &&
        terminals[i].pendingFpSync &&
        now - terminals[i].connectedAt > 15000UL) {
      terminals[i].pendingFpSync = false;
      pushFpMapToTerminal(terminals[i].mac, terminals[i].terminalId);
    }
  }
}
