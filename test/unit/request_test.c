/**
 * request_test.c - tests del parser del request y del marshall del reply
 *                  (RFC 1928 §4, §6)
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <arpa/inet.h>
#include <netdb.h>
#include <check.h>

#include "request.h"
#include "socks5.h"
#include "tests.h"

/** requests de referencia */
static const uint8_t REQ_IPV4[] = {
    0x05, 0x01, 0x00, 0x01,                     // VER CMD RSV ATYP
    0x01, 0x01, 0x01, 0x01,                     // 1.1.1.1
    0x00, 0x50,                                 // 80
};
static const uint8_t REQ_IPV6[] = {
    0x05, 0x01, 0x00, 0x04,
    0x20, 0x01, 0x0d, 0xb8, 0x00, 0x00, 0x00, 0x00,  // 2001:db8::1
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01,
    0x01, 0xbb,                                 // 443
};
static const uint8_t REQ_FQDN[] = {
    0x05, 0x01, 0x00, 0x03,
    0x0b, 'e', 'x', 'a', 'm', 'p', 'l', 'e', '.', 'c', 'o', 'm',
    0x1f, 0x90,                                 // 8080
};

static void
parser_setup(struct request_parser *p, struct request *r) {
    p->request = r;
    request_parser_init(p);
}

/** carga `len' bytes de `data' en el buffer */
static void
fill(buffer *b, const uint8_t *data, const size_t len) {
    size_t n;
    uint8_t *ptr = buffer_write_ptr(b, &n);
    ck_assert_uint_ge(n, len);
    memcpy(ptr, data, len);
    buffer_write_adv(b, len);
}

/**
 * alimenta de a un byte con request_parser_feed. verifica que el parser no
 * termine antes del último byte y retorna el estado final.
 */
static enum request_state
feed_bytes(struct request_parser *p, const uint8_t *data, const size_t len) {
    enum request_state st = p->state;
    for(size_t i = 0; i < len; i++) {
        bool errored = false;
        ck_assert(!request_is_done(st, &errored));
        st = request_parser_feed(p, data[i]);
    }
    return st;
}

/** consume `data' entero de una vez a través de un buffer */
static enum request_state
consume_whole(struct request_parser *p, const uint8_t *data, const size_t len,
              bool *errored) {
    uint8_t raw[512];
    buffer b;
    buffer_init(&b, N(raw), raw);
    fill(&b, data, len);
    const enum request_state st = request_consume(&b, p, errored);
    ck_assert(!buffer_can_read(&b));            // consumió todo
    return st;
}

static void
assert_ipv4(const struct request *r) {
    ck_assert_uint_eq(SOCKS5_CMD_CONNECT, r->cmd);
    ck_assert_uint_eq(SOCKS5_ATYP_IPV4,   r->atyp);
    ck_assert_int_eq(AF_INET, r->dest_addr.ipv4.sin_family);
    ck_assert_uint_eq(inet_addr("1.1.1.1"), r->dest_addr.ipv4.sin_addr.s_addr);
    ck_assert_uint_eq(htons(80), r->dest_port);
    ck_assert_uint_eq(htons(80), r->dest_addr.ipv4.sin_port);
}

static void
assert_ipv6(const struct request *r) {
    struct in6_addr expected;
    ck_assert_int_eq(1, inet_pton(AF_INET6, "2001:db8::1", &expected));
    ck_assert_uint_eq(SOCKS5_CMD_CONNECT, r->cmd);
    ck_assert_uint_eq(SOCKS5_ATYP_IPV6,   r->atyp);
    ck_assert_int_eq(AF_INET6, r->dest_addr.ipv6.sin6_family);
    ck_assert(0 == memcmp(&expected, &r->dest_addr.ipv6.sin6_addr,
                          sizeof(expected)));
    ck_assert_uint_eq(htons(443), r->dest_port);
    ck_assert_uint_eq(htons(443), r->dest_addr.ipv6.sin6_port);
}

static void
assert_fqdn(const struct request *r) {
    ck_assert_uint_eq(SOCKS5_CMD_CONNECT,     r->cmd);
    ck_assert_uint_eq(SOCKS5_ATYP_DOMAINNAME, r->atyp);
    ck_assert_str_eq("example.com", r->dest_addr.fqdn);
    ck_assert_uint_eq(htons(8080), r->dest_port);
}

