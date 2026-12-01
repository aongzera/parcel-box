/*
 * PC tests for the recent-Events log on the NETPIE Device Shadow
 * (event_log). Each test drives the log as netpie_mqtt_task does: connect,
 * tick (which asks for the Shadow), feed the get-response, upload Events,
 * and checks only the JSON payloads published and the get requests sent.
 */
#include <string.h>

#include "bridge_link.h"
#include "event_log.h"
#include "test_harness.h"

#define MAX_OUT 32

/* 2026-11-29T07:32:00Z = 29 Nov 14:32 in Thai time. */
#define T_29NOV_1432 1795937520LL

typedef struct {
    EventLog log;
    bool online;
    char payloads[MAX_OUT][EVENT_LOG_PAYLOAD_MAX];
    int publish_count;
    int attempt_count;
    int get_count;
} Rig;

static bool publish_update(void *context, const char *payload)
{
    Rig *rig = context;
    rig->attempt_count++;
    if (!rig->online) {
        return false;
    }
    if (rig->publish_count < MAX_OUT) {
        strncpy(rig->payloads[rig->publish_count], payload, EVENT_LOG_PAYLOAD_MAX - 1u);
        rig->payloads[rig->publish_count][EVENT_LOG_PAYLOAD_MAX - 1u] = '\0';
    }
    rig->publish_count++;
    return true;
}

static bool request_get(void *context)
{
    Rig *rig = context;
    if (!rig->online) {
        return false;
    }
    rig->get_count++;
    return true;
}

static void start(Rig *rig)
{
    EventLogOutputs outputs;
    memset(rig, 0, sizeof *rig);
    rig->online = true;
    memset(&outputs, 0, sizeof outputs);
    outputs.context = rig;
    outputs.publish_update = publish_update;
    outputs.request_get = request_get;
    event_log_init(&rig->log, outputs);
}

static bool restore(Rig *rig, const char *json)
{
    return event_log_restore(&rig->log, json, strlen(json));
}

/* Started, connected, and restored from a Shadow with no log. */
static void start_restored(Rig *rig)
{
    start(rig);
    event_log_on_connect(&rig->log);
    event_log_tick(&rig->log, 0);
    CHECK(restore(rig, "{\"deviceid\":\"d\",\"data\":{}}"));
}

static EventTime at(int64_t unix_s)
{
    EventTime time;
    time.known = true;
    time.unix_s = unix_s;
    return time;
}

static EventTime unknown_time(void)
{
    EventTime time;
    time.known = false;
    time.unix_s = 0;
    return time;
}

static void check_str(const char *expected, const char *actual)
{
    CHECK(strcmp(expected, actual) == 0);
    if (strcmp(expected, actual) != 0) {
        printf("      expected: %s\n      actual:   %s\n", expected, actual);
    }
}

static void check_payload(const Rig *rig, int index, const char *expected)
{
    CHECK(index < rig->publish_count);
    if (index < rig->publish_count) {
        check_str(expected, rig->payloads[index]);
    }
}

static void check_text(const Rig *rig, const char *expected)
{
    char text[EVENT_LOG_TEXT_MAX];
    event_log_text(&rig->log, text);
    check_str(expected, text);
}

/* ---- Waiting for the Shadow before the first upload ---- */

static void test_upload_waits_until_the_get_response_is_restored(void)
{
    Rig rig;
    start(&rig);
    event_log_on_connect(&rig.log);
    event_log_tick(&rig.log, 0);

    CHECK(!event_log_ready(&rig.log));
    CHECK(!event_log_upload(&rig.log, BRIDGE_DELIVERED, at(T_29NOV_1432)));
    CHECK_EQ_INT(0, rig.attempt_count);

    CHECK(restore(&rig, "{\"data\":{}}"));
    CHECK(event_log_ready(&rig.log));
    CHECK(event_log_upload(&rig.log, BRIDGE_DELIVERED, at(T_29NOV_1432)));
    CHECK_EQ_INT(1, rig.publish_count);
}

