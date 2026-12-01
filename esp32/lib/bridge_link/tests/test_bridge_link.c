/*
 * PC tests for the ESP32 end of the board link (bridge_link). Each test feeds
 * bytes as the STM32 (or a person at a serial monitor) would send them, then
 * checks only what comes out: the replies, Events and Box statuses.
 *
 * Every line ends in its checksum, `*cc`: the CRC-8 (polynomial 0x1D,
 * initial value 0x00) of every byte before the "*", each half written as
 * 0x30 + its value ("0" to "9", then ":;<=>?"). The checksums here were
 * worked out with an independent Python script, not with the code under
 * test.
 */
#include <string.h>

#include "bridge_link.h"
#include "test_harness.h"

#define MAX_OUT 16
#define OUT_LEN 64

typedef struct {
    char replies[MAX_OUT][OUT_LEN];
    int reply_count;
    BridgeEvent events[MAX_OUT];
    int event_count;
    BridgeStatus statuses[MAX_OUT];
    int status_count;
    char lines[MAX_OUT][OUT_LEN];
    int line_count;
    int dropped_count;
} Recorder;

static void record_line(void *context, const char *line)
{
    Recorder *r = context;
    if (r->line_count < MAX_OUT) {
        strncpy(r->lines[r->line_count], line, OUT_LEN - 1);
        r->lines[r->line_count][OUT_LEN - 1] = '\0';
    }
    r->line_count++;
}

static void record_dropped(void *context)
{
    Recorder *r = context;
    r->dropped_count++;
}

static void record_reply(void *context, const char *line)
{
    Recorder *r = context;
    if (r->reply_count < MAX_OUT) {
        strncpy(r->replies[r->reply_count], line, OUT_LEN - 1);
        r->replies[r->reply_count][OUT_LEN - 1] = '\0';
    }
    r->reply_count++;
}

static void record_event(void *context, BridgeEvent event)
{
    Recorder *r = context;
    if (r->event_count < MAX_OUT) {
        r->events[r->event_count] = event;
    }
    r->event_count++;
}

static void record_status(void *context, BridgeStatus status)
{
    Recorder *r = context;
    if (r->status_count < MAX_OUT) {
        r->statuses[r->status_count] = status;
    }
    r->status_count++;
}

typedef struct {
    BridgeLink link;
    Recorder recorder;
} Rig;

/* A link as the STM32's: every line must carry a right checksum. */
static void start(Rig *rig)
{
    BridgeLinkOutputs outputs;
    memset(rig, 0, sizeof *rig);
    outputs.context = &rig->recorder;
    outputs.write_line = record_reply;
    outputs.on_event = record_event;
    outputs.on_status = record_status;
    outputs.on_line = record_line;
    outputs.on_dropped = record_dropped;
    bridge_link_init(&rig->link, outputs);
}

/* A link as the USB serial monitor's, for typed lines. */
static void start_typed(Rig *rig)
{
    start(rig);
    bridge_link_allow_lines_without_checksum(&rig->link);
}

static void feed(Rig *rig, const char *bytes)
{
    while (*bytes != '\0') {
        bridge_link_feed(&rig->link, (uint8_t)*bytes++);
    }
}

#define CHECK_REPLY(rig, index, expected)                                   \
    do {                                                                    \
        CHECK((index) < MAX_OUT && (rig)->recorder.reply_count > (index));  \
        if ((index) < MAX_OUT && (rig)->recorder.reply_count > (index) &&   \
            strcmp((rig)->recorder.replies[(index)], (expected)) != 0) {    \
            printf("    %s:%d: reply %d: expected \"%s\", got \"%s\"\n",    \
                   __FILE__, __LINE__, (index), (expected),                 \
                   (rig)->recorder.replies[(index)]);                       \
            test_current_failed = 1;                                        \
        }                                                                   \
    } while (0)

/* --- BOOT ------------------------------------------------------------- */

static void test_boot_is_answered_with_ack_0(void)
{
    Rig rig;
    start(&rig);
    feed(&rig, "BOOT*;6\n");
    CHECK_EQ_INT(1, rig.recorder.reply_count);
    CHECK_REPLY(&rig, 0, "ACK,0*73\n");
    CHECK_EQ_INT(0, rig.recorder.event_count);
}

static void test_a_repeated_boot_is_answered_again(void)
{
    Rig rig;
    start(&rig);
    feed(&rig, "BOOT*;6\nBOOT*;6\n");
    CHECK_EQ_INT(2, rig.recorder.reply_count);
    CHECK_REPLY(&rig, 1, "ACK,0*73\n");
}

/* --- EVT -------------------------------------------------------------- */

static void test_an_event_is_acked_with_its_seq_and_forwarded(void)
{
    Rig rig;
    start(&rig);
    feed(&rig, "BOOT*;6\nEVT,1,DELIVERED*4>\n");
    CHECK_EQ_INT(2, rig.recorder.reply_count);
    CHECK_REPLY(&rig, 1, "ACK,1*6>\n");
    CHECK_EQ_INT(1, rig.recorder.event_count);
    CHECK_EQ_INT(1, rig.recorder.events[0].seq);
    CHECK_EQ_INT(BRIDGE_DELIVERED, rig.recorder.events[0].outcome);
}

