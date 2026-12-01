# Dashboard: the Owner's window into the Box (NETPIE Dashboard)

> **Who this is for:** anyone on the team. No code: you add widgets and paste short expressions.
> **Related tickets:** [#34 Dashboard](https://github.com/aongzera/parcel-box/issues/34) · [#23](https://github.com/aongzera/parcel-box/issues/23) · [#8](https://github.com/aongzera/parcel-box/issues/8)
> **Read first:** [netpie.md](netpie.md), steps 1–4. The Dashboard reads everything from the `box` Device's Shadow.
> **Checked against:** NETPIE's manual, [Dashboard](https://docs.netpie.io/dashboard.html), on 1 Dec 2026.

---

## 1. What is the Dashboard?

A **NETPIE Dashboard** (in the portal: Console → Dashboard) that shows what the Box is doing **right now** and the **last few Events**. It looks roughly like this:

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

It is **read-only**: no buttons, toggles or sliders. The Box logic lives in the STM32, never in the Dashboard (ADR 0001).

> Older NETPIE material calls this **Freeboard** and has you add "datasources" with a Device's keys. The current portal works differently: you add the `box` Device to the Dashboard with **Read Shadow** permission, and widgets refer to it as `#["box"]`.

## 2. Why do we need it?

- **It's what the Owner (and the graders) see.** The badge flipping from Empty to Occupied the moment a parcel drops in is the demo's "wow" moment.
- **Telegram says something happened; the Dashboard says how things are now.** "Is there a parcel in my Box right now?" is answered here.
- **It proves the cloud part works**, which the course requires.
- **It shows whether the Box is alive.** If the Box loses power or WiFi, the light goes offline, so silence isn't mistaken for "nothing happened".

---

## 3. Step by step

| # | Step | Time |
|---|---|---|
| 1 | Create the Dashboard | 5 min |
| 2 | Give it the `box` Device (Read Shadow) | 10 min |
| 3 | Empty/Occupied and Lid badges | 30 min |
| 4 | Last Delivery and recent Events | 20 min |
| 5 | Online/offline light | 30 min |
| 6 | Export it and test on a phone | 15 min |

You can do all of it **before the ESP32 code exists**: use the test Shadow from [netpie.md step 4](netpie.md#step-4-write-a-test-shadow-by-hand), or run the simulator from [step 6](netpie.md#step-6-run-the-box-simulator-optional-for-building-the-dashboard) and press keys.

> ⚠️ **The Dashboard doesn't save by itself.** After any change, click **Save** (top right) before leaving the page, or the change is lost.

### Step 1: Create the Dashboard

1. In the `parcel-box` project, open **Console → Dashboard** and click **Create** (top right).
2. Dashboard Name `Smart Parcel Box`, Description `Live Box status for the Owner`. Click **SAVE**.
3. Click the new Dashboard in the list to open it.

✅ **Done when:** the empty `Smart Parcel Box` Dashboard is open, and its status at the top says **Connected** (green).

### Step 2: Give it the `box` Device

1. Open the Dashboard's **Setting** tab and click **Add device**.
2. Device: `box`. Alias: `box` (keep it exactly `box`: every expression below uses it).
3. Privileges: tick **Read Shadow** only. Leave Write Shadow, Publish Message and the rest unticked, so the Dashboard can't change anything.
4. Click **SAVE**.

✅ **Done when:** `box` is in the Dashboard's device list with Read Shadow.

### Step 3: Empty/Occupied and Lid badges

In the **Dashboard** tab, click **Edit**, then **Add Panel**. Use the panel's settings button to title it `Box`. Then use the panel's **Add Widget** button for each widget below, and click **Done** after each.

In any field with the ⚡ sign or a **+ Device** button, typing `#` lists the Device's fields for you, so you don't have to type the whole path.

1. **Indicator Light**, TITLE `Occupied`, ON TEXT `OCCUPIED`, OFF TEXT `EMPTY`, LIGHT STATE:
   ```js
   #["box"]["shadow"]["state"] == "OCCUPIED"
   ```
2. **Indicator Light**, TITLE `Lid`, ON TEXT `LID OPEN`, OFF TEXT `LID CLOSED`, LIGHT STATE:
   ```js
   #["box"]["shadow"]["lid"] == "OPEN"
   ```
3. Click **Save** (top right).

If LIGHT STATE won't accept the `== "…"` part, use a **Text** widget instead, with VALUE `#["box"]["shadow"]["state"]` (and one for `lid`), SIZE **Big**. It shows the word itself, which is just as clear.

✅ **Done when:** changing `state` to `OCCUPIED`, or `lid` to `OPEN` (in the Shadow tab, or with the simulator's `d` / `l`), changes the widgets within a couple of seconds, with no page refresh.

### Step 4: Last Delivery and recent Events

Click **Edit**, and in the `Box` panel:

1. **Text** widget, TITLE `Last Delivery`, VALUE:
   ```js
   #["box"]["shadow"]["lastDeliveryAt"]
   ```
2. **HTML** widget (title it `Recent Events` in its HTML, since HTML widgets have no TITLE field), Height Blocks **4**, HTML:
   ```html
   <b>Recent Events</b>
   <pre style="margin:6px 0 0; white-space:pre-wrap">${#["box"]["shadow"]["log"]}</pre>
   ```
   The `<pre>` keeps one Event per line. In an HTML widget, a Shadow value goes inside `${ … }`.
3. Click **Save**.

The ESP32 writes the times already formatted in Thai time (`29 Nov 14:32`), or `time unknown` before its clock syncs, so the Dashboard shows the text as it is.

✅ **Done when:** the two test Events show on separate lines, newest at the top.

### Step 5: Online/offline light

The Box is **online** if `lastSeenAt` is less than 30 s old. This has to be re-checked every second even when nothing new arrives (a dead Box sends nothing), so this widget runs its own 1-second timer.

1. Click **Edit**, **Add Panel**, title it `Connection`.
2. Add an **HTML** widget, Height Blocks **2**, HTML:
   ```html
   <div id="boxConn" style="font-size:22px; font-weight:bold">…</div>
   <div id="boxSeen" style="color:#888"></div>
   <script>
     var boxSeenAt = Number(${#["box"]["shadow"]["lastSeenAt"]}) || 0;
     function boxShow() {
       var online = boxSeenAt > 0 && Date.now() - boxSeenAt < 30000;
       document.getElementById("boxConn").textContent = online ? "🟢 online" : "⚪ offline";
       document.getElementById("boxSeen").textContent = "Last seen: " +
         (boxSeenAt ? new Date(boxSeenAt).toLocaleString("th-TH") : "never");
     }
     clearInterval(window.boxConnTimer);
     window.boxConnTimer = setInterval(boxShow, 1000);
     boxShow();
   </script>
   ```
3. Click **Save**.

✅ **Done when:**
- With `lastSeenAt` at `0` it says **offline**, "Last seen: never".
- Set `lastSeenAt` to the current time in ms (copy the number from [currentmillis.com](https://currentmillis.com)), or start the simulator: it says **online**.
- About 30 s after that (or after the simulator's `x`), it says **offline** by itself, without a refresh.

**If the script doesn't run** (the text stays `…`), use the portal's own connection status instead: an **Indicator Light**, TITLE `Box`, ON TEXT `online`, OFF TEXT `offline`, LIGHT STATE `#["box"]["status"]` (1 while `box` is connected to NETPIE). It reacts to the ESP32's connection, not its heartbeat, so it can lag a little more when the Box dies. Tell the code owner which one you used.

### Step 6: Export it and test on a phone

1. Open the **⋯** menu (top right) → **Export**, and send the JSON file to the code owner, who commits it as `cloud/dashboard.json`. (**Import** in the same menu rebuilds the Dashboard from it.)
2. Open the Dashboard on a phone, logged in to the portal. For the demo, **⋯ → Enter fullscreen** hides the portal around it.
3. If the portal offers a public / share link for Dashboards, try it; otherwise the demo uses a phone or laptop logged in to the portal. Write which in #34.

✅ **Done when:** the Dashboard works on a phone, and `cloud/dashboard.json` is committed.

---

## 4. When something goes wrong

| Problem | Fix |
|---|---|
| Widgets show nothing | Step 2: is `box` added with **Read Shadow**, alias exactly `box`? Type `#` in the field and pick the path from the list. |
| My changes disappeared | You left without clicking **Save** (top right). |
| Status at the top says **Disconnected** | Check your internet; the Dashboard can't reach NETPIE. |
| Always "offline" | The ESP32 isn't writing `lastSeenAt` yet (that's #23), it hasn't synced NTP, or your device's clock is wrong. |
| Events run together on one line | Use the **HTML** widget with `<pre>`, not a Text widget. |
