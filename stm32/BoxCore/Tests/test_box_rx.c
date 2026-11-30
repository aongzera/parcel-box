/*
 * PC tests for the UART line reader (box_rx). Each test feeds bytes as the
 * ESP32 would send them, then checks only the lines and ACKs that come out.
 *
 * Every line ends in its checksum, `*cc`: the CRC-8 (polynomial 0x1D,
 * initial value 0x00) of every byte before the "*", each half written as
 * 0x30 + its value ("0" to "9", then ":;<=>?"). The checksums here
 * were worked out with an independent Python script, not with the code
 * under test.
 */
#include <string.h>

#include "box_rx.h"
#include "test_harness.h"

#define MAX_OUT 16
#define OUT_LEN 64

typedef struct {
    char lines[MAX_OUT][OUT_LEN];
    int line_count;
    uint32_t acks[MAX_OUT];
    int ack_count;
    int dropped_count;
} Recorder;

static void record_dropped(void *context)
{
    Recorder *r = context;
    r->dropped_count++;
}

static void record_line(void *context, const char *line)
{
    Recorder *r = context;
    if (r->line_count < MAX_OUT) {
        strncpy(r->lines[r->line_count], line, OUT_LEN - 1);
        r->lines[r->line_count][OUT_LEN - 1] = '\0';
    }
    r->line_count++;
}

static void record_ack(void *context, uint32_t seq)
{
    Recorder *r = context;
    if (r->ack_count < MAX_OUT) {
        r->acks[r->ack_count] = seq;
    }
    r->ack_count++;
}

typedef struct {
    BoxRx rx;
    Recorder recorder;
} Rig;

static void start(Rig *rig)
{
    BoxRxOutputs outputs;
    memset(rig, 0, sizeof *rig);
    memset(&outputs, 0, sizeof outputs);
    outputs.context = &rig->recorder;
    outputs.on_line = record_line;
    outputs.on_ack = record_ack;
    outputs.on_dropped = record_dropped;
    box_rx_init(&rig->rx, outputs);
}

static void feed(Rig *rig, const char *bytes)
{
    while (*bytes != '\0') {
        box_rx_feed(&rig->rx, (uint8_t)*bytes++);
    }
}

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

#define CHECK_ACK(rig, index, expected)                                     \
    do {                                                                    \
        CHECK((index) < MAX_OUT && (rig)->recorder.ack_count > (index));    \
        if ((index) < MAX_OUT && (rig)->recorder.ack_count > (index)) {     \
            CHECK_EQ_INT((expected), (rig)->recorder.acks[(index)]);        \
        }                                                                   \
    } while (0)

/* ---- Tests --------------------------------------------------------------- */

static void test_an_ack_line_reports_its_sequence_number(void)
{
    Rig rig;
    start(&rig);

    feed(&rig, "ACK,7*20\n");

    CHECK_EQ_INT(1, rig.recorder.ack_count);
    CHECK_ACK(&rig, 0, 7);
    CHECK_EQ_INT(1, rig.recorder.line_count);
    CHECK_LINE(&rig, 0, "ACK,7*20");   /* as received, for the mirror */
}

static void test_a_crlf_line_ending_is_read_like_a_newline(void)
{
    Rig rig;
    start(&rig);

    feed(&rig, "ACK,12*42\r\nACK,13*5?\r\n");

    CHECK_EQ_INT(2, rig.recorder.line_count);
    CHECK_LINE(&rig, 0, "ACK,12*42");
    CHECK_LINE(&rig, 1, "ACK,13*5?");
    CHECK_EQ_INT(2, rig.recorder.ack_count);
    CHECK_ACK(&rig, 0, 12);
    CHECK_ACK(&rig, 1, 13);
}

static void test_a_line_with_a_missing_or_wrong_checksum_is_dropped_whole(void)
{
    static const char *const bad[] = {
        "ACK,7",           /* no checksum */
        "ACK,7*",
        "ACK,7*2",         /* one character */
        "ACK,7*21",        /* wrong */
        "ACK,7*02",        /* the right characters, swapped */
        "ACK,7*2@",        /* past "?" */
        "ACK,7*2/",        /* before "0" */
        "ACK,8*9B",        /* ACK,8*9; in hex, as before issue #32 */
        "ACK,8*9b",        /* the same, lowercase */
        "ACK,7*020",       /* three characters */
        "ACK,7*20 ",       /* something after it */
        "ACK,7 *20",       /* the right checksum for "ACK,7", not "ACK,7 " */
        "ACK,7*20*20",
        "ACK,0",           /* what a person would type by hand */
    };
    size_t i;

    for (i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        Rig rig;
        start(&rig);

        feed(&rig, bad[i]);
        feed(&rig, "\n");

        if (rig.recorder.line_count != 0 || rig.recorder.ack_count != 0) {
            printf("    \"%s\" was not dropped\n", bad[i]);
            test_current_failed = 1;
        }
    }
}