static void test_each_outcome_name_is_forwarded_as_that_outcome(void)
{
    Rig rig;
    start(&rig);
    feed(&rig, "EVT,7,COLLECTED*55\nEVT,8,OPENED_OCCUPIED*63\nEVT,9,OPENED_EMPTY*;2\n");
    CHECK_EQ_INT(3, rig.recorder.event_count);
    CHECK_EQ_INT(BRIDGE_COLLECTED, rig.recorder.events[0].outcome);
    CHECK_EQ_INT(BRIDGE_OPENED_OCCUPIED, rig.recorder.events[1].outcome);
    CHECK_EQ_INT(BRIDGE_OPENED_EMPTY, rig.recorder.events[2].outcome);
    CHECK_REPLY(&rig, 0, "ACK,7*20\n");
    CHECK_REPLY(&rig, 1, "ACK,8*9;\n");
    CHECK_REPLY(&rig, 2, "ACK,9*86\n");
}

/* How many replies had gone out when on_event was called. */
static int replies_before_event = -1;

static void note_replies_before_event(void *context, BridgeEvent event)
{
    (void)event;
    replies_before_event = ((Recorder *)context)->reply_count;
}

static void test_an_event_is_acked_before_it_is_handed_on(void)
{
    /* So the ACK never waits for on_event (the offline queue, an upload),
     * and the STM32's outbox keeps moving while the ESP32 is offline. */
    Rig rig;
    BridgeLinkOutputs outputs;
    memset(&rig, 0, sizeof rig);
    memset(&outputs, 0, sizeof outputs);
    outputs.context = &rig.recorder;
    outputs.write_line = record_reply;
    outputs.on_event = note_replies_before_event;
    bridge_link_init(&rig.link, outputs);
    replies_before_event = -1;
    feed(&rig, "EVT,1,DELIVERED*4>\n");
    CHECK_EQ_INT(1, replies_before_event);
    CHECK_REPLY(&rig, 0, "ACK,1*6>\n");
}

static void test_the_largest_seq_is_acked(void)
{
    Rig rig;
    start(&rig);
    feed(&rig, "EVT,4294967295,DELIVERED*62\n");
    CHECK_REPLY(&rig, 0, "ACK,4294967295*20\n");
    CHECK_EQ_INT(1, rig.recorder.event_count);
    CHECK(rig.recorder.events[0].seq == 4294967295u);
}

/* --- Checksums -------------------------------------------------------- */

/* On a link that needs checksums, each line must be dropped (reported, but
 * no reply, Event or status), and the link must still work after it. */
static void check_dropped_on(Rig *rig, const char *line)
{
    feed(rig, line);
    if (rig->recorder.reply_count != 0 || rig->recorder.event_count != 0 ||
        rig->recorder.status_count != 0 || rig->recorder.line_count != 0) {
        printf("    not dropped: \"%s\"\n", line);
        test_current_failed = 1;
    }
    CHECK_EQ_INT(1, rig->recorder.dropped_count);
    feed(rig, "EVT,2,DELIVERED*51\n");
    CHECK_EQ_INT(1, rig->recorder.reply_count);
    CHECK_REPLY(rig, 0, "ACK,2*49\n");
    CHECK_EQ_INT(1, rig->recorder.event_count);
}

static void check_dropped(const char *line)
{
    Rig rig;
    start(&rig);
    check_dropped_on(&rig, line);
}

static void check_dropped_when_typed(const char *line)
{
    Rig rig;
    start_typed(&rig);
    check_dropped_on(&rig, line);
}

static void test_a_line_with_no_checksum_is_dropped(void)
{
    check_dropped("BOOT\n");
    check_dropped("EVT,1,DELIVERED\n");
    check_dropped("STS,EMPTY,LID_OPEN\n");
}

static void test_a_line_with_a_wrong_or_malformed_checksum_is_dropped(void)
{
    check_dropped("BOOT*;7\n");                 /* wrong */
    check_dropped("BOOT*6;\n");                 /* the right characters, swapped */
    check_dropped("BOOT*\n");
    check_dropped("BOOT*;\n");                  /* one character */
    check_dropped("BOOT*0;6\n");                /* three characters */
    check_dropped("BOOT*;@\n");                 /* past "?" */
    check_dropped("BOOT*/6\n");                 /* before "0" */
    check_dropped("BOOT*;6 \n");                /* something after it */
    check_dropped("BOOT *;6\n");                /* "BOOT"'s, not "BOOT "'s */
    check_dropped("BOOT*;6*;6\n");
    check_dropped("EVT,1,DELIVERED*4?\n");
}

static void test_a_checksum_in_hex_as_before_issue_32_is_dropped(void)
{
    /* EVT,3,COLLECTED*8: with its checksum in hex, upper- and lowercase. */
    check_dropped("EVT,3,COLLECTED*8A\n");
    check_dropped("EVT,3,COLLECTED*8a\n");
    check_dropped_when_typed("EVT,3,COLLECTED*8A\n");
}

static void test_a_flipped_bit_that_makes_evt_12_into_evt_92_is_dropped(void)
{
    /* "EVT,12,DELIVERED*8:" with one bit flipped on the wire ('1' ^ 0x08
     * is '9'): 92 > 12, so if it were accepted, the real Events 13 to 92
     * would be taken for resends. */
    check_dropped("EVT,92,DELIVERED*8:\n");
}

/* The CRC-8 of product.md section 5, written out from the spec to seal the
 * thousands of lines below; the test below checks it against checksums
 * worked out independently before it trusts it. */