/******************************* parser ************************************/

START_TEST (test_request_ipv4_whole) {
    struct request_parser p;
    struct request r;
    parser_setup(&p, &r);

    bool errored = false;
    const enum request_state st = consume_whole(&p, REQ_IPV4, N(REQ_IPV4), &errored);
    ck_assert_uint_eq(request_done, st);
    ck_assert(request_is_done(st, &errored));
    ck_assert(!errored);
    assert_ipv4(&r);
}
END_TEST

START_TEST (test_request_ipv4_byte_by_byte) {
    struct request_parser p;
    struct request r;
    parser_setup(&p, &r);

    ck_assert_uint_eq(request_cmd,     request_parser_feed(&p, REQ_IPV4[0]));
    ck_assert_uint_eq(request_rsv,     request_parser_feed(&p, REQ_IPV4[1]));
    ck_assert_uint_eq(request_atyp,    request_parser_feed(&p, REQ_IPV4[2]));
    ck_assert_uint_eq(request_dstaddr, request_parser_feed(&p, REQ_IPV4[3]));
    for(unsigned i = 4; i < 7; i++) {
        ck_assert_uint_eq(request_dstaddr, request_parser_feed(&p, REQ_IPV4[i]));
    }
    ck_assert_uint_eq(request_dstport, request_parser_feed(&p, REQ_IPV4[7]));
    ck_assert_uint_eq(request_dstport, request_parser_feed(&p, REQ_IPV4[8]));
    ck_assert_uint_eq(request_done,    request_parser_feed(&p, REQ_IPV4[9]));

    bool errored = false;
    ck_assert(request_is_done(p.state, &errored));
    ck_assert(!errored);
    assert_ipv4(&r);
}
END_TEST

START_TEST (test_request_ipv6_whole) {
    struct request_parser p;
    struct request r;
    parser_setup(&p, &r);

    bool errored = false;
    const enum request_state st = consume_whole(&p, REQ_IPV6, N(REQ_IPV6), &errored);
    ck_assert_uint_eq(request_done, st);
    ck_assert(!errored);
    assert_ipv6(&r);
}
END_TEST

START_TEST (test_request_ipv6_byte_by_byte) {
    struct request_parser p;
    struct request r;
    parser_setup(&p, &r);

    const enum request_state st = feed_bytes(&p, REQ_IPV6, N(REQ_IPV6));
    ck_assert_uint_eq(request_done, st);
    bool errored = false;
    ck_assert(request_is_done(st, &errored));
    ck_assert(!errored);
    assert_ipv6(&r);
}
END_TEST

START_TEST (test_request_fqdn_whole) {
    struct request_parser p;
    struct request r;
    parser_setup(&p, &r);

    bool errored = false;
    const enum request_state st = consume_whole(&p, REQ_FQDN, N(REQ_FQDN), &errored);
    ck_assert_uint_eq(request_done, st);
    ck_assert(!errored);
    assert_fqdn(&r);
}
END_TEST

START_TEST (test_request_fqdn_byte_by_byte) {
    struct request_parser p;
    struct request r;
    parser_setup(&p, &r);

    ck_assert_uint_eq(request_cmd,  request_parser_feed(&p, REQ_FQDN[0]));
    ck_assert_uint_eq(request_rsv,  request_parser_feed(&p, REQ_FQDN[1]));
    ck_assert_uint_eq(request_atyp, request_parser_feed(&p, REQ_FQDN[2]));
    ck_assert_uint_eq(request_dstaddr_fqdn_len,
                      request_parser_feed(&p, REQ_FQDN[3]));
    const enum request_state st = feed_bytes(&p, REQ_FQDN + 4, N(REQ_FQDN) - 4);
    ck_assert_uint_eq(request_done, st);
    bool errored = false;
    ck_assert(request_is_done(st, &errored));
    ck_assert(!errored);
    assert_fqdn(&r);
}
END_TEST

