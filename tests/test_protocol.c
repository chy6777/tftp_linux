/*
 * test_protocol.c - TFTP 报文编解码单元测试
 */
#include <stdio.h>
#include <string.h>

#include "protocol.h"
#include "tftp.h"

static int g_fail = 0;

#define CHECK(cond)                                                     \
    do {                                                                \
        if (!(cond)) {                                                  \
            printf("  FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);    \
            g_fail++;                                                   \
        }                                                               \
    } while (0)

static int bytes_eq(const uint8_t *buf, size_t n, const uint8_t *exp, size_t en)
{
    return n == en && memcmp(buf, exp, n) == 0;
}

static void test_rrq_plain(void)
{
    static const uint8_t exp[] = {
        0x00, 0x01, 'a', '.', 't', 'x', 't', 0x00,
        'o', 'c', 't', 'e', 't', 0x00
    };
    uint8_t buf[128];
    size_t n = 0;
    tftp_pkt_t pkt;

    CHECK(proto_build_req(buf, sizeof buf, TFTP_OP_RRQ, "a.txt", "octet",
                          NULL, 0, &n) == 0);
    CHECK(bytes_eq(buf, n, exp, sizeof exp));

    CHECK(proto_parse(buf, n, &pkt) == 0);
    CHECK(pkt.op == TFTP_OP_RRQ);
    CHECK(strcmp(pkt.filename, "a.txt") == 0);
    CHECK(strcmp(pkt.mode, "octet") == 0);
    CHECK(pkt.opt_count == 0);
}

static void test_rrq_options(void)
{
    tftp_opt_t opts[3];
    uint8_t buf[256];
    size_t n = 0;
    tftp_pkt_t pkt;
    const char *v;

    snprintf(opts[0].name, sizeof opts[0].name, "blksize");
    snprintf(opts[0].value, sizeof opts[0].value, "1468");
    snprintf(opts[1].name, sizeof opts[1].name, "tsize");
    snprintf(opts[1].value, sizeof opts[1].value, "0");
    snprintf(opts[2].name, sizeof opts[2].name, "timeout");
    snprintf(opts[2].value, sizeof opts[2].value, "5");

    CHECK(proto_build_req(buf, sizeof buf, TFTP_OP_WRQ, "b.bin", "octet",
                          opts, 3, &n) == 0);
    CHECK(proto_parse(buf, n, &pkt) == 0);
    CHECK(pkt.op == TFTP_OP_WRQ);
    CHECK(pkt.opt_count == 3);
    v = proto_get_opt(&pkt, "blksize");
    CHECK(v != NULL && strcmp(v, "1468") == 0);
    v = proto_get_opt(&pkt, "tsize");
    CHECK(v != NULL && strcmp(v, "0") == 0);
    v = proto_get_opt(&pkt, "timeout");
    CHECK(v != NULL && strcmp(v, "5") == 0);
    v = proto_get_opt(&pkt, "sha256");
    CHECK(v == NULL);
}

static void test_data(void)
{
    static const uint8_t payload[] = { 0xDE, 0xAD, 0xBE, 0xEF };
    static const uint8_t exp[] = {
        0x00, 0x03, 0x00, 0x02, 0xDE, 0xAD, 0xBE, 0xEF
    };
    uint8_t buf[64];
    size_t n = 0;
    tftp_pkt_t pkt;

    CHECK(proto_build_data(buf, sizeof buf, 2, payload, sizeof payload, &n) == 0);
    CHECK(bytes_eq(buf, n, exp, sizeof exp));
    CHECK(proto_parse(buf, n, &pkt) == 0);
    CHECK(pkt.op == TFTP_OP_DATA);
    CHECK(pkt.block == 2);
    CHECK(pkt.len == sizeof payload);
    CHECK(memcmp(pkt.data, payload, sizeof payload) == 0);

    /* 0 字节 DATA 是合法的 EOF 包 */
    CHECK(proto_build_data(buf, sizeof buf, 65535, NULL, 0, &n) == 0);
    CHECK(n == 4);
    CHECK(proto_parse(buf, n, &pkt) == 0);
    CHECK(pkt.block == 65535);
    CHECK(pkt.len == 0);
}

static void test_ack(void)
{
    static const uint8_t exp[] = { 0x00, 0x04, 0xFF, 0xFF };
    uint8_t buf[16];
    size_t n = 0;
    tftp_pkt_t pkt;

    CHECK(proto_build_ack(buf, sizeof buf, 65535, &n) == 0);
    CHECK(bytes_eq(buf, n, exp, sizeof exp));
    CHECK(proto_parse(buf, n, &pkt) == 0);
    CHECK(pkt.op == TFTP_OP_ACK);
    CHECK(pkt.block == 65535);
}

static void test_error(void)
{
    uint8_t buf[128];
    size_t n = 0;
    tftp_pkt_t pkt;

    CHECK(proto_build_error(buf, sizeof buf, TFTP_ERR_NOT_FOUND,
                            "file not found", &n) == 0);
    CHECK(proto_parse(buf, n, &pkt) == 0);
    CHECK(pkt.op == TFTP_OP_ERROR);
    CHECK(pkt.err_code == TFTP_ERR_NOT_FOUND);
    CHECK(strcmp(pkt.err_msg, "file not found") == 0);
}

static void test_oack(void)
{
    tftp_opt_t opts[2];
    uint8_t buf[128];
    size_t n = 0;
    tftp_pkt_t pkt;

    snprintf(opts[0].name, sizeof opts[0].name, "blksize");
    snprintf(opts[0].value, sizeof opts[0].value, "1024");
    snprintf(opts[1].name, sizeof opts[1].name, "tsize");
    snprintf(opts[1].value, sizeof opts[1].value, "1048576");

    CHECK(proto_build_oack(buf, sizeof buf, opts, 2, &n) == 0);
    CHECK(buf[0] == 0x00 && buf[1] == 0x06);
    CHECK(proto_parse(buf, n, &pkt) == 0);
    CHECK(pkt.op == TFTP_OP_OACK);
    CHECK(pkt.opt_count == 2);
    CHECK(strcmp(proto_get_opt(&pkt, "blksize"), "1024") == 0);
    CHECK(strcmp(proto_get_opt(&pkt, "tsize"), "1048576") == 0);
}

static void test_malformed(void)
{
    uint8_t buf[64];
    size_t n = 0;
    tftp_pkt_t pkt;

    CHECK(proto_parse(NULL, 0, &pkt) == -1);
    buf[0] = 0x00;
    CHECK(proto_parse(buf, 1, &pkt) == -1);

    /* 未知操作码 */
    buf[0] = 0x00; buf[1] = 99;
    CHECK(proto_parse(buf, 2, &pkt) == -1);

    /* RRQ 缺少 NUL 结尾 */
    buf[0] = 0x00; buf[1] = 0x01; buf[2] = 'a';
    CHECK(proto_parse(buf, 3, &pkt) == -1);

    /* RRQ 只有文件名没有模式 */
    buf[0] = 0x00; buf[1] = 0x01; buf[2] = 'a'; buf[3] = 0x00;
    CHECK(proto_parse(buf, 4, &pkt) == -1);

    /* 截断的 DATA / ACK */
    buf[0] = 0x00; buf[1] = 0x03; buf[2] = 0x00;
    CHECK(proto_parse(buf, 3, &pkt) == -1);
    buf[0] = 0x00; buf[1] = 0x04; buf[2] = 0x00;
    CHECK(proto_parse(buf, 3, &pkt) == -1);

    /* 缓冲区不足时构造失败 */
    CHECK(proto_build_ack(buf, 3, 1, &n) == -1);
    CHECK(proto_build_data(buf, 5, 1, "abc", 3, &n) == -1);
}

static void test_option_overflow(void)
{
    tftp_opt_t opts[10];
    uint8_t buf[1024];
    size_t n = 0;
    tftp_pkt_t pkt;
    int i;

    for (i = 0; i < 10; i++) {
        snprintf(opts[i].name, sizeof opts[i].name, "opt%d", i);
        snprintf(opts[i].value, sizeof opts[i].value, "v%d", i);
    }
    CHECK(proto_build_oack(buf, sizeof buf, opts, 10, &n) == 0);
    CHECK(proto_parse(buf, n, &pkt) == 0);
    /* 只保存前 TFTP_MAX_OPTS 个，不越界 */
    CHECK(pkt.opt_count == TFTP_MAX_OPTS);
    CHECK(strcmp(pkt.opt[0].name, "opt0") == 0);
}

int main(void)
{
    printf("test_protocol:\n");
    test_rrq_plain();
    test_rrq_options();
    test_data();
    test_ack();
    test_error();
    test_oack();
    test_malformed();
    test_option_overflow();

    if (g_fail == 0) {
        printf("  ALL PASS\n");
        return 0;
    }
    printf("  %d FAILURE(S)\n", g_fail);
    return 1;
}
