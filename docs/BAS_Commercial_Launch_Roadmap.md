# BAS (Business Attendance System) — Commercial Launch Roadmap

**Issued by:** CTO sign-off, based on the Technical Due Diligence Review
**Purpose:** Sequence every finding from the audit into a phased path to commercial release, with enough detail to plan sprints and set customer/investor expectations.
**Ground rule:** No revenue from real customers before Beta-level fixes are complete. RC-level items are required before *scaling* the product (multiple terminals, multiple customers, unattended field support); they are not necessarily required to take on the first handful of trusted early customers under close supervision.

---

## How to read this document

Each item has:
- **Why it matters** — customer impact / business risk if left unfixed
- **Complexity** — engineering effort estimate (S = days, M = 1–2 weeks, L = 2–4+ weeks, XL = ongoing/major redesign)
- **Dependencies** — what needs to exist first
- **Required before selling?** — Yes / No / Conditional, with the condition stated

Phases build on each other: Beta assumes all Alpha items are done; RC assumes Beta is done.

---

## PHASE 1 — ALPHA BLOCKERS
*Foundational fixes. Nothing ships to a paying customer without these. This phase is about making the product **honest and safe**, not feature-complete.*

### 1.1 Authenticate ESP-NOW attendance & enrollment packets
- **Why it matters:** Right now any device in radio range can forge a clock-in/out or hijack a fingerprint slot without touching the terminal. This is a direct payroll-fraud vector and defeats the entire premise of a biometric attendance system. This is the single highest-severity item in the whole audit.
- **Complexity:** M — doesn't require full ESP-NOW encryption (that's a larger change, see 1.2/RC). Minimum viable fix: verify sender MAC against the `terminals[]` registry before processing `PKT_ATTENDANCE`/`PKT_ENROLL_DONE` (as already done for heartbeats), plus add a shared per-terminal secret and an HMAC/checksum field to the packet structs so a spoofed MAC alone isn't sufficient. Requires updating both server and terminal packet structs in lockstep.
- **Dependencies:** None — can start immediately. Should land before backup/restore since it changes the packet format that backup/restore doesn't touch, but ordering with 1.3/1.4 is flexible.
- **Required before selling?** **Yes — hard blocker.**

### 1.2 Force admin credential change on first boot
- **Why it matters:** Every unit ships with the same `admin`/`admin123` — a customer who never opens the settings page never actually secures their dashboard. Cheap to exploit, embarrassing to explain to a customer after the fact.
- **Complexity:** S — add a first-boot flag in LittleFS; block dashboard functionality (or at least the admin routes) behind a forced password-set screen until it's flipped.
- **Dependencies:** None.
- **Required before selling?** **Yes — hard blocker.**

### 1.3 Persist `ClockState` across reboots
- **Why it matters:** A single power blip or crash mid-shift currently corrupts every currently-clocked-in employee's IN/OUT parity, because clock state lives only in RAM. This directly produces wrong attendance/payroll numbers with no warning to the operator.
- **Complexity:** S — mirror the existing `lfsWrite`/atomic-write pattern already used for employees/schedules; write `ClockState` to LittleFS on every toggle (low write frequency, well within flash endurance).
- **Dependencies:** None; reuses existing atomic-write infrastructure, so it's fast to build.
- **Required before selling?** **Yes — hard blocker.**