START_TEST (test_request_fqdn_max_len) {
    // FQDN de 255 caracteres (el máximo que entra en el byte de largo)
    uint8_t data[4 + 1 + 255 + 2];
    data[0] = SOCKS5_VERSION;
    data[1] = SOCKS5_CMD_CONNECT;
    data[2] = SOCKS5_RSV;
    data[3] = SOCKS5_ATYP_DOMAINNAME;
    data[4] = 255;
    memset(data + 5, 'a', 255);
    data[5 + 255]     = 0x00;
    data[5 + 255 + 1] = 0x50;

    struct request_parser p;
    struct request r;
    parser_setup(&p, &r);

    ck_assert_uint_eq(request_done, feed_bytes(&p, data, N(data)));
    ck_assert_uint_eq(255, strlen(r.dest_addr.fqdn));
    ck_assert_uint_eq(htons(80), r.dest_port);
}
END_TEST

START_TEST (test_request_fragmented_consume) {
    // llega fragmentado por recv: cortes en el medio del header, del
    // nombre y del puerto.
    const size_t chunks[] = { 2, 3, 4, 6, 2, 1 };
    uint8_t raw[8];                             // más chico que el request
    buffer b;
    buffer_init(&b, N(raw), raw);

    struct request_parser p;
    struct request r;
    parser_setup(&p, &r);

    bool errored = false;
    size_t off = 0;
    enum request_state st = request_version;
    for(unsigned i = 0; i < N(chunks); i++) {
        fill(&b, REQ_FQDN + off, chunks[i]);
        off += chunks[i];
        st = request_consume(&b, &p, &errored);
        ck_assert(!buffer_can_read(&b));
        if(i + 1 < N(chunks)) {
            ck_assert(!request_is_done(st, &errored));
        }
    }
    ck_assert_uint_eq(N(REQ_FQDN), off);
    ck_assert_uint_eq(request_done, st);
    ck_assert(!errored);
    assert_fqdn(&r);
}
END_TEST

START_TEST (test_request_leftover_bytes) {
    // el cliente manda datos detrás del request (p. ej. pipelining del
    // primer pedido HTTP): tienen que quedar en el buffer.
    const uint8_t extra[] = { 'G', 'E', 'T', ' ' };
    uint8_t raw[64];
    buffer b;
    buffer_init(&b, N(raw), raw);
    fill(&b, REQ_IPV4, N(REQ_IPV4));
    fill(&b, extra, N(extra));

    struct request_parser p;
    struct request r;
    parser_setup(&p, &r);

    bool errored = false;
    const enum request_state st = request_consume(&b, &p, &errored);
    ck_assert_uint_eq(request_done, st);
    ck_assert(!errored);
    assert_ipv4(&r);

    size_t n;
    const uint8_t *ptr = buffer_read_ptr(&b, &n);
    ck_assert_uint_eq(N(extra), n);
    ck_assert(0 == memcmp(extra, ptr, n));

    // alimentar de más a un parser terminado no cambia nada
    ck_assert_uint_eq(request_done, request_parser_feed(&p, 0xFF));
    assert_ipv4(&r);
}
END_TEST

START_TEST (test_request_bad_version) {
    const uint8_t data[] = { 0x04, 0x01, 0x00, 0x01 };
    uint8_t raw[16];
    buffer b;
    buffer_init(&b, N(raw), raw);
    fill(&b, data, N(data));

    struct request_parser p;
    struct request r;
    parser_setup(&p, &r);

    bool errored = false;
    const enum request_state st = request_consume(&b, &p, &errored);
    ck_assert_uint_eq(request_error_unsupported_version, st);
    ck_assert(request_is_done(st, &errored));
    ck_assert(errored);
    // no siguió consumiendo después del error
    size_t n;
    buffer_read_ptr(&b, &n);
    ck_assert_uint_eq(N(data) - 1, n);
    ck_assert_uint_eq(SOCKS5_REP_GENERAL_FAILURE, request_state_to_rep(st));
}
END_TEST

START_TEST (test_request_bad_rsv) {
    const uint8_t data[] = { 0x05, 0x01, 0x01, 0x01, 0x01, 0x01 };
    uint8_t raw[16];
    buffer b;
    buffer_init(&b, N(raw), raw);
    fill(&b, data, N(data));

    struct request_parser p;
    struct request r;
    parser_setup(&p, &r);

    bool errored = false;
    const enum request_state st = request_consume(&b, &p, &errored);
    ck_assert_uint_eq(request_error_invalid_rsv, st);
    ck_assert(errored);
    size_t n;
    buffer_read_ptr(&b, &n);
    ck_assert_uint_eq(N(data) - 3, n);
    ck_assert_uint_eq(SOCKS5_REP_GENERAL_FAILURE, request_state_to_rep(st));
}
END_TEST

