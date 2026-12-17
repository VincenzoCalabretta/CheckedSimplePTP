#include "src/ptp/ptp_wire.h"

#include <stdio.h>
#include <string.h>

static int failures;

#define CHECK(cond)                                                               \
    do {                                                                          \
        if (!(cond)) {                                                            \
            (void)fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__,          \
                          __LINE__, #cond);                                       \
            failures++;                                                           \
        }                                                                         \
    } while (0)

static struct ptp_frame sample(enum ptp_msg_type type, uint16_t seq)
{
    static const uint8_t mac[6] = { 0x02, 0x00, 0x00, 0x00, 0x00, 0x0a };
    struct ptp_frame f;

    memset(&f, 0, sizeof(f));
    f.message_type = (uint8_t)type;
    memcpy(f.source_mac, mac, sizeof(mac));
    f.source.clock = ptp_clock_id_from_mac(mac);
    f.source.port = 1;
    f.sequence_id = seq;
    f.correction_fs = 0;
    f.timestamp.seconds = 0x000012345678ULL;
    f.timestamp.nanos = 987654321u;
    f.requesting.clock = ptp_clock_id_from_mac(mac);
    f.requesting.port = 1;
    f.announce.priority1 = 10;
    f.announce.grandmaster = ptp_clock_id_from_mac(mac);
    f.announce.steps_removed = 2;
    return f;
}

static int encode_ok(const struct ptp_frame *f, uint8_t *buf, size_t *len)
{
    *len = 0;
    return ptp_frame_encode(f, buf, 256, len);
}

static void test_golden_sync(void)
{
    static const uint8_t expected[60] = {
        0x01, 0x1b, 0x19, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x00, 0x0a, 0x88, 0xf7,
        0x00, 0x02, 0x00, 0x2c, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0xff, 0xfe, 0x00, 0x00, 0x0a,
        0x00, 0x01, 0x00, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00,
    };
    struct ptp_frame f = sample(PTP_MSG_SYNC, 7);
    uint8_t buf[256];
    size_t len = 0;

    CHECK(encode_ok(&f, buf, &len) == 0);
    CHECK(len == 60u);
    CHECK(memcmp(buf, expected, sizeof(expected)) == 0);
}

static void test_roundtrip(void)
{
    static const enum ptp_msg_type types[] = {
        PTP_MSG_SYNC, PTP_MSG_DELAY_REQ, PTP_MSG_FOLLOW_UP, PTP_MSG_DELAY_RESP, PTP_MSG_ANNOUNCE
    };
    static const size_t lengths[] = { 60, 60, 60, 68, 68 };

    for (size_t i = 0; i < sizeof(types) / sizeof(types[0]); i++) {
        struct ptp_frame in = sample(types[i], (uint16_t)(i + 100u));
        struct ptp_frame out;
        uint8_t buf[256];
        size_t len = 0;

        in.correction_fs = -123456789;
        CHECK(encode_ok(&in, buf, &len) == 0);
        CHECK(len == lengths[i]);
        if (len == 60u) {
            CHECK(buf[len - 1u] == 0u);
            CHECK(buf[len - 2u] == 0u);
        }
        memset(&out, 0xa5, sizeof(out));
        CHECK(ptp_frame_decode(buf, len, &out) == PTP_DECODE_OK);
        CHECK(out.message_type == in.message_type);
        CHECK(out.sequence_id == in.sequence_id);
        CHECK(memcmp(out.source_mac, in.source_mac, 6) == 0);
        CHECK(ptp_port_id_equal(&out.source, &in.source));
        CHECK(out.correction_fs == in.correction_fs);
        if (types[i] == PTP_MSG_FOLLOW_UP || types[i] == PTP_MSG_DELAY_RESP) {
            CHECK(out.timestamp.seconds == in.timestamp.seconds);
            CHECK(out.timestamp.nanos == in.timestamp.nanos);
        }
        if (types[i] == PTP_MSG_DELAY_RESP) {
            CHECK(ptp_port_id_equal(&out.requesting, &in.requesting));
        }
        if (types[i] == PTP_MSG_ANNOUNCE) {
            CHECK(out.announce.priority1 == in.announce.priority1);
            CHECK(ptp_clock_id_equal(&out.announce.grandmaster, &in.announce.grandmaster));
            CHECK(out.announce.steps_removed == in.announce.steps_removed);
        }
    }
}

static void test_not_ptp(void)
{
    struct ptp_frame f = sample(PTP_MSG_SYNC, 1);
    struct ptp_frame out;
    uint8_t buf[256];
    size_t len = 0;

    CHECK(encode_ok(&f, buf, &len) == 0);
    CHECK(ptp_frame_decode(buf, 13, &out) == PTP_DECODE_NOT_PTP);
    buf[0] = 0x00;
    CHECK(ptp_frame_decode(buf, len, &out) == PTP_DECODE_NOT_PTP);
    buf[0] = 0x01;
    buf[12] = 0x08;
    CHECK(ptp_frame_decode(buf, len, &out) == PTP_DECODE_NOT_PTP);
    CHECK(ptp_frame_decode(buf, len, NULL) == PTP_DECODE_NOT_PTP);
}