static void test_tick_asks_for_the_shadow_once_then_again_after_the_retry_wait(void)
{
    Rig rig;
    start(&rig);
    event_log_on_connect(&rig.log);

    event_log_tick(&rig.log, 1000);
    CHECK_EQ_INT(1, rig.get_count);
    event_log_tick(&rig.log, 1000 + EVENT_LOG_GET_RETRY_MS - 1u);
    CHECK_EQ_INT(1, rig.get_count);
    event_log_tick(&rig.log, 1000 + EVENT_LOG_GET_RETRY_MS);
    CHECK_EQ_INT(2, rig.get_count);
}

static void test_get_retry_wait_works_across_ms_wraparound(void)
{
    Rig rig;
    start(&rig);
    event_log_tick(&rig.log, 0xFFFFFF00u);
    CHECK_EQ_INT(1, rig.get_count);
    event_log_tick(&rig.log, 0xFFFFFF00u + 100u);   /* wrapped, 100 ms later */
    CHECK_EQ_INT(1, rig.get_count);
    event_log_tick(&rig.log, 0xFFFFFF00u + EVENT_LOG_GET_RETRY_MS);
    CHECK_EQ_INT(2, rig.get_count);
}

static void test_reconnect_asks_for_the_shadow_again_at_once(void)
{
    Rig rig;
    start(&rig);
    event_log_tick(&rig.log, 0);
    CHECK_EQ_INT(1, rig.get_count);

    event_log_on_connect(&rig.log);
    event_log_tick(&rig.log, 10);
    CHECK_EQ_INT(2, rig.get_count);
}

static void test_a_failed_get_request_is_tried_again_at_the_next_tick(void)
{
    Rig rig;
    start(&rig);
    rig.online = false;
    event_log_tick(&rig.log, 0);
    CHECK_EQ_INT(0, rig.get_count);

    rig.online = true;
    event_log_tick(&rig.log, 50);
    CHECK_EQ_INT(1, rig.get_count);
}

static void test_no_get_is_asked_once_restored(void)
{
    Rig rig;
    start_restored(&rig);
    CHECK_EQ_INT(1, rig.get_count);
    event_log_on_connect(&rig.log);
    event_log_tick(&rig.log, 100000);
    CHECK_EQ_INT(1, rig.get_count);
}

/* ---- What an upload writes ---- */

static void test_delivered_writes_log_and_last_delivery_in_thai_time(void)
{
    Rig rig;
    start_restored(&rig);
    CHECK(event_log_upload(&rig.log, BRIDGE_DELIVERED, at(T_29NOV_1432)));
    check_payload(&rig, 0,
        "{\"data\":{\"log\":\"29 Nov 14:32  DELIVERED\","
        "\"lastDeliveryAt\":\"29 Nov 14:32\"}}");
}

static void test_four_outcomes_are_logged_newest_first(void)
{
    Rig rig;
    start_restored(&rig);
    CHECK(event_log_upload(&rig.log, BRIDGE_DELIVERED, at(T_29NOV_1432)));
    CHECK(event_log_upload(&rig.log, BRIDGE_OPENED_OCCUPIED, at(T_29NOV_1432 + 60)));
    CHECK(event_log_upload(&rig.log, BRIDGE_COLLECTED, at(T_29NOV_1432 + 120)));
    CHECK(event_log_upload(&rig.log, BRIDGE_OPENED_EMPTY, at(T_29NOV_1432 + 3600)));

    check_payload(&rig, 3,
        "{\"data\":{\"log\":\"29 Nov 15:32  OPENED_EMPTY\\n"
        "29 Nov 14:34  COLLECTED\\n"
        "29 Nov 14:33  OPENED_OCCUPIED\\n"
        "29 Nov 14:32  DELIVERED\"}}");
    check_text(&rig,
        "29 Nov 15:32  OPENED_EMPTY\n"
        "29 Nov 14:34  COLLECTED\n"
        "29 Nov 14:33  OPENED_OCCUPIED\n"
        "29 Nov 14:32  DELIVERED");
}

