/*
 * Telegram Alerts logic implementation: see telegram_alert.h.
 */
#include "telegram_alert.h"

#include <stdio.h>
#include <string.h>

bool telegram_alert_should_send(BridgeOutcome outcome)
{
    switch (outcome) {
    case BRIDGE_DELIVERED:
    case BRIDGE_COLLECTED:
    case BRIDGE_OPENED_OCCUPIED:
        return true;
    case BRIDGE_OPENED_EMPTY:
    default:
        return false;
    }
}

bool telegram_alert_format_message(BridgeOutcome outcome,
                                   EventTime time,
                                   char *dest,
                                   size_t dest_size)
{
    if (!dest || dest_size == 0) {
        return false;
    }
    dest[0] = '\0';

    if (!telegram_alert_should_send(outcome)) {
        return false;
    }

    bool has_time = time.known &&
                    time.unix_s >= EVENT_TIME_SANE_MIN &&
                    time.unix_s <= EVENT_TIME_SANE_MAX;
    unsigned hours = 0;
    unsigned minutes = 0;
    if (has_time) {
        int64_t local_s = time.unix_s + TELEGRAM_ALERT_TZ_OFFSET_S;
        int64_t seconds = local_s % 86400;
        hours = (unsigned)(seconds / 3600);
        minutes = (unsigned)((seconds / 60) % 60);
    }

    int n = 0;
    switch (outcome) {
    case BRIDGE_DELIVERED:
        if (has_time) {
            n = snprintf(dest, dest_size, "📦 Parcel delivered at %02u:%02u", hours, minutes);
        } else {
            n = snprintf(dest, dest_size, "📦 Parcel delivered");
        }
        break;
    case BRIDGE_COLLECTED:
        if (has_time) {
            n = snprintf(dest, dest_size, "📭 Parcels collected at %02u:%02u", hours, minutes);
        } else {
            n = snprintf(dest, dest_size, "📭 Parcels collected");
        }
        break;
    case BRIDGE_OPENED_OCCUPIED:
        if (has_time) {
            n = snprintf(dest, dest_size, "⚠️ Box opened, a parcel is still inside (%02u:%02u)", hours, minutes);
        } else {
            n = snprintf(dest, dest_size, "⚠️ Box opened, a parcel is still inside");
        }
        break;
    default:
        return false;
    }

    if (n < 0 || (size_t)n >= dest_size) {
        dest[0] = '\0';
        return false;
    }
    return true;
}

static bool is_unreserved(unsigned char c)
{
    return (c >= 'A' && c <= 'Z') ||
           (c >= 'a' && c <= 'z') ||
           (c >= '0' && c <= '9') ||
           c == '-' || c == '_' || c == '.' || c == '~';
}

bool telegram_url_encode(const char *src, char *dest, size_t dest_size)
{
    static const char hex[] = "0123456789ABCDEF";

    if (!src || !dest || dest_size == 0) {
        return false;
    }

    size_t j = 0;
    for (size_t i = 0; src[i] != '\0'; i++) {
        unsigned char c = (unsigned char)src[i];
        if (is_unreserved(c)) {
            if (j + 1 >= dest_size) {
                dest[0] = '\0';
                return false;
            }
            dest[j++] = (char)c;
        } else {
            if (j + 3 >= dest_size) {
                dest[0] = '\0';
                return false;
            }
            dest[j++] = '%';
            dest[j++] = hex[(c >> 4) & 0x0F];
            dest[j++] = hex[c & 0x0F];
        }
    }
    dest[j] = '\0';
    return true;
}

bool telegram_alert_build_url(const char *bot_token,
                              const char *chat_id,
                              const char *message,
                              char *dest,
                              size_t dest_size)
{
    if (!bot_token || bot_token[0] == '\0' ||
        !chat_id || chat_id[0] == '\0' ||
        !message || !dest || dest_size == 0) {
        return false;
    }

    char encoded[TELEGRAM_ALERT_ENCODED_MAX];
    if (!telegram_url_encode(message, encoded, sizeof(encoded))) {
        dest[0] = '\0';
        return false;
    }

    int n = snprintf(dest, dest_size,
                     "https://api.telegram.org/bot%s/sendMessage?chat_id=%s&text=%s",
                     bot_token, chat_id, encoded);
    if (n < 0 || (size_t)n >= dest_size) {
        dest[0] = '\0';
        return false;
    }
    return true;
}
