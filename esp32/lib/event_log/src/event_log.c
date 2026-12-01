/* The recent-Events log on the NETPIE Device Shadow: see event_log.h. */
#include "event_log.h"

#include <stdio.h>
#include <string.h>

/* Thai time (UTC+7), as on the Telegram Alerts. */
#define THAI_OFFSET_S (7 * 3600LL)

/* How deep the get-response's JSON may nest before it counts as malformed,
 * so a hostile reply can't overflow the MQTT task's stack. */
#define JSON_MAX_DEPTH 16

void event_log_init(EventLog *log, EventLogOutputs outputs)
{
    memset(log, 0, sizeof *log);
    log->outputs = outputs;
}

void event_log_on_connect(EventLog *log)
{
    log->get_requested = false;   /* ask again at the next tick */
}

void event_log_tick(EventLog *log, uint32_t now_ms)
{
    if (log->restored || log->outputs.request_get == NULL) {
        return;
    }
    /* The wait as an unsigned difference, so it is right across the wrap. */
    if (log->get_requested &&
        (uint32_t)(now_ms - log->requested_at_ms) < EVENT_LOG_GET_RETRY_MS) {
        return;
    }
    if (log->outputs.request_get(log->outputs.context)) {
        log->get_requested = true;
        log->requested_at_ms = now_ms;
        log->gets_unanswered++;
    }
}

bool event_log_ready(const EventLog *log)
{
    return log->restored;
}

uint32_t event_log_gets_unanswered(const EventLog *log)
{
    return log->restored ? 0u : log->gets_unanswered;
}

/* ---- Time ---- */

/* Days since 1970-01-01 to a civil date (Howard Hinnant's algorithm). */
static void civil_from_days(int64_t days, unsigned *month, unsigned *day)
{
    int64_t z = days + 719468;
    int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    int64_t doe = z - era * 146097;
    int64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    int64_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    int64_t mp = (5 * doy + 2) / 153;
    *day = (unsigned)(doy - (153 * mp + 2) / 5 + 1);
    *month = (unsigned)(mp < 10 ? mp + 3 : mp - 9);
}

static bool time_is_known(EventTime time)
{
    return time.known && time.unix_s >= EVENT_TIME_SANE_MIN &&
           time.unix_s <= EVENT_TIME_SANE_MAX;
}

void event_log_format_time(EventTime time, char text[EVENT_LOG_TIME_MAX])
{
    static const char *const months[12] = {
        "Jan", "Feb", "Mar", "Apr", "May", "Jun",
        "Jul", "Aug", "Sep", "Oct", "Nov", "Dec",
    };
    int64_t local_s;
    int64_t seconds;
    unsigned month;
    unsigned day;

    if (!time_is_known(time)) {
        strcpy(text, "unknown");
        return;
    }
    local_s = time.unix_s + THAI_OFFSET_S;   /* positive: past SANE_MIN */
    seconds = local_s % 86400;
    civil_from_days(local_s / 86400, &month, &day);
    snprintf(text, EVENT_LOG_TIME_MAX, "%02u %s %02u:%02u", day, months[month - 1u],
             (unsigned)(seconds / 3600), (unsigned)((seconds / 60) % 60));
}

/* "29 Nov 14:32  DELIVERED" or "time unknown  DELIVERED". */
static void format_line(BridgeOutcome outcome, EventTime time,
                        char line[EVENT_LOG_LINE_MAX + 1u])
{
    char when[EVENT_LOG_TIME_MAX];
    if (time_is_known(time)) {
        event_log_format_time(time, when);
    } else {
        strcpy(when, "time unknown");
    }
    snprintf(line, EVENT_LOG_LINE_MAX + 1u, "%s  %s", when, bridge_outcome_name(outcome));
}

/* ---- Writing the payload ---- */

typedef struct {
    char *buf;
    size_t size;
    size_t len;
    bool overflow;
} Out;

static void put(Out *out, char c)
{
    if (out->len + 1u >= out->size) {
        out->overflow = true;
        return;
    }
    out->buf[out->len++] = c;
    out->buf[out->len] = '\0';
}

static void put_raw(Out *out, const char *text)
{
    while (*text != '\0') {
        put(out, *text++);
    }
}

/* `text` as the inside of a JSON string. */
static void put_escaped(Out *out, const char *text)
{
    static const char hex[] = "0123456789abcdef";
    for (; *text != '\0'; text++) {
        unsigned char c = (unsigned char)*text;
        if (c == '"' || c == '\\') {
            put(out, '\\');
            put(out, (char)c);
        } else if (c == '\n') {
            put_raw(out, "\\n");
        } else if (c < 0x20u) {
            put_raw(out, "\\u00");
            put(out, hex[c >> 4]);
            put(out, hex[c & 0x0Fu]);
        } else {
            put(out, (char)c);
        }
    }
}