static unsigned spec_crc8(const char *body, size_t length)
{
    unsigned crc = 0x00u;
    size_t i;
    int bit;
    for (i = 0; i < length; i++) {
        crc ^= (unsigned char)body[i];
        for (bit = 0; bit < 8; bit++) {
            crc = (crc & 0x80u) ? ((crc << 1) ^ 0x1Du) & 0xFFu : (crc << 1) & 0xFFu;
        }
    }
    return crc;
}

/* `body*cc`: each half of the CRC-8 as 0x30 + its value, "0" to "?". */
static void seal(char *line, const char *body)
{
    unsigned crc = spec_crc8(body, strlen(body));
    sprintf(line, "%s*%c%c", body, (char)(0x30u + (crc >> 4)), (char)(0x30u + (crc & 0x0Fu)));
}

/* Byte by byte: a flip may make a NUL or a "\n". */
static void feed_bytes(BridgeLink *link, const char *bytes, size_t length)
{
    size_t i;
    for (i = 0; i < length; i++) {
        bridge_link_feed(link, (uint8_t)bytes[i]);
    }
}

/* Watches what the link reads from one line, `good`, intact and then in
 * copies garbled on the wire. A garbled copy that is read as a line at
 * all (an Event, a Box status or a reply) is an escape: one or two flipped
 * bits always make it another line. A garbled copy may still be kept for
 * the debug log as an unknown line: a flip that makes a "\n" leaves a tail
 * such as "ED_OCCUPIED*=2", which now and then has the right checksum. */
typedef struct {
    const char *good;
    bool garbled;    /* the copies being fed are garbled */
    long reads;      /* reads of the intact line since `garbled` was cleared */
    long escapes;    /* reads of garbled copies */
    long unread;     /* intact lines that were not read */
} FlipWatch;

static void watch_read(FlipWatch *watch, const char *as)
{
    if (!watch->garbled) {
        watch->reads++;
    } else if (watch->escapes++ < 5) {
        printf("    \"%s\" with one or two bits flipped: read as %s\n", watch->good, as);
    }
}

static void watch_reply(void *context, const char *line)
{
    (void)line;
    watch_read(context, "a line to ACK");
}

static void watch_event(void *context, BridgeEvent event)
{
    char as[48];
    sprintf(as, "Event %lu %s", (unsigned long)event.seq, bridge_outcome_name(event.outcome));
    watch_read(context, as);
}

static void watch_status(void *context, BridgeStatus status)
{
    (void)status;
    watch_read(context, "a Box status");
}

/* `m` has one or two bits set. */
static bool one_or_two_bits(unsigned m)
{
    unsigned rest = m & (m - 1u);
    return m != 0u && (rest & (rest - 1u)) == 0u;
}

/* Feeds `fresh` copies of `good` (`length` bytes, then "\n") with every
 * single bit and every pair of bits flipped. A BridgeLink is a plain value,
 * so the intact start of the line is fed once and the link copied from
 * there, rather than fed again for every flip. The "\n" is never flipped:
 * that joins two lines, which is not a 2-bit error in one codeword. */
static void feed_every_one_and_two_bit_flip(const BridgeLink *fresh, const char *good,
                                            size_t length)
{
    BridgeLink before = *fresh;   /* fed good[0] to good[i - 1] */
    size_t i;
    size_t j;
    unsigned m;
    int bit;
    int bit2;

    for (i = 0; i < length; i++) {
        /* One or two bits in byte i. */
        for (m = 1u; m < 256u; m++) {
            BridgeLink link;
            if (!one_or_two_bits(m)) {
                continue;
            }
            link = before;
            bridge_link_feed(&link, (uint8_t)(good[i] ^ m));
            feed_bytes(&link, good + i + 1u, length - i - 1u);
            bridge_link_feed(&link, '\n');
        }
        /* One bit in byte i and one in a later byte j. */
        for (bit = 0; bit < 8; bit++) {
            BridgeLink after = before;   /* fed up to good[j - 1] */
            bridge_link_feed(&after, (uint8_t)(good[i] ^ (1 << bit)));
            for (j = i + 1u; j < length; j++) {
                for (bit2 = 0; bit2 < 8; bit2++) {
                    BridgeLink link = after;
                    bridge_link_feed(&link, (uint8_t)(good[j] ^ (1 << bit2)));
                    feed_bytes(&link, good + j + 1u, length - j - 1u);
                    bridge_link_feed(&link, '\n');
                }
                bridge_link_feed(&after, (uint8_t)good[j]);
            }
        }
        bridge_link_feed(&before, (uint8_t)good[i]);
    }
}

/* Seals `body`, checks a fresh link reads the intact line, then feeds it
 * every one- and two-bit flip of it. */
static void check_every_flip_of(const char *body, FlipWatch *watch)
{
    char line[BRIDGE_LINK_LINE_MAX + 1];
    BridgeLinkOutputs outputs;
    BridgeLink fresh;
    BridgeLink link;

    memset(&outputs, 0, sizeof outputs);
    outputs.context = watch;
    outputs.write_line = watch_reply;
    outputs.on_event = watch_event;
    outputs.on_status = watch_status;
    bridge_link_init(&fresh, outputs);
    seal(line, body);
    watch->good = line;

    watch->garbled = false;
    watch->reads = 0;
    link = fresh;
    feed_bytes(&link, line, strlen(line));
    bridge_link_feed(&link, '\n');
    if (watch->reads == 0 && watch->unread++ < 5) {
        printf("    \"%s\" intact was not read\n", line);
    }

    watch->garbled = true;
    feed_every_one_and_two_bit_flip(&fresh, line, strlen(line));
}