static void test_header_rejections(void)
{
    struct ptp_frame f = sample(PTP_MSG_SYNC, 1);
    struct ptp_frame out;
    uint8_t base[256];
    uint8_t buf[256];
    size_t len = 0;

    CHECK(encode_ok(&f, base, &len) == 0);
    CHECK(ptp_frame_decode(base, 59, &out) == PTP_DECODE_INVALID);
    CHECK(ptp_frame_decode(base, 1515, &out) == PTP_DECODE_INVALID);

#define REJECT_BYTE(off, val)                                                     \
    do {                                                                          \
        memcpy(buf, base, len);                                                   \
        buf[off] = (uint8_t)(val);                                                \
        CHECK(ptp_frame_decode(buf, len, &out) == PTP_DECODE_INVALID);            \
    } while (0)

    /* payload shorter than fixed PTP header */
    {
        memcpy(buf, base, len);
        buf[16] = 0x00;
        buf[17] = 0x20; /* messageLength=32 */
        CHECK(ptp_frame_decode(buf, 60, &out) == PTP_DECODE_INVALID);
    }
    REJECT_BYTE(15, 0x03); /* version */
    REJECT_BYTE(18, 0x01); /* domain */
    REJECT_BYTE(19, 0x01); /* minorSdoId/reserved */
    REJECT_BYTE(14, 0x10); /* transportSpecific */
    REJECT_BYTE(14, 0x02); /* unsupported message type */
    REJECT_BYTE(16, 0x01); /* wrong messageLength high byte */
    REJECT_BYTE(17, 0x2d); /* wrong messageLength low byte */
    REJECT_BYTE(20, 0x00); /* flags cleared on Sync */
    REJECT_BYTE(21, 0x01); /* unexpected flag bit */
    REJECT_BYTE(30, 0x01); /* reserved messageTypeSpecific */
    REJECT_BYTE(46, 0x01); /* controlField */
    REJECT_BYTE(47, 0x01); /* logMessageInterval */
#undef REJECT_BYTE

    memcpy(buf, base, len);
    buf[42] = 0; /* zero port number in source */
    buf[43] = 0;
    CHECK(ptp_frame_decode(buf, len, &out) == PTP_DECODE_INVALID);
    memcpy(buf, base, len);
    memset(buf + 34, 0, 8); /* zero source clockIdentity */
    CHECK(ptp_frame_decode(buf, len, &out) == PTP_DECODE_INVALID);
}

static void test_follow_up_and_delay_resp_rejections(void)
{
    struct ptp_frame f = sample(PTP_MSG_FOLLOW_UP, 1);
    struct ptp_frame out;
    uint8_t base[256];
    uint8_t buf[256];
    size_t len = 0;

    CHECK(encode_ok(&f, base, &len) == 0);
    memcpy(buf, base, len);
    /* nanosecond field at Ethernet offset 14 + PTP header 34 + timestamp offset 6 */
    memset(buf + 54, 0, 4);
    buf[54] = 0x3b;
    buf[55] = 0x9a;
    buf[56] = 0xca;
    buf[57] = 0x00; /* 1,000,000,000 */
    CHECK(ptp_frame_decode(buf, len, &out) == PTP_DECODE_INVALID);
    memcpy(buf, base, len);
    buf[20] = 0x01; /* flags must be zero for Follow_Up */
    CHECK(ptp_frame_decode(buf, len, &out) == PTP_DECODE_INVALID);

    f = sample(PTP_MSG_DELAY_RESP, 2);
    CHECK(encode_ok(&f, base, &len) == 0);
    memcpy(buf, base, len);
    buf[54] = 0x3b; /* invalid nanoseconds on Delay_Resp */
    buf[55] = 0x9a;
    buf[56] = 0xca;
    buf[57] = 0x00;
    CHECK(ptp_frame_decode(buf, len, &out) == PTP_DECODE_INVALID);
    memcpy(buf, base, len);
    buf[66] = 0; /* requesting port zero, clock identity stays valid */
    buf[67] = 0;
    CHECK(ptp_frame_decode(buf, len, &out) == PTP_DECODE_INVALID);
    memcpy(buf, base, len);
    memset(buf + 58, 0, 8); /* requesting clock identity zero, port stays valid */
    CHECK(ptp_frame_decode(buf, len, &out) == PTP_DECODE_INVALID);

    /* Announce header claims 54-byte message but frame is only 60 bytes. */
    f = sample(PTP_MSG_ANNOUNCE, 3);
    CHECK(encode_ok(&f, base, &len) == 0);
    CHECK(len == 68u);
    CHECK(ptp_frame_decode(base, 60, &out) == PTP_DECODE_INVALID);
}