bool event_log_upload(EventLog *log, BridgeOutcome outcome, EventTime time)
{
    char line[EVENT_LOG_LINE_MAX + 1u];
    uint32_t kept;
    uint32_t i;
    Out out;

    if (!log->restored || log->outputs.publish_update == NULL) {
        return false;   /* stays in the queue until the Shadow is read back */
    }
    format_line(outcome, time, line);
    kept = log->count < EVENT_LOG_LINES ? log->count : EVENT_LOG_LINES - 1u;

    out.buf = log->payload;
    out.size = sizeof log->payload;
    out.len = 0;
    out.overflow = false;
    log->payload[0] = '\0';
    put_raw(&out, "{\"data\":{\"log\":\"");
    put_escaped(&out, line);
    for (i = 0; i < kept; i++) {
        put_raw(&out, "\\n");
        put_escaped(&out, log->lines[i]);
    }
    put(&out, '"');
    if (outcome == BRIDGE_DELIVERED) {
        char when[EVENT_LOG_TIME_MAX];
        event_log_format_time(time, when);
        put_raw(&out, ",\"lastDeliveryAt\":\"");
        put_escaped(&out, when);
        put(&out, '"');
    }
    put_raw(&out, "}}");
    if (out.overflow) {
        return false;   /* can't happen: EVENT_LOG_PAYLOAD_MAX is the worst */
    }

    if (!log->outputs.publish_update(log->outputs.context, log->payload)) {
        return false;   /* the log is unchanged, so a retry sends the same */
    }
    memmove(log->lines[1], log->lines[0], kept * sizeof log->lines[0]);
    memcpy(log->lines[0], line, sizeof line);
    log->count = kept + 1u;
    return true;
}

void event_log_text(const EventLog *log, char text[EVENT_LOG_TEXT_MAX])
{
    Out out;
    uint32_t i;
    out.buf = text;
    out.size = EVENT_LOG_TEXT_MAX;
    out.len = 0;
    out.overflow = false;
    text[0] = '\0';
    for (i = 0; i < log->count; i++) {
        if (i > 0u) {
            put(&out, '\n');
        }
        put_raw(&out, log->lines[i]);
    }
}

/* ---- Reading the get-response ---- */

typedef struct {
    const char *p;
    const char *end;
} Cursor;

/* Where a decoded string's characters go: a short key to compare, the
 * log's lines, or nowhere (a value being skipped). */
typedef struct {
    char key[16];   /* "deviceid", "data", "log", with room to spare */
    size_t key_len;
    bool key_long;
    char (*lines)[EVENT_LOG_LINE_MAX + 1u];
    uint32_t count;
    size_t line_len;
} Sink;

static void skip_ws(Cursor *c)
{
    while (c->p < c->end &&
           (*c->p == ' ' || *c->p == '\t' || *c->p == '\n' || *c->p == '\r')) {
        c->p++;
    }
}

static bool take(Cursor *c, char expected)
{
    skip_ws(c);
    if (c->p < c->end && *c->p == expected) {
        c->p++;
        return true;
    }
    return false;
}

static bool peek(Cursor *c, char expected)
{
    skip_ws(c);
    return c->p < c->end && *c->p == expected;
}

static void end_line(Sink *sink)
{
    if (sink->line_len > 0u && sink->count < EVENT_LOG_LINES) {
        sink->count++;   /* blank lines are skipped */
    }
    sink->line_len = 0;
}

static void sink_put(Sink *sink, unsigned char ch)
{
    if (sink == NULL) {
        return;
    }
    if (sink->lines == NULL) {
        if (sink->key_len < sizeof sink->key - 1u) {
            sink->key[sink->key_len++] = (char)ch;
            sink->key[sink->key_len] = '\0';
        } else {
            sink->key_long = true;
        }
        return;
    }
    if (ch == '\n') {
        end_line(sink);
        return;
    }
    if (ch == '\r') {
        return;   /* CRLF logs: the '\n' ends the line */
    }
    if (sink->count >= EVENT_LOG_LINES || sink->line_len >= EVENT_LOG_LINE_MAX) {
        return;   /* past the 10th line, or cutting a long line */
    }
    if (ch < 0x20u || ch >= 0x7Fu) {
        ch = '?';   /* control characters and non-ASCII */
    }
    sink->lines[sink->count][sink->line_len++] = (char)ch;
    sink->lines[sink->count][sink->line_len] = '\0';
}

static int hex_value(char ch)
{
    if (ch >= '0' && ch <= '9') {
        return ch - '0';
    }
    if (ch >= 'a' && ch <= 'f') {
        return ch - 'a' + 10;
    }
    if (ch >= 'A' && ch <= 'F') {
        return ch - 'A' + 10;
    }
    return -1;
}

