# NETPIE: the Box's link to the cloud

> **Who this is for:** anyone on the team, no embedded knowledge needed. You used NETPIE in the labs; this is the same portal.
> **Related tickets:** [#3 NETPIE setup](https://github.com/aongzera/parcel-box/issues/3) · [#34 Freeboard](https://github.com/aongzera/parcel-box/issues/34) · [#23](https://github.com/aongzera/parcel-box/issues/23) · [#8](https://github.com/aongzera/parcel-box/issues/8)
> **Why NETPIE and not Firebase:** [ADR 0003](../adr/0003-netpie-over-firebase.md).

---

## 1. What is NETPIE?

NETPIE 2020 is a free Thai IoT cloud (from NECTEC). We use three parts of it:

| NETPIE part | What it is | Everyday comparison |
|---|---|---|
| **Device** | One thing that connects to NETPIE, with its own keys. Our ESP32 is the Device `box`. | A SIM card: it has its own number and password |
| **Shadow** | A small JSON record NETPIE keeps for each Device, even while the Device is offline | A whiteboard next to the Box: the ESP32 writes on it, anyone allowed can read it |
| **Freeboard** | A dashboard you build by dragging widgets, no code | A PowerPoint slide whose text boxes update live |

## 2. What does it do in our project?

```
Sensors → STM32 → ESP32 ──MQTT──▶ [ NETPIE: box's Shadow ] ──live──▶ Freeboard (the Dashboard)
                        └────────▶ Telegram
```

The ESP32 is the **only thing that writes** the Shadow. The Freeboard **only reads** it. The Shadow fields are fixed in [product.md section 5](../../product.md#cloud-adr-0003):

| Field | Example | Shown on the Dashboard as |
|---|---|---|
| `state` | `OCCUPIED` | The big Empty/Occupied badge |
| `lid` | `CLOSED` | The Lid open/closed badge |
| `lastSeenAt` | `1764400325000` | The online/offline light |
| `lastDeliveryAt` | `29 Nov 14:32` | "Last Delivery: …" |
| `log` | `29 Nov 14:32  DELIVERED` (one Event per line) | The recent Events box |

---

## 3. Step by step (ticket #3)

Do these in order. Write down anything that doesn't match these steps and tell the code owner: NETPIE's menus change now and then.

### Step 1: Sign in

1. Go to **[portal.netpie.io](https://portal.netpie.io)** and sign in (or sign up) with the account you used in the labs.

✅ **Done when:** you see the portal's project list.

### Step 2: Create the project

1. **Create Project**, name it `parcel-box`.
2. Open it.

✅ **Done when:** the `parcel-box` project is open.

### Step 3: Create the two Devices

We need **two** Devices, because one set of keys can normally hold only one connection at a time: if the Freeboard used the ESP32's keys, it could kick the ESP32 off.

1. **Device List → Create**, name it `box`. This one is for the ESP32.
2. Create a second one named `dashboard`. This one is for the Freeboard.
3. Open `box` and copy its **Client ID**, **Token** and **Secret**.
4. Send these three to the code owner **privately** (not in the group chat, not in an issue). They go in `esp32/include/secrets.h` as `NETPIE_CLIENT_ID`, `NETPIE_TOKEN` and `NETPIE_SECRET`.

✅ **Done when:** both Devices are in the list, and the code owner has `box`'s keys.

### Step 4: Put both Devices in one Group

1. **Device Groups → Create**, name it `parcel-box`.
2. Add `box` and `dashboard` to it.

Devices in the same Group can talk to each other, which should let the Freeboard (connected as `dashboard`) see `box`'s data. This is checked in the Dashboard guide, step 2: if it can't, that step says what to do instead.

✅ **Done when:** the Group lists both Devices.

### Step 5: Write a test Shadow by hand

This lets the Freeboard be built before the ESP32 code is ready.

1. Open the `box` Device → **Shadow**.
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

✅ **Done when:** opening the Shadow again shows these values.

### Step 6: Add the team

1. Add the code owner (and anyone who builds the Freeboard) to the project, if the portal lets you share it. Otherwise, the person with the account builds the Freeboard on it.

✅ **Done when:** whoever builds the Freeboard can open the `parcel-box` project.

---

## 4. Testing that the ESP32 reaches NETPIE (after #23)

1. Flash the ESP32 and open its serial monitor.
2. Type `STS,OCCUPIED,LID_CLOSED`.
3. In the portal, open `box`: it should show **online**, and its Shadow should say `"state": "OCCUPIED"`.

## 5. Things to know

- **Keys are secrets.** The repo is public. If `box`'s Token or Secret leaks, regenerate them in the portal and update `secrets.h`.
- **The Shadow survives.** If the ESP32 loses power, the Shadow keeps the last values; that is why the online/offline light uses `lastSeenAt`, not the badges.
- **Free plan limits:** NETPIE's free plan has a monthly message quota. The ESP32 writes `lastSeenAt` at most every 10 s to stay well inside it. If the portal shows a quota warning, tell the code owner.