START_TEST (test_request_unknown_atyp) {
    // ATYP=02 no existe: no se puede saber el largo de DST.ADDR, así que
    // corta ahí y deja el resto sin consumir.
    const uint8_t data[] = { 0x05, 0x01, 0x00, 0x02, 0x7F, 0x00, 0x00, 0x01 };
    uint8_t raw[16];
    buffer b;
    buffer_init(&b, N(raw), raw);
    fill(&b, data, N(data));

    struct request_parser p;
    struct request r;
    parser_setup(&p, &r);

    bool errored = false;
    const enum request_state st = request_consume(&b, &p, &errored);
    ck_assert_uint_eq(request_error_unsupported_atyp, st);
    ck_assert(request_is_done(st, &errored));
    ck_assert(errored);
    ck_assert_uint_eq(0x02, r.atyp);
    size_t n;
    buffer_read_ptr(&b, &n);
    ck_assert_uint_eq(N(data) - 4, n);
    ck_assert_uint_eq(SOCKS5_REP_ATYP_NOT_SUPPORTED, request_state_to_rep(st));
}
END_TEST

START_TEST (test_request_unsupported_cmd) {
    // BIND y UDP ASSOCIATE (y un CMD inventado) se parsean enteros y
    // terminan en request_error_unsupported_cmd -> REP 07.
    const uint8_t cmds[] = { SOCKS5_CMD_BIND, SOCKS5_CMD_UDP_ASSOCIATE, 0x7F };
    for(unsigned i = 0; i < N(cmds); i++) {
        uint8_t data[N(REQ_FQDN)];
        memcpy(data, REQ_FQDN, sizeof(data));
        data[1] = cmds[i];

        struct request_parser p;
        struct request r;
        parser_setup(&p, &r);

        ck_assert_uint_eq(request_error_unsupported_cmd,
                          feed_bytes(&p, data, N(data)));
        bool errored = false;
        ck_assert(request_is_done(p.state, &errored));
        ck_assert(errored);
        ck_assert_uint_eq(cmds[i], r.cmd);
        ck_assert_str_eq("example.com", r.dest_addr.fqdn);
        ck_assert_uint_eq(htons(8080), r.dest_port);
        ck_assert_uint_eq(SOCKS5_REP_COMMAND_NOT_SUPPORTED,
                          request_state_to_rep(p.state));
    }

    // por buffer: consume el request completo, ni un byte más ni menos
    uint8_t data[N(REQ_IPV4)];
    memcpy(data, REQ_IPV4, sizeof(data));
    data[1] = SOCKS5_CMD_BIND;
    struct request_parser p;
    struct request r;
    parser_setup(&p, &r);
    bool errored = false;
    ck_assert_uint_eq(request_error_unsupported_cmd,
                      consume_whole(&p, data, N(data), &errored));
    ck_assert(errored);
}
END_TEST

START_TEST (test_request_fqdn_zero_len) {
    const uint8_t data[] = { 0x05, 0x01, 0x00, 0x03, 0x00, 0x00, 0x50 };
    uint8_t raw[16];
    buffer b;
    buffer_init(&b, N(raw), raw);
    fill(&b, data, N(data));

    struct request_parser p;
    struct request r;
    parser_setup(&p, &r);

    bool errored = false;
    const enum request_state st = request_consume(&b, &p, &errored);
    ck_assert_uint_eq(request_error_invalid_fqdn_len, st);
    ck_assert(request_is_done(st, &errored));
    ck_assert(errored);
    size_t n;
    buffer_read_ptr(&b, &n);
    ck_assert_uint_eq(N(data) - 5, n);
    ck_assert_uint_eq(SOCKS5_REP_GENERAL_FAILURE, request_state_to_rep(st));
}
END_TEST

