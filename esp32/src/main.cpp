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
 *                   an Event leaving the queue, oldest first. Only while
 *                   WiFi is connected; otherwise it waits in the queue.
 *   # Queue full: dropped Event <seq>
 *                   the queue was full, so its oldest Event was dropped
 *   # Telegram alert sent / # Telegram alert failed (HTTP <code>)
 *                   background Telegram Alert task outcome (runs off loop()
 *                   so HTTPS never blocks STM32 UART reads)
 *   # Telegram queue full: dropped alert
 *                   the Telegram Alert queue was full, so its oldest Alert
 *                   was dropped
 *   # forward STS,...  a changed Box status, to forward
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
 * WiFi and NTP start in setup() without waiting for either, and reconnect
 * by themselves. The ACKs never wait for them: bridge_link ACKs each EVT
 * before handing it on, and the queue never talks to the STM32, so the
 * STM32's outbox keeps moving while the ESP32 is offline.
 *
 * The upload is a stub until #8 (NETPIE): it only prints the
 * "# upload ..." line, and succeeds only while WiFi is connected. Box
 * status forwarding is a stub too, until #23: it only prints
 * "# forward STS,...".
 */
#include <Arduino.h>
#include <HTTPClient.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/semphr.h>
#include <freertos/task.h>

#include <atomic>
#include <time.h>

#include "bridge_link.h"
#include "event_queue.h"
#include "event_time.h"
#include "secrets.h"
#include "telegram_alert.h"

/* UART1 to the STM32, 115200 8N1 (docs/pinmap.md). */
static const int STM32_RX_PIN = 18;   /* from Nucleo D8 (PA9, TX) */
static const int STM32_TX_PIN = 17;   /* to Nucleo D2 (PA10, RX) */
static const unsigned long LINK_BAUD = 115200;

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

/* The last Box status printed. Only a change is printed; #23 must still
 * update last-seen on every STS (heartbeat). */
static bool status_known = false;
static BridgeStatus last_status;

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

/* Events from both links, waiting to be uploaded (lib/event_queue). */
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
    Serial.printf("# queued EVT,%lu,%s\n", (unsigned long)event.seq,
                  bridge_outcome_name(event.outcome));
    event_queue_push(&event_queue, event);
    enqueue_telegram_alert(event.outcome, arrived);
}

/* A stub until #8. The real NETPIE Shadow write goes here: one Event per call,
 * returning true only once it is stored. It runs inside loop(), so keep it
 * short (a timeout well under a second) or make it asynchronous; see the
 * note in event_queue.h. */
static bool upload_event(void *, const QueuedEvent *queued)
{
    char time_text[EVENT_TIME_TEXT_MAX];

    if (WiFi.status() != WL_CONNECTED) {
        return false;   /* stays in the queue; retried later */
    }
    event_time_format(queued->time, time_text);
    Serial.printf("# upload EVT,%lu,%s at %s\n", (unsigned long)queued->event.seq,
                  bridge_outcome_name(queued->event.outcome), time_text);
    return true;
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
        if (connected) {
            event_queue_retry_now(&event_queue);   /* drain now, not in 5 s */
        }
    }
}

static void print_status_if_changed(void *, BridgeStatus status)
{
    if (status_known && status.occupied == last_status.occupied &&
        status.lid_open == last_status.lid_open) {
        return;   /* a heartbeat */
    }
    status_known = true;
    last_status = status;
    Serial.printf("# forward STS,%s,%s\n",
                  status.occupied ? "OCCUPIED" : "EMPTY",
                  status.lid_open ? "LID_OPEN" : "LID_CLOSED");
}

void setup()
{
    BridgeLinkOutputs from_stm32 = {};
    BridgeLinkOutputs from_usb = {};
    EventQueueOutputs queue_outputs = {};

    Serial.begin(LINK_BAUD);
    Serial1.begin(LINK_BAUD, SERIAL_8N1, STM32_RX_PIN, STM32_TX_PIN);
    Serial1.onReceiveError(note_stm32_receive_error);

    /* Neither waits: WiFi connects, and NTP syncs, in the background. Until
     * NTP syncs, Events are stamped "unknown" (lib/event_queue/event_time.h). */
    WiFi.mode(WIFI_STA);
    WiFi.setAutoReconnect(true);
    WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
    configTime(0, 0, "pool.ntp.org", "time.google.com");   /* UTC */

    queue_outputs.clock_s = read_clock;
    queue_outputs.upload = upload_event;
    queue_outputs.on_dropped = report_queue_full;
    event_queue_init(&event_queue, queue_outputs);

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
    from_stm32.on_status = print_status_if_changed;
    from_stm32.on_line = mirror_stm32_line;
    from_stm32.on_dropped = report_dropped_line;
    bridge_link_init(&stm32_link, from_stm32);

    from_usb.write_line = reply_to_usb;
    from_usb.on_event = queue_event;   /* typed Events join the same queue */
    from_usb.on_status = print_status_if_changed;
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
    /* At most one upload per pass, so the UART is read again soon. */
    event_queue_tick(&event_queue, millis());
}
