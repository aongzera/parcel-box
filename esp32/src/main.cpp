/*
 * The ESP32-S3 bridge: wires the board link (lib/bridge_link) to the STM32's
 * UART, and to the USB serial monitor so you can type the STM32's lines by
 * hand (product.md section 5). Each source gets its own link, so a half
 * typed line never mixes with the STM32's bytes, and each one's replies go
 * back where its lines came from.
 *
 * Every line on the STM32 link, both ways, ends in a checksum, `*cc`
 * (product.md section 5). Lines you type need none: type `BOOT` or
 * `EVT,1,DELIVERED` as they are. A typed line with a "*" must have the
 * right checksum, as the STM32's lines must.
 *
 * On the USB serial monitor:
 *   < line*cc       a line received intact from the STM32
 *   > ACK,n*cc      a reply sent to the STM32
 *   ACK,n*cc        a reply to a line you typed
 *   # dropped line  a line from the STM32, or typed, was too long, held a
 *                   non-printable byte (a backspace, say), came around
 *                   a UART receive error, or had a missing (STM32 only)
 *                   or wrong checksum, so it was ignored
 *   # queued EVT,...   an Event, stamped with the time it arrived and put
 *                   in the offline queue (lib/event_queue). A resent Event
 *                   (its ACK was lost) is ACKed again but not queued; type
 *                   BOOT first to start a fresh session.
 *   # upload EVT,<seq>,<OUTCOME> at <time | unknown>
 *                   an Event leaving the queue, oldest first, once its
 *                   `log` (and, on DELIVERED, `lastDeliveryAt`) was
 *                   published to the NETPIE Shadow (lib/event_log). Only
 *                   while NETPIE is connected and the Shadow's log has been
 *                   read back; otherwise it waits in the queue.
 *   # NETPIE shadow get / # NETPIE log restored (<n> lines)
 *                   the Shadow being read back after a (re)start, so the
 *                   first upload adds to its log instead of wiping it
 *   # Shadow reply missing or too large (>1024 B); Event uploads paused
 *                   the Shadow was asked for 3 times with no usable reply
 *                   (printed once)
 *   # Event hand-off full: dropped Event <seq>
 *                   the NETPIE task was too busy to take an Event from
 *                   loop() (32 waiting): it was not queued
 *   # NETPIE task not running: dropped Event <seq>
 *                   the NETPIE task or its queues couldn't be created at
 *                   boot, so no Event can be queued
 *   # Queue full: dropped Event <seq>
 *                   the queue was full, so its oldest Event was dropped
 *   # NETPIE connected / # NETPIE disconnected / # NETPIE connect failed (rc=n)
 *   # NETPIE shadow {"data":{...}}
 *                   a Box status or lastSeenAt update written to the NETPIE
 *                   Device Shadow (@shadow/data/update) from the background
 *                   NETPIE MQTT task (runs off loop() so DNS/TCP/MQTT never
 *                   blocks STM32 UART reads)
 *   # Telegram alert sent / # Telegram alert failed (HTTP <code>)
 *                   background Telegram Alert task outcome (runs off loop()
 *                   so HTTPS never blocks STM32 UART reads)
 *   # Telegram queue full: dropped alert
 *                   the Telegram Alert queue was full, so its oldest Alert
 *                   was dropped
 *   # WiFi connected / # WiFi disconnected
 *
 * A UART receive error on the STM32 link drops every line from the STM32
 * until it has been quiet for STM32_QUIET_MS: that is what catches most
 * lost bytes (a lost byte usually raises a framing or overrun error). The
 * checksum catches the flipped bits a UART can't see (8N1 has no parity):
 * one or two can't turn EVT,12 into EVT,92. It does not promise to catch
 * a lost byte on its own: "EVT,90,DELIVERED" and "EVT,9,DELIVERED" have
 * the same CRC. The STM32 resends what matters.
 *
 * WiFi and NTP start without waiting, while NETPIE MQTT and Telegram Alerts
 * run in dedicated FreeRTOS tasks off loop(). The ACKs never wait for them:
 * bridge_link ACKs each EVT before handing it on, and neither the queue,
 * the Shadow sync, nor Telegram talks to the STM32, so the STM32's outbox
 * keeps moving while the ESP32 is offline.
 *
 * Events cross from loop() to netpie_mqtt_task through a FreeRTOS queue
 * (event_handoff): loop() stamps each Event with its arrival time and sends
 * it without waiting; the task alone owns the offline queue, the recent-
 * Events log and PubSubClient, so none of them is shared between tasks.
 */
