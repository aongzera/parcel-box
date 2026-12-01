/*
 * PC tests for the ESP32's NETPIE Device Shadow sync (shadow_status). Each
 * test feeds STS lines and reconnect events as main.cpp would, ticks the
 * sync from the main loop, and checks only the JSON payloads published.
 */
#include <string.h>

#include "bridge_link.h"
#include "shadow_status.h"
#include "test_harness.h"

#define MAX_OUT 32
#define SYNCED_S 1794148325LL   /* 2026-11-08T14:32:05Z */

typedef struct {
    ShadowStatus shadow;
    int64_t clock_s;
    uint32_t now_ms;
    bool online;
    char payloads[MAX_OUT][SHADOW_STATUS_PAYLOAD_MAX];
    int publish_count;
    int attempt_count;
} Rig;

static int64_t read_clock(void *context)
{
    return ((Rig *)context)->clock_s;
}

static bool publish(void *context, const char *payload)
{
    Rig *rig = context;
    rig->attempt_count++;
    if (!rig->online) {
        return false;
    }
    if (rig->publish_count < MAX_OUT) {
        strncpy(rig->payloads[rig->publish_count], payload,
                SHADOW_STATUS_PAYLOAD_MAX - 1u);
        rig->payloads[rig->publish_count][SHADOW_STATUS_PAYLOAD_MAX - 1u] = '\0';
    }
    rig->publish_count++;
    return true;
}

static void start(Rig *rig)
{
    ShadowStatusOutputs outputs;
    memset(rig, 0, sizeof *rig);
    rig->clock_s = SYNCED_S;
    rig->online = true;
    memset(&outputs, 0, sizeof outputs);
    outputs.context = rig;
    outputs.clock_s = read_clock;
    outputs.publish = publish;
    shadow_status_init(&rig->shadow, outputs);
}

static BridgeStatus make_status(bool occupied, bool lid_open)
{
    BridgeStatus status;
    status.occupied = occupied;
    status.lid_open = lid_open;
    return status;
}

static void feed_sts(Rig *rig, bool occupied, bool lid_open)
{
    shadow_status_on_sts(&rig->shadow, make_status(occupied, lid_open), rig->now_ms);
    shadow_status_tick(&rig->shadow, rig->now_ms);
}

static void check_payload(const Rig *rig, int index, const char *expected)
{
    CHECK(index < rig->publish_count);
    if (index < rig->publish_count) {
        CHECK(strcmp(rig->payloads[index], expected) == 0);
        if (strcmp(rig->payloads[index], expected) != 0) {
            printf("      expected: %s\n      actual:   %s\n",
                   expected, rig->payloads[index]);
        }
    }
}

static void test_nothing_is_published_before_the_first_sts_even_after_connect(void)
{
    Rig rig;
    start(&rig);
    shadow_status_on_connect(&rig.shadow);
    shadow_status_tick(&rig.shadow, rig.now_ms);
    rig.now_ms += 15000u;
    shadow_status_tick(&rig.shadow, rig.now_ms);

    CHECK_EQ_INT(0, rig.attempt_count);
    CHECK_EQ_INT(0, rig.publish_count);
}

static void test_first_sts_before_ntp_sync_publishes_only_state_and_lid(void)
{
    Rig rig;
    start(&rig);
    rig.clock_s = 12;   /* 12 s after boot, NTP has not synced */
    feed_sts(&rig, false, false);

    CHECK_EQ_INT(1, rig.publish_count);
    check_payload(&rig, 0, "{\"data\":{\"state\":\"EMPTY\",\"lid\":\"CLOSED\"}}");

    /* Repeated heartbeats while still unsynced publish nothing. */
    rig.now_ms += SHADOW_LAST_SEEN_INTERVAL_MS;
    rig.clock_s += 10;
    feed_sts(&rig, false, false);
    CHECK_EQ_INT(1, rig.publish_count);
}