static void test_last_delivery_is_written_only_on_delivered(void)
{
    Rig rig;
    start_restored(&rig);
    CHECK(event_log_upload(&rig.log, BRIDGE_COLLECTED, at(T_29NOV_1432)));
    CHECK(event_log_upload(&rig.log, BRIDGE_OPENED_OCCUPIED, at(T_29NOV_1432)));
    CHECK(event_log_upload(&rig.log, BRIDGE_OPENED_EMPTY, at(T_29NOV_1432)));
    CHECK(event_log_upload(&rig.log, BRIDGE_DELIVERED, at(T_29NOV_1432 + 60)));

    CHECK_EQ_INT(4, rig.publish_count);
    CHECK(strstr(rig.payloads[0], "lastDeliveryAt") == NULL);
    CHECK(strstr(rig.payloads[1], "lastDeliveryAt") == NULL);
    CHECK(strstr(rig.payloads[2], "lastDeliveryAt") == NULL);
    CHECK(strstr(rig.payloads[3], "\"lastDeliveryAt\":\"29 Nov 14:33\"") != NULL);
}

static void test_twelve_events_keep_only_the_newest_ten(void)
{
    Rig rig;
    int i;
    start_restored(&rig);
    for (i = 0; i < 12; i++) {
        CHECK(event_log_upload(&rig.log, BRIDGE_OPENED_EMPTY,
                               at(T_29NOV_1432 + 60LL * i)));
    }
    check_text(&rig,
        "29 Nov 14:43  OPENED_EMPTY\n"
        "29 Nov 14:42  OPENED_EMPTY\n"
        "29 Nov 14:41  OPENED_EMPTY\n"
        "29 Nov 14:40  OPENED_EMPTY\n"
        "29 Nov 14:39  OPENED_EMPTY\n"
        "29 Nov 14:38  OPENED_EMPTY\n"
        "29 Nov 14:37  OPENED_EMPTY\n"
        "29 Nov 14:36  OPENED_EMPTY\n"
        "29 Nov 14:35  OPENED_EMPTY\n"
        "29 Nov 14:34  OPENED_EMPTY");
    check_payload(&rig, 11,
        "{\"data\":{\"log\":\"29 Nov 14:43  OPENED_EMPTY\\n"
        "29 Nov 14:42  OPENED_EMPTY\\n29 Nov 14:41  OPENED_EMPTY\\n"
        "29 Nov 14:40  OPENED_EMPTY\\n29 Nov 14:39  OPENED_EMPTY\\n"
        "29 Nov 14:38  OPENED_EMPTY\\n29 Nov 14:37  OPENED_EMPTY\\n"
        "29 Nov 14:36  OPENED_EMPTY\\n29 Nov 14:35  OPENED_EMPTY\\n"
        "29 Nov 14:34  OPENED_EMPTY\"}}");
}

static void test_event_before_ntp_sync_reads_time_unknown_never_1970(void)
{
    Rig rig;
    EventTime epoch = at(0);   /* a clock that never synced, if misread */
    start_restored(&rig);
    CHECK(event_log_upload(&rig.log, BRIDGE_DELIVERED, unknown_time()));
    check_payload(&rig, 0,
        "{\"data\":{\"log\":\"time unknown  DELIVERED\","
        "\"lastDeliveryAt\":\"unknown\"}}");

    CHECK(event_log_upload(&rig.log, BRIDGE_COLLECTED, epoch));
    check_payload(&rig, 1,
        "{\"data\":{\"log\":\"time unknown  COLLECTED\\n"
        "time unknown  DELIVERED\"}}");
    CHECK(strstr(rig.payloads[1], "1970") == NULL);
    CHECK(strstr(rig.payloads[1], "Jan") == NULL);
}

static void test_time_format_crosses_midnight_month_year_and_leap_day(void)
{
    char text[EVENT_LOG_TIME_MAX];
    event_log_format_time(at(1796058300LL), text);   /* 2026-11-30T17:05Z */
    check_str("01 Dec 00:05", text);
    event_log_format_time(at(1798739940LL), text);   /* 2026-12-31T17:59Z */
    check_str("01 Jan 00:59", text);
    event_log_format_time(at(1835370000LL), text);   /* 2028-02-28T17:00Z */
    check_str("29 Feb 00:00", text);
    event_log_format_time(unknown_time(), text);
    check_str("unknown", text);
}