/* The CRC-8 catches every one- and two-bit error in a line this short, and
 * the check characters keep that: a flip in one changes exactly one bit
 * of the value, or leaves the set "0" to "?" (issue #32). So no line the
 * STM32 sends, with one or two bits flipped on the wire, is read as
 * another line: every Event the Box is likely to number (1 to 1000) with
 * each outcome, every STS, BOOT, and the longest EVT. (The STM32's reader
 * has the same test for the ACKs, in test_box_rx.c.) */
static void test_no_line_with_one_or_two_flipped_bits_is_read_as_another_line(void)
{
    static const char *const outcomes[] = {
        "DELIVERED", "COLLECTED", "OPENED_OCCUPIED", "OPENED_EMPTY",
    };
    static const char *const others[] = {
        "STS,EMPTY,LID_OPEN", "STS,EMPTY,LID_CLOSED",
        "STS,OCCUPIED,LID_OPEN", "STS,OCCUPIED,LID_CLOSED",
        "BOOT", "EVT,4294967295,OPENED_OCCUPIED",
    };
    FlipWatch watch;
    char body[BRIDGE_LINK_LINE_MAX + 1];
    char line[BRIDGE_LINK_LINE_MAX + 1];
    unsigned seq;
    size_t i;

    /* The sealer agrees with checksums worked out independently. */
    seal(line, "EVT,1,DELIVERED");
    CHECK(strcmp(line, "EVT,1,DELIVERED*4>") == 0);
    seal(line, "BOOT");
    CHECK(strcmp(line, "BOOT*;6") == 0);
    seal(line, "EVT,4294967295,OPENED_OCCUPIED");
    CHECK(strcmp(line, "EVT,4294967295,OPENED_OCCUPIED*49") == 0);

    memset(&watch, 0, sizeof watch);
    for (seq = 1u; seq <= 1000u; seq++) {
        for (i = 0; i < sizeof outcomes / sizeof outcomes[0]; i++) {
            sprintf(body, "EVT,%u,%s", seq, outcomes[i]);
            check_every_flip_of(body, &watch);
        }
    }
    for (i = 0; i < sizeof others / sizeof others[0]; i++) {
        check_every_flip_of(others[i], &watch);
    }
    CHECK_EQ_INT(0, watch.unread);
    CHECK_EQ_INT(0, watch.escapes);
}

static void test_the_line_passed_on_for_the_debug_log_keeps_its_checksum(void)
{
    Rig rig;
    start(&rig);
    feed(&rig, "BOOT*;6\r\n");
    CHECK_EQ_INT(1, rig.recorder.line_count);
    CHECK(strcmp(rig.recorder.lines[0], "BOOT*;6") == 0);
}

/* --- Typed lines (the USB link) ---------------------------------------- */

static void test_a_typed_line_needs_no_checksum(void)
{
    Rig rig;
    start_typed(&rig);
    feed(&rig, "BOOT\nEVT,1,DELIVERED\r\nSTS,EMPTY,LID_OPEN\n");
    CHECK_EQ_INT(2, rig.recorder.reply_count);
    CHECK_EQ_INT(1, rig.recorder.event_count);
    CHECK_EQ_INT(1, rig.recorder.events[0].seq);
    CHECK_EQ_INT(1, rig.recorder.status_count);
    CHECK_EQ_INT(0, rig.recorder.dropped_count);
}

static void test_a_typed_line_with_a_right_checksum_is_read_too(void)
{
    Rig rig;
    start_typed(&rig);
    feed(&rig, "BOOT*;6\nEVT,1,DELIVERED*4>\n");
    CHECK_EQ_INT(2, rig.recorder.reply_count);
    CHECK_EQ_INT(1, rig.recorder.event_count);
}

static void test_the_replies_to_typed_lines_carry_a_checksum(void)
{
    Rig rig;
    start_typed(&rig);
    feed(&rig, "BOOT\nEVT,1,DELIVERED\n");
    CHECK_REPLY(&rig, 0, "ACK,0*73\n");
    CHECK_REPLY(&rig, 1, "ACK,1*6>\n");
}

static void test_a_typed_line_with_a_wrong_or_malformed_checksum_is_dropped(void)
{
    check_dropped_when_typed("BOOT*;7\n");
    check_dropped_when_typed("EVT,1,DELIVERED*4?\n");
    check_dropped_when_typed("EVT,92,DELIVERED*8:\n");
    check_dropped_when_typed("BOOT*\n");
    check_dropped_when_typed("BOOT*;\n");
    check_dropped_when_typed("BOOT*;@\n");
    check_dropped_when_typed("BOOT*;6 \n");
    check_dropped_when_typed("BOO*T\n");        /* any "*" means a checksum */
}

/* --- Duplicates ------------------------------------------------------- */

static void test_a_resent_event_is_acked_again_but_not_forwarded(void)
{
    Rig rig;
    start(&rig);
    /* The STM32 didn't get the first ACK, so it sends the Event again. */
    feed(&rig, "BOOT*;6\nEVT,1,DELIVERED*4>\nEVT,1,DELIVERED*4>\n");
    CHECK_EQ_INT(3, rig.recorder.reply_count);
    CHECK_REPLY(&rig, 1, "ACK,1*6>\n");
    CHECK_REPLY(&rig, 2, "ACK,1*6>\n");
    CHECK_EQ_INT(1, rig.recorder.event_count);
}