static void test_all_four_box_status_combinations_format_exact_shadow_json(void)
{
    Rig rig;
    start(&rig);
    rig.clock_s = 0;   /* unsynced, so payloads carry state and lid only */

    feed_sts(&rig, false, false);
    feed_sts(&rig, false, true);
    feed_sts(&rig, true, true);
    feed_sts(&rig, true, false);

    CHECK_EQ_INT(4, rig.publish_count);
    check_payload(&rig, 0, "{\"data\":{\"state\":\"EMPTY\",\"lid\":\"CLOSED\"}}");
    check_payload(&rig, 1, "{\"data\":{\"state\":\"EMPTY\",\"lid\":\"OPEN\"}}");
    check_payload(&rig, 2, "{\"data\":{\"state\":\"OCCUPIED\",\"lid\":\"OPEN\"}}");
    check_payload(&rig, 3, "{\"data\":{\"state\":\"OCCUPIED\",\"lid\":\"CLOSED\"}}");
}

static void test_first_sts_after_ntp_sync_publishes_status_and_last_seen_at_in_ms(void)
{
    Rig rig;
    start(&rig);
    feed_sts(&rig, true, false);

    CHECK_EQ_INT(1, rig.publish_count);
    check_payload(
        &rig, 0,
        "{\"data\":{\"state\":\"OCCUPIED\",\"lid\":\"CLOSED\",\"lastSeenAt\":1794148325000}}");
}

static void test_heartbeats_throttle_last_seen_at_to_at_most_every_10_seconds(void)
{
    Rig rig;
    start(&rig);
    rig.now_ms = 1000u;
    feed_sts(&rig, false, false);
    CHECK_EQ_INT(1, rig.publish_count);

    rig.now_ms = 5000u;
    rig.clock_s = SYNCED_S + 4;
    feed_sts(&rig, false, false);
    CHECK_EQ_INT(1, rig.publish_count);

    rig.now_ms = 1000u + SHADOW_LAST_SEEN_INTERVAL_MS - 1u;
    rig.clock_s = SYNCED_S + 9;
    feed_sts(&rig, false, false);
    CHECK_EQ_INT(1, rig.publish_count);

    rig.now_ms = 1000u + SHADOW_LAST_SEEN_INTERVAL_MS;
    rig.clock_s = SYNCED_S + 10;
    feed_sts(&rig, false, false);
    CHECK_EQ_INT(2, rig.publish_count);
    check_payload(&rig, 1, "{\"data\":{\"lastSeenAt\":1794148335000}}");

    rig.now_ms += 5000u;
    rig.clock_s += 5;
    feed_sts(&rig, false, false);
    CHECK_EQ_INT(2, rig.publish_count);

    rig.now_ms += 5000u;
    rig.clock_s += 5;
    feed_sts(&rig, false, false);
    CHECK_EQ_INT(3, rig.publish_count);
    check_payload(&rig, 2, "{\"data\":{\"lastSeenAt\":1794148345000}}");
}

static void test_when_sts_lines_stop_last_seen_at_stops_advancing(void)
{
    Rig rig;
    start(&rig);
    feed_sts(&rig, false, false);
    CHECK_EQ_INT(1, rig.publish_count);

    /* One throttled heartbeat, then silence forever. */
    rig.now_ms += 5000u;
    rig.clock_s += 5;
    feed_sts(&rig, false, false);
    CHECK_EQ_INT(1, rig.publish_count);

    rig.now_ms += 10000u;
    rig.clock_s += 10;
    shadow_status_tick(&rig.shadow, rig.now_ms);
    rig.now_ms += 30000u;
    rig.clock_s += 30;
    shadow_status_tick(&rig.shadow, rig.now_ms);

    CHECK_EQ_INT(1, rig.publish_count);
}