/* The CRC-8 of product.md section 5, written out from the spec to seal the
 * ACK lines below; the test checks it against checksums worked out
 * independently before it trusts it. Each half of the CRC is written as
 * 0x30 + its value, "0" to "?". */
static void seal(char *line, const char *body)
{
    unsigned crc = 0x00u;
    size_t i;
    int bit;
    for (i = 0; body[i] != '\0'; i++) {
        crc ^= (unsigned char)body[i];
        for (bit = 0; bit < 8; bit++) {
            crc = (crc & 0x80u) ? ((crc << 1) ^ 0x1Du) & 0xFFu : (crc << 1) & 0xFFu;
        }
    }
    sprintf(line, "%s*%c%c", body, (char)(0x30u + (crc >> 4)), (char)(0x30u + (crc & 0x0Fu)));
}

/* Watches what the reader takes from one line, `good`, intact and then in
 * copies garbled on the wire. An ACK, or any line kept, from a garbled copy
 * is an escape: one or two flipped bits always make it another line. */
typedef struct {
    const char *good;
    bool garbled;    /* the copies being fed are garbled */
    long reads;      /* ACKs read from the intact line */
    long escapes;    /* ACKs read, or lines kept, from garbled copies */
    long unread;     /* intact lines that were not read */
} FlipWatch;

static void watch_ack(void *context, uint32_t seq)
{
    FlipWatch *watch = context;
    if (!watch->garbled) {
        watch->reads++;
    } else if (watch->escapes++ < 5) {
        printf("    \"%s\" with one or two bits flipped: read as ACK %lu\n",
               watch->good, (unsigned long)seq);
    }
}

static void watch_line(void *context, const char *line)
{
    FlipWatch *watch = context;
    if (watch->garbled && strcmp(line, watch->good) != 0 && watch->escapes++ < 5) {
        printf("    \"%s\" with one or two bits flipped: kept as \"%s\"\n",
               watch->good, line);
    }
}

/* Byte by byte: a flip may make a NUL or a "\n". */
static void feed_bytes(BoxRx *rx, const char *bytes, size_t length)
{
    size_t i;
    for (i = 0; i < length; i++) {
        box_rx_feed(rx, (uint8_t)bytes[i]);
    }
}

/* `m` has one or two bits set. */
static bool one_or_two_bits(unsigned m)
{
    unsigned rest = m & (m - 1u);
    return m != 0u && (rest & (rest - 1u)) == 0u;
}

/* Feeds `fresh` copies of `good` (`length` bytes, then "\n") with every
 * single bit and every pair of bits flipped. A BoxRx is a plain value, so
 * the intact start of the line is fed once and the reader copied from
 * there, rather than fed again for every flip. The "\n" is never flipped:
 * that joins two lines, which is not a 2-bit error in one codeword. */
static void feed_every_one_and_two_bit_flip(const BoxRx *fresh, const char *good, size_t length)
{
    BoxRx before = *fresh;   /* fed good[0] to good[i - 1] */
    size_t i;
    size_t j;
    unsigned m;
    int bit;
    int bit2;

    for (i = 0; i < length; i++) {
        /* One or two bits in byte i. */
        for (m = 1u; m < 256u; m++) {
            BoxRx rx;
            if (!one_or_two_bits(m)) {
                continue;
            }
            rx = before;
            box_rx_feed(&rx, (uint8_t)(good[i] ^ m));
            feed_bytes(&rx, good + i + 1u, length - i - 1u);
            box_rx_feed(&rx, '\n');
        }
        /* One bit in byte i and one in a later byte j. */
        for (bit = 0; bit < 8; bit++) {
            BoxRx after = before;   /* fed up to good[j - 1] */
            box_rx_feed(&after, (uint8_t)(good[i] ^ (1 << bit)));
            for (j = i + 1u; j < length; j++) {
                for (bit2 = 0; bit2 < 8; bit2++) {
                    BoxRx rx = after;
                    box_rx_feed(&rx, (uint8_t)(good[j] ^ (1 << bit2)));
                    feed_bytes(&rx, good + j + 1u, length - j - 1u);
                    box_rx_feed(&rx, '\n');
                }
                box_rx_feed(&after, (uint8_t)good[j]);
            }
        }
        box_rx_feed(&before, (uint8_t)good[i]);
    }
}