START_TEST (test_request_init_resets) {
    // reusar el parser (pool de conexiones): init deja todo como nuevo
    struct request_parser p;
    struct request r;
    parser_setup(&p, &r);
    ck_assert_uint_eq(request_done, feed_bytes(&p, REQ_FQDN, N(REQ_FQDN)));

    parser_setup(&p, &r);
    ck_assert_uint_eq(request_version, p.state);
    ck_assert_uint_eq(0, r.cmd);
    ck_assert_uint_eq(0, r.atyp);
    ck_assert_uint_eq(0, r.dest_port);
    ck_assert_uint_eq('\0', r.dest_addr.fqdn[0]);
    ck_assert_uint_eq(request_done, feed_bytes(&p, REQ_IPV4, N(REQ_IPV4)));
    assert_ipv4(&r);
}
END_TEST

/******************************* marshall **********************************/

START_TEST (test_request_marshall_error) {
    const uint8_t expected[] = { 0x05, 0x05, 0x00, 0x01, 0, 0, 0, 0, 0, 0 };
    uint8_t raw[32];
    buffer b;
    buffer_init(&b, N(raw), raw);

    // aunque venga una BND, un reply de error lleva 0.0.0.0:0
    struct sockaddr_in in = {
        .sin_family = AF_INET,
        .sin_port   = htons(1234),
    };
    in.sin_addr.s_addr = inet_addr("10.0.0.1");
    ck_assert_int_eq(N(expected), request_marshall(&b,
            SOCKS5_REP_CONNECTION_REFUSED, (struct sockaddr *) &in));

    size_t n;
    const uint8_t *ptr = buffer_read_ptr(&b, &n);
    ck_assert_uint_eq(N(expected), n);
    ck_assert(0 == memcmp(expected, ptr, n));
}
END_TEST

START_TEST (test_request_marshall_null_bnd) {
    const uint8_t expected[] = { 0x05, 0x00, 0x00, 0x01, 0, 0, 0, 0, 0, 0 };
    uint8_t raw[32];
    buffer b;
    buffer_init(&b, N(raw), raw);

    ck_assert_int_eq(N(expected), request_marshall(&b, SOCKS5_REP_SUCCEEDED, NULL));
    size_t n;
    const uint8_t *ptr = buffer_read_ptr(&b, &n);
    ck_assert_uint_eq(N(expected), n);
    ck_assert(0 == memcmp(expected, ptr, n));
}
END_TEST

START_TEST (test_request_marshall_ipv4) {
    const uint8_t expected[] = {
        0x05, 0x00, 0x00, 0x01, 192, 168, 0, 10, 0x04, 0xD2,
    };
    uint8_t raw[32];
    buffer b;
    buffer_init(&b, N(raw), raw);

    struct sockaddr_in in = {
        .sin_family = AF_INET,
        .sin_port   = htons(1234),
    };
    in.sin_addr.s_addr = inet_addr("192.168.0.10");
    ck_assert_int_eq(N(expected), request_marshall(&b, SOCKS5_REP_SUCCEEDED,
                                                   (struct sockaddr *) &in));
    size_t n;
    const uint8_t *ptr = buffer_read_ptr(&b, &n);
    ck_assert_uint_eq(N(expected), n);
    ck_assert(0 == memcmp(expected, ptr, n));
}
END_TEST

START_TEST (test_request_marshall_ipv6) {
    const uint8_t expected[] = {
        0x05, 0x00, 0x00, 0x04,
        0x20, 0x01, 0x0d, 0xb8, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01,
        0xC3, 0x50,                             // 50000
    };
    uint8_t raw[32];
    buffer b;
    buffer_init(&b, N(raw), raw);

    struct sockaddr_in6 in6 = {
        .sin6_family = AF_INET6,
        .sin6_port   = htons(50000),
    };
    ck_assert_int_eq(1, inet_pton(AF_INET6, "2001:db8::1", &in6.sin6_addr));
    ck_assert_int_eq(N(expected), request_marshall(&b, SOCKS5_REP_SUCCEEDED,
                                                   (struct sockaddr *) &in6));
    size_t n;
    const uint8_t *ptr = buffer_read_ptr(&b, &n);
    ck_assert_uint_eq(N(expected), n);
    ck_assert(0 == memcmp(expected, ptr, n));
}
END_TEST

