/*
 * PC unit tests for Telegram Alerts (telegram_alert.h).
 * Verifies message formatting for all outcomes, time handling, URL encoding,
 * and URL building without Arduino dependencies (`make test`).
 */
#include <string.h>

#include "event_time.h"
#include "telegram_alert.h"
#include "test_harness.h"

static void test_should_send_alerts_for_expected_outcomes(void)
{
    CHECK(telegram_alert_should_send(BRIDGE_DELIVERED));
    CHECK(telegram_alert_should_send(BRIDGE_COLLECTED));
    CHECK(telegram_alert_should_send(BRIDGE_OPENED_OCCUPIED));
    CHECK(!telegram_alert_should_send(BRIDGE_OPENED_EMPTY));
    CHECK(!telegram_alert_should_send((BridgeOutcome)99));
}

static void test_delivered_alert_message_with_known_time(void)
{
    /* 1794123125 = 2026-11-08T07:32:05Z -> 14:32 Thai time (UTC+7) */
    EventTime time = event_time_from_clock(1794123125);
    char text[TELEGRAM_ALERT_MESSAGE_MAX];

    CHECK(telegram_alert_format_message(BRIDGE_DELIVERED, time, text, sizeof(text)));
    CHECK(strcmp(text, "📦 Parcel delivered at 14:32") == 0);
}

static void test_collected_alert_message_with_known_time(void)
{
    /* 1794135900 = 2026-11-08T11:05:00Z -> 18:05 Thai time (UTC+7) */
    EventTime time = event_time_from_clock(1794135900);
    char text[TELEGRAM_ALERT_MESSAGE_MAX];

    CHECK(telegram_alert_format_message(BRIDGE_COLLECTED, time, text, sizeof(text)));
    CHECK(strcmp(text, "📭 Parcels collected at 18:05") == 0);
}

static void test_opened_occupied_alert_message_with_known_time(void)
{
    /* 1794103920 = 2026-11-08T02:12:00Z -> 09:12 Thai time (UTC+7) */
    EventTime time = event_time_from_clock(1794103920);
    char text[TELEGRAM_ALERT_MESSAGE_MAX];

    CHECK(telegram_alert_format_message(BRIDGE_OPENED_OCCUPIED, time, text, sizeof(text)));
    CHECK(strcmp(text, "⚠️ Box opened, a parcel is still inside (09:12)") == 0);
}

static void test_thai_time_midnight_wraparound(void)
{
    char text[TELEGRAM_ALERT_MESSAGE_MAX];

    /* 1794157199 = 2026-11-08T16:59:59Z -> 23:59 Thai time */
    EventTime before_midnight = event_time_from_clock(1794157199);
    CHECK(telegram_alert_format_message(BRIDGE_DELIVERED, before_midnight, text, sizeof(text)));
    CHECK(strcmp(text, "📦 Parcel delivered at 23:59") == 0);

    /* 1794157200 = 2026-11-08T17:00:00Z -> 00:00 Thai time */
    EventTime at_midnight = event_time_from_clock(1794157200);
    CHECK(telegram_alert_format_message(BRIDGE_DELIVERED, at_midnight, text, sizeof(text)));
    CHECK(strcmp(text, "📦 Parcel delivered at 00:00") == 0);

    /* 1794180600 = 2026-11-08T23:30:00Z -> 06:30 Thai time */
    EventTime after_midnight = event_time_from_clock(1794180600);
    CHECK(telegram_alert_format_message(BRIDGE_COLLECTED, after_midnight, text, sizeof(text)));
    CHECK(strcmp(text, "📭 Parcels collected at 06:30") == 0);

    /* EVENT_TIME_SANE_MAX = 9999-12-31T23:59:59Z -> 06:59 Thai time, no overflow */
    EventTime max_sane = event_time_from_clock(EVENT_TIME_SANE_MAX);
    CHECK(telegram_alert_format_message(BRIDGE_OPENED_OCCUPIED, max_sane, text, sizeof(text)));
    CHECK(strcmp(text, "⚠️ Box opened, a parcel is still inside (06:59)") == 0);

    /* Past EVENT_TIME_SANE_MAX must be treated as unknown */
    EventTime past_max = { true, EVENT_TIME_SANE_MAX + 1 };
    CHECK(telegram_alert_format_message(BRIDGE_DELIVERED, past_max, text, sizeof(text)));
    CHECK(strcmp(text, "📦 Parcel delivered") == 0);
}

static void test_alerts_with_unknown_time_omit_time_gracefully(void)
{
    EventTime unknown_time = { false, 0 };
    char text[TELEGRAM_ALERT_MESSAGE_MAX];

    CHECK(telegram_alert_format_message(BRIDGE_DELIVERED, unknown_time, text, sizeof(text)));
    CHECK(strcmp(text, "📦 Parcel delivered") == 0);

    CHECK(telegram_alert_format_message(BRIDGE_COLLECTED, unknown_time, text, sizeof(text)));
    CHECK(strcmp(text, "📭 Parcels collected") == 0);

    CHECK(telegram_alert_format_message(BRIDGE_OPENED_OCCUPIED, unknown_time, text, sizeof(text)));
    CHECK(strcmp(text, "⚠️ Box opened, a parcel is still inside") == 0);
}