#include <Arduino.h>
#include <HTTPClient.h>
#include <PubSubClient.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/semphr.h>
#include <freertos/task.h>

#include <atomic>
#include <time.h>

#include "bridge_link.h"
#include "event_log.h"
#include "event_queue.h"
#include "event_time.h"
#include "secrets.h"
#include "shadow_status.h"
#include "telegram_alert.h"

/* UART1 to the STM32, 115200 8N1 (docs/pinmap.md). */
static const int STM32_RX_PIN = 18;   /* from Nucleo D8 (PA9, TX) */
static const int STM32_TX_PIN = 17;   /* to Nucleo D2 (PA10, RX) */
static const unsigned long LINK_BAUD = 115200;
/* Raised from the 256-byte default before Serial1.begin() as defense-in-depth
 * against brief scheduling stalls in loop(). */
static const size_t STM32_RX_BUFFER_BYTES = 1024;

static BridgeLink stm32_link;   /* lines from the STM32 */
static BridgeLink usb_link;     /* lines typed in the serial monitor */

/* After a receive error, how long the STM32 line must have no bytes before
 * lines from it are read again: many byte-times (one is ~87 us), so every
 * byte from around the error has been read by then. The STM32 sends each
 * line in one go, so this never splits a good one. */
static const unsigned long STM32_QUIET_MS = 10;

/* Set by Serial1's receive-error callback (any error type), which runs in
 * the UART event task, not in loop(): loop() passes it on to stm32_link. */
static std::atomic<bool> stm32_receive_error(false);

/* When a byte from the STM32, or a receive error, last came. */
static unsigned long stm32_last_activity_ms;

static void note_stm32_receive_error(hardwareSerial_error_t)
{
    stm32_receive_error = true;
}

static void pass_on_stm32_receive_error()
{
    if (stm32_receive_error.exchange(false)) {
        bridge_link_lost(&stm32_link);
        stm32_last_activity_ms = millis();
    }
}

/* NETPIE 2020 MQTT broker (product.md section 5, ADR 0003). Connect, keepalive,
 * and Shadow publishes run in netpie_mqtt_task so DNS lookups, TCP connects,
 * and CONNACK waits never stall loop() from draining the STM32 UART. Event
 * uploads and the Shadow read-back run there too, so PubSubClient is only
 * ever touched from one task. */
static const char *NETPIE_HOST = "mqtt.netpie.io";
static const uint16_t NETPIE_PORT = 1883;
static const uint32_t NETPIE_TCP_CONNECT_TIMEOUT_MS = 2000;
static const uint16_t NETPIE_SOCKET_TIMEOUT_S = 2;
static const uint32_t NETPIE_RECONNECT_INTERVAL_MS = 5000;
/* Stack size in bytes (portSTACK_TYPE is uint8_t on ESP32-S3): plain TCP
 * MQTT, Shadow JSON formatting, and Serial.printf fit in 6 KiB; 2 KiB more
 * for parsing the get-response inside mqtt.loop()'s callback (a 300-byte
 * line buffer, up to 16 nested JSON levels). The 615-byte Event payload is
 * static, in EventLog, not on this stack. */
static const uint32_t NETPIE_TASK_STACK_BYTES = 8192;
static const UBaseType_t NETPIE_TASK_PRIORITY = 1;
static const TickType_t NETPIE_TASK_POLL_TICKS = pdMS_TO_TICKS(50);