START_TEST (test_request_marshall_no_space) {
    // IPv4 necesita 10 bytes, IPv6 22: con uno menos -> -1 y el buffer
    // queda intacto.
    struct sockaddr_in6 in6 = {
        .sin6_family = AF_INET6,
        .sin6_port   = htons(80),
    };
    in6.sin6_addr = in6addr_loopback;

    uint8_t raw4[9];
    buffer b;
    buffer_init(&b, N(raw4), raw4);
    ck_assert_int_eq(-1, request_marshall(&b, SOCKS5_REP_GENERAL_FAILURE, NULL));
    ck_assert(!buffer_can_read(&b));

    uint8_t raw6[21];
    buffer_init(&b, N(raw6), raw6);
    ck_assert_int_eq(-1, request_marshall(&b, SOCKS5_REP_SUCCEEDED,
                                          (struct sockaddr *) &in6));
    ck_assert(!buffer_can_read(&b));

    // en 21 bytes entran dos errores de 10; el tercero ya no
    ck_assert_int_eq(10, request_marshall(&b, SOCKS5_REP_GENERAL_FAILURE, NULL));
    ck_assert_int_eq(10, request_marshall(&b, SOCKS5_REP_GENERAL_FAILURE, NULL));
    ck_assert_int_eq(-1, request_marshall(&b, SOCKS5_REP_GENERAL_FAILURE, NULL));
    size_t n;
    buffer_read_ptr(&b, &n);
    ck_assert_uint_eq(20, n);
}
END_TEST

/******************************* errno → REP *******************************/

START_TEST (test_errno_to_rep) {
    ck_assert_uint_eq(SOCKS5_REP_SUCCEEDED,           errno_to_rep(0));
    ck_assert_uint_eq(SOCKS5_REP_NETWORK_UNREACHABLE, errno_to_rep(ENETUNREACH));
    ck_assert_uint_eq(SOCKS5_REP_HOST_UNREACHABLE,    errno_to_rep(EHOSTUNREACH));
    ck_assert_uint_eq(SOCKS5_REP_CONNECTION_REFUSED,  errno_to_rep(ECONNREFUSED));
    ck_assert_uint_eq(SOCKS5_REP_TTL_EXPIRED,         errno_to_rep(ETIMEDOUT));
    // cualquier otro: falla general
    ck_assert_uint_eq(SOCKS5_REP_GENERAL_FAILURE,     errno_to_rep(ENOMEM));
    ck_assert_uint_eq(SOCKS5_REP_GENERAL_FAILURE,     errno_to_rep(EACCES));
    ck_assert_uint_eq(SOCKS5_REP_GENERAL_FAILURE,     errno_to_rep(-1));
}
END_TEST

/** la red del destino no se puede usar: 03 */
START_TEST(test_errno_to_rep_network) {
    // socket(AF_INET6) en un host sin IPv6
    ck_assert_uint_eq(SOCKS5_REP_NETWORK_UNREACHABLE, errno_to_rep(EAFNOSUPPORT));
    // la interfaz de salida está caída
    ck_assert_uint_eq(SOCKS5_REP_NETWORK_UNREACHABLE, errno_to_rep(ENETDOWN));
}
END_TEST

/** el nombre no resolvió: 04 (RFC 1928 §6, host unreachable) */
START_TEST(test_gai_error_to_rep_host_unreachable) {
    ck_assert_uint_eq(SOCKS5_REP_HOST_UNREACHABLE, gai_error_to_rep(EAI_NONAME, 0));
    ck_assert_uint_eq(SOCKS5_REP_HOST_UNREACHABLE, gai_error_to_rep(EAI_FAIL, 0));
    ck_assert_uint_eq(SOCKS5_REP_HOST_UNREACHABLE, gai_error_to_rep(EAI_AGAIN, 0));
}
END_TEST

/** EAI_SYSTEM: el error real está en errno */
START_TEST(test_gai_error_to_rep_system) {
    ck_assert_uint_eq(SOCKS5_REP_NETWORK_UNREACHABLE, gai_error_to_rep(EAI_SYSTEM, ENETUNREACH));
    ck_assert_uint_eq(SOCKS5_REP_GENERAL_FAILURE, gai_error_to_rep(EAI_SYSTEM, ENOMEM));
}
END_TEST

