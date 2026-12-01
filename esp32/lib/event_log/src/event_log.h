/*
 * The recent-Events log on the NETPIE Device Shadow (product.md section 5,
 * "Cloud", ADR 0003): the ESP32 keeps the EVENT_LOG_LINES most recent
 * Events in RAM, newest first, one per line, and writes the whole `log`
 * field on each upload, plus `lastDeliveryAt` on a DELIVERED:
 *
 *   {"data":{"log":"29 Nov 14:32  DELIVERED\n29 Nov 12:10  OPENED_EMPTY",
 *            "lastDeliveryAt":"29 Nov 14:32"}}
 *
 * Times are the Event's arrival time in Thai time (UTC+7), "DD Mon HH:MM".
 * If NTP had never synced when the Event arrived, the line reads
 * `time unknown  DELIVERED` and lastDeliveryAt is "unknown": never 1970.
 *
 * Retries can't duplicate: an upload builds the new text from the log in
 * RAM and changes the log only once publish_update() accepts it, so a
 * retried Event writes the same text again.
 *
 * Restart: the log would start empty and the first upload would wipe the
 * Shadow's lines, so nothing is uploaded until the Shadow has been read
 * back (`@shadow/data/get`, answered on `@private/shadow/data/get/response`)
 * and its `log` restored. Until then event_log_upload() returns false, so
 * the Event stays in the offline queue (lib/event_queue).
 *
 * Pure C99 with no Arduino or PubSubClient calls, so it is tested on the PC
 * (`make test`). main.cpp supplies the MQTT calls; all of these functions
 * run on one task (netpie_mqtt_task), the one that owns PubSubClient.
 *
 * How to use it:
 *   1. event_log_init() with your outputs.
 *   2. event_log_on_connect() right after MQTT (re)connects and subscribes
 *      to EVENT_LOG_GET_RESPONSE_TOPIC.
 *   3. event_log_tick() often: it asks for the Shadow (request_get) until a
 *      reply is restored, again every EVENT_LOG_GET_RETRY_MS.
 *   4. event_log_restore() with each message on the response topic.
 *   5. event_log_upload() as event_queue's upload.
 */
#ifndef EVENT_LOG_H
#define EVENT_LOG_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "bridge_link.h"
#include "event_time.h"

