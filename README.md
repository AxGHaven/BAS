# BAS — Business Attendance System

Offline-first attendance and payroll hardware for micro businesses (1–10 employees).
Two-device ESP32 architecture: an ESP32-S3 **Server** (attendance DB, payroll, web dashboard,
SD/LittleFS storage) and one or more ESP32-CYD **Terminals** (fingerprint + NFC scanning,
TFT UI), linked over ESP-NOW. No internet, no subscription.

Brand: AxG HavenLabs.

## Status

**Pre-Alpha / audited prototype.** A full CTO-level technical due diligence review has been
completed (`docs/BAS_Technical_Due_Diligence_Review.md`, overall score 4/10) and a phased
commercial launch roadmap has been produced (`docs/BAS_Commercial_Launch_Roadmap.md`).

**Do not sell to real customers until every item in `ROADMAP.md` Phase 1 (Alpha) is checked off.**

See `ROADMAP.md` for the live progress checklist.

## Structure

```
Server/           ESP32-S3 firmware (BAS_Server.ino + headers)
Server/data/      LittleFS web dashboard assets (index.html)
Terminal/         ESP32-CYD firmware (BAS_Terminal002.ino + config.h)
docs/             Audit report + launch roadmap
ROADMAP.md         Checklist tracking progress against the roadmap
```

## Hardware

- **Server:** ESP32-S3 N16R8, DS3231 RTC, SD card module (SPI2)
- **Terminal:** ESP32-2432S028 "Cheap Yellow Display" (CYD), AS608 fingerprint sensor,
  PN532 NFC reader, DS3231 RTC, SD card, TFT_eSPI

## Before flashing

1. Set `CFG_TERMINAL_MACS` in `Server/config.h` to your terminal's actual MAC (read from
   Serial monitor on first CYD boot).
2. Set `CFG_S3_MAC` in `Terminal/config.h` to your server's actual softAP MAC.
3. Change `CFG_AP_PASS` and `CFG_ADMIN_PASS` in `Server/config.h` from the defaults —
   this is Alpha blocker 1.2 and is not yet automated.
4. Upload `Server/data/index.html` to the S3's LittleFS filesystem separately from the sketch.

## Contributing / workflow

Check off `ROADMAP.md` items in the same commit that closes them, e.g.:

```
git commit -m "Alpha 1.3: persist ClockState to LittleFS on every IN/OUT toggle"
```

Keeps the checklist and git history in sync as a single source of truth for progress.