static void test_an_event_older_than_the_last_accepted_is_acked_but_not_forwarded(void)
{
    Rig rig;
    start(&rig);
    feed(&rig, "BOOT*;6\nEVT,1,DELIVERED*4>\nEVT,2,COLLECTED*74\nEVT,1,DELIVERED*4>\n");
    CHECK_EQ_INT(4, rig.recorder.reply_count);
    CHECK_REPLY(&rig, 3, "ACK,1*6>\n");
    CHECK_EQ_INT(2, rig.recorder.event_count);
    CHECK_EQ_INT(2, rig.recorder.events[1].seq);
}

static void test_a_gap_in_the_numbers_is_accepted(void)
{
    Rig rig;
    start(&rig);
    /* The STM32's outbox was full, so Events 2 to 4 were dropped there. */
    feed(&rig, "BOOT*;6\nEVT,1,DELIVERED*4>\nEVT,5,COLLECTED*;4\n");
    CHECK_REPLY(&rig, 2, "ACK,5*1:\n");
    CHECK_EQ_INT(2, rig.recorder.event_count);
    CHECK_EQ_INT(5, rig.recorder.events[1].seq);
}

static void test_after_start_the_first_event_is_accepted_whatever_its_number(void)
{
    Rig rig;
    start(&rig);
    /* The ESP32 restarted mid-session: no BOOT comes, as the STM32 didn't. */
    feed(&rig, "EVT,5,DELIVERED*91\nEVT,3,COLLECTED*8:\n");
    CHECK_EQ_INT(2, rig.recorder.reply_count);
    CHECK_REPLY(&rig, 0, "ACK,5*1:\n");
    CHECK_REPLY(&rig, 1, "ACK,3*54\n");
    CHECK_EQ_INT(1, rig.recorder.event_count);
    CHECK_EQ_INT(5, rig.recorder.events[0].seq);
}

static void test_boot_starts_a_new_session_so_event_1_is_accepted_again(void)
{
    Rig rig;
    start(&rig);
    /* The STM32 rebooted after Event 3; its numbers start again at 1. */
    feed(&rig, "BOOT*;6\nEVT,1,DELIVERED*4>\nEVT,3,COLLECTED*8:\n");
    feed(&rig, "BOOT*;6\nEVT,1,OPENED_EMPTY*<>\n");
    CHECK_REPLY(&rig, 3, "ACK,0*73\n");
    CHECK_REPLY(&rig, 4, "ACK,1*6>\n");
    CHECK_EQ_INT(3, rig.recorder.event_count);
    CHECK_EQ_INT(1, rig.recorder.events[2].seq);
    CHECK_EQ_INT(BRIDGE_OPENED_EMPTY, rig.recorder.events[2].outcome);
}

static void test_a_repeated_boot_is_acked_each_time_and_the_event_after_is_forwarded_once(void)
{
    Rig rig;
    start(&rig);
    /* The first ACK,0 was lost, so the STM32 sent BOOT again. */
    feed(&rig, "BOOT*;6\nBOOT*;6\nEVT,1,DELIVERED*4>\n");
    CHECK_EQ_INT(3, rig.recorder.reply_count);
    CHECK_REPLY(&rig, 0, "ACK,0*73\n");
    CHECK_REPLY(&rig, 1, "ACK,0*73\n");
    CHECK_REPLY(&rig, 2, "ACK,1*6>\n");
    CHECK_EQ_INT(1, rig.recorder.event_count);
    CHECK_EQ_INT(1, rig.recorder.events[0].seq);
}

/* Each line must get no reply and forward nothing, and the link must still
 * work after it. */
static void check_ignored(const char *line)
{
    Rig rig;
    start(&rig);
    feed(&rig, line);
    if (rig.recorder.reply_count != 0 || rig.recorder.event_count != 0 ||
        rig.recorder.status_count != 0) {
        printf("    not ignored: \"%s\"\n", line);
    }
    CHECK_EQ_INT(0, rig.recorder.reply_count);
    CHECK_EQ_INT(0, rig.recorder.event_count);
    CHECK_EQ_INT(0, rig.recorder.status_count);
    feed(&rig, "EVT,2,DELIVERED*51\n");
    CHECK_EQ_INT(1, rig.recorder.reply_count);
    CHECK_REPLY(&rig, 0, "ACK,2*49\n");
    CHECK_EQ_INT(1, rig.recorder.event_count);
}

/* The malformed lines below each carry the right checksum for their body,
 * so it is the body that is rejected. */
static void test_an_event_with_a_bad_seq_is_not_acked_or_forwarded(void)
{
    check_ignored("EVT,,DELIVERED*:;\n");
    check_ignored("EVT,0,DELIVERED*;0\n");             /* ACK,0 belongs to BOOT */
    check_ignored("EVT,01,DELIVERED*4<\n");
    check_ignored("EVT,-1,DELIVERED*41\n");
    check_ignored("EVT,1x,DELIVERED*;9\n");
    check_ignored("EVT,4294967296,DELIVERED*7=\n");    /* more than 32 bits */
    check_ignored("EVT,99999999999,DELIVERED*62\n");
    check_ignored("EVT,DELIVERED*84\n");
}

static void test_an_event_with_a_bad_outcome_is_not_acked_or_forwarded(void)
{
    check_ignored("EVT,1,*50\n");
    check_ignored("EVT,1*;3\n");
    check_ignored("EVT,1,DELIVER*19\n");
    check_ignored("EVT,1,delivered*53\n");
    check_ignored("EVT,1,DELIVERED,*:>\n");
    check_ignored("EVT,1,DELIVERED *32\n");
}

