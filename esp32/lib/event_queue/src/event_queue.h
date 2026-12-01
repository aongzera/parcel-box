/*
 * The ESP32's offline Event queue: holds each Event the STM32 sends, with
 * the time it arrived, until it has been uploaded to the cloud, so Events
 * that happen while WiFi or NETPIE is down reach the Owner in order and
 * with their real times once the connection is back (product.md section 4,
 * "Without WiFi", and section 5).
 *
 * Pure C99 with no Arduino calls, so it is tested on the PC (`make test`).
 * main.cpp supplies the clock and the upload.
 *
 * How to use it:
 *   1. event_queue_init() with your outputs.
 *   2. event_queue_push() each Event the moment it arrives, so it is
 *      stamped then with clock_s() (see event_time.h: before NTP syncs it
 *      is "unknown"); or, if it was stamped on arrival elsewhere,
 *      event_queue_push_at() with that time. main.cpp stamps each Event in
 *      loop() (bridge_link's on_event) and the NETPIE task pushes it with
 *      event_queue_push_at().
 *   3. event_queue_tick() from the task that owns the queue (main.cpp:
 *      netpie_mqtt_task), as often as you like.
 *
 * Uploading: each tick tries at most one upload, of the oldest Event, so
 * the owning task gets back to its other work between uploads. If upload()
 * returns true, the Event leaves the queue and the next tick uploads the
 * next one. If it returns false, the Event stays at the head and no upload
 * is tried again until EVENT_QUEUE_RETRY_MS later, so a down link isn't
 * hammered, unless event_queue_retry_now() ends the wait (main.cpp calls
 * it when NETPIE MQTT connects and when the Shadow's log is restored).
 * Events are never reordered or skipped.
 *
 * Queue full: pushing onto a full queue drops the oldest Event and reports
 * it to on_dropped (main.cpp prints `# Queue full: dropped Event <seq>`).
 * The newest Events are kept, like the STM32's outbox. The queue is in RAM
 * only, so it doesn't survive a power loss (product.md section 10).
 *
 * ACKs don't wait for the queue: bridge_link sends `ACK,<seq>` before it
 * calls on_event, and the queue never talks to the STM32, so the STM32's
 * outbox keeps moving while the ESP32 is offline.
 *
 * Threads: the queue isn't thread-safe; use it from one task. main.cpp
 * keeps it on netpie_mqtt_task, beside PubSubClient, so upload() (the
 * NETPIE Shadow write, lib/event_log) is synchronous there and never
 * blocks loop()'s UART reads. loop() stamps each Event on arrival and
 * hands it over through a FreeRTOS queue; the task queues it with
 * event_queue_push_at().
 *
 * Duplicates: a write that is stored but reported as failed is uploaded
 * again. The NETPIE write (product.md section 5) sends the whole
 * recent-Events text each time, built from the log as it was before this
 * Event, so a retry writes the same text again instead of adding a second
 * copy. The seq is not a unique key: it restarts at 1 after every BOOT
 * (each STM32 reset).
 */
#ifndef EVENT_QUEUE_H
#define EVENT_QUEUE_H

#include <stdbool.h>
#include <stdint.h>

#include "bridge_link.h"
#include "event_time.h"

#ifdef __cplusplus
extern "C" {
#endif

/* How many Events the queue holds. A Lid cycle takes several seconds, so
 * this covers well over the few minutes a WiFi outage lasts in practice
 * (even the demo's worst case, the room's WiFi failing), at 24 bytes an
 * Event (~1.5 KB of the ESP32-S3's 512 KB RAM). */
#define EVENT_QUEUE_CAPACITY 64u

/* How long to wait after a failed upload before trying again. */
#define EVENT_QUEUE_RETRY_MS 5000u

/* An Event and the time it arrived from the STM32. */
typedef struct {
    BridgeEvent event;
    EventTime time;
} QueuedEvent;

typedef struct {
    void *context;
    /* The clock, in seconds since 1970 (a time_t). May be NULL: every
     * Event's time is then "unknown". */
    int64_t (*clock_s)(void *context);
    /* Upload one Event; true if it was stored in the cloud. */
    bool (*upload)(void *context, const QueuedEvent *queued);
    /* An Event was dropped because the queue was full. May be NULL. */
    void (*on_dropped)(void *context, const QueuedEvent *dropped);
} EventQueueOutputs;

/* Declared here so it can live in a static variable; treat the fields as
 * private. */
typedef struct {
    EventQueueOutputs outputs;
    QueuedEvent entries[EVENT_QUEUE_CAPACITY];   /* a ring, oldest at head */
    uint32_t head;
    uint32_t count;
    bool backing_off;        /* the last upload failed */
    uint32_t failed_at_ms;   /* when it failed */
} EventQueue;

void event_queue_init(EventQueue *queue, EventQueueOutputs outputs);

/* An Event arrived: stamp it with the clock now and queue it. */
void event_queue_push(EventQueue *queue, BridgeEvent event);

/* An Event that was already stamped when it arrived (main.cpp stamps it in
 * loop() and hands it to the NETPIE task, which queues it): queue it with
 * that time. Drops the oldest when full, as event_queue_push() does. */
void event_queue_push_at(EventQueue *queue, BridgeEvent event, EventTime time);

/* Try to upload the oldest Event, if there is one and no retry wait is
 * running. `now_ms` is a millisecond clock that may wrap around. */
void event_queue_tick(EventQueue *queue, uint32_t now_ms);

/* The connection is back (main.cpp: NETPIE MQTT just connected, or the
 * Shadow's log was just restored): end any retry
 * wait, so the next tick tries the oldest Event at once. Harmless if no
 * wait is running. */
void event_queue_retry_now(EventQueue *queue);

/* How many Events are waiting to be uploaded. */
uint32_t event_queue_count(const EventQueue *queue);

#ifdef __cplusplus
}
#endif

#endif /* EVENT_QUEUE_H */