#ifdef __cplusplus
extern "C" {
#endif

#define EVENT_LOG_GET_TOPIC "@shadow/data/get"
#define EVENT_LOG_GET_RESPONSE_TOPIC "@private/shadow/data/get/response"

/* How many Events the Dashboard shows (product.md section 5). */
#define EVENT_LOG_LINES 10u

/* The longest line, "time unknown  OPENED_OCCUPIED" or
 * "29 Nov 14:32  OPENED_OCCUPIED": 12 + 2 + 15 = 29 characters. Lines
 * restored from the Shadow are cut to this length. */
#define EVENT_LOG_LINE_MAX 29u

/* The whole log as plain text: 10 lines, 9 '\n's and the NUL. */
#define EVENT_LOG_TEXT_MAX (EVENT_LOG_LINES * (EVENT_LOG_LINE_MAX + 1u))

/* "29 Nov 14:32" or "unknown", and the NUL. */
#define EVENT_LOG_TIME_MAX 13u

/* Room for the longest update payload and its NUL. The newest line is
 * always one of ours (no escapes); the 9 older ones may have been restored
 * from the Shadow, 29 characters each escaped to 2 bytes at worst (a `"`
 * or `\` typed in the portal). The longest is a DELIVERED:
 *   {"data":{"log":"                     16
 *   29 Nov 14:32  DELIVERED               23
 *   9 x (`\n` + 58)                      540
 *   ","lastDeliveryAt":"                  20
 *   29 Nov 14:32                          12
 *   "}}                                    3
 *   NUL                                    1   = 615
 * (an OPENED_OCCUPIED line is 6 longer but has no lastDeliveryAt, 32
 * shorter). */
#define EVENT_LOG_PAYLOAD_MAX 615u

/* How long to wait for a get-response before asking again. */
#define EVENT_LOG_GET_RETRY_MS 5000u

/* After this many gets with no usable reply, main.cpp warns once that
 * uploads are paused (the reply is missing, or too large for the MQTT
 * buffer and dropped by PubSubClient). */
#define EVENT_LOG_GET_WARN_AFTER 3u

/* PubSubClient's buffer holds a whole MQTT packet, in or out: up to 5
 * bytes of fixed header, the 2-byte topic length, the topic, the payload.
 *
 * Out, the longest is an update: 5 + 2 + 19 ("@shadow/data/update")
 * + 614 = 640 bytes.
 *
 * In, the get-response carries the whole Shadow. Its worst case, with
 * every field this project writes at its longest (keys in any order) and,
 * to be safe, all 10 log lines at the restored worst (10 x 58 + 9 x 2):
 *   {"deviceid":"<36-char UUID>",                       51
 *   "data":{                                              8
 *   "lastDeliveryAt":"29 Nov 14:32",                     32
 *   "lastSeenAt":253402300799000,                        29
 *   "lid":"CLOSED",                                      15
 *   "log":"<598 escaped>",                              607
 *   "state":"OCCUPIED"},                                 20
 *   "rev":4294967295,"modified":253402300799000}         44
 * = 806 bytes of payload, + 5 + 2 + 33 (the response topic) = 846.
 * 1024 leaves ~180 bytes for metadata NETPIE adds that isn't listed
 * here, or a test field typed into the portal. A larger message is
 * dropped by PubSubClient, so the get is retried and uploads wait. */
#define EVENT_LOG_MQTT_BUFFER_BYTES 1024u

typedef struct {
    void *context;
    /* Publish `payload` (NUL-terminated JSON) to @shadow/data/update;
     * true only if the MQTT client accepted it. */
    bool (*publish_update)(void *context, const char *payload);
    /* Publish an empty message to EVENT_LOG_GET_TOPIC; true only if the
     * MQTT client accepted it. */
    bool (*request_get)(void *context);
} EventLogOutputs;

/* Declared here so it can live in a static variable; treat the fields as
 * private. */
typedef struct {
    EventLogOutputs outputs;
    char lines[EVENT_LOG_LINES][EVENT_LOG_LINE_MAX + 1u];   /* newest first */
    uint32_t count;
    bool restored;          /* the Shadow's log has been read back */
    bool get_requested;     /* a get was sent and is awaiting its reply */
    uint32_t requested_at_ms;
    uint32_t gets_unanswered;   /* gets sent since init, until restored */
    char payload[EVENT_LOG_PAYLOAD_MAX];   /* kept off the task's stack */
} EventLog;

void event_log_init(EventLog *log, EventLogOutputs outputs);

/* MQTT just (re)connected: an unanswered get is asked again at the next
 * tick (a reply to the old session's get may never come). */
void event_log_on_connect(EventLog *log);

/* Until the Shadow is restored, call request_get() now if no get is
 * waiting, or if the last one has waited EVENT_LOG_GET_RETRY_MS. `now_ms`
 * is a millisecond clock that may wrap around. */
void event_log_tick(EventLog *log, uint32_t now_ms);

/* A message on EVENT_LOG_GET_RESPONSE_TOPIC (not NUL-terminated). Restores
 * the first EVENT_LOG_LINES lines of `data.log` (none if the Shadow has no
 * log). Returns true if it did; false if the log was already restored
 * (a later reply never overwrites newer Events), the JSON is malformed, or
 * it isn't a Shadow: it needs a `data` object or a `deviceid` key (a
 * never-written Shadow has a deviceid but no data), so an error reply
 * can't pass for an empty log. On false the get is asked again after
 * EVENT_LOG_GET_RETRY_MS. In restored lines '\r' is dropped (CRLF logs)
 * and other control characters and non-ASCII become '?'. */
bool event_log_restore(EventLog *log, const char *json, size_t length);

/* True once a get-response has been restored, so uploads can go. */
bool event_log_ready(const EventLog *log);

/* How many gets were sent (request_get() returned true) without a reply
 * restoring the log; 0 once restored. */
uint32_t event_log_gets_unanswered(const EventLog *log);

/* Upload one Event: publish the log with it on top (and lastDeliveryAt
 * on DELIVERED), and keep it in the log only if the publish was accepted.
 * Returns false, changing nothing, before the Shadow is restored or if
 * the publish fails. */
bool event_log_upload(EventLog *log, BridgeOutcome outcome, EventTime time);

/* How an Event's time reads on the Dashboard: "29 Nov 14:32" in Thai
 * time, or "unknown". */
void event_log_format_time(EventTime time, char text[EVENT_LOG_TIME_MAX]);

/* The log as the Dashboard shows it: lines newest first, joined by '\n'
 * (not JSON-escaped). For the debug log and the tests. */
void event_log_text(const EventLog *log, char text[EVENT_LOG_TEXT_MAX]);

#ifdef __cplusplus
}
#endif

#endif /* EVENT_LOG_H */