/* --- STS -------------------------------------------------------------- */

static void test_a_box_status_is_forwarded_without_a_reply(void)
{
    Rig rig;
    start(&rig);
    feed(&rig, "STS,OCCUPIED,LID_CLOSED*39\nSTS,EMPTY,LID_OPEN*01\n");
    CHECK_EQ_INT(0, rig.recorder.reply_count);
    CHECK_EQ_INT(2, rig.recorder.status_count);
    CHECK(rig.recorder.statuses[0].occupied);
    CHECK(!rig.recorder.statuses[0].lid_open);
    CHECK(!rig.recorder.statuses[1].occupied);
    CHECK(rig.recorder.statuses[1].lid_open);
}

static void test_a_garbled_box_status_is_ignored(void)
{
    check_ignored("STS*7>\n");
    check_ignored("STS,OCCUPIED*03\n");
    check_ignored("STS,OCCUPIED,*3<\n");
    check_ignored("STS,FULL,LID_CLOSED*95\n");
    check_ignored("STS,OCCUPIED,LID_SHUT*13\n");
    check_ignored("STS,LID_CLOSED,OCCUPIED*0?\n");
    check_ignored("STS,OCCUPIED,LID_CLOSED,*:4\n");
}

/* --- Reading lines ---------------------------------------------------- */

static void test_crlf_line_endings_are_read_like_lf(void)
{
    Rig rig;
    start(&rig);
    feed(&rig, "BOOT*;6\r\nEVT,1,COLLECTED*6;\r\nSTS,EMPTY,LID_CLOSED*:5\r\n");
    CHECK_EQ_INT(2, rig.recorder.reply_count);
    CHECK_REPLY(&rig, 0, "ACK,0*73\n");
    CHECK_REPLY(&rig, 1, "ACK,1*6>\n");
    CHECK_EQ_INT(1, rig.recorder.event_count);
    CHECK_EQ_INT(1, rig.recorder.status_count);
}

static void test_unknown_and_empty_lines_are_ignored(void)
{
    check_ignored("HELLO*?0\n");
    check_ignored("ACK,1*6>\n");
    check_ignored("boot*3>\n");
    check_ignored("BOOT,1*>8\n");
    check_ignored(" BOOT*77\n");
    check_ignored("\n");
    check_ignored("\r\n");
    check_ignored("EVT*:8\n");
    check_ignored("*00\n");   /* an empty body */
}

/* `count` copies of `c`, NUL-terminated, in `out`. */
static const char *repeat(char *out, char c, int count)
{
    memset(out, c, (size_t)count);
    out[count] = '\0';
    return out;
}

/* The checksum of n 'x's, for n = 0 to 39, worked out with Python. */
static const char *const x_checksums[40] = {
    "00", ";1", "<0", "84", ">3", "24", "42", "98", ";2", ">7",
    "50", "6?", "9>", "?<", "52", "55", "06", "??", "75", "81",
    "8:", "45", "<;", "4;", "6=", ":4", "64", "51", "72", "=2",
    "73", "<?", "3?", "40", ":2", "2:", ">4", "77", ";;", "12",
};

/* A line of `length` characters (4 to 42) with a right checksum:
 * "xxx...x*cc". */
static const char *x_line(char *out, int length)
{
    int xs = length - 3;
    repeat(out, 'x', xs);
    strcat(out, "*");
    strcat(out, x_checksums[xs]);
    return out;
}

static void test_an_overlong_line_is_dropped_whole(void)
{
    char line[BRIDGE_LINK_LINE_MAX + 8];
    Rig rig;

    /* One character too many, with a right checksum. */
    start(&rig);
    feed(&rig, x_line(line, BRIDGE_LINK_LINE_MAX + 1));
    feed(&rig, "\n");
    CHECK_EQ_INT(1, rig.recorder.dropped_count);
    CHECK_EQ_INT(0, rig.recorder.line_count);

    /* Then a valid line's worth at the end, which must not leak out. */
    check_ignored("xxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxBOOT*;6\n");
    check_ignored("EVT,1,DELIVEREDxxxxxxxxxxxxxxxxxxxxxxxxxxxxxx*29\n");
}

static void test_a_line_of_the_longest_length_is_kept(void)
{
    char line[BRIDGE_LINK_LINE_MAX + 4];
    Rig rig;
    start(&rig);
    feed(&rig, x_line(line, BRIDGE_LINK_LINE_MAX));
    feed(&rig, "\r\n");
    CHECK_EQ_INT(1, rig.recorder.line_count);
    CHECK_EQ_INT(0, rig.recorder.dropped_count);
}

static void test_the_longest_line_the_stm32_sends_is_read(void)
{
    Rig rig;
    start(&rig);
    /* 33 characters, with a "\r\n" ending. */
    feed(&rig, "EVT,4294967295,OPENED_OCCUPIED*49\r\n");
    CHECK_REPLY(&rig, 0, "ACK,4294967295*20\n");
    CHECK_EQ_INT(1, rig.recorder.event_count);
}

static void test_a_line_with_a_non_printable_byte_is_dropped(void)
{
    /* Even with a checksum that counts the bad byte. */
    check_ignored("BO\x01OT*=;\n");
    check_ignored("EVT,1,DELIVERED\x80*93\n");
    check_ignored("BOOT\r*:3\r\n");
    check_ignored("BOOT\t*=7\n");
}

