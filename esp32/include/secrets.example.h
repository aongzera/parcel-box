/*
 * Placeholder secrets for the ESP32. Copy this file to secrets.h (gitignored)
 * in the same folder and fill in the real values, which you get privately
 * from the code owner. Never commit secrets.h, and never paste these values
 * into issues, PRs or the group chat (product.md section 5, "Secrets").
 * CI builds with this file copied as is.
 */
#ifndef SECRETS_H
#define SECRETS_H

/* The WiFi network the Box joins. */
#define WIFI_SSID     "your-wifi-name"
#define WIFI_PASSWORD "your-wifi-password"

/* NETPIE 2020: the `box` Device's keys (docs/guides/netpie.md, step 3).
 * Only this Device may write the Box's Shadow. */
#define NETPIE_CLIENT_ID "your-device-client-id"
#define NETPIE_TOKEN     "your-device-token"
#define NETPIE_SECRET    "your-device-secret"

/* Telegram (docs/guides/telegram.md). */
#define TELEGRAM_BOT_TOKEN "123456789:your-bot-token"
#define TELEGRAM_CHAT_ID   "-1001234567890"

#endif /* SECRETS_H */