static void test_failed_publish_keeps_the_log_so_a_retry_writes_the_same_text(void)
{
    Rig rig;
    start_restored(&rig);
    CHECK(event_log_upload(&rig.log, BRIDGE_DELIVERED, at(T_29NOV_1432)));

    rig.online = false;
    CHECK(!event_log_upload(&rig.log, BRIDGE_COLLECTED, at(T_29NOV_1432 + 60)));
    check_text(&rig, "29 Nov 14:32  DELIVERED");

    rig.online = true;
    CHECK(event_log_upload(&rig.log, BRIDGE_COLLECTED, at(T_29NOV_1432 + 60)));
    CHECK_EQ_INT(2, rig.publish_count);
    check_payload(&rig, 1,
        "{\"data\":{\"log\":\"29 Nov 14:33  COLLECTED\\n"
        "29 Nov 14:32  DELIVERED\"}}");
}

/* ---- Restoring the log from the get-response ---- */

static void test_restart_keeps_the_shadow_log_and_the_next_event_goes_on_top(void)
{
    Rig rig;
    start(&rig);
    event_log_on_connect(&rig.log);
    event_log_tick(&rig.log, 0);
    CHECK(restore(&rig,
        "{\"deviceid\":\"0b6d4e1a-8a43-4c1c-9a52-2f9e1a3b7c11\","
        "\"data\":{\"lastDeliveryAt\":\"29 Nov 14:32\",\"lastSeenAt\":1795937520000,"
        "\"lid\":\"CLOSED\",\"log\":\"29 Nov 14:32  DELIVERED\\n29 Nov 12:10  OPENED_EMPTY\","
        "\"state\":\"OCCUPIED\"},\"rev\":42,\"modified\":1795937520123}"));
    check_text(&rig, "29 Nov 14:32  DELIVERED\n29 Nov 12:10  OPENED_EMPTY");

    CHECK(event_log_upload(&rig.log, BRIDGE_COLLECTED, at(T_29NOV_1432 + 3600)));
    check_payload(&rig, 0,
        "{\"data\":{\"log\":\"29 Nov 15:32  COLLECTED\\n"
        "29 Nov 14:32  DELIVERED\\n29 Nov 12:10  OPENED_EMPTY\"}}");
}

static void test_restore_skips_nested_values_and_ignores_log_outside_data(void)
{
    Rig rig;
    start(&rig);
    CHECK(restore(&rig,
        " { \"log\" : \"top level\" , \"meta\" : { \"data\" : { \"log\" : \"nested\" } ,"
        " \"a\" : [ 1 , { \"b\" : \"}]\\\"\" } , true , null , -1.5e3 ] } ,"
        " \"data\" : { \"x\" : { \"log\" : \"too deep\" } , \"log\" : \"real\" } } "));
    check_text(&rig, "real");
}

static void test_restore_with_no_data_or_a_null_log_starts_empty(void)
{
    Rig rig;
    start(&rig);
    CHECK(restore(&rig, "{\"deviceid\":\"d\",\"rev\":0}"));
    CHECK(event_log_ready(&rig.log));
    check_text(&rig, "");

    start(&rig);
    CHECK(restore(&rig, "{\"data\":{\"log\":null}}"));
    check_text(&rig, "");

    start(&rig);
    CHECK(restore(&rig, "{\"data\":{\"log\":\"\"}}"));
    check_text(&rig, "");

    /* A never-written Shadow: NETPIE answers with deviceid and no data. */
    start(&rig);
    CHECK(restore(&rig, "{\"deviceid\":\"d\",\"data\":null,\"rev\":0}"));
    CHECK(event_log_ready(&rig.log));
}

/* An error-shaped reply isn't the Shadow: accepting it would wipe the
 * Shadow's older lines on the next upload. */
static void test_a_reply_with_neither_data_nor_deviceid_is_not_a_restore(void)
{
    static const char *const not_shadow[] = {
        "{}",
        "{\"code\":401,\"message\":\"unauthorized\"}",
        "{\"data\":[1,2]}",
        "{\"data\":\"text\",\"rev\":1}",
    };
    Rig rig;
    size_t i;
    start(&rig);
    event_log_tick(&rig.log, 0);
    for (i = 0; i < sizeof not_shadow / sizeof not_shadow[0]; i++) {
        CHECK(!restore(&rig, not_shadow[i]));
        if (event_log_ready(&rig.log)) {
            printf("      accepted: %s\n", not_shadow[i]);
        }
    }
    CHECK(!event_log_ready(&rig.log));
    event_log_tick(&rig.log, EVENT_LOG_GET_RETRY_MS);
    CHECK_EQ_INT(2, rig.get_count);
}