/* A JSON string, decoded into `sink` (NULL: skipped). */
static bool read_string(Cursor *c, Sink *sink)
{
    if (!take(c, '"')) {
        return false;
    }
    while (c->p < c->end) {
        char ch = *c->p++;
        if (ch == '"') {
            return true;
        }
        if (ch != '\\') {
            sink_put(sink, (unsigned char)ch);
            continue;
        }
        if (c->p >= c->end) {
            return false;
        }
        ch = *c->p++;
        switch (ch) {
        case '"': case '\\': case '/':
            sink_put(sink, (unsigned char)ch);
            break;
        case 'n': sink_put(sink, '\n'); break;
        case 't': sink_put(sink, '\t'); break;
        case 'r': sink_put(sink, '\r'); break;
        case 'b': sink_put(sink, '\b'); break;
        case 'f': sink_put(sink, '\f'); break;
        case 'u': {
            long code = 0;
            int i;
            if (c->end - c->p < 4) {
                return false;
            }
            for (i = 0; i < 4; i++) {
                int digit = hex_value(*c->p++);
                if (digit < 0) {
                    return false;
                }
                code = code * 16 + digit;
            }
            sink_put(sink, code < 0x80 ? (unsigned char)code : (unsigned char)'?');
            break;
        }
        default:
            return false;
        }
    }
    return false;   /* unterminated */
}

static bool skip_value(Cursor *c, int depth);

/* The members of an object whose '{' was just read, each value skipped. */
static bool skip_members(Cursor *c, int depth)
{
    if (take(c, '}')) {
        return true;
    }
    do {
        if (!read_string(c, NULL) || !take(c, ':') || !skip_value(c, depth)) {
            return false;
        }
    } while (take(c, ','));
    return take(c, '}');
}

static bool skip_value(Cursor *c, int depth)
{
    if (depth > JSON_MAX_DEPTH) {
        return false;
    }
    skip_ws(c);
    if (c->p >= c->end) {
        return false;
    }
    if (*c->p == '"') {
        return read_string(c, NULL);
    }
    if (*c->p == '{') {
        c->p++;
        return skip_members(c, depth + 1);
    }
    if (*c->p == '[') {
        c->p++;
        if (take(c, ']')) {
            return true;
        }
        do {
            if (!skip_value(c, depth + 1)) {
                return false;
            }
        } while (take(c, ','));
        return take(c, ']');
    }
    /* A number, true, false or null: a run of their characters. */
    {
        const char *start = c->p;
        /* strchr() also finds the NUL, so a NUL is checked for first. */
        while (c->p < c->end && *c->p != '\0' &&
               strchr("0123456789+-.eEtruefalsn", *c->p) != NULL) {
            c->p++;
        }
        return c->p > start;
    }
}

/* An object's key, read into `key`; true if it is a short exact match. */
static bool read_key(Cursor *c, Sink *key, const char *wanted, bool *matches)
{
    memset(key, 0, sizeof *key);
    if (!read_string(c, key) || !take(c, ':')) {
        return false;
    }
    *matches = !key->key_long && strcmp(key->key, wanted) == 0;
    return true;
}

/* The "data" object, whose '{' was just read: its "log" string goes to
 * `lines`. A log that isn't a string (null, say) leaves no lines. */
static bool read_data(Cursor *c, Sink *lines)
{
    Sink key;
    bool is_log;
    if (take(c, '}')) {
        return true;
    }
    do {
        if (!read_key(c, &key, "log", &is_log)) {
            return false;
        }
        if (is_log && peek(c, '"')) {
            lines->count = 0;
            lines->line_len = 0;
            if (!read_string(c, lines)) {
                return false;
            }
            end_line(lines);
        } else if (!skip_value(c, 2)) {
            return false;
        }
    } while (take(c, ','));
    return take(c, '}');
}

bool event_log_restore(EventLog *log, const char *json, size_t length)
{
    char lines[EVENT_LOG_LINES][EVENT_LOG_LINE_MAX + 1u];
    Cursor c;
    Sink sink;
    Sink key;
    bool is_data;
    bool is_shadow = false;   /* a `data` object or a `deviceid` key seen */

    if (log->restored || json == NULL) {
        return false;   /* a later reply never overwrites newer Events */
    }
    memset(lines, 0, sizeof lines);
    memset(&sink, 0, sizeof sink);
    sink.lines = lines;
    c.p = json;
    c.end = json + length;

    if (!take(&c, '{')) {
        return false;
    }
    if (!take(&c, '}')) {
        do {
            if (!read_key(&c, &key, "data", &is_data)) {
                return false;
            }
            if (!key.key_long && strcmp(key.key, "deviceid") == 0) {
                is_shadow = true;
            }
            if (is_data && take(&c, '{')) {
                is_shadow = true;
                if (!read_data(&c, &sink)) {
                    return false;
                }
            } else if (!skip_value(&c, 1)) {
                return false;
            }
        } while (take(&c, ','));
        if (!take(&c, '}')) {
            return false;
        }
    }
    skip_ws(&c);
    if (c.p != c.end) {
        return false;   /* trailing garbage */
    }
    if (!is_shadow) {
        return false;   /* an error reply, say: not an empty log */
    }

    memcpy(log->lines, lines, sizeof lines);
    log->count = sink.count;
    log->restored = true;
    return true;
}
