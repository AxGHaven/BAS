# BAS — Roadmap to Commercial Launch

Tracks progress against the CTO-approved Commercial Launch Roadmap.
Full detail (why it matters, complexity, dependencies) lives in `docs/BAS_Commercial_Launch_Roadmap.md`.
Full original audit lives in `docs/BAS_Technical_Due_Diligence_Review.md`.

**Rule:** no real customer payroll until Phase 1 is 100% checked. No overnight-shift/payroll-accuracy claims until Phase 2 is checked. No multi-terminal/scale until Phase 3 is checked.

---

## Phase 1 — Alpha Blockers (required before selling)
- [ ] 1.1 Authenticate ESP-NOW attendance & enrollment packets (verify sender MAC + HMAC/shared secret)
- [ ] 1.2 Force admin credential change on first boot
- [ ] 1.3 Persist `ClockState` to LittleFS across reboots
- [ ] 1.4 Manual backup/restore endpoint (full LittleFS + SD export/import)
- [ ] 1.5 Server-side SD failure fallback — buffer attendance events to LittleFS when SD is down

## Phase 2 — Beta Improvements (required before selling payroll accuracy / to overnight-shift customers)
- [ ] 2.1 ESP-NOW payload encryption (build together with 3.2 pairing)
- [ ] 2.2 Correct statutory deduction math (SSS/PhilHealth/Pag-IBIG bracket tables, editable)
- [ ] 2.3 Overnight/cross-midnight shift support
- [ ] 2.4 Semi-monthly pay period support
- [ ] 2.5 CSV field sanitization (escape commas)
- [ ] 2.6 Scheduled/automatic backup
- [ ] 2.7 RTC drift/mismatch detection + dashboard alert

## Phase 3 — Release Candidate (required before scaling past a small hand-supported base)
- [ ] 3.1 OTA firmware updates (with rollback-on-failure safety)
- [ ] 3.2 Runtime terminal pairing (remove compile-time MAC requirement)
- [ ] 3.3 Withholding tax (BIR) computation
- [ ] 3.4 13th-month pay calculation
- [ ] 3.5 Holiday pay / rest-day premium rates
- [ ] 3.6 Leave/absence tracking
- [ ] 3.7 Payroll computation performance pass (single CSV read per period, not per employee)

## Phase 4 — Version 2 / Future (not launch-blocking)
- [ ] 4.1 Optional off-site/cloud backup target
- [ ] 4.2 At-rest encryption for SD/LittleFS
- [ ] 4.3 TLS for admin dashboard
- [ ] 4.4 Auth rate limiting / brute-force protection
- [ ] 4.5 Employee self-service payslip view
- [ ] 4.6 Dynamic/configurable array limits

---

## How to use this file
1. When you finish an item, check it (`- [x]`) and commit with a message referencing the item number — e.g. `git commit -m "1.3: persist ClockState to LittleFS across reboots"`.
2. When a whole phase is done, tag it: `git tag alpha-complete` (then `beta-complete`, `rc-complete`).
3. Re-run `git log --oneline` any time you want a quick history of what's actually shipped vs. what's still open.
