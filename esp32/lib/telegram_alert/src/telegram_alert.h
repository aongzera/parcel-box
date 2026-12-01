/*
 * Telegram Alerts: formats plain-language messages for Events and builds
 * URLs for the Telegram Bot API (docs/guides/telegram.md and product.md
 * sections 4 and 5).
 *
 * Every Event except OPENED_EMPTY raises an Alert:
 *   - DELIVERED:       "📦 Parcel delivered at 14:32" or "📦 Parcel delivered"
 *   - COLLECTED:       "📭 Parcels collected at 18:05" or "📭 Parcels collected"
 *   - OPENED_OCCUPIED: "⚠️ Box opened, a parcel is still inside (09:12)" or
 *                      "⚠️ Box opened, a parcel is still inside"
 *   - OPENED_EMPTY:    no message (goes into Event log only)
 *
 * If the Event's arrival time is unknown (NTP had never synced), the time is
 * omitted gracefully without showing 1970.
 *
 * Pure C99 with no Arduino calls, so it is tested on the PC (`make test`).
 */
#ifndef TELEGRAM_ALERT_H
#define TELEGRAM_ALERT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "bridge_link.h"
#include "event_time.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Maximum length of a plain-language alert message, including NUL terminator. */
#define TELEGRAM_ALERT_MESSAGE_MAX 96

/* Maximum length of a URL-encoded alert message, including NUL terminator. */
#define TELEGRAM_ALERT_ENCODED_MAX 256

/* Maximum length of the full Telegram sendMessage URL, including NUL. */
#define TELEGRAM_ALERT_URL_MAX 512

/* Offset from UTC for user-facing Alert timestamps: Thai time (UTC+7). */
#define TELEGRAM_ALERT_TZ_OFFSET_S (7 * 3600LL)

/**
 * Returns true if the given outcome triggers a Telegram alert.
 * DELIVERED, COLLECTED, and OPENED_OCCUPIED trigger alerts.
 * OPENED_EMPTY does not.
 */
bool telegram_alert_should_send(BridgeOutcome outcome);

/**
 * Formats a plain-language message for the given outcome and time.
 * If time is known (NTP synced), includes the time formatted as HH:MM in
 * Thai time (UTC+7).
 * If time is unknown, omits the time without printing 1970.
 *
 * Returns true if formatted successfully, false if the outcome does not
 * trigger an alert or if dest_size is insufficient.
 */
bool telegram_alert_format_message(BridgeOutcome outcome,
                                   EventTime time,
                                   char *dest,
                                   size_t dest_size);

/**
 * URL-encodes a string according to RFC 3986 (percent-encoding).
 * Characters A-Z, a-z, 0-9, '-', '_', '.', '~' are left unencoded.
 * All other bytes are encoded as %XX in uppercase hex.
 *
 * Returns true if encoded successfully, false if dest_size is insufficient or
 * src/dest is NULL.
 */
bool telegram_url_encode(const char *src, char *dest, size_t dest_size);

/**
 * Builds the full Telegram Bot API sendMessage URL:
 *   https://api.telegram.org/bot<token>/sendMessage?chat_id=<chat_id>&text=<encoded_message>
 *
 * Returns true if built successfully, false if any parameter is NULL/empty or
 * dest_size is insufficient.
 */
bool telegram_alert_build_url(const char *bot_token,
                              const char *chat_id,
                              const char *message,
                              char *dest,
                              size_t dest_size);

#ifdef __cplusplus
}
#endif

#endif /* TELEGRAM_ALERT_H */
