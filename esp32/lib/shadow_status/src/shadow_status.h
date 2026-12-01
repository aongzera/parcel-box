/*
 * NETPIE Device Shadow sync for Box status and lastSeenAt: tracks the latest
 * Box status from STM32 STS lines, publishes changes to @shadow/data/update,
 * throttles lastSeenAt (ms since 1970, UTC) to at most once every 10 s once
 * NTP has synced, and resyncs the current Box status right after an MQTT
 * (re)connect (product.md section 5, "Cloud", ADR 0003).
 *
 * Pure C99 with no Arduino or PubSubClient calls, so it is tested on the PC
 * (`make test`). main.cpp feeds it STS lines from bridge_link, calls
 * shadow_status_on_connect() whenever MQTT connects, and supplies the clock
 * and MQTT publish callback.
 *
 * How to use it:
 *   1. shadow_status_init() with your outputs (clock_s and publish).
 *   2. shadow_status_on_sts() from bridge_link's on_status callback.
 *   3. shadow_status_on_connect() right after PubSubClient connects.
 *   4. shadow_status_tick() from the main loop, so network I/O never runs
 *      inside bridge_link_feed() while draining the STM32 UART.
 *
 * Offline behaviour:
 *   - Before the first STS arrives, nothing is published (even on connect).
 *   - If publish() fails, pending Box status and lastSeenAt stay pending and
 *     the lastSeenAt throttle timer does not advance. Retries back off for
 *     SHADOW_STATUS_RETRY_MS unless shadow_status_on_connect() ends the wait.
 *   - When STS lines stop arriving, lastSeenAt stops advancing; a reconnect
 *     republishes the known Box status without fabricating a new lastSeenAt.
 */
#ifndef SHADOW_STATUS_H
#define SHADOW_STATUS_H

#include <stdbool.h>
#include <stdint.h>

#include "bridge_link.h"
#include "event_time.h"

#ifdef __cplusplus
extern "C" {
#endif

/* NETPIE 2020 Device Shadow update topic (product.md section 5). */
#define SHADOW_UPDATE_TOPIC "@shadow/data/update"

/* Minimum interval between lastSeenAt writes (product.md section 5). */
#define SHADOW_LAST_SEEN_INTERVAL_MS 10000u

/* How long to wait after a failed publish before trying again, unless
 * shadow_status_on_connect() ends the wait sooner. */
#define SHADOW_STATUS_RETRY_MS 5000u

/* Room for the longest payload,
 * {"data":{"state":"OCCUPIED","lid":"CLOSED","lastSeenAt":253402300799000}}
 * (73 bytes), and its NUL. */
#define SHADOW_STATUS_PAYLOAD_MAX 96u

typedef struct {
    void *context;
    /* The clock, in seconds since 1970 (a time_t). May be NULL: lastSeenAt
     * is then never written (treated as unsynced). */
    int64_t (*clock_s)(void *context);
    /* Publish `payload` (NUL-terminated JSON) to SHADOW_UPDATE_TOPIC;
     * return true only if the MQTT client accepted it. */
    bool (*publish)(void *context, const char *payload);
} ShadowStatusOutputs;

/* Declared here so it can live in a static variable; treat the fields as
 * private. */
typedef struct {
    ShadowStatusOutputs outputs;
    bool status_known;
    BridgeStatus status;
    bool status_dirty;
    bool seen_dirty;
    int64_t pending_seen_ms;   /* UTC ms from the latest due STS */
    bool has_published_seen;
    uint32_t last_seen_published_ms;
    bool backing_off;
    uint32_t failed_at_ms;
} ShadowStatus;

void shadow_status_init(ShadowStatus *shadow, ShadowStatusOutputs outputs);

/* An STS line arrived: mark Box status pending if it changed (or is the
 * first), and mark lastSeenAt pending if NTP has synced and at least
 * SHADOW_LAST_SEEN_INTERVAL_MS has passed since the last lastSeenAt write. */
void shadow_status_on_sts(ShadowStatus *shadow, BridgeStatus status, uint32_t now_ms);

/* MQTT just (re)connected: end any retry wait and, if Box status is known,
 * mark it pending so the Shadow catches up after an outage. Does not
 * fabricate a new lastSeenAt if no STS arrived. */
void shadow_status_on_connect(ShadowStatus *shadow);

/* Publish any pending Box status and/or lastSeenAt update. `now_ms` is a
 * millisecond clock that may wrap around. */
void shadow_status_tick(ShadowStatus *shadow, uint32_t now_ms);

#ifdef __cplusplus
}
#endif

#endif /* SHADOW_STATUS_H */