struct NetpieStatusItem {
    BridgeStatus status;
};

static QueueHandle_t netpie_status_queue = nullptr;

/* Events from loop() to netpie_mqtt_task, already stamped with their
 * arrival time. A FreeRTOS queue copies each item under its own lock, so
 * the one producer (loop(): both links' on_event run there) and the one
 * consumer (the task) never share memory. loop() sends with a 0-tick
 * timeout, so it never waits. The task empties it every pass (at most
 * NETPIE_TASK_POLL_TICKS apart, or after one blocking connect of a few
 * seconds), and a Lid cycle takes seconds, so 32 is far more than can
 * arrive in between. */
struct NetpieEventItem {
    BridgeEvent event;
    EventTime time;
};

static const UBaseType_t EVENT_HANDOFF_CAPACITY = 32;
static QueueHandle_t event_handoff = nullptr;

/* Owned exclusively by netpie_mqtt_task after setup() initializes them. */
static WiFiClient netpie_tcp;
static PubSubClient mqtt(netpie_tcp);
static bool mqtt_was_connected = false;
static bool mqtt_reconnect_waiting = false;
static uint32_t mqtt_last_attempt_ms = 0;

/* Box status and lastSeenAt sync to NETPIE's Device Shadow (lib/shadow_status),
 * owned exclusively by netpie_mqtt_task after setup(). */
static ShadowStatus shadow_status;

/* The Shadow's 10 most recent Events (lib/event_log), owned exclusively by
 * netpie_mqtt_task after setup(). */
static EventLog event_log;

static void reply_to_stm32(void *, const char *line)
{
    Serial1.print(line);
    Serial.print("> ");   /* mirror it, to watch the protocol */
    Serial.print(line);
}

static void mirror_stm32_line(void *, const char *line)
{
    Serial.print("< ");
    Serial.println(line);
}

static void reply_to_usb(void *, const char *line)
{
    Serial.print(line);
}

static void report_dropped_line(void *)
{
    Serial.println("# dropped line");
}

/* Events from both links, waiting to be uploaded (lib/event_queue). Owned
 * exclusively by netpie_mqtt_task after setup(): loop() reaches it only
 * through event_handoff. */
static EventQueue event_queue;

/* Seconds since 1970 once NTP has synced; before that, since boot. */
static int64_t read_clock(void *)
{
    return (int64_t)time(nullptr);
}

/* Telegram Alert delivery runs in its own FreeRTOS task so TLS handshakes
 * and HTTP requests never block loop() from draining the STM32 UART. */
struct TelegramAlertItem {
    BridgeOutcome outcome;
    EventTime time;
};

static const UBaseType_t TELEGRAM_QUEUE_CAPACITY = 16;
/* Stack size in bytes (portSTACK_TYPE is uint8_t on ESP32-S3): mbedTLS
 * handshakes require >= 8192 bytes of stack. */
static const uint32_t TELEGRAM_TASK_STACK_BYTES = 10240;
static const UBaseType_t TELEGRAM_TASK_PRIORITY = 1;
static const unsigned long TELEGRAM_HANDSHAKE_TIMEOUT_S = 5;
static const uint32_t TELEGRAM_CONNECT_TIMEOUT_MS = 5000;
static const uint16_t TELEGRAM_HTTP_TIMEOUT_MS = 5000;

static QueueHandle_t telegram_alert_queue = nullptr;
static SemaphoreHandle_t telegram_queue_mutex = nullptr;

/* Enqueues a Telegram Alert non-blockingly for accepted Events that warrant
 * one. Called once per unique Event from queue_event(), never on NETPIE
 * upload retries. */
