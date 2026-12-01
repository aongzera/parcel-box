/* NETPIE Device Shadow sync for Box status and lastSeenAt: see shadow_status.h. */
#include "shadow_status.h"

#include <string.h>

/* The longest payload (sizeof counts its NUL) must fit in
 * SHADOW_STATUS_PAYLOAD_MAX. */
#define LONGEST_PAYLOAD \
    "{\"data\":{\"state\":\"OCCUPIED\",\"lid\":\"CLOSED\",\"lastSeenAt\":253402300799000}}"
typedef char shadow_status_payload_max_fits_longest
    [(sizeof LONGEST_PAYLOAD <= SHADOW_STATUS_PAYLOAD_MAX) ? 1 : -1];

void shadow_status_init(ShadowStatus *shadow, ShadowStatusOutputs outputs)
{
    memset(shadow, 0, sizeof *shadow);
    shadow->outputs = outputs;
}

static bool last_seen_is_due(const ShadowStatus *shadow, uint32_t now_ms)
{
    if (!shadow->has_published_seen || shadow->seen_dirty) {
        return true;
    }
    /* Unsigned subtraction keeps this right when now_ms wraps around. */
    return (uint32_t)(now_ms - shadow->last_seen_published_ms) >=
           SHADOW_LAST_SEEN_INTERVAL_MS;
}

void shadow_status_on_sts(ShadowStatus *shadow, BridgeStatus status, uint32_t now_ms)
{
    int64_t clock_s = 0;
    EventTime time;

    if (!shadow->status_known ||
        shadow->status.occupied != status.occupied ||
        shadow->status.lid_open != status.lid_open) {
        shadow->status_known = true;
        shadow->status = status;
        shadow->status_dirty = true;
    }

    if (shadow->outputs.clock_s != NULL) {
        clock_s = shadow->outputs.clock_s(shadow->outputs.context);
    }
    time = event_time_from_clock(clock_s);
    if (time.known && last_seen_is_due(shadow, now_ms)) {
        shadow->seen_dirty = true;
        shadow->pending_seen_ms = time.unix_s * 1000LL;
    }
}

void shadow_status_on_connect(ShadowStatus *shadow)
{
    shadow->backing_off = false;
    if (shadow->status_known) {
        shadow->status_dirty = true;
    }
}

/* Append a non-negative 64-bit integer in decimal, avoiding newlib-nano's
 * missing %lld support on ESP32. */
static void append_u64(char *dst, uint64_t value)
{
    char digits[20];
    int n = 0;
    size_t len = strlen(dst);

    do {
        digits[n++] = (char)('0' + value % 10u);
        value /= 10u;
    } while (value != 0u);
    while (n > 0) {
        dst[len++] = digits[--n];
    }
    dst[len] = '\0';
}

static void format_payload(char payload[SHADOW_STATUS_PAYLOAD_MAX],
                           bool include_status, BridgeStatus status,
                           bool include_seen, int64_t seen_ms)
{
    strcpy(payload, "{\"data\":{");
    if (include_status) {
        strcat(payload, "\"state\":\"");
        strcat(payload, status.occupied ? "OCCUPIED" : "EMPTY");
        strcat(payload, "\",\"lid\":\"");
        strcat(payload, status.lid_open ? "OPEN" : "CLOSED");
        strcat(payload, "\"");
    }
    if (include_seen) {
        if (include_status) {
            strcat(payload, ",");
        }
        strcat(payload, "\"lastSeenAt\":");
        append_u64(payload, (uint64_t)seen_ms);
    }
    strcat(payload, "}}");
}

void shadow_status_tick(ShadowStatus *shadow, uint32_t now_ms)
{
    char payload[SHADOW_STATUS_PAYLOAD_MAX];
    bool send_status;
    bool send_seen;

    if ((!shadow->status_dirty && !shadow->seen_dirty) ||
        shadow->outputs.publish == NULL) {
        return;
    }
    if (shadow->backing_off &&
        (uint32_t)(now_ms - shadow->failed_at_ms) < SHADOW_STATUS_RETRY_MS) {
        return;
    }

    send_status = shadow->status_dirty;
    send_seen = shadow->seen_dirty;
    format_payload(payload, send_status, shadow->status,
                   send_seen, shadow->pending_seen_ms);

    if (!shadow->outputs.publish(shadow->outputs.context, payload)) {
        shadow->backing_off = true;
        shadow->failed_at_ms = now_ms;
        return;
    }

    shadow->backing_off = false;
    if (send_status) {
        shadow->status_dirty = false;
    }
    if (send_seen) {
        shadow->seen_dirty = false;
        shadow->has_published_seen = true;
        shadow->last_seen_published_ms = now_ms;
    }
}