static void test_restore_drops_carriage_returns_so_crlf_logs_read_cleanly(void)
{
    Rig rig;
    start(&rig);
    CHECK(restore(&rig, "{\"data\":{\"log\":\"29 Nov 14:32  DELIVERED\\r\\n"
                        "29 Nov 12:10  OPENED_EMPTY\\r\\n\"}}"));
    check_text(&rig, "29 Nov 14:32  DELIVERED\n29 Nov 12:10  OPENED_EMPTY");
}

static void test_an_embedded_nul_in_the_reply_is_malformed(void)
{
    static const char json[] = "{\"deviceid\":\"d\",\"n\":1\0}";
    Rig rig;
    start(&rig);
    CHECK(!event_log_restore(&rig.log, json, sizeof json - 1u));
    CHECK(!event_log_ready(&rig.log));
}

static void test_unanswered_gets_are_counted_until_a_restore(void)
{
    Rig rig;
    uint32_t i;
    start(&rig);
    CHECK_EQ_INT(0, event_log_gets_unanswered(&rig.log));
    for (i = 0; i < EVENT_LOG_GET_WARN_AFTER; i++) {
        event_log_tick(&rig.log, i * EVENT_LOG_GET_RETRY_MS);
    }
    CHECK_EQ_INT(EVENT_LOG_GET_WARN_AFTER, event_log_gets_unanswered(&rig.log));

    rig.online = false;   /* a get that wasn't sent doesn't count */
    event_log_tick(&rig.log, EVENT_LOG_GET_WARN_AFTER * EVENT_LOG_GET_RETRY_MS);
    CHECK_EQ_INT(EVENT_LOG_GET_WARN_AFTER, event_log_gets_unanswered(&rig.log));

    CHECK(restore(&rig, "{\"data\":{}}"));
    CHECK_EQ_INT(0, event_log_gets_unanswered(&rig.log));
}

static void test_restore_keeps_only_ten_lines_skips_blank_ones_and_cuts_long_ones(void)
{
    Rig rig;
    start(&rig);
    CHECK(restore(&rig,
        "{\"data\":{\"log\":\"1\\n\\n2\\n3\\n4\\n5\\n6\\n7\\n8\\n"
        "this line is far too long to be one of ours\\n10\\n11\\n12\\n\"}}"));
    check_text(&rig, "1\n2\n3\n4\n5\n6\n7\n8\nthis line is far too long to \n10");
}

static void test_restore_decodes_json_escapes_and_upload_escapes_them_back(void)
{
    Rig rig;
    start(&rig);
    CHECK(restore(&rig,
        "{\"data\":{\"log\":\"a \\\"q\\\" b\\\\c\\/d \\u0041\\u00e9\\tX\\r\\bY\"}}"));
    /* \u00e9 is not ASCII and \t, \b are control characters: each '?'.
     * \r is dropped. */
    check_text(&rig, "a \"q\" b\\c/d A??X?Y");

    CHECK(event_log_upload(&rig.log, BRIDGE_OPENED_EMPTY, at(T_29NOV_1432)));
    check_payload(&rig, 0,
        "{\"data\":{\"log\":\"29 Nov 14:32  OPENED_EMPTY\\n"
        "a \\\"q\\\" b\\\\c/d A??X?Y\"}}");
}

static void test_malformed_get_response_is_ignored_and_the_get_is_retried(void)
{
    static const char *const bad[] = {
        "",
        "not json",
        "[1,2]",
        "{\"data\":{\"log\":\"unterminated}}",
        "{\"data\":{\"log\":\"bad escape \\x\"}}",
        "{\"data\":{\"log\":\"short \\u00\"}}",
        "{\"data\":{\"log\" \"no colon\"}}",
        "{\"data\":{\"log\":\"ok\"",
        "{\"data\":[\"x\",{\"y\":1}}",
    };
    Rig rig;
    size_t i;
    start(&rig);
    event_log_tick(&rig.log, 0);
    for (i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        CHECK(!restore(&rig, bad[i]));
        if (event_log_ready(&rig.log)) {
            printf("      accepted: %s\n", bad[i]);
        }
        CHECK(!event_log_ready(&rig.log));
    }
    CHECK(!event_log_upload(&rig.log, BRIDGE_DELIVERED, at(T_29NOV_1432)));
    event_log_tick(&rig.log, EVENT_LOG_GET_RETRY_MS);
    CHECK_EQ_INT(2, rig.get_count);
}