static void enqueue_telegram_alert(BridgeOutcome outcome, EventTime time)
{
    if (!telegram_alert_should_send(outcome) ||
        telegram_alert_queue == nullptr ||
        telegram_queue_mutex == nullptr) {
        return;
    }

    TelegramAlertItem item = { outcome, time };
    bool dropped_alert = false;

    /* Guard only 0-tick queue mutations so keep-newest overflow cannot race
     * with telegram_alert_task()'s receive. No blocking I/O occurs under
     * this mutex, so loop() never blocks on WiFi/TLS/HTTP. */
    if (xSemaphoreTake(telegram_queue_mutex, portMAX_DELAY) == pdPASS) {
        if (xQueueSend(telegram_alert_queue, &item, 0) != pdPASS) {
            /* Keep-newest policy matching event_queue: drop oldest, push newest. */
            TelegramAlertItem dropped;
            if (xQueueReceive(telegram_alert_queue, &dropped, 0) == pdPASS) {
                dropped_alert = true;
            }
            if (xQueueSend(telegram_alert_queue, &item, 0) != pdPASS) {
                dropped_alert = true;
            }
        }
        xSemaphoreGive(telegram_queue_mutex);
    }

    if (dropped_alert) {
        Serial.println("# Telegram queue full: dropped alert");
    }
}

/* Sends a plain-language Telegram Alert over HTTPS (docs/guides/telegram.md).
 * Runs on telegram_alert_task with bounded timeouts so a failed or stalled
 * request logs and moves on without hanging or crashing. */
static void send_telegram_alert(BridgeOutcome outcome, EventTime time)
{
    if (TELEGRAM_BOT_TOKEN[0] == '\0' || TELEGRAM_CHAT_ID[0] == '\0') {
        Serial.println("# Telegram alert: missing bot token or chat ID");
        return;
    }

    char message[TELEGRAM_ALERT_MESSAGE_MAX];
    if (!telegram_alert_format_message(outcome, time, message, sizeof(message))) {
        Serial.println("# Telegram alert: failed to format message");
        return;
    }

    char url[TELEGRAM_ALERT_URL_MAX];
    if (!telegram_alert_build_url(TELEGRAM_BOT_TOKEN, TELEGRAM_CHAT_ID, message, url, sizeof(url))) {
        Serial.println("# Telegram alert: failed to build URL");
        return;
    }

    WiFiClientSecure client;
    /* Skip TLS certificate validation: mbedTLS rejects certificates before
     * NTP sync (RTC starts at 1970) and a pinned CA would break if Telegram
     * rotates its root CA. See docs/guides/telegram.md. */
    client.setInsecure();
    client.setHandshakeTimeout(TELEGRAM_HANDSHAKE_TIMEOUT_S);
    client.setConnectionTimeout(TELEGRAM_CONNECT_TIMEOUT_MS);

    HTTPClient http;
    http.setReuse(false);
    http.setConnectTimeout(TELEGRAM_CONNECT_TIMEOUT_MS);
    http.setTimeout(TELEGRAM_HTTP_TIMEOUT_MS);

    if (!http.begin(client, url)) {
        Serial.println("# Telegram alert: HTTP begin failed");
        return;
    }

    int code = http.GET();
    if (code == HTTP_CODE_OK) {
        Serial.println("# Telegram alert sent");
    } else {
        Serial.printf("# Telegram alert failed (HTTP %d)\n", code);
    }
    http.end();
}

static void telegram_alert_task(void *)
{
    for (;;) {
        TelegramAlertItem item;
        if (xQueuePeek(telegram_alert_queue, &item, portMAX_DELAY) != pdPASS) {
            continue;
        }
        while (WiFi.status() != WL_CONNECTED) {
            vTaskDelay(pdMS_TO_TICKS(500));
        }
        bool have_item = false;
        if (xSemaphoreTake(telegram_queue_mutex, portMAX_DELAY) == pdPASS) {
            have_item = (xQueueReceive(telegram_alert_queue, &item, 0) == pdPASS);
            xSemaphoreGive(telegram_queue_mutex);
        }
        if (have_item) {
            send_telegram_alert(item.outcome, item.time);
        }
    }
}

/* The link calls this the moment an EVT line arrives, after it has ACKed
 * it, so the Event and its Alert are stamped once with the arrival time. */
