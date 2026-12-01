# Smart Parcel Box: product overview

> Embedded System Lab final project, Fall 2026. A 3-person team, with code written mostly using agentic AI.

This is the one-stop briefing for teammates and AI agents: what the Box is, how it behaves, how the parts link together, and how the work is organised. The words in **bold** have exact meanings defined in [GLOSSARY.md](GLOSSARY.md). Use those words and not their synonyms (say **Lid**, not door; **Collection**, not pickup).

Related docs:
- [Spec (aongzera/parcel-box#1)](https://github.com/aongzera/parcel-box/issues/1): the full user stories and implementation decisions
- [ADR 0001](docs/adr/0001-stm32-owns-box-state.md): the STM32 owns all Box state
- [ADR 0003](docs/adr/0003-netpie-over-firebase.md): NETPIE, not Firebase (it replaced [ADR 0002](docs/adr/0002-firebase-over-netpie.md))
- [AGENTS.md](AGENTS.md): agent setup and CI rules

---

## 1. What it is

An IoT parcel drop **Box**, built from a shoebox with a hinged **Lid**. It knows when a parcel has been delivered and when it has been collected, and it tells the **Owner** about both. If parcels are left outside, the Owner only finds out by going to look, and the parcels can get stolen or rained on. This Box fixes that.

## 2. Course requirements (fixed, not negotiable)

- The **STM32** reads and writes sensor data. The **ESP32-S3 (NodeMCU)** is its WiFi bridge.
- The application must include:
  1. Communication and some processing between the STM32 and the NodeMCU.
  2. At least 3 types of sensor and/or actuator.
  3. A connection to the internet and a cloud system.
- Deliverables:
  - A one-paragraph weekly progress report on MCV.
  - On demo day (after final exam week):
    - A **4-minute presentation**.
    - A **final report of at least 4 pages**, where each member writes at least 1 page about their own role.
    - The **source code in a public repo**, submitted as an archive plus the repo link.
- Deadline: **Sun 25 Oct 2026**, Final Project Initialization on MCV, with the parts answer `19, 29, 11`.

## 3. Hardware

| Kit no. | Part | Role in the Box |
|---|---|---|
| 19 | KY-021 mini magnetic reed module | Lid open/closed. The magnet is on the Lid, the switch on the rim. |
| 29 | KY-032 IR obstacle-avoidance sensor | **Parcel presence**. Mounted low inside, angled at the floor. |
| 11 | KY-012 active buzzer | Audible feedback. An active buzzer can only beep, not play tones. |
| — | NUCLEO-F411RE | Runs all the Box logic |
| — | ESP32-S3 (NodeMCU) | WiFi bridge to the cloud |
| — | Shoebox | The enclosure. Electronics sit outside the parcel area. |

Known limits of the KY-032:
- **Dark or black parcels** absorb IR and may not be detected.
- **Flat envelopes** may lie under the beam.
- Its range is set with the potentiometer on the board.

Always test with a dark parcel.

## 4. How the Box behaves

### Lid cycles

A **Lid cycle** is the Lid opening and then closing. After the Lid closes, the Box waits about 2 s for the reading to settle (so a hand inside doesn't count). Then it compares its state **before** the Lid opened with its state **after**:

| Before → After | Outcome (Event) | Telegram Alert? |
|---|---|---|
| Empty → Occupied | **Delivery** (`DELIVERED`) | Yes |
| Occupied → Empty | **Collection** (`COLLECTED`) | Yes |
| Occupied → Occupied | **Opened while occupied** (`OPENED_OCCUPIED`) | Yes |
| Empty → Empty | **Opened while empty** (`OPENED_EMPTY`) | No, it goes in the log only |

Opened while occupied exists because the IR sensor can only say "something is inside", not how many parcels. The Box can't tell whether a parcel was added or taken, so it reports that it was opened and doesn't guess.

Other rules:
- The reed switch is debounced (~50 ms), so a wobble counts as one Lid cycle.
- If the Lid reopens during the settle, the Lid cycle continues: the settle restarts on the next close, and the outcome compares against the state before the first open.
- At power-up, the Box reads its starting state and emits **no** Event, so there are no false Alerts. It reads that state once the Lid has been closed for one settle time (so ~2 s after boot, or after the Lid closes if it was open at boot), then sends its first Box status. A Lid cycle that starts before then is part of power-up and emits no Event.

### Buzzer

- A single short beep (about 150 ms) when a Delivery is registered. This is the Courier's confirmation. No other outcome beeps.
- A repeating beep (the nag: 200 ms on, 800 ms off) if the Lid stays open longer than 30 s, which stops as soon as it closes. Each opening gets the full 30 s again.
- The nag also covers a Lid that is open when the Box is switched on: it counts from power-up, without waiting for the Box to know whether it is Empty or Occupied.
- The two never cut each other short: the buzzer sounds while either one wants it.

### Without WiFi

The Box keeps detecting Lid cycles and beeping locally. Events are queued and delivered, in order and with their original times, once the connection comes back. "Original time" means when the Event arrived at the ESP32 from the STM32, since the ESP32 stamps each Event on arrival. Only the ESP32's offline queue keeps that time. The few seconds an Event may wait in the STM32's outbox before it reaches the ESP32 (e.g. while the ESP32 reboots or the UART wire is loose) aren't kept: the Event gets the time it finally arrived.

## 5. Architecture

```
 ┌──────────── Box (shoebox) ────────────┐
 │                                        │
 │  KY-021 reed ─┐                        │
 │  KY-032 IR ───┼─▶ NUCLEO-F411RE        │
 │  KY-012 buzz ◀┘   (all Box logic)      │
 │                       │  UART text     │
 │                       ▼  lines + ACK   │
 │                   ESP32-S3             │
 │                   (bridge: queue,      │
 │                    timestamp, forward) │
 └───────────────────────┬────────────────┘
                         │ WiFi
          ┌──────────────┴──────────────┐
          ▼                             ▼
 NETPIE 2020 (MQTT)               Telegram Bot API
 Device Shadow: Box status +      (Alerts to the team group)
 recent Events
          │
          ▼
 Dashboard (NETPIE Dashboard, live, read-only)
```

### Who owns what (ADR 0001)

- **The STM32 is the brain.** It reads the sensors, drives the buzzer and decides every Lid cycle outcome. Inside it are:
  - the **Box logic core**: pure C with no HAL, and tested on a PC;
  - an **Event sender**: sequence numbers, an outbox, resend until ACK;
  - a thin **hardware adapter**: the only code that touches HAL.
- **The ESP32 is only a messenger.** It has no Box logic. It parses lines, replies ACK, ignores duplicates, stamps times (NTP), queues Events while offline, and writes to NETPIE and Telegram.
- Don't move logic to the ESP32 just because it is more powerful. That breaks the course requirement, and the Box would stop working without WiFi.

### UART protocol (the contract between the boards)

- 115200 baud, 8N1, ASCII, one message per line ending in a newline. Fields are comma-separated, and unknown lines are ignored. (`BOOT` is not an unknown line: the ESP32 must handle it, see below.)
- **Every line, both ways, ends in a checksum:** `<message>*cc`, written like NMEA's, where `cc` is the CRC-8 of every byte of the message (everything before the `*`) in two check characters: the high half of the CRC, then the low half, each written as the character 0x30 + its value. So 0 to 9 are `0` to `9`, and 10 to 15 are `:` `;` `<` `=` `>` `?`. This is not hex. The CRC-8 is the polynomial **0x1D** (x⁸ + x⁴ + x³ + x² + 1), initial value **0x00**, most significant bit first, no reflection and no final XOR (its check value, for `123456789`, is 0x37). For example `BOOT*;6` (0xB6), `ACK,0*73`, `EVT,1,DELIVERED*4>` (0x4E). A line with no checksum, a wrong one, or any other character in it (hex `A` to `F` and `a` to `f` included) is dropped whole, like a garbled line: no ACK, so an `EVT` or `BOOT` is simply resent 1 s later. So both boards must be reflashed together: one still on the old hex firmware drops every line from one on the new firmware, `BOOT` is resent forever and the outbox fills. The table below shows the messages without their checksums.
- Why: 8N1 has no parity bit, so a flipped bit or a lost byte can turn one valid line into another (the checksum is for the flipped bits; lost bytes are mostly caught by the UART's error flags, see below). One flipped bit turns `EVT,12,...` into `EVT,92,...` (`1` is 0x31, `9` is 0x39); the ESP32 would accept 92, and its duplicate check (below) would then silently drop the real Events 13 to 92. Why a CRC and not NMEA's XOR: an XOR misses the same bit flipped in two different bytes. Why 0x1D: it is a primitive polynomial, so its CRC only repeats after 255 bits, and the longest message (`EVT,4294967295,OPENED_OCCUPIED`, 240 bits, 248 with its 8-bit CRC) is shorter than that. So the CRC catches any one or two flipped bits in the message and the CRC together. Why 0x30 + value and not hex: a flipped bit in a check character must be one flipped bit of the CRC, or the guarantee is lost. In hex it isn't: `D` and `E` are one bit apart as characters, but 0xD and 0xE are two, so a few lines with one message bit and one hex-digit bit flipped got through (issue #32). With 0x30 + value, bits 0 to 3 of a check character are the value itself, and a flip in bits 4 to 7 takes it outside `0` to `?`, so the line is dropped.
- **What the checksum catches:** any line with **one or two flipped bits**, anywhere in it (message, `*` or checksum), is never read as another line. So is any run of up to 8 damaged bits inside the message. Worse damage (three or more scattered bits, say) can get through, about 1 time in 256. The guarantee is about flipped bits, not lost bytes: a lost byte shortens the line, and a shortened line can have the same CRC (`EVT,90,DELIVERED` and `EVT,9,DELIVERED` are both 0xED). A lost byte usually raises a UART framing or overrun error, and both boards drop the line on that. A flip that turns a byte into a newline splits the line in two: the first part has no checksum and is dropped, and the second now and then has a right checksum of its own, but it is only the end of a message (e.g. `ED_OCCUPIED*=2`), never a valid line, so it is ignored. The PC tests check this exhaustively: they flip every bit and every pair of bits in every line kind (the Events 1 to 1000 with each outcome, `ACK,0` to `ACK,1000`, every `STS`, `BOOT`, and the longest `EVT` and `ACK`), and none is read as another line.

| Direction | Message | Meaning |
|---|---|---|
| STM32 → ESP32 | `BOOT` | The STM32 (re)started: a new **session** begins, and its Event sequence numbers start again at 1. Sent once the Box knows its starting state, right after the first STS, and resent every 1 s until `ACK,0`. |
| ESP32 → STM32 | `ACK,0` | The reply to `BOOT`: the new session is open. |
| STM32 → ESP32 | `EVT,<seq>,<OUTCOME>` | An Event. The outcome is one of the four names in section 4. Never sent in a session before its `ACK,0`. |
| STM32 → ESP32 | `STS,<EMPTY\|OCCUPIED>,<LID_OPEN\|LID_CLOSED>` | **Box status**. Sent on every change and every few seconds as a heartbeat, but not until the Box knows its starting state after boot (see below). |
| ESP32 → STM32 | `ACK,<seq>` | The Event was accepted. The STM32 resends until it gets this. |

**Sending Events (the STM32's Event sender, `box_sender.h`):**

- First the session: `BOOT` until `ACK,0` (below). Only then do Events go out.
- Each Event gets its sequence number when it happens: 1 for the first after power-up, then one more for each Event.
- Events wait in a small outbox (8 Events, counting the one being sent) and leave strictly in order, one at a time. The oldest is sent at once, then again every **1 s** until `ACK,<its seq>` arrives; then the next one is sent at once. An `ACK` for any other sequence number is ignored, so a late or repeated `ACK` is harmless.
- **Outbox full** (the ESP32 hasn't ACKed for a while): a new Event drops the oldest one that is only waiting, and the debug log says `# Outbox full: dropped Event <seq>`. Once the session is open, that is the one behind the Event being sent, which is never dropped, since the ESP32 may already have it. Before `ACK,0` nothing has been sent, so the oldest Event is dropped and the newest 8 are kept. Like the ESP32's offline queue, this keeps the newest Events, and the sequence numbers sent still only go up (with a gap). The outbox doesn't survive a reboot (section 10).

**Sessions and duplicates (what the ESP32 must do):**

- On every `BOOT`, reply `ACK,0` and start a new session: forget the last accepted sequence number. A repeated `BOOT` (its `ACK,0` was lost) just does this again, which is harmless, because the STM32 sends no `EVT` until an `ACK,0` arrives.
- On every `EVT,<seq>,...`, reply `ACK,<seq>`. Accept the Event only if `<seq>` is higher than the last one accepted in this session; otherwise it is a resend of one already accepted: ACK it but ignore it. So each Event is delivered exactly once.
- After the ESP32 itself starts, no Event has been accepted yet in this session, so it accepts the next `EVT` whatever its number.
- **Known limitation:** if the ESP32 reboots after accepting an Event but before the STM32 gets its `ACK`, the STM32 resends that Event and the restarted ESP32 accepts it again, so it appears twice in the Event log (and may raise a second Alert).
- A lower sequence number, or a gap in the heartbeat, no longer means anything for sessions: only `BOOT` starts one. A gap in the numbers is normal (outbox full, see above).
- On the STM32: until `ACK,0` arrives, every other `ACK` is ignored, so a late `ACK` from before the reboot can't complete the new session's Event 1. Events that happen meanwhile wait in the outbox, and the first goes out as soon as `ACK,0` arrives.

Why a `BOOT` line resent until ACKed, and not a session id in every `EVT`: without it, a reboot can't be told from a duplicate. If the old session sent exactly one Event and the STM32 restarts within a heartbeat, the new `EVT,1` has the same number as the last one accepted, and the ~2 s of silence after boot looks like a normal heartbeat gap, so the ESP32 would drop a real Event. A single unacknowledged `BOOT` could be lost on the wire, so it is resent like an Event, and no `EVT` can overtake it. A per-boot id would need something unique on every boot. The F411 has no random number generator. A boot counter would need a flash write per boot, or the RTC backup registers, which reset on power loss (VBAT is tied to VDD on the Nucleo), so two sessions could still get the same id. `BOOT`/`ACK,0` needs no storage, reuses the resend-until-ACK logic (`BOOT` counts as sequence number 0; Events start at 1), and a person can type both lines in a serial monitor (`BOOT*;6`, `ACK,0*73`).

After a reboot the STM32 sends **no** line at all, not even a heartbeat or `BOOT`, until it knows its starting state (section 4): about 2 s after boot, or, if the Lid was open at boot, only once it has closed and settled. After a normal boot this silence is ~2 s, too short to show. If the Lid stays open after a reboot, the Dashboard shows the Box offline until the Lid closes and settles. STS has no "unknown" value; the first STS after boot is the real starting state.

**Why plain text matters:** either board can be tested alone by typing or reading these lines in a serial monitor. You can drive the ESP32 and Dashboard without an STM32 by typing `EVT,1,DELIVERED` in the ESP32's USB serial monitor (type `BOOT` first to start a fresh session, so `EVT,1` isn't taken for a duplicate). Only there, a typed line may leave out its checksum; if it has a `*`, the checksum must be right. Its replies still carry one (`ACK,0*73`). The STM32 has no such input: it reads only its ESP32 UART, so every line it gets needs its checksum. To stand in for the ESP32 (a USB-serial adapter on that UART, sending CR+LF), type `ACK,0*73` after `BOOT*;6`, then `ACK,<seq>*cc` for each Event: `ACK,1*6>`, `ACK,2*49`, `ACK,3*54`, `ACK,4*07`, `ACK,5*1:`. For any other line, work out its checksum (e.g. `python -c "import functools as f;s='ACK,6';c=f.reduce(lambda c,b:f.reduce(lambda c,_:(c<<1^(29 if c&128 else 0))&255,range(8),c^b),s.encode(),0);print(s+'*'+chr(48+c//16)+chr(48+c%16))"` prints `ACK,6*3=`; 29 is 0x1D, 48 is 0x30).

### Cloud (ADR 0003)

- **NETPIE 2020:** the ESP32 is one NETPIE **Device** (`box`). It connects over MQTT to `mqtt.netpie.io:1883` (Client ID, Token and Secret from `secrets.h`) and writes its **Device Shadow** by publishing `{"data":{...}}` to `@shadow/data/update`. Only fields that change need to be sent; the Shadow keeps the rest. The Shadow fields are the contract between the ESP32 and the Dashboard:

  | Field | Example | Written when |
  |---|---|---|
  | `state` | `"OCCUPIED"` / `"EMPTY"` | Box status changes |
  | `lid` | `"OPEN"` / `"CLOSED"` | Box status changes |
  | `lastSeenAt` | `1764400325000` (ms since 1970, UTC) | at most every 10 s while STS lines arrive, once NTP has synced |
  | `lastDeliveryAt` | `"29 Nov 14:32"` (Thai time) or `"unknown"` | each Delivery is uploaded |
  | `log` | `"29 Nov 14:32  DELIVERED\n29 Nov 12:10  OPENED_EMPTY"` | each Event is uploaded |

- **Event log on the Dashboard:** `log` holds the **10 most recent** Events, newest first, one per line, as plain text, because the NETPIE Dashboard shows live values, not history (ADR 0003). The ESP32 keeps this text in RAM and writes the whole field each time, so a retried upload writes the same text and can't add a duplicate. After the ESP32 restarts it reads the Shadow back (`@shadow/data/get`, answered on `@private/shadow/data/get/response`) before adding to the log. Older Events are only in the Telegram group.
- **Who can write:** only a holder of the `box` Device's credentials, which are only in `secrets.h`. The Dashboard has only **Read Shadow** permission on `box` and no controls.
- **Timestamps:** the ESP32 stamps each Event with the time it **arrived from the STM32**, not the upload time. If NTP has never synced, the time is "unknown". It must never show as 1970.
- **Dashboard:** a NETPIE Dashboard (portal: Console → Dashboard; older NETPIE material calls it Freeboard) with live updates and no controls, made of widgets in the NETPIE portal (no code). It reads `box`'s Shadow through the Dashboard's own connection, with Read Shadow permission, so it never uses `box`'s keys. An exported copy is committed as `cloud/dashboard.json`. It shows exactly four things:
  1. Empty/Occupied and Lid open/closed badges.
  2. The last-Delivery time.
  3. The 10 most recent Events, newest first, including Opened while empty.
  4. Online/offline (offline if the last-seen time is more than ~30 s ago, re-checked every second by a timer in the widget, so it turns offline even when no data arrives).
- **Telegram:** one bot, posting plain-language Alerts (e.g. "📦 Parcel delivered at 14:32") to the team's group chat, which acts as the Owner for the demo. LINE Notify was shut down in 2025, so we don't use LINE.

### Secrets (the repo is public)

- WiFi credentials, the Telegram bot token and chat ID, and the NETPIE Device credentials all go in **`esp32/include/secrets.h`**. That file is gitignored. Commit only **`secrets.example.h`** with placeholders.
- Never paste secrets into issues, PRs or the group chat. Send them privately.
- CI fails if any `secrets.h` is committed. If one leaks, **rotate the key**: deleting the file isn't enough, because it stays in git history.

## 6. Repo layout

| Path | What lives there |
|---|---|
| `stm32/` | The STM32CubeIDE project (NUCLEO-F411RE, HAL), generated by CubeMX from `parcel-box.ioc` (open it for the pin view). `BoxCore/` is the Box logic core and the UART line writer, `Core/` the hardware adapter (hand-written code inside `USER CODE` blocks, so regenerating keeps it), `Drivers/` ST's HAL and CMSIS. `stm32/Makefile` builds the same sources from the command line and in CI. |
| `esp32/` | The PlatformIO project (Arduino framework) for the ESP32-S3 bridge |
| `cloud/` | The exported Dashboard (`dashboard.json`), to rebuild it in the NETPIE portal |
| `docs/` | ADRs, the pin map ([docs/pinmap.md](docs/pinmap.md)), agent setup and the manual test checklists |
| `GLOSSARY.md` | The domain vocabulary. Read it before naming anything. |
| `AGENTS.md` | Instructions for AI agents, and the CI rules |
| `product.md` | This file |

The folders fill in as the tickets land.

## 7. Testing and CI

- **Automated, the only automated suite:** the Box logic core and the UART line writer, plus the ESP32's end of the link (`esp32/lib/bridge_link`) and its offline Event queue (`esp32/lib/event_queue`), both pure C with no Arduino calls, compiled and run **on a PC** with `make test` from the repo root. Tests feed in sensor timelines, ticks and UART lines, and check only what comes out (Events, Box status changes, buzzer commands, UART lines and ACKs). They never check internal variables.
- **Manual checklists** in `docs/`, written so non-coders can run them:
  - the ESP32 alone (typing UART lines);
  - the STM32 alone (reading its UART output);
  - the full system on the finished shoebox, including a dark parcel, a flat envelope and WiFi loss.
- **CI** (`.github/workflows/ci.yml`, on PRs and on pushes to `main`):
  - the secrets guard;
  - `make test`;
  - a build of the STM32 firmware with `make -C stm32` (arm-none-eabi-gcc);
  - a PlatformIO build of `esp32/` with placeholder secrets.

  Jobs for parts that don't exist yet skip themselves.

## 8. How work is organised

- **Code tasks** are GitHub Issues: sub-issues of the spec, with GitHub's "blocked by" links.
  - `ready-for-agent` means a fully specified coding ticket, done with Claude Code.
  - `ready-for-human` means a hands-on or web-console ticket (wiring, building the Box, account setup), written as step-by-step instructions.
- **Overall progress and non-code tasks** (slides, reports, demo video) are tracked separately in the team's progress tracker.
- **Code** goes in through PRs to `main`, and CI must pass.

### Ticket map

| # | Ticket | Type | Blocked by |
|---|---|---|---|
| [2](https://github.com/aongzera/parcel-box/issues/2) | Wire the kit on a breadboard | human | none |
| [3](https://github.com/aongzera/parcel-box/issues/3) | Set up NETPIE (was Firebase) | human | none |
| [4](https://github.com/aongzera/parcel-box/issues/4) | Create the Telegram bot and team group | human | none |
| [5](https://github.com/aongzera/parcel-box/issues/5) | Box logic core with tests on the PC | agent | none |
| [6](https://github.com/aongzera/parcel-box/issues/6) | ESP32 + Dashboard tracer: live Box status (ESP32 side #23, Dashboard #34) | agent + human | 3 |
| [7](https://github.com/aongzera/parcel-box/issues/7) | STM32 firmware: real sensors to UART lines | agent | 2, 5 |
| [8](https://github.com/aongzera/parcel-box/issues/8) | Event log on the Dashboard | agent | 6 |
| [9](https://github.com/aongzera/parcel-box/issues/9) | Telegram Alerts | agent | 4, 8 |
| [10](https://github.com/aongzera/parcel-box/issues/10) | Connect the boards, with reliable delivery | agent | 7, 8 |
| [11](https://github.com/aongzera/parcel-box/issues/11) | Buzzer: Delivery beep and lid-left-open nag | agent | 7 |
| [12](https://github.com/aongzera/parcel-box/issues/12) | Shoebox build and IR tuning | human | 2 |
| [13](https://github.com/aongzera/parcel-box/issues/13) | Write the manual test checklists | agent | 8, 10 |
| [14](https://github.com/aongzera/parcel-box/issues/14) | Final end-to-end test run and backup demo video | human | 9–13 |

**Pin map:** [docs/pinmap.md](docs/pinmap.md) is the wiring contract for issue #2. The STM32 also mirrors every UART line to its USB virtual COM port (USART2) for debugging.

## 9. Demo plan (4 minutes)

1. Show the Empty Box on the Dashboard.
2. A Courier drops a parcel in. The Box beeps, a Telegram Alert arrives, and the Dashboard flips to Occupied.
3. Open the Box again (Opened while occupied), which sends an Alert.
4. The Owner takes the parcel out (Collection). An Alert arrives, and the Dashboard goes back to Empty.
5. Optional: leave the Lid open to trigger the nag beep.

Keep a recorded backup video in case the room's WiFi fails.

## 10. Out of scope

- A lock or anything that physically secures the Box.
- Counting parcels.
- Multiple Boxes or Owners, logins, or controls on the Dashboard.
- Keeping queued Events through a power loss.
- An Alert for a Lid left open (the buzzer handles that).
- LINE, Firebase, a mobile app, or battery power.
- The full Event history on the Dashboard: it shows the 10 most recent Events (ADR 0003).

## 11. Rules for AI agents working here

1. Read `GLOSSARY.md`, the ADRs and this file first. Use glossary terms in code, tests, issues and commits.
2. Box logic belongs in the STM32's Box logic core, never in the ESP32 or the Dashboard (ADR 0001).
3. Keep the Box logic core free of HAL, so the PC tests keep working. `make test` must stay the entry point.
4. Don't change the UART protocol in section 5 without updating this file and both boards.
5. Never commit secrets. Every new secret gets a placeholder in `secrets.example.h`.
6. If a change contradicts an ADR, say so explicitly. Don't silently override it.
7. Tickets marked `ready-for-human` are for a person to do by hand. Don't try to automate console sign-ups or wiring.