static void test_announce_rejections(void)
{
    struct ptp_frame f = sample(PTP_MSG_ANNOUNCE, 3);
    struct ptp_frame out;
    uint8_t base[256];
    uint8_t buf[256];
    size_t len = 0;
    const size_t body = 14u + 34u;

    CHECK(encode_ok(&f, base, &len) == 0);
#define REJECT_ANN(off, val)                                                      \
    do {                                                                          \
        memcpy(buf, base, len);                                                   \
        buf[body + (off)] = (uint8_t)(val);                                       \
        CHECK(ptp_frame_decode(buf, len, &out) == PTP_DECODE_INVALID);            \
    } while (0)

    REJECT_ANN(0, 1);  /* currentUtcOffset */
    REJECT_ANN(2, 1);  /* reserved */
    REJECT_ANN(3, 0);  /* priority too small */
    REJECT_ANN(3, 255); /* priority too large */
    REJECT_ANN(4, 0);  /* clockClass */
    REJECT_ANN(5, 0);  /* clockAccuracy */
    REJECT_ANN(7, 0);  /* offsetScaledLogVariance */
    REJECT_ANN(8, 0);  /* priority2 */
    REJECT_ANN(19, 0); /* timeSource */
#undef REJECT_ANN
    memcpy(buf, base, len);
    memset(buf + body + 9, 0, 8); /* zero grandmasterIdentity */
    CHECK(ptp_frame_decode(buf, len, &out) == PTP_DECODE_INVALID);
}

static void test_encode_rejections(void)
{
    struct ptp_frame f;
    uint8_t buf[256];
    size_t len = 0;

    f = sample(PTP_MSG_SYNC, 1);
    f.message_type = 0x0a;
    CHECK(ptp_frame_encode(&f, buf, sizeof(buf), &len) != 0);

    f = sample(PTP_MSG_SYNC, 1);
    memset(f.source.clock.bytes, 0, 8);
    CHECK(ptp_frame_encode(&f, buf, sizeof(buf), &len) != 0);

    f = sample(PTP_MSG_SYNC, 1);
    f.source.port = 0;
    CHECK(ptp_frame_encode(&f, buf, sizeof(buf), &len) != 0);

    f = sample(PTP_MSG_FOLLOW_UP, 1);
    f.timestamp.seconds = 1ULL << 48;
    CHECK(ptp_frame_encode(&f, buf, sizeof(buf), &len) != 0);
    f.timestamp.seconds = 1;
    f.timestamp.nanos = 1000000000u;
    CHECK(ptp_frame_encode(&f, buf, sizeof(buf), &len) != 0);

    f = sample(PTP_MSG_DELAY_RESP, 1);
    f.requesting.port = 0;
    CHECK(ptp_frame_encode(&f, buf, sizeof(buf), &len) != 0);
    f = sample(PTP_MSG_DELAY_RESP, 1);
    memset(f.requesting.clock.bytes, 0, 8);
    CHECK(ptp_frame_encode(&f, buf, sizeof(buf), &len) != 0);

    f = sample(PTP_MSG_ANNOUNCE, 1);
    f.announce.priority1 = 0;
    CHECK(ptp_frame_encode(&f, buf, sizeof(buf), &len) != 0);
    f.announce.priority1 = 255;
    CHECK(ptp_frame_encode(&f, buf, sizeof(buf), &len) != 0);
    f = sample(PTP_MSG_ANNOUNCE, 1);
    memset(f.announce.grandmaster.bytes, 0, 8);
    CHECK(ptp_frame_encode(&f, buf, sizeof(buf), &len) != 0);

    f = sample(PTP_MSG_SYNC, 1);
    CHECK(ptp_frame_encode(&f, buf, 67, &len) != 0);
    CHECK(ptp_frame_encode(&f, buf, 59, &len) != 0);
    CHECK(ptp_frame_encode(&f, buf, 60, &len) != 0);
}

static void test_ids(void)
{
    static const uint8_t mac[6] = { 0x02, 0x11, 0x22, 0x33, 0x44, 0x55 };
    struct ptp_clock_id id = ptp_clock_id_from_mac(mac);
    static const uint8_t expected[8] = { 0x02, 0x11, 0x22, 0xff, 0xfe, 0x33, 0x44, 0x55 };
    struct ptp_clock_id other = id;
    struct ptp_port_id a;
    struct ptp_port_id b;

    CHECK(memcmp(id.bytes, expected, 8) == 0);
    CHECK(ptp_clock_id_equal(&id, &other));
    other.bytes[7] ^= 1u;
    CHECK(!ptp_clock_id_equal(&id, &other));
    a.clock = id;
    a.port = 1;
    b.clock = id;
    b.port = 2;
    CHECK(!ptp_port_id_equal(&a, &b));
    b.port = 1;
    CHECK(ptp_port_id_equal(&a, &b));
    b.clock.bytes[0] ^= 1u;
    CHECK(!ptp_port_id_equal(&a, &b));
}

int main(void)
{
    test_golden_sync();
    test_roundtrip();
    test_not_ptp();
    test_header_rejections();
    test_follow_up_and_delay_resp_rejections();
    test_announce_rejections();
    test_encode_rejections();
    test_ids();

    if (failures != 0) {
        (void)fprintf(stderr, "%d wire test checks failed\n", failures);
        return 1;
    }
    (void)printf("wire tests passed\n");
    return 0;
}