/* The CRC-8 catches every one- and two-bit error in a line this short, and
 * the check characters keep that: a flip in one changes exactly one bit
 * of the value, or leaves the set "0" to "?" (issue #32). So no ACK the
 * ESP32 sends, with one or two bits flipped on the wire, is read as an
 * ACK or kept as any line at all: those for BOOT and every Event the Box
 * is likely to number (0 to 1000), and the longest. (The ESP32's reader
 * has the same test for the lines the STM32 sends, in test_bridge_link.c;
 * there a flip that makes a "\n" now and then leaves a tail with its own
 * right checksum, so that test counts lines read, not lines kept.) */
static void test_no_ack_line_with_one_or_two_flipped_bits_is_read_as_another_line(void)
{
    FlipWatch watch;
    char body[24];
    char line[BOX_RX_LINE_MAX + 1];
    unsigned long seq;

    /* The sealer agrees with checksums worked out independently. */
    seal(line, "ACK,1");
    CHECK(strcmp(line, "ACK,1*6>") == 0);
    seal(line, "ACK,4294967295");
    CHECK(strcmp(line, "ACK,4294967295*20") == 0);

    memset(&watch, 0, sizeof watch);
    for (seq = 0u; seq <= 1001u; seq++) {
        BoxRxOutputs outputs;
        BoxRx fresh;
        BoxRx rx;

        sprintf(body, "ACK,%lu", seq <= 1000u ? seq : 4294967295ul);
        seal(line, body);
        memset(&outputs, 0, sizeof outputs);
        outputs.context = &watch;
        outputs.on_ack = watch_ack;
        outputs.on_line = watch_line;
        box_rx_init(&fresh, outputs);
        watch.good = line;

        watch.garbled = false;
        watch.reads = 0;
        rx = fresh;
        feed_bytes(&rx, line, strlen(line));
        box_rx_feed(&rx, '\n');
        if (watch.reads != 1 && watch.unread++ < 5) {
            printf("    \"%s\" intact was not read\n", line);
        }

        watch.garbled = true;
        feed_every_one_and_two_bit_flip(&fresh, line, strlen(line));
    }
    CHECK_EQ_INT(0, watch.unread);
    CHECK_EQ_INT(0, watch.escapes);
}

static void test_an_unknown_line_is_passed_on_but_is_not_an_ack(void)
{
    Rig rig;
    start(&rig);

    feed(&rig, "HELLO,1*;7\nACK*0=\n");

    CHECK_EQ_INT(2, rig.recorder.line_count);
    CHECK_LINE(&rig, 0, "HELLO,1*;7");
    CHECK_LINE(&rig, 1, "ACK*0=");
    CHECK_EQ_INT(0, rig.recorder.ack_count);
}

static void test_a_malformed_ack_is_passed_on_but_reports_nothing(void)
{
    /* Each with the right checksum for its body. */
    static const char *const malformed[] = {
        "ACK,*9:",            /* no number */
        "ACK,abc*;<",         /* not a number */
        "ACK,12x*98",         /* junk after the number */
        "ACK,12,3*1=",        /* an extra field */
        "ACK,-1*:6",          /* a sign */
        "ACK,+1*13",
        "ACK, 5*>9",          /* a space */
        "ACK,5 *98",
        "ack,5*:1",           /* wrong case */
        "ACK;5*57",
        " ACK,5*32",
    };
    size_t i;

    for (i = 0; i < sizeof malformed / sizeof malformed[0]; i++) {
        Rig rig;
        start(&rig);

        feed(&rig, malformed[i]);
        feed(&rig, "\n");

        CHECK_EQ_INT(1, rig.recorder.line_count);
        CHECK_LINE(&rig, 0, malformed[i]);
        if (rig.recorder.ack_count != 0) {
            printf("    \"%s\" was read as an ACK\n", malformed[i]);
            test_current_failed = 1;
        }
    }
}