static void test_status_change_within_throttle_window_does_not_reset_last_seen_timer(void)
{
    Rig rig;
    start(&rig);
    rig.now_ms = 0u;
    feed_sts(&rig, false, false);
    CHECK_EQ_INT(1, rig.publish_count);

    /* Status changes 4 s later: publishes state and lid only. */
    rig.now_ms = 4000u;
    rig.clock_s = SYNCED_S + 4;
    feed_sts(&rig, true, false);
    CHECK_EQ_INT(2, rig.publish_count);
    check_payload(&rig, 1, "{\"data\":{\"state\":\"OCCUPIED\",\"lid\":\"CLOSED\"}}");

    /* 10 s after the first publish (6 s after the status change): lastSeenAt is due. */
    rig.now_ms = SHADOW_LAST_SEEN_INTERVAL_MS;
    rig.clock_s = SYNCED_S + 10;
    feed_sts(&rig, true, false);
    CHECK_EQ_INT(3, rig.publish_count);
    check_payload(&rig, 2, "{\"data\":{\"lastSeenAt\":1794148335000}}");
}

static void test_ntp_syncing_later_lets_next_heartbeat_publish_last_seen_at_at_once(void)
{
    Rig rig;
    start(&rig);
    rig.clock_s = 5;   /* unsynced */
    feed_sts(&rig, false, false);
    CHECK_EQ_INT(1, rig.publish_count);
    check_payload(&rig, 0, "{\"data\":{\"state\":\"EMPTY\",\"lid\":\"CLOSED\"}}");

    /* NTP syncs 3 s later; the next heartbeat writes lastSeenAt right away. */
    rig.now_ms = 3000u;
    rig.clock_s = SYNCED_S;
    feed_sts(&rig, false, false);
    CHECK_EQ_INT(2, rig.publish_count);
    check_payload(&rig, 1, "{\"data\":{\"lastSeenAt\":1794148325000}}");
}

static void test_reconnect_republishes_known_status_without_fabricating_last_seen_at(void)
{
    Rig rig;
    start(&rig);
    feed_sts(&rig, true, true);
    CHECK_EQ_INT(1, rig.publish_count);

    /* No more STS lines arrive; 30 s later MQTT reconnects. */
    rig.now_ms = 30000u;
    rig.clock_s = SYNCED_S + 30;
    shadow_status_on_connect(&rig.shadow);
    shadow_status_tick(&rig.shadow, rig.now_ms);

    CHECK_EQ_INT(2, rig.publish_count);
    check_payload(&rig, 1, "{\"data\":{\"state\":\"OCCUPIED\",\"lid\":\"OPEN\"}}");
}

static void test_failed_publish_keeps_pending_update_and_does_not_advance_last_seen_timer(void)
{
    Rig rig;
    start(&rig);
    rig.now_ms = 0u;
    feed_sts(&rig, false, false);
    CHECK_EQ_INT(1, rig.publish_count);

    rig.online = false;
    rig.now_ms = SHADOW_LAST_SEEN_INTERVAL_MS;
    rig.clock_s = SYNCED_S + 10;
    feed_sts(&rig, true, false);
    CHECK_EQ_INT(1, rig.publish_count);
    CHECK_EQ_INT(2, rig.attempt_count);

    /* Still backing off 1 ms before retry wait ends. */
    rig.online = true;
    rig.now_ms = SHADOW_LAST_SEEN_INTERVAL_MS + SHADOW_STATUS_RETRY_MS - 1u;
    shadow_status_tick(&rig.shadow, rig.now_ms);
    CHECK_EQ_INT(1, rig.publish_count);

    /* Retry succeeds and sends both status and the recorded lastSeenAt. */
    rig.now_ms = SHADOW_LAST_SEEN_INTERVAL_MS + SHADOW_STATUS_RETRY_MS;
    shadow_status_tick(&rig.shadow, rig.now_ms);
    CHECK_EQ_INT(2, rig.publish_count);
    check_payload(
        &rig, 1,
        "{\"data\":{\"state\":\"OCCUPIED\",\"lid\":\"CLOSED\",\"lastSeenAt\":1794148335000}}");

    /* The 10 s throttle starts from the successful publish, not the failure. */
    rig.now_ms += SHADOW_LAST_SEEN_INTERVAL_MS - 1u;
    rig.clock_s += 14;
    feed_sts(&rig, true, false);
    CHECK_EQ_INT(2, rig.publish_count);

    rig.now_ms += 1u;
    rig.clock_s += 1;
    feed_sts(&rig, true, false);
    CHECK_EQ_INT(3, rig.publish_count);
}