static void queue_event(void *, BridgeEvent event)
{
    EventTime arrived = event_time_from_clock(read_clock(nullptr));
    NetpieEventItem item = { event, arrived };
    Serial.printf("# queued EVT,%lu,%s\n", (unsigned long)event.seq,
                  bridge_outcome_name(event.outcome));
    /* 0 ticks: loop() never waits on the NETPIE task. */
    if (event_handoff == nullptr) {
        Serial.printf("# NETPIE task not running: dropped Event %lu\n",
                      (unsigned long)event.seq);
    } else if (xQueueSend(event_handoff, &item, 0) != pdPASS) {
        Serial.printf("# Event hand-off full: dropped Event %lu\n",
                      (unsigned long)event.seq);
    }
    enqueue_telegram_alert(event.outcome, arrived);
}

/* Runs on netpie_mqtt_task: move every Event loop() handed over into the
 * offline queue, keeping the time it arrived. */
static void drain_event_handoff()
{
    NetpieEventItem item;
    while (xQueueReceive(event_handoff, &item, 0) == pdPASS) {
        event_queue_push_at(&event_queue, item.event, item.time);
    }
}

/* event_queue's upload, on netpie_mqtt_task: one Event per call, true only
 * once PubSubClient accepted the Shadow write (lib/event_log). It waits in
 * the queue while NETPIE is down or the Shadow's log hasn't been read back
 * yet. */
static bool upload_event(void *, const QueuedEvent *queued)
{
    char time_text[EVENT_TIME_TEXT_MAX];

    if (!mqtt.connected() ||
        !event_log_upload(&event_log, queued->event.outcome, queued->time)) {
        return false;   /* stays in the queue; retried later */
    }
    event_time_format(queued->time, time_text);
    Serial.printf("# upload EVT,%lu,%s at %s\n", (unsigned long)queued->event.seq,
                  bridge_outcome_name(queued->event.outcome), time_text);
    return true;
}

static bool publish_event_log(void *, const char *payload)
{
    if (!mqtt.connected()) {
        return false;
    }
    if (!mqtt.publish(SHADOW_UPDATE_TOPIC, payload)) {
        Serial.println("# NETPIE shadow publish failed");
        return false;
    }
    Serial.print("# NETPIE shadow ");
    Serial.println(payload);
    return true;
}

static bool request_shadow_get(void *)
{
    if (!mqtt.connected() || !mqtt.publish(EVENT_LOG_GET_TOPIC, "")) {
        return false;
    }
    Serial.println("# NETPIE shadow get");
    return true;
}

/* PubSubClient's callback: runs inside mqtt.loop(), on netpie_mqtt_task. */
static void on_mqtt_message(char *topic, uint8_t *payload, unsigned int length)
{
    if (strcmp(topic, EVENT_LOG_GET_RESPONSE_TOPIC) != 0) {
        return;
    }
    if (event_log_restore(&event_log, (const char *)payload, length)) {
        char text[EVENT_LOG_TEXT_MAX];
        event_log_text(&event_log, text);
        Serial.printf("# NETPIE log restored (%lu lines)\n",
                      (unsigned long)event_log.count);
        if (text[0] != '\0') {
            Serial.println(text);
        }
        event_queue_retry_now(&event_queue);   /* upload now, not in 5 s */
    } else if (!event_log_ready(&event_log)) {
        Serial.println("# NETPIE shadow get: unreadable reply");
    }
}

static void report_queue_full(void *, const QueuedEvent *dropped)
{
    Serial.printf("# Queue full: dropped Event %lu\n",
                  (unsigned long)dropped->event.seq);
}

/* Print each change of the WiFi connection, for the debug log. */
static bool wifi_was_connected = false;

static void report_wifi_changes()
{
    bool connected = WiFi.status() == WL_CONNECTED;
    if (connected != wifi_was_connected) {
        wifi_was_connected = connected;
        Serial.println(connected ? "# WiFi connected" : "# WiFi disconnected");
    }
}

