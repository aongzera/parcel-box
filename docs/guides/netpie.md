# NETPIE: the Box's link to the cloud

> **Who this is for:** anyone on the team, no embedded knowledge needed. You used NETPIE in the labs; this is the same portal.
> **Related tickets:** [#3 NETPIE setup](https://github.com/aongzera/parcel-box/issues/3) · [#34 Dashboard](https://github.com/aongzera/parcel-box/issues/34) · [#23](https://github.com/aongzera/parcel-box/issues/23) · [#8](https://github.com/aongzera/parcel-box/issues/8)
> **Why NETPIE and not Firebase:** [ADR 0003](../adr/0003-netpie-over-firebase.md).
> **Checked against:** NETPIE's own manual, [docs.netpie.io](https://docs.netpie.io) (Getting started, Device Configuration, Dashboard), on 1 Dec 2026.

---

## 1. What is NETPIE?

NETPIE 2020 is a free Thai IoT cloud (from NECTEC). We use three parts of it:

| NETPIE part | What it is | Everyday comparison |
|---|---|---|
| **Device** | One thing that connects to NETPIE, with its own keys (Client ID, Token, Secret). Our ESP32 is the Device `box`. | A SIM card: it has its own number and password |
| **Shadow** | A small JSON record NETPIE keeps for each Device, even while the Device is offline | A whiteboard next to the Box: the ESP32 writes on it, anyone allowed can read it |
| **Dashboard** | A page you build in the portal by adding Panels and Widgets, no code (Console → Dashboard) | A slide whose text boxes update live |

> Older NETPIE material calls the dashboard tool **Freeboard**, with "datasources". The current portal doesn't: you add a Device to the Dashboard and refer to it as `#["box"]`. This guide follows the current portal.

## 2. What does it do in our project?

```
Sensors → STM32 → ESP32 ──MQTT──▶ [ NETPIE: box's Shadow ] ──live──▶ Dashboard
                        └────────▶ Telegram
```

The ESP32 is the **only thing that writes** the Shadow. The Dashboard **only reads** it. The Shadow fields are fixed in [product.md section 5](../../product.md#cloud-adr-0003):

| Field | Example | Shown on the Dashboard as |
|---|---|---|
| `state` | `OCCUPIED` | The big Empty/Occupied badge |
| `lid` | `CLOSED` | The Lid open/closed badge |
| `lastSeenAt` | `1764400325000` | The online/offline light and "Last seen" |
| `lastDeliveryAt` | `29 Nov 14:32` | "Last Delivery: …" |
| `log` | `29 Nov 14:32  DELIVERED` (one Event per line) | The recent Events box |

**One Device is enough.** The Dashboard has its own connection to NETPIE (its own ID and Secret, under its ⓘ button), and you give it permission to *read* `box`'s Shadow. So the Dashboard never uses `box`'s keys and can't kick the ESP32 off. You don't need a second Device or a Device Group.

---

## 3. Step by step (ticket #3)

Do these in order. NETPIE's screens change now and then: if something doesn't match, write down what you saw in #3 and tell the code owner.

### Step 1: Sign in

1. Go to **[portal.netpie.io](https://portal.netpie.io)** and sign in (or **Register with NETPIE**) with the account you used in the labs.

✅ **Done when:** you see your project list (empty if you've never made one).

### Step 2: Create the project

1. Click the **+** at the bottom of the project list.
2. Fill in the name `parcel-box` (fields with * are required) and click **Create**.
3. Click the new project to open it.

✅ **Done when:** the `parcel-box` project overview is open.

### Step 3: Create the `box` Device and hand over its keys

1. In the left menu, click **Device Lists**, then **Create** (top right).
2. Name it `box` and click **Create**.
3. Click `box` in the list. Copy its **Client ID**, **Token** and **Secret**.
4. Send these three to the code owner **privately** (not in the group chat, not in an issue). They go in `esp32/include/secrets.h` as `NETPIE_CLIENT_ID`, `NETPIE_TOKEN` and `NETPIE_SECRET`.

✅ **Done when:** `box` is in the Device list, and the code owner has its keys.

### Step 4: Write a test Shadow by hand

This lets the Dashboard be built before the ESP32 code is ready.

1. Open the `box` Device → **Shadow** tab.
2. Edit it to this, then save:
   ```json
   {
     "state": "EMPTY",
     "lid": "CLOSED",
     "lastSeenAt": 0,
     "lastDeliveryAt": "unknown",
     "log": "29 Nov 14:32  DELIVERED\n29 Nov 12:10  OPENED_EMPTY"
   }
   ```
   If the Shadow tab can't be edited, skip this step and use the simulator (step 6) instead: it writes the same fields.

Leave the Device's **Schema** empty. A schema with `"additionalProperties": false` would make NETPIE silently drop any field it doesn't list.

✅ **Done when:** opening the Shadow again shows these values.

### Step 5: Add the team

1. Add the code owner (and whoever builds the Dashboard) to the project, if the portal lets you share it. Otherwise, the person with the account builds the Dashboard on it.

✅ **Done when:** whoever builds the Dashboard can open the `parcel-box` project.

### Step 6: Run the Box simulator (optional, for building the Dashboard)

A small Python program that connects **as `box`** and writes the Shadow exactly the way the real ESP32 does: Box status, `lastSeenAt` every 10 s, and the 10 most recent Events. You press a key, and the Dashboard should react.

1. Install **Python 3** (tick **Add to PATH**), then:
   ```powershell
   pip install "paho-mqtt>=2"
   ```
2. Save this as `simulate_box.py` **outside** the repo folder (e.g. your Desktop):
   ```python
   # simulate_box.py: pretends to be the Box, so you can test the Dashboard
   # without the ESP32. Needs Python 3 and:  pip install "paho-mqtt>=2"
   import json, threading, time
   from getpass import getpass
   import paho.mqtt.client as mqtt

   # The keys are typed in when it starts, so they are never saved in a file.
   client_id = input("box Client ID: ").strip()
   token = getpass("box Token (hidden): ").strip()
   secret = getpass("box Secret (hidden): ").strip()

   client = mqtt.Client(mqtt.CallbackAPIVersion.VERSION2, client_id=client_id)
   client.username_pw_set(token, secret)
   client.on_connect = lambda c, u, f, rc, p: print("Connected to NETPIE" if rc == 0 else f"Connect failed: {rc}")
   client.connect("mqtt.netpie.io", 1883)
   client.loop_start()

   def write(fields):
       # Same topic and shape the ESP32 uses: {"data": {...}}
       client.publish("@shadow/data/update", json.dumps({"data": fields}))
       print("  wrote", fields)

   log = []      # newest first, at most 10 lines, like the real ESP32
   alive = True  # False = pretend the Box lost power

   def event(kind, state):
       stamp = time.strftime("%d %b %H:%M")
       log.insert(0, f"{stamp}  {kind}")
       del log[10:]
       fields = {"state": state, "lid": "CLOSED", "log": "\n".join(log)}
       if kind == "DELIVERED":
           fields["lastDeliveryAt"] = stamp
       write(fields)

   def heartbeat():
       while True:
           if alive:
               write({"lastSeenAt": int(time.time() * 1000)})
           time.sleep(10)

   threading.Thread(target=heartbeat, daemon=True).start()

   HELP = """Keys:  d = Delivery          c = Collection
          o = opened, parcel inside   e = opened, empty
          l = Lid open           x = Box dies (heartbeat stops)
          a = Box alive again    q = quit"""
   print(HELP)
   while True:
       k = input("> ").strip().lower()
       if k == "d":   event("DELIVERED", "OCCUPIED")
       elif k == "c": event("COLLECTED", "EMPTY")
       elif k == "o": event("OPENED_OCCUPIED", "OCCUPIED")
       elif k == "e": event("OPENED_EMPTY", "EMPTY")
       elif k == "l": write({"lid": "OPEN"})
       elif k == "x": alive = False; print("  heartbeat stopped: offline in ~30 s")
       elif k == "a": alive = True
       elif k == "q": break
       else: print(HELP)
   client.loop_stop()
   client.disconnect()
   ```
3. Run it from that folder and paste `box`'s Client ID, Token and Secret when asked:
   ```powershell
   python simulate_box.py
   ```

| Do this | Expect in `box`'s Shadow |
|---|---|
| Start it, wait 10 s | Prints "Connected to NETPIE"; `lastSeenAt` becomes a big number; `box` shows online in Device Lists |
| Press `d` then Enter | `state` = OCCUPIED, a DELIVERED line on top of `log`, `lastDeliveryAt` set |
| Press `c` | `state` = EMPTY, a COLLECTED line on top; `lastDeliveryAt` unchanged |
| Press `d` twelve times | `log` keeps only 10 lines |
| Press `x` | `lastSeenAt` stops changing |

- **Never save the keys in the file, and never put `simulate_box.py` with keys in the repo:** the repo is public.
- **Turn the simulator off once the real ESP32 runs.** Both use `box`'s keys, and two connections with the same keys kick each other off.
- Restarting the simulator starts `log` empty (the real ESP32 reads the old log back first). That doesn't matter for building the Dashboard.

✅ **Done when:** every row in the table behaves as expected.

---

## 4. Testing that the ESP32 reaches NETPIE (after #23)

1. Stop the simulator if it's running.
2. Flash the ESP32 and open its serial monitor.
3. Type `STS,OCCUPIED,LID_CLOSED`.
4. In the portal, **Device Lists** should show `box` as **online**, and its Shadow should say `"state": "OCCUPIED"`.

## 5. Things to know

- **Keys are secrets.** The repo is public. If `box`'s Token or Secret leaks, regenerate them in the portal and update `secrets.h`.
- **The Shadow survives.** If the ESP32 loses power, the Shadow keeps the last values; that is why the online/offline light uses `lastSeenAt`, not the badges.
- **Free plan limits:** NETPIE's free plan has a monthly quota (see [Free Quota](https://docs.netpie.io/quota-netpie.html)). The ESP32 writes `lastSeenAt` at most every 10 s to stay well inside it. If the portal shows a quota warning, tell the code owner.