static void test_changes_and_heartbeats_while_offline_catch_up_immediately_on_reconnect(void)
{
    Rig rig;
    start(&rig);
    feed_sts(&rig, false, false);
    CHECK_EQ_INT(1, rig.publish_count);

    /* Offline for 25 s while status changes and heartbeats keep arriving. */
    rig.online = false;
    rig.now_ms = 5000u;
    rig.clock_s = SYNCED_S + 5;
    feed_sts(&rig, false, true);

    rig.now_ms = 10000u;
    rig.clock_s = SYNCED_S + 10;
    feed_sts(&rig, true, true);

    rig.now_ms = 15000u;
    rig.clock_s = SYNCED_S + 15;
    feed_sts(&rig, true, false);

    rig.now_ms = 20000u;
    rig.clock_s = SYNCED_S + 20;
    feed_sts(&rig, true, false);
    CHECK_EQ_INT(1, rig.publish_count);

    /* Reconnect catches up on the first tick without waiting for retry backoff. */
    rig.online = true;
    rig.now_ms = 21000u;
    rig.clock_s = SYNCED_S + 21;
    shadow_status_on_connect(&rig.shadow);
    shadow_status_tick(&rig.shadow, rig.now_ms);

    CHECK_EQ_INT(2, rig.publish_count);
    check_payload(
        &rig, 1,
        "{\"data\":{\"state\":\"OCCUPIED\",\"lid\":\"CLOSED\",\"lastSeenAt\":1794148345000}}");
}

static void test_last_seen_throttle_and_retry_backoff_work_across_ms_wraparound(void)
{
    Rig rig;
    start(&rig);

    /* First publish 4096 ms before uint32_t wraps. */
    rig.now_ms = 0xFFFFF000u;
    feed_sts(&rig, false, false);
    CHECK_EQ_INT(1, rig.publish_count);

    /* 9999 ms later (wrapped past 0): still throttled. */
    rig.now_ms = 0xFFFFF000u + SHADOW_LAST_SEEN_INTERVAL_MS - 1u;
    rig.clock_s = SYNCED_S + 9;
    feed_sts(&rig, false, false);
    CHECK_EQ_INT(1, rig.publish_count);

    /* 10000 ms later (wrapped): due and publishes. */
    rig.now_ms = 0xFFFFF000u + SHADOW_LAST_SEEN_INTERVAL_MS;
    rig.clock_s = SYNCED_S + 10;
    feed_sts(&rig, false, false);
    CHECK_EQ_INT(2, rig.publish_count);
    check_payload(&rig, 1, "{\"data\":{\"lastSeenAt\":1794148335000}}");

    /* Retry backoff across uint32_t wraparound. */
    rig.online = false;
    rig.now_ms = 0xFFFFFFFFu - 100u;
    feed_sts(&rig, true, false);   /* fails */
    rig.online = true;
    rig.now_ms = 100u;             /* only 201 ms later */
    shadow_status_tick(&rig.shadow, rig.now_ms);
    CHECK_EQ_INT(2, rig.publish_count);

    rig.now_ms = (uint32_t)((0xFFFFFFFFu - 100u) + SHADOW_STATUS_RETRY_MS);
    shadow_status_tick(&rig.shadow, rig.now_ms);
    CHECK_EQ_INT(3, rig.publish_count);
}

static void test_null_clock_and_null_publish_are_handled_safely(void)
{
    Rig rig;
    ShadowStatusOutputs outputs;

    start(&rig);
    memset(&outputs, 0, sizeof outputs);
    outputs.context = &rig;
    outputs.publish = publish;   /* no clock_s */
    shadow_status_init(&rig.shadow, outputs);
    feed_sts(&rig, true, false);
    CHECK_EQ_INT(1, rig.publish_count);
    check_payload(&rig, 0, "{\"data\":{\"state\":\"OCCUPIED\",\"lid\":\"CLOSED\"}}");

    /* No publish callback: safe no-op. */
    memset(&outputs, 0, sizeof outputs);
    outputs.context = &rig;
    outputs.clock_s = read_clock;
    shadow_status_init(&rig.shadow, outputs);
    feed_sts(&rig, false, true);
    CHECK_EQ_INT(1, rig.publish_count);
}