static bool publish_shadow_status(void *, const char *payload)
{
    if (!mqtt.connected()) {
        return false;
    }
    if (!mqtt.publish(SHADOW_UPDATE_TOPIC, payload)) {
        Serial.println("# NETPIE shadow publish failed");
        return false;
    }
    Serial.printf("# NETPIE shadow %s\n", payload);
    return true;
}

static void forward_status(void *, BridgeStatus status)
{
    if (netpie_status_queue == nullptr) {
        return;
    }
    NetpieStatusItem item = { status };
    /* Length-1 queue + overwrite: strictly non-blocking (0 ticks) and atomic
     * inside FreeRTOS, so loop() never stalls and netpie_mqtt_task always gets
     * the latest Box status even while mqtt.connect() is in progress. */
    (void)xQueueOverwrite(netpie_status_queue, &item);
}

static void drain_status_queue()
{
    NetpieStatusItem item;
    while (xQueueReceive(netpie_status_queue, &item, 0) == pdPASS) {
        shadow_status_on_sts(&shadow_status, item.status, (uint32_t)millis());
    }
}

/* Runs on netpie_mqtt_task. Keeps the MQTT connection to NETPIE alive;
 * reconnect attempts wait NETPIE_RECONNECT_INTERVAL_MS after a failure or
 * unexpected drop, and fire at once when WiFi comes back. */
static void maintain_mqtt(uint32_t now_ms)
{
    if (WiFi.status() != WL_CONNECTED) {
        if (mqtt_was_connected) {
            mqtt_was_connected = false;
            netpie_tcp.stop();
            Serial.println("# NETPIE disconnected");
        }
        mqtt_reconnect_waiting = false;
        return;
    }

    if (mqtt.connected()) {
        mqtt.loop();
        if (!mqtt.connected()) {
            mqtt_was_connected = false;
            mqtt_reconnect_waiting = true;
            /* Stamp after mqtt.loop() returns so a socket timeout doesn't
             * eat into the reconnect backoff window. */
            mqtt_last_attempt_ms = (uint32_t)millis();
            Serial.println("# NETPIE disconnected");
        }
        return;
    }

    if (mqtt_was_connected) {
        mqtt_was_connected = false;
        mqtt_reconnect_waiting = true;
        mqtt_last_attempt_ms = now_ms;
        Serial.println("# NETPIE disconnected");
    }

    if (mqtt_reconnect_waiting &&
        (uint32_t)(now_ms - mqtt_last_attempt_ms) < NETPIE_RECONNECT_INTERVAL_MS) {
        return;
    }

    if (mqtt.connect(NETPIE_CLIENT_ID, NETPIE_TOKEN, NETPIE_SECRET)) {
        mqtt_was_connected = true;
        mqtt_reconnect_waiting = false;
        Serial.println("# NETPIE connected");
        shadow_status_on_connect(&shadow_status);
        /* Clean session: subscribe again, then (from event_log_tick) ask
         * for the Shadow if it hasn't been read back yet. Without the
         * subscription the reply would never come, so start over. */
        if (!mqtt.subscribe(EVENT_LOG_GET_RESPONSE_TOPIC)) {
            Serial.println("# NETPIE subscribe failed");
            mqtt.disconnect();
            return;
        }
        event_log_on_connect(&event_log);
        event_queue_retry_now(&event_queue);   /* upload now, not in 5 s */
    } else {
        /* Stamp after mqtt.connect() returns so a slow DNS or TCP timeout
         * never shrinks or skips the 5 s reconnect backoff window. */
        mqtt_last_attempt_ms = (uint32_t)millis();
        mqtt_reconnect_waiting = true;
        Serial.printf("# NETPIE connect failed (rc=%d)\n", mqtt.state());
    }
}

/* Runs on netpie_mqtt_task. Uploads wait for the Shadow's reply, so say
 * once, plainly, when it isn't coming instead of stalling silently. */