static void test_a_line_that_lost_bytes_is_dropped(void)
{
    Rig rig;
    start(&rig);
    /* Bytes lost in "EVT,1,DELIVERED*4>": even though what arrived checks
     * out, the line is dropped. */
    feed(&rig, "BOOT*;6\nEVT,1");
    bridge_link_lost(&rig.link);
    feed(&rig, ",DELIVERED*4>\n");
    CHECK_EQ_INT(1, rig.recorder.dropped_count);
    CHECK_EQ_INT(1, rig.recorder.reply_count);
    CHECK_EQ_INT(0, rig.recorder.event_count);
}

static void test_after_lost_bytes_every_line_is_dropped_until_the_line_goes_quiet(void)
{
    Rig rig;
    start(&rig);
    /* The loss is reported late: the bytes before the gap (a whole STS
     * line) were still buffered, and the gap fell inside the EVT line. */
    feed(&rig, "BOOT*;6\n");
    bridge_link_lost(&rig.link);
    feed(&rig, "STS,EMPTY,LID_CLOSED*:5\nEVT,1");
    feed(&rig, ",DELIVERED*4>\n");
    CHECK_EQ_INT(2, rig.recorder.dropped_count);
    CHECK_EQ_INT(0, rig.recorder.status_count);
    CHECK_EQ_INT(1, rig.recorder.reply_count);   /* BOOT's ACK,0 only */
    CHECK_EQ_INT(0, rig.recorder.event_count);

    bridge_link_quiet(&rig.link);
    feed(&rig, "EVT,2,DELIVERED*51\n");
    CHECK_EQ_INT(2, rig.recorder.reply_count);
    CHECK_REPLY(&rig, 1, "ACK,2*49\n");
    CHECK_EQ_INT(1, rig.recorder.event_count);
    CHECK_EQ_INT(2, rig.recorder.events[0].seq);
}

static void test_a_line_begun_before_the_line_went_quiet_is_dropped(void)
{
    Rig rig;
    start(&rig);
    feed(&rig, "BOOT*;6\n");
    bridge_link_lost(&rig.link);
    feed(&rig, "EVT,1");   /* its "\n" was lost, or comes after the quiet */
    bridge_link_quiet(&rig.link);
    feed(&rig, ",DELIVERED*4>\nEVT,3,COLLECTED*8:\n");
    CHECK_EQ_INT(1, rig.recorder.dropped_count);
    CHECK_EQ_INT(1, rig.recorder.event_count);
    CHECK_EQ_INT(3, rig.recorder.events[0].seq);
}

static void test_quiet_with_no_bytes_lost_changes_nothing(void)
{
    Rig rig;
    start(&rig);
    /* main.cpp may report every quiet spell, so mid-line is harmless. */
    feed(&rig, "BOOT*;6\nEVT,1");
    bridge_link_quiet(&rig.link);
    feed(&rig, ",DELIVERED*4>\n");
    CHECK_EQ_INT(0, rig.recorder.dropped_count);
    CHECK_EQ_INT(1, rig.recorder.event_count);
}

static void test_an_empty_line_around_lost_bytes_is_skipped_silently(void)
{
    Rig rig;
    start(&rig);
    bridge_link_lost(&rig.link);
    feed(&rig, "\n\r\n");
    bridge_link_quiet(&rig.link);
    CHECK_EQ_INT(0, rig.recorder.dropped_count);
    CHECK_EQ_INT(0, rig.recorder.line_count);
    CHECK_EQ_INT(0, rig.recorder.reply_count);
}

/* --- Debug log -------------------------------------------------------- */

#define CHECK_LINE(rig, index, expected)                                    \
    do {                                                                    \
        CHECK((index) < MAX_OUT && (rig)->recorder.line_count > (index));   \
        if ((index) < MAX_OUT && (rig)->recorder.line_count > (index) &&    \
            strcmp((rig)->recorder.lines[(index)], (expected)) != 0) {      \
            printf("    %s:%d: line %d: expected \"%s\", got \"%s\"\n",     \
                   __FILE__, __LINE__, (index), (expected),                 \
                   (rig)->recorder.lines[(index)]);                         \
            test_current_failed = 1;                                        \
        }                                                                   \
    } while (0)

static void test_each_kept_line_is_passed_on_for_the_debug_log(void)
{
    Rig rig;
    start(&rig);
    feed(&rig, "BOOT*;6\r\nHELLO*?0\nEVT,1,DELIVERED*4>\n");
    CHECK_EQ_INT(3, rig.recorder.line_count);
    CHECK_LINE(&rig, 0, "BOOT*;6");
    CHECK_LINE(&rig, 1, "HELLO*?0");
    CHECK_LINE(&rig, 2, "EVT,1,DELIVERED*4>");
    CHECK_EQ_INT(0, rig.recorder.dropped_count);
}

static void test_a_dropped_line_is_reported_and_not_passed_on(void)
{
    Rig rig;
    start(&rig);
    feed(&rig, "BOOX\bT*47\n");   /* a typo fixed with backspace */
    feed(&rig, "xxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxx\n");
    feed(&rig, "BOOT*;7\n");      /* a wrong checksum */
    CHECK_EQ_INT(3, rig.recorder.dropped_count);
    CHECK_EQ_INT(0, rig.recorder.line_count);
    CHECK_EQ_INT(0, rig.recorder.reply_count);
}