/* --- With the board link ------------------------------------------------ */

typedef struct {
    Rig rig;
    BridgeLink link;
    char replies[128];
} LinkRig;

static void link_reply(void *context, const char *line)
{
    LinkRig *both = context;
    strncat(both->replies, line, sizeof both->replies - strlen(both->replies) - 1u);
}

static void link_status(void *context, BridgeStatus status)
{
    LinkRig *both = context;
    shadow_status_on_sts(&both->rig.shadow, status, both->rig.now_ms);
}

static void test_wired_to_bridge_link_acks_keep_flowing_offline_and_shadow_catches_up(void)
{
    static const char lines[] =
        "BOOT\nSTS,OCCUPIED,LID_CLOSED\nEVT,1,DELIVERED\nSTS,EMPTY,LID_OPEN\n";
    LinkRig both;
    BridgeLinkOutputs outputs;
    size_t i;

    start(&both.rig);
    both.replies[0] = '\0';
    memset(&outputs, 0, sizeof outputs);
    outputs.context = &both;
    outputs.write_line = link_reply;
    outputs.on_status = link_status;
    bridge_link_init(&both.link, outputs);
    bridge_link_allow_lines_without_checksum(&both.link);

    both.rig.online = false;
    for (i = 0; lines[i] != '\0'; i++) {
        bridge_link_feed(&both.link, (uint8_t)lines[i]);
        shadow_status_tick(&both.rig.shadow, both.rig.now_ms);
    }
    CHECK(strcmp(both.replies, "ACK,0*73\nACK,1*6>\n") == 0);
    CHECK_EQ_INT(0, both.rig.publish_count);

    both.rig.online = true;
    both.rig.now_ms += 2000u;
    shadow_status_on_connect(&both.rig.shadow);
    shadow_status_tick(&both.rig.shadow, both.rig.now_ms);
    CHECK_EQ_INT(1, both.rig.publish_count);
    check_payload(
        &both.rig, 0,
        "{\"data\":{\"state\":\"EMPTY\",\"lid\":\"OPEN\",\"lastSeenAt\":1794148325000}}");
}

int main(void)
{
    RUN_TEST(test_nothing_is_published_before_the_first_sts_even_after_connect);
    RUN_TEST(test_first_sts_before_ntp_sync_publishes_only_state_and_lid);
    RUN_TEST(test_all_four_box_status_combinations_format_exact_shadow_json);
    RUN_TEST(test_first_sts_after_ntp_sync_publishes_status_and_last_seen_at_in_ms);
    RUN_TEST(test_heartbeats_throttle_last_seen_at_to_at_most_every_10_seconds);
    RUN_TEST(test_when_sts_lines_stop_last_seen_at_stops_advancing);
    RUN_TEST(test_status_change_within_throttle_window_does_not_reset_last_seen_timer);
    RUN_TEST(test_ntp_syncing_later_lets_next_heartbeat_publish_last_seen_at_at_once);
    RUN_TEST(test_reconnect_republishes_known_status_without_fabricating_last_seen_at);
    RUN_TEST(test_failed_publish_keeps_pending_update_and_does_not_advance_last_seen_timer);
    RUN_TEST(test_changes_and_heartbeats_while_offline_catch_up_immediately_on_reconnect);
    RUN_TEST(test_last_seen_throttle_and_retry_backoff_work_across_ms_wraparound);
    RUN_TEST(test_null_clock_and_null_publish_are_handled_safely);
    RUN_TEST(test_wired_to_bridge_link_acks_keep_flowing_offline_and_shadow_catches_up);
    return TEST_SUMMARY();
}