static void test_the_largest_sequence_number_is_read_in_full(void)
{
    Rig rig;
    start(&rig);

    feed(&rig, "ACK,4294967295*20\n");

    CHECK_EQ_INT(1, rig.recorder.ack_count);
    CHECK_ACK(&rig, 0, 4294967295u);
}

static void test_a_sequence_number_too_big_for_32_bits_is_not_an_ack(void)
{
    static const char *const too_big[] = {
        "ACK,4294967296*07",      /* UINT32_MAX + 1 */
        "ACK,4294967300*=0",      /* overflows on the last digit */
        "ACK,9999999999*66",
        "ACK,12345678901*55",     /* 11 digits */
        "ACK,00000000001*2;",     /* 11 digits, even if the value is small */
    };
    size_t i;

    for (i = 0; i < sizeof too_big / sizeof too_big[0]; i++) {
        Rig rig;
        start(&rig);

        feed(&rig, too_big[i]);
        feed(&rig, "\n");

        CHECK_EQ_INT(1, rig.recorder.line_count);
        if (rig.recorder.ack_count != 0) {
            printf("    \"%s\" was read as ACK %lu\n", too_big[i],
                   (unsigned long)rig.recorder.acks[0]);
            test_current_failed = 1;
        }
    }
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

static void test_a_line_of_the_longest_length_is_kept(void)
{
    char longest[BOX_RX_LINE_MAX + 1];
    Rig rig;
    start(&rig);

    feed(&rig, x_line(longest, BOX_RX_LINE_MAX));
    feed(&rig, "\r\n");

    CHECK_EQ_INT(1, rig.recorder.line_count);
    CHECK_LINE(&rig, 0, longest);
}

static void test_an_overlong_line_is_dropped_and_the_next_line_is_read(void)
{
    char filler[200];
    Rig rig;
    start(&rig);

    /* One character too many (with a right checksum), then far too many. */
    feed(&rig, x_line(filler, BOX_RX_LINE_MAX + 1));
    feed(&rig, "\n");
    feed(&rig, repeat(filler, '7', 199));
    feed(&rig, "ACK,2*49\n");
    feed(&rig, "ACK,3*54\n");

    CHECK_EQ_INT(1, rig.recorder.line_count);
    CHECK_LINE(&rig, 0, "ACK,3*54");
    CHECK_EQ_INT(1, rig.recorder.ack_count);
    CHECK_ACK(&rig, 0, 3);
}

static void test_a_line_with_a_non_printable_byte_is_dropped(void)
{
    Rig rig;
    start(&rig);

    /* Noise as the wire is plugged in, a control byte, a stray "\r", a
     * byte with the top bit set, and a NUL: each spoils its own line only,
     * even with a checksum that counts the bad byte. */
    feed(&rig, "\x01\x7f" "ACK,1*9:\n");
    feed(&rig, "ACK,\r2*?4\n");
    feed(&rig, "ACK,\xb3*72\n");
    box_rx_feed(&rig.rx, 'A');
    box_rx_feed(&rig.rx, 0x00);
    feed(&rig, "CK,4*>4\n");
    feed(&rig, "ACK,5*1:\n");

    CHECK_EQ_INT(1, rig.recorder.line_count);
    CHECK_LINE(&rig, 0, "ACK,5*1:");
    CHECK_EQ_INT(1, rig.recorder.ack_count);
    CHECK_ACK(&rig, 0, 5);
}

static void test_empty_lines_are_ignored(void)
{
    Rig rig;
    start(&rig);

    feed(&rig, "\n\r\n\n");

    CHECK_EQ_INT(0, rig.recorder.line_count);
    CHECK_EQ_INT(0, rig.recorder.ack_count);
}

static void test_a_line_that_lost_bytes_is_dropped_and_the_next_line_is_read(void)
{
    Rig rig;
    start(&rig);

    /* A loss reported in "ACK,12*42" drops it, even though what arrived
     * checks out. */
    feed(&rig, "ACK,12");
    box_rx_lost(&rig.rx);
    feed(&rig, "*42\nACK,124*17\n");

    CHECK_EQ_INT(1, rig.recorder.line_count);
    CHECK_LINE(&rig, 0, "ACK,124*17");
    CHECK_EQ_INT(1, rig.recorder.ack_count);
    CHECK_ACK(&rig, 0, 124);
}

static void test_bytes_lost_between_lines_drop_the_line_after(void)
{
    Rig rig;
    start(&rig);

    /* The lost bytes may have held that line's start, or the "\n" before it. */
    feed(&rig, "ACK,1*6>\n");
    box_rx_lost(&rig.rx);
    feed(&rig, "ACK,2*49\nACK,3*54\n");

    CHECK_EQ_INT(2, rig.recorder.ack_count);
    CHECK_ACK(&rig, 0, 1);
    CHECK_ACK(&rig, 1, 3);
}

static void test_each_dropped_line_is_reported_once(void)
{
    char overlong[BOX_RX_LINE_MAX + 2];
    Rig rig;
    start(&rig);

    feed(&rig, "ACK,7*21\n");                          /* a wrong checksum */
    feed(&rig, "ACK,7\n");                             /* none at all */
    feed(&rig, x_line(overlong, BOX_RX_LINE_MAX + 1));
    feed(&rig, "\n");                                  /* too long */
    feed(&rig, "ACK,\xb3*72\n");                       /* not printable */
    feed(&rig, "ACK,12");
    box_rx_lost(&rig.rx);
    feed(&rig, "*42\n");                               /* lost bytes */
    feed(&rig, "\n\r\n");                              /* empty: not reported */
    feed(&rig, "ACK,5*1:\n");

    CHECK_EQ_INT(5, rig.recorder.dropped_count);
    CHECK_EQ_INT(1, rig.recorder.line_count);
    CHECK_LINE(&rig, 0, "ACK,5*1:");
    CHECK_EQ_INT(1, rig.recorder.ack_count);
}

static void test_a_line_that_is_kept_is_not_reported_as_dropped(void)
{
    Rig rig;
    start(&rig);

    feed(&rig, "ACK,1*6>\nHELLO,1*;7\n");

    CHECK_EQ_INT(0, rig.recorder.dropped_count);
    CHECK_EQ_INT(2, rig.recorder.line_count);
}

static void test_with_only_on_ack_set_dropped_lines_are_still_ignored(void)
{
    BoxRx rx;
    BoxRxOutputs outputs;
    Recorder recorder;
    const char *bytes = "ACK,7*21\nACK,7\nACK,\xb3*72\nACK,5*1:\n";

    memset(&recorder, 0, sizeof recorder);
    memset(&outputs, 0, sizeof outputs);
    outputs.context = &recorder;
    outputs.on_ack = record_ack;
    box_rx_init(&rx, outputs);
    while (*bytes != '\0') {
        box_rx_feed(&rx, (uint8_t)*bytes++);
    }
    box_rx_lost(&rx);
    box_rx_feed(&rx, '\n');

    CHECK_EQ_INT(1, recorder.ack_count);
    CHECK_EQ_INT(5, (int)recorder.acks[0]);
}

int main(void)
{
    RUN_TEST(test_an_ack_line_reports_its_sequence_number);
    RUN_TEST(test_a_crlf_line_ending_is_read_like_a_newline);
    RUN_TEST(test_a_line_with_a_missing_or_wrong_checksum_is_dropped_whole);
    RUN_TEST(test_no_ack_line_with_one_or_two_flipped_bits_is_read_as_another_line);
    RUN_TEST(test_an_unknown_line_is_passed_on_but_is_not_an_ack);
    RUN_TEST(test_a_malformed_ack_is_passed_on_but_reports_nothing);
    RUN_TEST(test_the_largest_sequence_number_is_read_in_full);
    RUN_TEST(test_a_sequence_number_too_big_for_32_bits_is_not_an_ack);
    RUN_TEST(test_a_line_of_the_longest_length_is_kept);
    RUN_TEST(test_an_overlong_line_is_dropped_and_the_next_line_is_read);
    RUN_TEST(test_a_line_with_a_non_printable_byte_is_dropped);
    RUN_TEST(test_empty_lines_are_ignored);
    RUN_TEST(test_a_line_that_lost_bytes_is_dropped_and_the_next_line_is_read);
    RUN_TEST(test_bytes_lost_between_lines_drop_the_line_after);
    RUN_TEST(test_each_dropped_line_is_reported_once);
    RUN_TEST(test_a_line_that_is_kept_is_not_reported_as_dropped);
    RUN_TEST(test_with_only_on_ack_set_dropped_lines_are_still_ignored);
    return TEST_SUMMARY();
}
