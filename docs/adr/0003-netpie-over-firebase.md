---
status: accepted (supersedes ADR 0002)
---

# NETPIE, not Firebase, for the cloud

We switched back to NETPIE 2020 (the course labs' cloud), with the Dashboard built in NETPIE's Freeboard, so the cloud work can be split across the team. A Freeboard Dashboard is built by dragging widgets in a web console, which the teammates without Claude Code can do on their own, while the code owner writes only the ESP32 side. A custom Firebase page would have put all the cloud work on the one person who writes code. The team also already knows NETPIE from the labs, which helps in the demo Q&A. Nothing was lost in code: the Firebase writes were still stubs when we switched (2026-11-29).

## Consequences

- The ESP32 is a NETPIE Device. It connects over MQTT (`mqtt.netpie.io`) and writes Box status and the Event log into its Device Shadow. Telegram is unchanged: the ESP32 calls the bot directly.
- Freeboard is made for live values, not history, so the Dashboard shows only the most recent Events (a text log the ESP32 keeps in the Shadow), not every Event ever. The full history of Alerts is in the Telegram group.
- Who may write is set by NETPIE's device credentials, not by database rules we write. The Freeboard has no controls.
- The Dashboard lives in the NETPIE portal, not in the repo. We commit an exported copy of the Dashboard (`cloud/dashboard.json`) so it can be rebuilt.
- Naming note (2026-12-01): the current NETPIE portal calls this tool **Dashboard** (Console → Dashboard), and a Dashboard reads a Device's Shadow through its own connection with per-Device privileges, so no second Device is needed. "Freeboard" above means that tool.