static void warn_if_shadow_reply_missing()
{
    static bool warned = false;
    if (!warned &&
        event_log_gets_unanswered(&event_log) >= EVENT_LOG_GET_WARN_AFTER) {
        warned = true;
        Serial.printf("# Shadow reply missing or too large (>%u B); "
                      "Event uploads paused\n",
                      (unsigned)EVENT_LOG_MQTT_BUFFER_BYTES);
    }
}

static void netpie_mqtt_task(void *)
{
    for (;;) {
        NetpieStatusItem item;
        if (xQueueReceive(netpie_status_queue, &item, NETPIE_TASK_POLL_TICKS) == pdPASS) {
            shadow_status_on_sts(&shadow_status, item.status, (uint32_t)millis());
        }
        drain_event_handoff();
        maintain_mqtt((uint32_t)millis());
        /* Pick up any STS or Event that arrived while maintain_mqtt() was
         * blocked in DNS, TCP connect, or CONNACK before publishing to the
         * Shadow. */
        drain_status_queue();
        drain_event_handoff();
        shadow_status_tick(&shadow_status, (uint32_t)millis());
        if (mqtt.connected()) {
            event_log_tick(&event_log, (uint32_t)millis());
        }
        warn_if_shadow_reply_missing();
        /* At most one Event upload per pass. */
        event_queue_tick(&event_queue, (uint32_t)millis());
    }
}

