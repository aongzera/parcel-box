# Dashboard: the Owner's window into the Box (NETPIE Freeboard)

> **Who this is for:** anyone on the team. No code: you drag widgets and paste short expressions.
> **Related tickets:** [#34 Freeboard](https://github.com/aongzera/parcel-box/issues/34) · [#23](https://github.com/aongzera/parcel-box/issues/23) · [#8](https://github.com/aongzera/parcel-box/issues/8)
> **Read first:** [netpie.md](netpie.md), steps 1–5. The Dashboard reads everything from the `box` Device's Shadow.

---

## 1. What is the Dashboard?

A **Freeboard** in the NETPIE portal that shows what the Box is doing **right now** and the **last few Events**. It looks roughly like this:

```
┌──────────────────────────────────────────────┐
│  Smart Parcel Box                  ● online  │
│                                              │
│  [ OCCUPIED ]   [ LID CLOSED ]               │
│  Last Delivery: 29 Nov 14:32                 │
│                                              │
│  Recent Events                               │
│  29 Nov 14:32  DELIVERED                     │
│  29 Nov 12:10  OPENED_EMPTY                  │
│  29 Nov 09:05  COLLECTED                     │
└──────────────────────────────────────────────┘
```

It is **read-only**: no buttons, no switches. The Box logic lives in the STM32, never in the Dashboard (ADR 0001).

## 2. Why do we need it?

- **It's what the Owner (and the graders) see.** The badge flipping from Empty to Occupied the moment a parcel drops in is the demo's "wow" moment.
- **Telegram says something happened; the Dashboard says how things are now.** "Is there a parcel in my Box right now?" is answered here.
- **It proves the cloud part works**, which the course requires.
- **It shows whether the Box is alive.** If the Box loses power or WiFi, the light goes offline, so silence isn't mistaken for "nothing happened".

---

## 3. Step by step

| # | Step | Time |
|---|---|---|
| 1 | Create the Freeboard | 5 min |
| 2 | Add the datasources (the Shadow and a clock) | 20 min |
| 3 | Empty/Occupied and Lid badges | 30 min |
| 4 | Last Delivery and recent Events | 20 min |
| 5 | Online/offline light | 30 min |
| 6 | Share it and export it | 15 min |

You can do all of it **before the ESP32 code exists**, using the test Shadow from [netpie.md step 5](netpie.md#step-5-write-a-test-shadow-by-hand). Change the Shadow by hand in the portal and watch the widgets react.

### Step 1: Create the Freeboard

1. In the `parcel-box` project, open **Freeboard → Create**, name it `Smart Parcel Box`.

✅ **Done when:** an empty Freeboard is open in edit mode.

### Step 2: Add the datasources

**The Shadow:**
1. **Datasource → Add**, type **NETPIE2020** (the one from the labs).
2. Name it `box`. Fill in the **`dashboard`** Device's Client ID and Token (not `box`'s, see [netpie.md step 3](netpie.md#step-3-create-the-two-devices)).
3. Save. Open the datasource's value view and check you can see `box`'s Shadow fields (`state`, `lid`, …).
   - **If you only see the `dashboard` Device's own (empty) Shadow:** the datasource reads only the Device whose keys it has. Try the datasource with `box`'s keys instead, then watch the ESP32's serial monitor or the portal for `box` going offline/online repeatedly. If it does, the two can't share keys: tell the code owner, and they will make the ESP32 also publish the same fields to the `dashboard` Device (a small code change).
4. Write down which way worked in the ticket, so the next steps use the right paths.

**A clock** (for the online light):
1. **Datasource → Add**, type **Clock**, name it `clock`, refresh every **1** second.

✅ **Done when:** the `box` datasource shows `"state": "EMPTY"` from the test Shadow, and `clock` ticks.

In the steps below, a value is written like `datasources["box"]["shadow"]["state"]`. Use the paths the datasource's value view actually shows, if they differ.

### Step 3: Empty/Occupied and Lid badges

1. **Add Pane**, title `Box`.
2. In it, add a **Text** widget, title `Box`, value:
   ```js
   datasources["box"]["shadow"]["state"]
   ```
3. Add an **Indicator Light** widget, title `Occupied`, value:
   ```js
   datasources["box"]["shadow"]["state"] === "OCCUPIED"
   ```
   On text `OCCUPIED`, off text `EMPTY`.
4. Add another **Indicator Light**, title `Lid`, value:
   ```js
   datasources["box"]["shadow"]["lid"] === "OPEN"
   ```
   On text `LID OPEN`, off text `LID CLOSED`.

✅ **Done when:** changing `state` to `OCCUPIED`, or `lid` to `OPEN`, in the portal's Shadow editor changes the widgets within a couple of seconds, with no refresh.

### Step 4: Last Delivery and recent Events

1. Add a **Text** widget, title `Last Delivery`, value:
   ```js
   datasources["box"]["shadow"]["lastDeliveryAt"]
   ```
2. Add an **HTML** widget, title `Recent Events`, value (this keeps one Event per line):
   ```js
   "<pre style='margin:0'>" + (datasources["box"]["shadow"]["log"] || "No Events yet") + "</pre>"
   ```

✅ **Done when:** the two test Events from the test Shadow show on separate lines, newest at the top.

### Step 5: Online/offline light

The Box is **online** if `lastSeenAt` is less than 30 s old. This must be re-checked every second even when no data arrives (if the Box dies, nothing new arrives), which is why the expression also reads `clock`: Freeboard re-runs it each time the clock ticks.

1. **Add Pane**, title `Connection`. Add an **Indicator Light**, title `Box`, value:
   ```js
   datasources["clock"]["numeric_value"] - (datasources["box"]["shadow"]["lastSeenAt"] || 0) < 30000
   ```
   On text `online`, off text `offline`.
2. Add a **Text** widget under it, title `Last seen`, value:
   ```js
   var t = datasources["box"]["shadow"]["lastSeenAt"];
   return t ? new Date(t).toLocaleString("th-TH") : "never";
   ```

✅ **Done when:**
- With `lastSeenAt` at `0` the light says **offline**.
- Set `lastSeenAt` in the Shadow to the current time in ms (open [currentmillis.com](https://currentmillis.com) and copy the number): it says **online**, and about 30 s later **offline** by itself.

### Step 6: Share it and export it

1. Look for Freeboard's **share / public** setting, so the Dashboard opens from a link without logging in. If there isn't one, the demo uses a laptop logged in to the portal; write that in the ticket.
2. Click **Export** (or **Save to file**) and send the file to the code owner, who commits it as `cloud/freeboard.json`.
3. Test the Dashboard on a phone.

✅ **Done when:** the link (or the logged-in laptop) shows the Dashboard on a phone, and `cloud/freeboard.json` is committed.