/** errores propios del servidor (memoria, hints mal armados): 01 */
START_TEST(test_gai_error_to_rep_general_failure) {
    ck_assert_uint_eq(SOCKS5_REP_GENERAL_FAILURE, gai_error_to_rep(EAI_MEMORY, 0));
    ck_assert_uint_eq(SOCKS5_REP_GENERAL_FAILURE, gai_error_to_rep(EAI_FAMILY, 0));
    ck_assert_uint_eq(SOCKS5_REP_GENERAL_FAILURE, gai_error_to_rep(EAI_SOCKTYPE, 0));
    ck_assert_uint_eq(SOCKS5_REP_GENERAL_FAILURE, gai_error_to_rep(EAI_SERVICE, 0));
}
END_TEST

/** 0 es éxito, como en errno_to_rep */
START_TEST(test_gai_error_to_rep_success) {
    ck_assert_uint_eq(SOCKS5_REP_SUCCEEDED, gai_error_to_rep(0, 0));
}
END_TEST

START_TEST (test_request_state_to_rep) {
    ck_assert_uint_eq(SOCKS5_REP_SUCCEEDED,
                      request_state_to_rep(request_done));
    ck_assert_uint_eq(SOCKS5_REP_COMMAND_NOT_SUPPORTED,
                      request_state_to_rep(request_error_unsupported_cmd));
    ck_assert_uint_eq(SOCKS5_REP_ATYP_NOT_SUPPORTED,
                      request_state_to_rep(request_error_unsupported_atyp));
    ck_assert_uint_eq(SOCKS5_REP_GENERAL_FAILURE,
                      request_state_to_rep(request_error_unsupported_version));
    ck_assert_uint_eq(SOCKS5_REP_GENERAL_FAILURE,
                      request_state_to_rep(request_error_invalid_rsv));
    ck_assert_uint_eq(SOCKS5_REP_GENERAL_FAILURE,
                      request_state_to_rep(request_error_invalid_fqdn_len));
}
END_TEST

Suite *
suite(void) {
    Suite *s = suite_create("request");

    TCase *tc = tcase_create("parser");
    tcase_add_test(tc, test_request_ipv4_whole);
    tcase_add_test(tc, test_request_ipv4_byte_by_byte);
    tcase_add_test(tc, test_request_ipv6_whole);
    tcase_add_test(tc, test_request_ipv6_byte_by_byte);
    tcase_add_test(tc, test_request_fqdn_whole);
    tcase_add_test(tc, test_request_fqdn_byte_by_byte);
    tcase_add_test(tc, test_request_fqdn_max_len);
    tcase_add_test(tc, test_request_fragmented_consume);
    tcase_add_test(tc, test_request_leftover_bytes);
    tcase_add_test(tc, test_request_bad_version);
    tcase_add_test(tc, test_request_bad_rsv);
    tcase_add_test(tc, test_request_unknown_atyp);
    tcase_add_test(tc, test_request_unsupported_cmd);
    tcase_add_test(tc, test_request_fqdn_zero_len);
    tcase_add_test(tc, test_request_init_resets);
    suite_add_tcase(s, tc);

    tc = tcase_create("marshall");
    tcase_add_test(tc, test_request_marshall_error);
    tcase_add_test(tc, test_request_marshall_null_bnd);
    tcase_add_test(tc, test_request_marshall_ipv4);
    tcase_add_test(tc, test_request_marshall_ipv6);
    tcase_add_test(tc, test_request_marshall_no_space);
    suite_add_tcase(s, tc);

    tc = tcase_create("rep");
    tcase_add_test(tc, test_errno_to_rep);
    tcase_add_test(tc, test_errno_to_rep_network);
    tcase_add_test(tc, test_gai_error_to_rep_host_unreachable);
    tcase_add_test(tc, test_gai_error_to_rep_system);
    tcase_add_test(tc, test_gai_error_to_rep_general_failure);
    tcase_add_test(tc, test_gai_error_to_rep_success);
    tcase_add_test(tc, test_request_state_to_rep);
    suite_add_tcase(s, tc);

    return s;
}

int
main(void) {
    int number_failed;
    SRunner *sr = srunner_create(suite());

    srunner_run_all(sr, CK_NORMAL);
    number_failed = srunner_ntests_failed(sr);
    srunner_free(sr);
    return (number_failed == 0) ? EXIT_SUCCESS : EXIT_FAILURE;
}