### 1.4 Backup/restore subsystem (minimum viable version)
- **Why it matters:** There is currently no way to recover a customer's data if the SD card fails — and SD card failure in continuous embedded duty is a "when," not an "if." Losing a small business's entire wage/attendance history with zero recovery path is a business-ending event for that customer and a severe liability/reputation risk for AxG HavenLabs.
- **Complexity:** M — for Alpha, this does not need to be automated/scheduled. Minimum bar: a single "Export Full Backup" endpoint that dumps all LittleFS JSON + a pointer to the current SD logs into one downloadable archive, and a matching "Restore from Backup" import endpoint. Automatic/scheduled backup-to-second-medium is a Beta/RC refinement (see 2.4).
- **Dependencies:** Should land after 1.1 if the packet/auth format changes touch stored data structures (it generally won't, but sequence after 1.1–1.3 to avoid re-doing the export format).
- **Required before selling?** **Yes — hard blocker.**

### 1.5 SD failure fallback for attendance events (server side)
- **Why it matters:** If the server's SD card is unavailable, incoming attendance events are currently dropped silently — not queued, not logged (the event log needs the same SD card), with no operator-facing alert. The terminal-side offline queue is well-built; the server side has no equivalent.
- **Complexity:** M — buffer incoming attendance records to LittleFS (small, structured, low volume) when SD is unavailable, flush to SD once `runHealthCheck()` confirms SD is back; surface a persistent dashboard warning (not just a boolean) while in this state.
- **Dependencies:** Benefits from 1.3's persistence pattern; can be built in parallel with it.
- **Required before selling?** **Yes — hard blocker.** This is the server-side mirror of the terminal's existing (good) offline-queue design; shipping without it means the "offline-first, no data loss" claim in the product summary is false for half of the system.

**Alpha phase summary:** 5 items, all M-complexity-or-below, no item requires more than ~2 weeks. Realistic total: **4–6 weeks** for one experienced embedded developer, since several items reuse the same atomic-write pattern.

---

## PHASE 2 — BETA IMPROVEMENTS
*The product now protects data and can't be trivially spoofed. Beta closes the gap between "safe" and "actually matches how the target market operates and pays people."*

### 2.1 ESP-NOW payload encryption
- **Why it matters:** Even after 1.1's sender-authentication fix, packet *contents* (employee IDs, timestamps, fingerprint slot maps) still travel in the clear and could be passively sniffed. Lower urgency than 1.1 because the authentication fix already closes the *spoofing* hole — this closes the *eavesdropping* hole, which is lower business impact for a local-only attendance system but still worth doing before wider rollout.
- **Complexity:** M — ESP-NOW supports native encrypted peers (LMK/PMK); requires generating and provisioning per-terminal keys at pairing time, which overlaps with the runtime-pairing work in RC (3.3). Doing this alongside 3.3 avoids building the key-provisioning flow twice.
- **Dependencies:** Best sequenced together with 3.3 (runtime terminal pairing) — recommend deferring the *implementation* to RC even though it's listed here for prioritization purposes, since building it twice (once for the static MAC list, again for dynamic pairing) wastes effort.
- **Required before selling?** No — not a hard blocker for early, closely-supported customers on a closed local network, but should land before broad retail availability.

### 2.2 Correct statutory deduction math (SSS / PhilHealth / Pag-IBIG bracket tables)
- **Why it matters:** Current flat-percentage approximation produces numbers a business owner could mistakenly file with government agencies. This is the highest legal-exposure item in the whole audit outside of security.
- **Complexity:** M — the tables themselves are just data (lookup tables keyed by salary bracket), not algorithmically complex; the work is mostly careful data entry/validation against current official schedules plus a clear "estimate, verify before filing" disclaimer as an interim safety net.
- **Dependencies:** None technical; needs the current official contribution tables sourced and kept updateable (tables change periodically, so store them as editable LittleFS data, not hardcoded constants — this also sets up easy annual updates).
- **Required before selling?** **Conditional — Yes if the product is marketed as handling government remittances accurately; No (with a prominent "estimate only" disclaimer) if payroll is positioned as a convenience calculator, not a compliance tool.** Given the product summary explicitly promises "payroll computation" as a core function, treat this as effectively required unless the marketing is rewritten to hedge it.

### 2.3 Overnight/cross-midnight shift support
- **Why it matters:** `computeWorkedHours()` currently returns zero hours for any shift crossing midnight, which silently breaks payroll for two of the explicitly named target segments (cafes, 24-hour retail).
- **Complexity:** S–M — fix is contained to the worked-hours and late-detection math (handle `endTime < startTime` as "next day"); doesn't touch storage format or comms.
- **Dependencies:** None.
- **Required before selling?** **Yes for any customer with overnight staff — hard blocker for that segment; not blocking for daytime-only customers.** Given it's cheap to fix, recommend just fixing it in Beta rather than carving out exceptions.

### 2.4 Semi-monthly pay period support
- **Why it matters:** Current implementation buckets payroll by calendar month only; most PH micro-businesses pay semi-monthly (15th/30th). Shipping monthly-only payroll to a market that runs semi-monthly means the "payroll" feature doesn't match how customers actually operate, undermining a core selling point.
- **Complexity:** M — requires generalizing `_monthTag()`-based period logic to a configurable period definition and adjusting the CSV file-naming/aggregation scheme accordingly.
- **Dependencies:** Should land alongside 2.2 since both touch the payroll computation core — worth doing as one payroll-engine pass rather than two.
- **Required before selling?** **Yes**, unless the initial customer base is confirmed to run monthly payroll (uncommon in this market but possible for some micro-businesses) — recommend treating as required given the target market described.

### 2.5 CSV field sanitization
- **Why it matters:** Employee names (or other fields) containing a comma silently misalign exported CSV columns, corrupting payroll reports without any error surfaced.
- **Complexity:** S — escape/quote fields on write (standard CSV quoting), or strip/reject commas at input validation time.
- **Dependencies:** None.
- **Required before selling?** No (an admin-set-only field, not an external attack surface), but cheap enough to fix in the same pass as 2.2/2.4 since they touch the same CSV code.

### 2.6 Scheduled/automatic backup (upgrade from 1.4's manual export)
- **Why it matters:** Manual export (1.4) protects against total loss but relies on the customer remembering to run it. Automating it (e.g., nightly export to a second location, or at minimum a dashboard reminder/badge) meaningfully reduces the odds of an uncovered gap when the SD card actually fails.
- **Complexity:** M — scheduling logic is simple; the meaningful design question is *where* the automatic backup goes (second SD partition, LittleFS for critical state, or an optional customer-provided USB/cloud target) — worth a short design pass before building.
- **Dependencies:** Builds directly on 1.4.
- **Required before selling?** No — 1.4's manual capability satisfies the Alpha blocker; this is a meaningful reliability upgrade, not a launch gate.

### 2.7 RTC drift/mismatch detection between server and terminal
- **Why it matters:** Two unsynchronized RTCs currently make independent decisions about the same event (stored timestamp vs. lateness determination), which can silently diverge over time or after a battery-backup failure.
- **Complexity:** S — have the terminal include its RTC reading in the heartbeat packet; server compares against its own clock and raises a dashboard warning if drift exceeds a threshold (e.g., 2 minutes). Doesn't need full time-sync push in Beta, just detection/alerting.
- **Dependencies:** None.
- **Required before selling?** No, but low-cost and high-value for catching the "dead coin-cell battery" failure mode called out in the manufacturing review before it silently corrupts data for weeks.

**Beta phase summary:** 7 items. Core payroll-accuracy work (2.2–2.4) is the largest chunk and should be scoped as one coordinated pass through the payroll engine. Realistic total: **6–8 weeks**, assuming Alpha is complete and stable.

---

## PHASE 3 — RELEASE CANDIDATE REQUIREMENTS
*The product now computes correct numbers and protects data. RC is about making it **manufacturable and supportable** at more than a handful of hand-installed units.*

### 3.1 Over-the-air (OTA) firmware updates
- **Why it matters:** Every fix or feature currently requires physical USB access to every deployed unit. Past a handful of customers, this becomes an unsustainable support cost (truck rolls, or asking non-technical shop owners to self-flash firmware). No security patch, bug fix, or feature improvement can reach the field without it.
- **Complexity:** L — requires OTA infrastructure (either self-hosted update server given the "no cloud dependency" positioning, or a local/manual OTA trigger via the dashboard using a customer-provided firmware file), plus rollback safety (dual-partition/fallback-on-boot-failure) so a bad OTA push can't brick a unit with no recovery path.
- **Dependencies:** Should land after the packet/security format is stable (post 1.1, 2.1) to avoid needing an OTA push just to fix the OTA mechanism's own dependencies.
- **Required before selling?** **Conditional — not required for a small, closely-supported initial customer base where hand-delivered updates are feasible; required before scaling past that.** Recommend treating as a hard RC gate before any marketing push beyond direct, high-touch sales.

### 3.2 Runtime terminal pairing (remove compile-time MAC requirement)
- **Why it matters:** Currently every server unit must be custom-compiled per customer's terminal set, and adding a terminal to an existing install requires reflashing the server. This is not a repeatable manufacturing/install process and directly limits how many terminals a customer can practically add later — a real product-market fit constraint for any customer who grows past one terminal.
- **Complexity:** L — needs a pairing UX (e.g., a "pairing mode" button/timeout on both units, or a QR/code-based handshake), a way to add/remove terminals from the server's registry without recompiling (move `CFG_TERMINAL_MACS` from a compile-time array to a LittleFS-backed runtime list), and ties naturally into provisioning the per-terminal encryption keys from 2.1.
- **Dependencies:** Best combined with 2.1 (ESP-NOW encryption) since both need a "provision this terminal" moment to hand over a key. Doing them together avoids two separate pairing flows.
- **Required before selling?** **Conditional — not required to sell single-terminal installs; required before offering or marketing multi-terminal support**, and required before manufacturing can treat unit production as SKU-standard rather than per-order-custom.

### 3.3 Withholding tax (BIR) computation
- **Why it matters:** Rounds out the statutory payroll picture started in Beta (2.2). Lower urgency than SSS/PhilHealth/Pag-IBIG because many micro-businesses at this pay scale may fall under exemption thresholds, but a complete "payroll" claim needs it eventually.
- **Complexity:** M — similar shape to 2.2 (bracket-table lookup), can reuse the editable-table infrastructure built for 2.2.
- **Dependencies:** 2.2 (payroll engine pass, editable tax-table infrastructure).
- **Required before selling?** No — reasonable to launch with SSS/PhilHealth/Pag-IBIG correct and withholding tax clearly marked as "not yet calculated, compute separately," provided that's disclosed.

### 3.4 13th-month pay calculation
- **Why it matters:** Legally mandated in the Philippines; a business owner using this as their system of record for payroll will eventually need this figure.
- **Complexity:** S–M — it's a derived figure (typically total basic salary earned in the year ÷ 12), mechanically simple once a full year of clean data exists in the system; mostly a reporting/UI addition once 2.2/2.4's payroll engine is solid.
- **Dependencies:** 2.2, 2.4 (needs a full year of correctly-computed periodic payroll to sum).
- **Required before selling?** No — not needed for day-to-day operation, only becomes relevant once a customer has been running the system for a year.

### 3.5 Holiday pay / rest-day premium rates
- **Why it matters:** Currently only a flat overtime multiplier exists; PH labor law differentiates regular holiday (200%), special non-working day (130%), and rest-day premiums.
- **Complexity:** M — needs a holiday calendar (configurable, since it changes yearly and by locality) plus rate-differentiation logic in the payroll engine.
- **Dependencies:** 2.2, 2.4.
- **Required before selling?** No for initial launch; genuinely useful and should be prioritized early in RC given how often it comes up in real PH payroll practice, but not a hard gate.

### 3.6 Leave/absence tracking
- **Why it matters:** Currently absences are implicit (no clock pair = no pay); no explicit SL/VL/unpaid-leave categorization or reporting exists.
- **Complexity:** M — new data model (leave requests/records) plus a small dashboard workflow; doesn't touch the core attendance/ESP-NOW path at all, so it's additive and low-risk to build.
- **Dependencies:** None beyond the stable payroll engine from Beta.
- **Required before selling?** No — reasonable to launch without it for a "simple daily-rate, tap-in/tap-out" positioning; increasingly expected as the product matures.

### 3.7 Payroll computation performance pass
- **Why it matters:** `computePayroll()` currently re-reads the full month's CSV once per employee rather than in a single pass. Invisible at ≤10 employees; would become noticeable if the product is ever positioned toward the upper end of "micro business" (20–40 staff).
- **Complexity:** S — refactor to a single CSV pass bucketed by employee; contained to `payroll.h`.
- **Dependencies:** None.
- **Required before selling?** No at current target scale; cheap enough to fix opportunistically whenever `payroll.h` is being touched for 2.2/2.4 anyway.

**RC phase summary:** 7 items. OTA (3.1) and runtime pairing (3.2) are the two large-effort items and are the true gate for scaling past a small, hand-supported customer base; everything else in this phase is payroll feature completeness that improves competitiveness but doesn't block a controlled initial launch. Realistic total: **8–12 weeks**, largely driven by 3.1 and 3.2.

---

## PHASE 4 — VERSION 2 / FUTURE ROADMAP
*Not required for commercial viability at current target scale. Valuable for competitiveness, broader market segments, or long-term defensibility — sequence opportunistically after RC ships.*

### 4.1 Optional off-site/cloud backup target
- **Why it matters:** Some customers will want backup redundancy beyond the local SD-to-SD or export flow built in Alpha/Beta; competitors typically offer at least an opt-in cloud/USB path. Must remain strictly optional to preserve the "no cloud dependency" positioning as a selling point.
- **Complexity:** L — needs to be designed as fully opt-in with clear data-residency messaging, likely as a companion desktop/USB sync tool rather than a always-on cloud service, to avoid contradicting the product's core pitch.
- **Dependencies:** 1.4/2.6 (local backup subsystem) as the foundation.
- **Required before selling?** No.

### 4.2 At-rest encryption for SD/LittleFS data
- **Why it matters:** Currently anyone with physical access to a unit can pull the SD card and read plaintext PII/wage data. Real risk, but expensive to fully solve on this hardware class and lower priority than the RF-layer security fixes (1.1, 2.1) since physical access requires being inside the business premises already.
- **Complexity:** XL — meaningful CPU/flash overhead on resource-constrained hardware, key-management complexity (where does the encryption key live if not also on the same physically-accessible device?), and no clean solution without added hardware (secure element) or accepting a weaker software-only scheme.
- **Dependencies:** Best paired with a hardware revision decision (e.g., adding a secure-element chip) rather than a pure firmware change.
- **Required before selling?** No — recommend documenting this as an accepted risk with a physical-security recommendation to customers (lock the enclosure, restrict physical access) rather than solving in software now.

### 4.3 TLS for the admin dashboard
- **Why it matters:** Basic Auth credentials are currently base64 (effectively cleartext) over plain HTTP; real-world exposure is bounded by the closed local AP, but TLS would close the gap entirely.
- **Complexity:** L — TLS on ESP32 with AsyncWebServer is achievable but adds meaningful flash/RAM/CPU overhead and certificate-management complexity for a device with no internet connection (no ACME/Let's Encrypt path — would need self-signed certs and browser trust warnings, which creates its own support burden).
- **Dependencies:** None technical, but worth revisiting after 3.1 (OTA) since cert provisioning could piggyback on that infrastructure.
- **Required before selling?** No — the closed-AP threat model makes this lower priority than the RF-authentication and default-credential fixes already gated into Alpha.

### 4.4 Authentication rate limiting / brute-force protection on the dashboard
- **Why it matters:** No throttling currently exists beyond the AP's 4-client connection cap.
- **Complexity:** S — track failed attempts per source IP/MAC with a backoff or temporary lockout.
- **Dependencies:** None.
- **Required before selling?** No — genuinely low real-world risk given the closed local network and low value of the target, but cheap enough to add in a routine maintenance pass.

### 4.5 Employee self-service (payslip viewing, terminal-side)
- **Why it matters:** Currently only the admin dashboard shows payroll figures; no employee-facing view exists.
- **Complexity:** M — additive feature, doesn't touch core attendance/security paths.
- **Dependencies:** Stable payroll engine (post-RC).
- **Required before selling?** No.

### 4.6 Dynamic/configurable fixed-array limits
- **Why it matters:** `MAX_EMPLOYEES`, `MAX_SCHEDULES`, etc. are compile-time constants; fine at current target scale (≤10 employees against a 64-employee cap) but would need revisiting if the product is ever repositioned toward larger micro-businesses (20–40 staff).
- **Complexity:** M — mostly refactoring fixed arrays to dynamically-sized structures; more relevant if/when 3.7's performance work is also being done.
- **Dependencies:** None urgent.
- **Required before selling?** No — current limits are 6x+ headroom over the stated target market.

---

## Consolidated Priority View

| Priority | Item | Phase | Complexity | Sell-blocking? |
|---|---|---|---|---|
| 1 | Authenticate ESP-NOW attendance/enrollment packets | Alpha | M | **Yes** |
| 2 | Force admin credential change on first boot | Alpha | S | **Yes** |
| 3 | Persist `ClockState` across reboots | Alpha | S | **Yes** |
| 4 | Manual backup/restore endpoint | Alpha | M | **Yes** |
| 5 | Server-side SD failure fallback for attendance events | Alpha | M | **Yes** |
| 6 | Correct statutory deduction math | Beta | M | Conditional (Yes, given current marketing) |
| 7 | Overnight/cross-midnight shift support | Beta | S–M | Conditional (Yes for named target segments) |
| 8 | Semi-monthly pay period support | Beta | M | Conditional (Yes for target market fit) |
| 9 | ESP-NOW payload encryption | Beta/RC | M | No |
| 10 | CSV field sanitization | Beta | S | No |
| 11 | Scheduled/automatic backup | Beta | M | No |
| 12 | RTC drift detection/alerting | Beta | S | No |
| 13 | OTA firmware updates | RC | L | Conditional (Yes before scaling) |
| 14 | Runtime terminal pairing | RC | L | Conditional (Yes before multi-terminal/scale) |
| 15 | Withholding tax (BIR) | RC | M | No |
| 16 | 13th-month pay | RC | S–M | No |
| 17 | Holiday/rest-day premium rates | RC | M | No |
| 18 | Leave/absence tracking | RC | M | No |
| 19 | Payroll computation performance pass | RC | S | No |
| 20 | Optional off-site backup | V2 | L | No |
| 21 | At-rest encryption | V2 | XL | No |
| 22 | Dashboard TLS | V2 | L | No |
| 23 | Auth rate limiting | V2 | S | No |
| 24 | Employee self-service payslips | V2 | M | No |
| 25 | Dynamic array limits | V2 | M | No |

---

## Bottom Line for Go/No-Go Decisions

- **Do not accept payment for real payroll use until Phase 1 (Alpha) is fully closed.** These five items are what stand between "prototype" and "a system a business can trust with wage data."
- **Do not market payroll accuracy or serve customers with overnight staff until Phase 2 (Beta) is closed.** Selling before this phase means either misrepresenting compliance accuracy or excluding named target segments (cafes, 24-hour retail).
- **Do not scale past a small, hand-supported customer base or offer multi-terminal installs until Phase 3 (RC) — specifically OTA and runtime pairing — is closed.** Everything else in RC improves competitiveness but isn't a hard gate for a controlled, high-touch initial launch.
- **Phase 4 items are legitimate roadmap, not launch requirements.** Revisit after RC ships and real customer feedback is in hand — some of these (e.g., at-rest encryption, TLS) may never be worth their cost on this hardware class, and that's an acceptable long-term risk decision as long as it's a documented one rather than an oversight.