static void test_an_empty_line_is_neither_kept_nor_dropped(void)
{
    Rig rig;
    start(&rig);
    feed(&rig, "\n\r\n");
    CHECK_EQ_INT(0, rig.recorder.line_count);
    CHECK_EQ_INT(0, rig.recorder.dropped_count);
}

static void count_event(void *context, BridgeEvent event)
{
    (void)event;
    (*(int *)context)++;
}

static void test_with_every_other_output_null_events_still_forward(void)
{
    BridgeLink link;
    BridgeLinkOutputs outputs;
    int events = 0;
    const char *bytes = "BOOT*;6\nEVT,1,DELIVERED*4>\nSTS,EMPTY,LID_OPEN*01\nHELLO*?0\n"
                        "xxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxx\nBOOT*;7\n"
                        "EVT,2,COLLECTED*74\n";
    memset(&outputs, 0, sizeof outputs);
    outputs.context = &events;
    outputs.on_event = count_event;
    bridge_link_init(&link, outputs);
    while (*bytes != '\0') {
        bridge_link_feed(&link, (uint8_t)*bytes++);
    }
    CHECK_EQ_INT(2, events);
}

static void test_an_outcome_name_comes_back_as_its_protocol_name(void)
{
    CHECK(strcmp(bridge_outcome_name(BRIDGE_DELIVERED), "DELIVERED") == 0);
    CHECK(strcmp(bridge_outcome_name(BRIDGE_COLLECTED), "COLLECTED") == 0);
    CHECK(strcmp(bridge_outcome_name(BRIDGE_OPENED_OCCUPIED), "OPENED_OCCUPIED") == 0);
    CHECK(strcmp(bridge_outcome_name(BRIDGE_OPENED_EMPTY), "OPENED_EMPTY") == 0);
}

int main(void)
{
    RUN_TEST(test_boot_is_answered_with_ack_0);
    RUN_TEST(test_a_repeated_boot_is_answered_again);
    RUN_TEST(test_an_event_is_acked_with_its_seq_and_forwarded);
    RUN_TEST(test_each_outcome_name_is_forwarded_as_that_outcome);
    RUN_TEST(test_an_event_is_acked_before_it_is_handed_on);
    RUN_TEST(test_the_largest_seq_is_acked);
    RUN_TEST(test_a_line_with_no_checksum_is_dropped);
    RUN_TEST(test_a_line_with_a_wrong_or_malformed_checksum_is_dropped);
    RUN_TEST(test_a_checksum_in_hex_as_before_issue_32_is_dropped);
    RUN_TEST(test_a_flipped_bit_that_makes_evt_12_into_evt_92_is_dropped);
    RUN_TEST(test_no_line_with_one_or_two_flipped_bits_is_read_as_another_line);
    RUN_TEST(test_the_line_passed_on_for_the_debug_log_keeps_its_checksum);
    RUN_TEST(test_a_typed_line_needs_no_checksum);
    RUN_TEST(test_a_typed_line_with_a_right_checksum_is_read_too);
    RUN_TEST(test_the_replies_to_typed_lines_carry_a_checksum);
    RUN_TEST(test_a_typed_line_with_a_wrong_or_malformed_checksum_is_dropped);
    RUN_TEST(test_a_resent_event_is_acked_again_but_not_forwarded);
    RUN_TEST(test_an_event_older_than_the_last_accepted_is_acked_but_not_forwarded);
    RUN_TEST(test_a_gap_in_the_numbers_is_accepted);
    RUN_TEST(test_after_start_the_first_event_is_accepted_whatever_its_number);
    RUN_TEST(test_boot_starts_a_new_session_so_event_1_is_accepted_again);
    RUN_TEST(test_a_repeated_boot_is_acked_each_time_and_the_event_after_is_forwarded_once);
    RUN_TEST(test_an_event_with_a_bad_seq_is_not_acked_or_forwarded);
    RUN_TEST(test_an_event_with_a_bad_outcome_is_not_acked_or_forwarded);
    RUN_TEST(test_a_box_status_is_forwarded_without_a_reply);
    RUN_TEST(test_a_garbled_box_status_is_ignored);
    RUN_TEST(test_crlf_line_endings_are_read_like_lf);
    RUN_TEST(test_unknown_and_empty_lines_are_ignored);
    RUN_TEST(test_an_overlong_line_is_dropped_whole);
    RUN_TEST(test_a_line_of_the_longest_length_is_kept);
    RUN_TEST(test_the_longest_line_the_stm32_sends_is_read);
    RUN_TEST(test_a_line_with_a_non_printable_byte_is_dropped);
    RUN_TEST(test_a_line_that_lost_bytes_is_dropped);
    RUN_TEST(test_after_lost_bytes_every_line_is_dropped_until_the_line_goes_quiet);
    RUN_TEST(test_a_line_begun_before_the_line_went_quiet_is_dropped);
    RUN_TEST(test_quiet_with_no_bytes_lost_changes_nothing);
    RUN_TEST(test_an_empty_line_around_lost_bytes_is_skipped_silently);
    RUN_TEST(test_each_kept_line_is_passed_on_for_the_debug_log);
    RUN_TEST(test_a_dropped_line_is_reported_and_not_passed_on);
    RUN_TEST(test_an_empty_line_is_neither_kept_nor_dropped);
    RUN_TEST(test_with_every_other_output_null_events_still_forward);
    RUN_TEST(test_an_outcome_name_comes_back_as_its_protocol_name);
    return TEST_SUMMARY();
}