void setup()
{
    BridgeLinkOutputs from_stm32 = {};
    BridgeLinkOutputs from_usb = {};
    EventQueueOutputs queue_outputs = {};
    ShadowStatusOutputs shadow_outputs = {};
    EventLogOutputs event_log_outputs = {};

    Serial.begin(LINK_BAUD);
    Serial1.setRxBufferSize(STM32_RX_BUFFER_BYTES);
    Serial1.begin(LINK_BAUD, SERIAL_8N1, STM32_RX_PIN, STM32_TX_PIN);
    Serial1.onReceiveError(note_stm32_receive_error);

    /* Neither waits: WiFi connects, and NTP syncs, in the background. Until
     * NTP syncs, Events are stamped "unknown" (lib/event_queue/event_time.h)
     * and lastSeenAt is not written (lib/shadow_status/shadow_status.h). */
    WiFi.mode(WIFI_STA);
    WiFi.setAutoReconnect(true);
    WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
    configTime(0, 0, "pool.ntp.org", "time.google.com");   /* UTC */

    netpie_tcp.setConnectionTimeout(NETPIE_TCP_CONNECT_TIMEOUT_MS);
    mqtt.setServer(NETPIE_HOST, NETPIE_PORT);
    mqtt.setSocketTimeout(NETPIE_SOCKET_TIMEOUT_S);
    mqtt.setCallback(on_mqtt_message);
    /* The 256-byte default can't hold the log (see event_log.h for the
     * worst case: 640 bytes out, 846 in). */
    if (!mqtt.setBufferSize(EVENT_LOG_MQTT_BUFFER_BYTES)) {
        Serial.printf("# NETPIE MQTT buffer of %u B could not be allocated: "
                      "the Shadow reply and Event uploads won't fit\n",
                      (unsigned)EVENT_LOG_MQTT_BUFFER_BYTES);
    }

    shadow_outputs.clock_s = read_clock;
    shadow_outputs.publish = publish_shadow_status;
    shadow_status_init(&shadow_status, shadow_outputs);

    event_log_outputs.publish_update = publish_event_log;
    event_log_outputs.request_get = request_shadow_get;
    event_log_init(&event_log, event_log_outputs);

    /* Before the task starts: it owns the queue from then on. */
    queue_outputs.clock_s = read_clock;
    queue_outputs.upload = upload_event;
    queue_outputs.on_dropped = report_queue_full;
    event_queue_init(&event_queue, queue_outputs);

    netpie_status_queue = xQueueCreate(1, sizeof(NetpieStatusItem));
    event_handoff = xQueueCreate(EVENT_HANDOFF_CAPACITY, sizeof(NetpieEventItem));
    bool netpie_started = false;
    if (netpie_status_queue == nullptr || event_handoff == nullptr) {
        Serial.println("# NETPIE queue creation failed");
    } else if (xTaskCreate(netpie_mqtt_task, "netpie_mqtt",
                           NETPIE_TASK_STACK_BYTES, nullptr,
                           NETPIE_TASK_PRIORITY, nullptr) != pdPASS) {
        Serial.println("# NETPIE MQTT task creation failed");
    } else {
        netpie_started = true;
    }
    if (!netpie_started) {
        /* Null queues make forward_status() and queue_event() drop. */
        if (netpie_status_queue != nullptr) {
            vQueueDelete(netpie_status_queue);
            netpie_status_queue = nullptr;
        }
        if (event_handoff != nullptr) {
            vQueueDelete(event_handoff);
            event_handoff = nullptr;
        }
    }

    telegram_alert_queue = xQueueCreate(TELEGRAM_QUEUE_CAPACITY,
                                        sizeof(TelegramAlertItem));
    telegram_queue_mutex = xSemaphoreCreateMutex();
    if (telegram_alert_queue == nullptr || telegram_queue_mutex == nullptr) {
        Serial.println("# Telegram alert queue creation failed");
        if (telegram_alert_queue != nullptr) {
            vQueueDelete(telegram_alert_queue);
            telegram_alert_queue = nullptr;
        }
        if (telegram_queue_mutex != nullptr) {
            vSemaphoreDelete(telegram_queue_mutex);
            telegram_queue_mutex = nullptr;
        }
    } else if (xTaskCreate(telegram_alert_task, "telegram_alert",
                           TELEGRAM_TASK_STACK_BYTES, nullptr,
                           TELEGRAM_TASK_PRIORITY, nullptr) != pdPASS) {
        Serial.println("# Telegram alert task creation failed");
        vQueueDelete(telegram_alert_queue);
        telegram_alert_queue = nullptr;
        vSemaphoreDelete(telegram_queue_mutex);
        telegram_queue_mutex = nullptr;
    }

    from_stm32.write_line = reply_to_stm32;
    from_stm32.on_event = queue_event;
    from_stm32.on_status = forward_status;
    from_stm32.on_line = mirror_stm32_line;
    from_stm32.on_dropped = report_dropped_line;
    bridge_link_init(&stm32_link, from_stm32);

    from_usb.write_line = reply_to_usb;
    from_usb.on_event = queue_event;   /* typed Events join the same queue */
    from_usb.on_status = forward_status;
    from_usb.on_dropped = report_dropped_line;
    bridge_link_init(&usb_link, from_usb);
    /* Typed lines only: the STM32 link always needs the checksum. */
    bridge_link_allow_lines_without_checksum(&usb_link);

    Serial.println("# ESP32 bridge ready");
}

void loop()
{
    /* A receive error is reported after the bytes around it may already be
     * buffered, or partly read, so it doesn't mark the gap's exact place:
     * the link drops every line from here until the line is quiet. That
     * may drop good lines too, which is safe (an EVT or BOOT is resent
     * within 1 s, an STS repeats). It is checked before every byte so as
     * few bytes as possible are read past an error before it is noticed. */
    pass_on_stm32_receive_error();
    while (Serial1.available() > 0) {
        bridge_link_feed(&stm32_link, (uint8_t)Serial1.read());
        stm32_last_activity_ms = millis();
        pass_on_stm32_receive_error();
    }
    pass_on_stm32_receive_error();
    if (millis() - stm32_last_activity_ms >= STM32_QUIET_MS) {
        bridge_link_quiet(&stm32_link);   /* does nothing unless discarding */
    }
    while (Serial.available() > 0) {
        bridge_link_feed(&usb_link, (uint8_t)Serial.read());
    }
    report_wifi_changes();
    /* Event uploads run on netpie_mqtt_task, so loop() never waits on the
     * network. */
}