static void test_alerts_with_unsynced_boot_time_never_show_1970(void)
{
    /* Clock at boot counting from 0 before NTP sync */
    EventTime boot_time = event_time_from_clock(0);
    char text[TELEGRAM_ALERT_MESSAGE_MAX];

    CHECK(telegram_alert_format_message(BRIDGE_DELIVERED, boot_time, text, sizeof(text)));
    CHECK(strcmp(text, "📦 Parcel delivered") == 0);

    /* Even if marked known with 0, must not show 1970 */
    EventTime forced_zero = { true, 0 };
    CHECK(telegram_alert_format_message(BRIDGE_DELIVERED, forced_zero, text, sizeof(text)));
    CHECK(strcmp(text, "📦 Parcel delivered") == 0);

    EventTime forced_boot = { true, 120 };
    CHECK(telegram_alert_format_message(BRIDGE_COLLECTED, forced_boot, text, sizeof(text)));
    CHECK(strcmp(text, "📭 Parcels collected") == 0);

    CHECK(telegram_alert_format_message(BRIDGE_OPENED_OCCUPIED, forced_boot, text, sizeof(text)));
    CHECK(strcmp(text, "⚠️ Box opened, a parcel is still inside") == 0);
}

static void test_opened_empty_produces_no_message(void)
{
    EventTime time = event_time_from_clock(1794148325);
    char text[TELEGRAM_ALERT_MESSAGE_MAX] = "original";

    CHECK(!telegram_alert_format_message(BRIDGE_OPENED_EMPTY, time, text, sizeof(text)));
    CHECK(text[0] == '\0');
}

static void test_url_encoding(void)
{
    char encoded[TELEGRAM_ALERT_ENCODED_MAX];

    CHECK(telegram_url_encode("Hello from the Box", encoded, sizeof(encoded)));
    CHECK(strcmp(encoded, "Hello%20from%20the%20Box") == 0);

    CHECK(telegram_url_encode("ABC-abc_123.~", encoded, sizeof(encoded)));
    CHECK(strcmp(encoded, "ABC-abc_123.~") == 0);

    CHECK(telegram_url_encode("📦 Parcel delivered at 14:32", encoded, sizeof(encoded)));
    CHECK(strcmp(encoded, "%F0%9F%93%A6%20Parcel%20delivered%20at%2014%3A32") == 0);

    CHECK(telegram_url_encode("📭 Parcels collected at 18:05", encoded, sizeof(encoded)));
    CHECK(strcmp(encoded, "%F0%9F%93%AD%20Parcels%20collected%20at%2018%3A05") == 0);

    CHECK(telegram_url_encode("⚠️ Box opened, a parcel is still inside (09:12)", encoded, sizeof(encoded)));
    CHECK(strcmp(encoded, "%E2%9A%A0%EF%B8%8F%20Box%20opened%2C%20a%20parcel%20is%20still%20inside%20%2809%3A12%29") == 0);
}

static void test_build_url(void)
{
    char url[TELEGRAM_ALERT_URL_MAX];

    CHECK(telegram_alert_build_url("123:TOKEN", "-100123", "Hello from the Box", url, sizeof(url)));
    CHECK(strcmp(url, "https://api.telegram.org/bot123:TOKEN/sendMessage?chat_id=-100123&text=Hello%20from%20the%20Box") == 0);

    /* Null or empty inputs */
    CHECK(!telegram_alert_build_url(NULL, "-100123", "Hello", url, sizeof(url)));
    CHECK(!telegram_alert_build_url("", "-100123", "Hello", url, sizeof(url)));
    CHECK(!telegram_alert_build_url("token", NULL, "Hello", url, sizeof(url)));
    CHECK(!telegram_alert_build_url("token", "", "Hello", url, sizeof(url)));
    CHECK(!telegram_alert_build_url("token", "-100123", NULL, url, sizeof(url)));
    CHECK(!telegram_alert_build_url("token", "-100123", "Hello", NULL, sizeof(url)));
    CHECK(!telegram_alert_build_url("token", "-100123", "Hello", url, 0));
}

static void test_insufficient_buffer_fails_safely(void)
{
    EventTime time = event_time_from_clock(1794148325);
    char small[8];

    CHECK(!telegram_alert_format_message(BRIDGE_DELIVERED, time, small, sizeof(small)));
    CHECK(small[0] == '\0');

    CHECK(!telegram_url_encode("Hello from the Box", small, sizeof(small)));
    CHECK(small[0] == '\0');

    CHECK(!telegram_alert_build_url("123:TOKEN", "-100123", "Hello", small, sizeof(small)));
    CHECK(small[0] == '\0');
}

int main(void)
{
    RUN_TEST(test_should_send_alerts_for_expected_outcomes);
    RUN_TEST(test_delivered_alert_message_with_known_time);
    RUN_TEST(test_collected_alert_message_with_known_time);
    RUN_TEST(test_opened_occupied_alert_message_with_known_time);
    RUN_TEST(test_thai_time_midnight_wraparound);
    RUN_TEST(test_alerts_with_unknown_time_omit_time_gracefully);
    RUN_TEST(test_alerts_with_unsynced_boot_time_never_show_1970);
    RUN_TEST(test_opened_empty_produces_no_message);
    RUN_TEST(test_url_encoding);
    RUN_TEST(test_build_url);
    RUN_TEST(test_insufficient_buffer_fails_safely);

    return TEST_SUMMARY();
}