static void test_a_later_get_response_never_overwrites_newer_events(void)
{
    Rig rig;
    start_restored(&rig);
    CHECK(event_log_upload(&rig.log, BRIDGE_DELIVERED, at(T_29NOV_1432)));
    CHECK(!restore(&rig, "{\"data\":{\"log\":\"stale\"}}"));
    check_text(&rig, "29 Nov 14:32  DELIVERED");
}

/* Ten restored lines of 29 '"' each: every character escapes to 2. */
static void restore_worst_case_log(Rig *rig)
{
    char json[1024];
    unsigned i;
    unsigned j;
    strcpy(json, "{\"data\":{\"log\":\"");
    for (i = 0; i < EVENT_LOG_LINES; i++) {
        for (j = 0; j < EVENT_LOG_LINE_MAX; j++) {
            strcat(json, "\\\"");
        }
        strcat(json, "\\n");
    }
    strcat(json, "\"}}");
    CHECK(restore(rig, json));
}

static void test_the_longest_payload_fills_payload_max_exactly(void)
{
    Rig rig;
    start(&rig);
    restore_worst_case_log(&rig);
    CHECK(event_log_upload(&rig.log, BRIDGE_DELIVERED, at(T_29NOV_1432)));
    CHECK_EQ_INT(EVENT_LOG_PAYLOAD_MAX - 1u, strlen(rig.payloads[0]));

    start(&rig);
    restore_worst_case_log(&rig);
    CHECK(event_log_upload(&rig.log, BRIDGE_OPENED_OCCUPIED, at(T_29NOV_1432)));
    CHECK(strlen(rig.payloads[0]) < EVENT_LOG_PAYLOAD_MAX - 1u);
}

int main(void)
{
    RUN_TEST(test_upload_waits_until_the_get_response_is_restored);
    RUN_TEST(test_tick_asks_for_the_shadow_once_then_again_after_the_retry_wait);
    RUN_TEST(test_get_retry_wait_works_across_ms_wraparound);
    RUN_TEST(test_reconnect_asks_for_the_shadow_again_at_once);
    RUN_TEST(test_a_failed_get_request_is_tried_again_at_the_next_tick);
    RUN_TEST(test_no_get_is_asked_once_restored);
    RUN_TEST(test_delivered_writes_log_and_last_delivery_in_thai_time);
    RUN_TEST(test_four_outcomes_are_logged_newest_first);
    RUN_TEST(test_last_delivery_is_written_only_on_delivered);
    RUN_TEST(test_twelve_events_keep_only_the_newest_ten);
    RUN_TEST(test_event_before_ntp_sync_reads_time_unknown_never_1970);
    RUN_TEST(test_time_format_crosses_midnight_month_year_and_leap_day);
    RUN_TEST(test_failed_publish_keeps_the_log_so_a_retry_writes_the_same_text);
    RUN_TEST(test_restart_keeps_the_shadow_log_and_the_next_event_goes_on_top);
    RUN_TEST(test_restore_skips_nested_values_and_ignores_log_outside_data);
    RUN_TEST(test_restore_with_no_data_or_a_null_log_starts_empty);
    RUN_TEST(test_a_reply_with_neither_data_nor_deviceid_is_not_a_restore);
    RUN_TEST(test_restore_drops_carriage_returns_so_crlf_logs_read_cleanly);
    RUN_TEST(test_an_embedded_nul_in_the_reply_is_malformed);
    RUN_TEST(test_unanswered_gets_are_counted_until_a_restore);
    RUN_TEST(test_restore_keeps_only_ten_lines_skips_blank_ones_and_cuts_long_ones);
    RUN_TEST(test_restore_decodes_json_escapes_and_upload_escapes_them_back);
    RUN_TEST(test_malformed_get_response_is_ignored_and_the_get_is_retried);
    RUN_TEST(test_a_later_get_response_never_overwrites_newer_events);
    RUN_TEST(test_the_longest_payload_fills_payload_max_exactly);
    return TEST_SUMMARY();
}
