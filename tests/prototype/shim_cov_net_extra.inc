/* Extended C99 loopback HTTP/1.1, TLS 1.3, TLS 1.2-min, mTLS, and bounded HTTPS
 * coverage tests for tls_http_http.c and tls_http_tls.c.
 * Included directly by tests/prototype/shim_sanitizer_harness.c. */

#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/x509.h>
#include <openssl/x509v3.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <time.h>

static int net_cov_add_ext(X509* issuer, X509* subject, int nid, const char* val) {
    X509V3_CTX ctx;
    X509V3_set_ctx_nodb(&ctx);
    X509V3_set_ctx(&ctx, issuer, subject, NULL, NULL, 0);
    X509_EXTENSION* ext = X509V3_EXT_conf_nid(NULL, &ctx, nid, val);
    if (!ext) return -1;
    int ok = X509_add_ext(subject, ext, -1);
    X509_EXTENSION_free(ext);
    return ok == 1 ? 0 : -1;
}

static int net_cov_write_pem_pair(
    const char* cert_path,
    const char* key_path,
    X509* cert,
    EVP_PKEY* key) {
    FILE* cf = fopen(cert_path, "wb");
    if (!cf) return -1;
    int c_ok = PEM_write_X509(cf, cert);
    fclose(cf);
    if (c_ok != 1) return -1;
    if (key_path) {
        FILE* kf = fopen(key_path, "wb");
        if (!kf) return -1;
        int k_ok = PEM_write_PrivateKey(kf, key, NULL, NULL, 0, NULL, NULL);
        fclose(kf);
        if (k_ok != 1) return -1;
    }
    return 0;
}

static X509* net_cov_make_cert(
    EVP_PKEY* subject_key,
    EVP_PKEY* issuer_key,
    X509* issuer_cert,
    long serial,
    const char* cn,
    int is_ca,
    const char* san,
    const char* eku) {
    X509* cert = X509_new();
    if (!cert) return NULL;
    if (X509_set_version(cert, 2) != 1 ||
        ASN1_INTEGER_set(X509_get_serialNumber(cert), serial) != 1 ||
        !X509_gmtime_adj(X509_getm_notBefore(cert), -60L) ||
        !X509_gmtime_adj(X509_getm_notAfter(cert), 86400L) ||
        X509_set_pubkey(cert, subject_key) != 1) {
        X509_free(cert);
        return NULL;
    }
    X509_NAME* name = X509_get_subject_name(cert);
    if (!name ||
        X509_NAME_add_entry_by_txt(name, "CN", MBSTRING_ASC,
                                   (const unsigned char*)cn, -1, -1, 0) != 1 ||
        X509_set_issuer_name(cert, issuer_cert ? X509_get_subject_name(issuer_cert) : name) != 1) {
        X509_free(cert);
        return NULL;
    }
    X509* ext_issuer = issuer_cert ? issuer_cert : cert;
    if (is_ca) {
        if (net_cov_add_ext(ext_issuer, cert, NID_basic_constraints, "critical,CA:TRUE") != 0 ||
            net_cov_add_ext(ext_issuer, cert, NID_key_usage, "critical,keyCertSign,cRLSign") != 0) {
            X509_free(cert);
            return NULL;
        }
    } else {
        if (net_cov_add_ext(ext_issuer, cert, NID_basic_constraints, "CA:FALSE") != 0) {
            X509_free(cert);
            return NULL;
        }
        if (san && net_cov_add_ext(ext_issuer, cert, NID_subject_alt_name, san) != 0) {
            X509_free(cert);
            return NULL;
        }
        if (eku && net_cov_add_ext(ext_issuer, cert, NID_ext_key_usage, eku) != 0) {
            X509_free(cert);
            return NULL;
        }
    }
    if (X509_sign(cert, issuer_key, EVP_sha256()) <= 0) {
        X509_free(cert);
        return NULL;
    }
    return cert;
}

typedef struct {
    char ca_pem[512];
    char bad_ca_pem[512];
    char srv_cert[512];
    char srv_key[512];
    char cli_cert[512];
    char cli_key[512];
} NetCovPki;

static int net_cov_gen_pki(const char* dir, NetCovPki* pki) {
    snprintf(pki->ca_pem, sizeof(pki->ca_pem), "%s/ca.pem", dir);
    snprintf(pki->bad_ca_pem, sizeof(pki->bad_ca_pem), "%s/bad_ca.pem", dir);
    snprintf(pki->srv_cert, sizeof(pki->srv_cert), "%s/srv.pem", dir);
    snprintf(pki->srv_key, sizeof(pki->srv_key), "%s/srv.key", dir);
    snprintf(pki->cli_cert, sizeof(pki->cli_cert), "%s/cli.pem", dir);
    snprintf(pki->cli_key, sizeof(pki->cli_key), "%s/cli.key", dir);

    EVP_PKEY* ca_k = EVP_PKEY_Q_keygen(NULL, NULL, "EC", "P-256");
    EVP_PKEY* bad_k = EVP_PKEY_Q_keygen(NULL, NULL, "EC", "P-256");
    EVP_PKEY* srv_k = EVP_PKEY_Q_keygen(NULL, NULL, "EC", "P-256");
    EVP_PKEY* cli_k = EVP_PKEY_Q_keygen(NULL, NULL, "EC", "P-256");
    X509* ca_c = ca_k ? net_cov_make_cert(ca_k, ca_k, NULL, 1, "SalusCovCA", 1, NULL, NULL) : NULL;
    X509* bad_c = bad_k ? net_cov_make_cert(bad_k, bad_k, NULL, 2, "UntrustedCA", 1, NULL, NULL) : NULL;
    X509* srv_c = (srv_k && ca_c) ? net_cov_make_cert(
        srv_k, ca_k, ca_c, 3, "127.0.0.1", 0, "IP:127.0.0.1,DNS:localhost", "serverAuth") : NULL;
    X509* cli_c = (cli_k && ca_c) ? net_cov_make_cert(
        cli_k, ca_k, ca_c, 4, "SalusCovClient", 0, NULL, "clientAuth") : NULL;

    int rc = -1;
    if (ca_c && bad_c && srv_c && cli_c &&
        net_cov_write_pem_pair(pki->ca_pem, NULL, ca_c, ca_k) == 0 &&
        net_cov_write_pem_pair(pki->bad_ca_pem, NULL, bad_c, bad_k) == 0 &&
        net_cov_write_pem_pair(pki->srv_cert, pki->srv_key, srv_c, srv_k) == 0 &&
        net_cov_write_pem_pair(pki->cli_cert, pki->cli_key, cli_c, cli_k) == 0) {
        rc = 0;
    }
    X509_free(cli_c);
    X509_free(srv_c);
    X509_free(bad_c);
    X509_free(ca_c);
    EVP_PKEY_free(cli_k);
    EVP_PKEY_free(srv_k);
    EVP_PKEY_free(bad_k);
    EVP_PKEY_free(ca_k);
    return rc;
}

/* ---------------- Plaintext HTTP/1.1 scripted loopback server ---------------- */

typedef struct {
    const char* raw;
    size_t len;
    int stall_ms;
} HttpScriptResp;

typedef struct {
    int listen_fd;
    const HttpScriptResp* items;
    size_t count;
} HttpScriptServer;

static void net_cov_send_all(int fd, const char* data, size_t len) {
    size_t sent = 0u;
    while (sent < len) {
        ssize_t n = send(fd, data + sent, len - sent, 0);
        if (n <= 0) break;
        sent += (size_t)n;
    }
}

static void* http_script_server_main(void* arg) {
    HttpScriptServer* srv = (HttpScriptServer*)arg;
    for (size_t i = 0u; i < srv->count; ++i) {
        int cfd = accept(srv->listen_fd, NULL, NULL);
        if (cfd < 0) break;
        struct timeval tv;
        tv.tv_sec = 2;
        tv.tv_usec = 0;
        (void)setsockopt(cfd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
        (void)setsockopt(cfd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
        char reqbuf[2048];
        (void)recv(cfd, reqbuf, sizeof(reqbuf), 0);
        if (srv->items[i].stall_ms > 0) {
            struct timespec ts;
            ts.tv_sec = srv->items[i].stall_ms / 1000;
            ts.tv_nsec = (long)(srv->items[i].stall_ms % 1000) * 1000000L;
            (void)nanosleep(&ts, NULL);
        }
        if (srv->items[i].len > 0u) {
            net_cov_send_all(cfd, srv->items[i].raw, srv->items[i].len);
        }
        close(cfd);
    }
    return NULL;
}

static int net_cov_make_loopback_listener(int* out_port) {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    int yes = 1;
    (void)setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(0x7f000001u);
    addr.sin_port = 0;
    if (bind(fd, (struct sockaddr*)&addr, sizeof(addr)) != 0 || listen(fd, 16) != 0) {
        close(fd);
        return -1;
    }
    socklen_t alen = sizeof(addr);
    if (getsockname(fd, (struct sockaddr*)&addr, &alen) != 0) {
        close(fd);
        return -1;
    }
    *out_port = (int)ntohs(addr.sin_port);
    return fd;
}

static int test_http_plain_loopback(void) {
    /* 18 headers (>16 initial HttpHeaderPair capacity) to exercise header array growth */
    static const char kManyHdrsResp[] =
        "HTTP/1.1 200 OK\r\n"
        "X-H01: v1\r\nX-H02: v2\r\nX-H03: v3\r\nX-H04: v4\r\n"
        "X-H05: v5\r\nX-H06: v6\r\nX-H07: v7\r\nX-H08: v8\r\n"
        "X-H09: v9\r\nX-H10: v10\r\nX-H11: v11\r\nX-H12: v12\r\n"
        "X-H13: v13\r\nX-H14: v14\r\nX-H15: v15\r\nX-H16: v16\r\n"
        "X-H17:  v17 \r\nX-H18: v18\r\n"
        "Content-Length: 5\r\n\r\nhello";
    static const char kChunkedResp[] =
        "HTTP/1.1 100 Continue\r\n\r\n"
        "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n"
        "5;ext=1\r\nhello\r\n6\r\n world\r\n0\r\nX-Trailer: ok\r\n\r\n";
    static const char kBinaryResp[] =
        "HTTP/1.1 200 OK\r\nContent-Length: 4\r\n\r\n\x00\xFF\x41\x80";
    static const char kHeadResp[] =
        "HTTP/1.1 200 OK\r\nContent-Length: 99\r\n\r\n";
    static const char kNoContentResp[] =
        "HTTP/1.1 204 No Content\r\nX-Empty: 1\r\n\r\n";
    static const char kNotModResp[] =
        "HTTP/1.1 304 Not Modified\r\n\r\n";
    static const char kEofBodyResp[] =
        "HTTP/1.1 200 OK\r\nX-Eof: 1\r\n\r\neof-body";
    /* Malformed responses exercising parse_http_status_line, headers, and chunk decoder rejections */
    static const char kBadStatus[] = "BAD/1.1 200 OK\r\nContent-Length: 0\r\n\r\n";
    static const char kBadTooMany100[] =
        "HTTP/1.1 100 Continue\r\n\r\nHTTP/1.1 100 Continue\r\n\r\n"
        "HTTP/1.1 100 Continue\r\n\r\nHTTP/1.1 100 Continue\r\n\r\n"
        "HTTP/1.1 100 Continue\r\n\r\nHTTP/1.1 100 Continue\r\n\r\n"
        "HTTP/1.1 100 Continue\r\n\r\nHTTP/1.1 100 Continue\r\n\r\n"
        "HTTP/1.1 100 Continue\r\n\r\n";
    static const char kBadBareLf[] = "HTTP/1.1 200 OK\r\nX-A: 1\nContent-Length: 0\r\n\r\n";
    static const char kBadObsFold[] = "HTTP/1.1 200 OK\r\n folded: 1\r\nContent-Length: 0\r\n\r\n";
    static const char kBadConflictCl[] =
        "HTTP/1.1 200 OK\r\nContent-Length: 1\r\nContent-Length: 2\r\n\r\na";
    static const char kBadClAndTe[] =
        "HTTP/1.1 200 OK\r\nContent-Length: 1\r\nTransfer-Encoding: chunked\r\n\r\n0\r\n\r\n";
    static const char kBadTeGzip[] =
        "HTTP/1.1 200 OK\r\nTransfer-Encoding: gzip\r\n\r\n";
    static const char kBadChunkHex[] =
        "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\nZZ\r\n";
    static const char kBadChunkTrailer[] =
        "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n0\r\nContent-Length: 1\r\n\r\n";
    static const char kBadChunkGarbage[] =
        "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n1\r\na\r\n0\r\n\r\nEXTRA";
    static const char kBadTruncCl[] =
        "HTTP/1.1 200 OK\r\nContent-Length: 10\r\n\r\nabc";
    static const char kBadUtf8Text[] =
        "HTTP/1.1 200 OK\r\nContent-Length: 2\r\n\r\n\xFF\xFE";

    HttpScriptResp items[] = {
        {kManyHdrsResp, sizeof(kManyHdrsResp) - 1u, 0},
        {kChunkedResp, sizeof(kChunkedResp) - 1u, 0},
        {kBinaryResp, sizeof(kBinaryResp) - 1u, 0},
        {kHeadResp, sizeof(kHeadResp) - 1u, 0},
        {kNoContentResp, sizeof(kNoContentResp) - 1u, 0},
        {kNotModResp, sizeof(kNotModResp) - 1u, 0},
        {kEofBodyResp, sizeof(kEofBodyResp) - 1u, 0},
        {kBadStatus, sizeof(kBadStatus) - 1u, 0},
        {kBadTooMany100, sizeof(kBadTooMany100) - 1u, 0},
        {kBadBareLf, sizeof(kBadBareLf) - 1u, 0},
        {kBadObsFold, sizeof(kBadObsFold) - 1u, 0},
        {kBadConflictCl, sizeof(kBadConflictCl) - 1u, 0},
        {kBadClAndTe, sizeof(kBadClAndTe) - 1u, 0},
        {kBadTeGzip, sizeof(kBadTeGzip) - 1u, 0},
        {kBadChunkHex, sizeof(kBadChunkHex) - 1u, 0},
        {kBadChunkTrailer, sizeof(kBadChunkTrailer) - 1u, 0},
        {kBadChunkGarbage, sizeof(kBadChunkGarbage) - 1u, 0},
        {kBadTruncCl, sizeof(kBadTruncCl) - 1u, 0},
        {kBadUtf8Text, sizeof(kBadUtf8Text) - 1u, 0},
        {kNoContentResp, sizeof(kNoContentResp) - 1u, 150}, /* timeout test */
    };

    int port = 0;
    int lfd = net_cov_make_loopback_listener(&port);
    CHECK(lfd >= 0 && port > 0);
    HttpScriptServer srv = {lfd, items, sizeof(items) / sizeof(items[0])};
    pthread_t th;
    CHECK(pthread_create(&th, NULL, http_script_server_main, &srv) == 0);

    /* 1. 200 OK with 18 headers + extra request headers */
    int32_t r0 = salus_rt_http_request_ex(
        "POST", "127.0.0.1", port, "/many", "text/plain",
        "X-Custom:  abc \r\nX-Two: 2", "body", 0, 3000);
    CHECK(r0 > 0);
    CHECK(salus_rt_http_response_status(r0) == 200);
    CHECK(strcmp(salus_rt_http_response_body(r0), "hello") == 0);
    CHECK(salus_rt_http_response_body_len(r0) == 5);
    CHECK(strcmp(salus_rt_http_response_body_hex(r0), "68656c6c6f") == 0);
    CHECK(strcmp(salus_rt_http_response_header(r0, "x-h17"), "v17") == 0);
    CHECK(strcmp(salus_rt_http_response_header(r0, "X-Missing"), "") == 0);
    CHECK(strcmp(salus_rt_http_response_header(r0, ""), "") == 0);
    CHECK(strstr(salus_rt_http_response_headers(r0), "X-H18: v18") != NULL);
    CHECK(salus_rt_http_response_active_count() >= 1);
    CHECK(salus_rt_http_response_close(r0) == SALUS_NET_OK);
    CHECK(salus_rt_http_response_close(r0) == SALUS_NET_ERR_NOT_FOUND);
    CHECK(salus_rt_http_response_status(r0) == SALUS_NET_ERR_NOT_FOUND);

    /* 2. 100 Continue + chunked + extensions + trailer */
    int32_t r1 = salus_rt_http_request("GET", "127.0.0.1", port, "/chunked", "", "", 3000);
    CHECK(r1 > 0);
    CHECK(salus_rt_http_response_status(r1) == 200);
    CHECK(strcmp(salus_rt_http_response_body(r1), "hello world") == 0);
    CHECK(salus_rt_http_response_close(r1) == SALUS_NET_OK);

    /* 3. Binary hex request & binary non-UTF-8 response */
    int32_t r2 = salus_rt_http_request_ex(
        "POST", "127.0.0.1", port, "/bin", "application/octet-stream", "", "00ff4180", 1, 3000);
    CHECK(r2 > 0);
    CHECK(salus_rt_http_response_body_len(r2) == 4);
    CHECK(strcmp(salus_rt_http_response_body(r2), "") == 0);
    CHECK(strcmp(salus_rt_http_response_body_hex(r2), "00ff4180") == 0);
    CHECK(salus_rt_http_response_close(r2) == SALUS_NET_OK);

    /* 4. Mixed-case HeAd, 204, 304, EOF-delimited body */
    int32_t r3 = salus_rt_http_request("HeAd", "127.0.0.1", port, "/head", "", "", 3000);
    CHECK(r3 > 0 && salus_rt_http_response_status(r3) == 200 && salus_rt_http_response_body_len(r3) == 0);
    CHECK(salus_rt_http_response_close(r3) == SALUS_NET_OK);
    int32_t r4 = salus_rt_http_request("GET", "127.0.0.1", port, "/204", "", "", 3000);
    CHECK(r4 > 0 && salus_rt_http_response_status(r4) == 204);
    CHECK(salus_rt_http_response_close(r4) == SALUS_NET_OK);
    int32_t r5 = salus_rt_http_request("GET", "127.0.0.1", port, "/304", "", "", 3000);
    CHECK(r5 > 0 && salus_rt_http_response_status(r5) == 304);
    CHECK(salus_rt_http_response_close(r5) == SALUS_NET_OK);
    int32_t r6 = salus_rt_http_request("GET", "127.0.0.1", port, "/eof", "", "", 3000);
    CHECK(r6 > 0 && strcmp(salus_rt_http_response_body(r6), "eof-body") == 0);
    CHECK(salus_rt_http_response_close(r6) == SALUS_NET_OK);

    /* 5. 12 malformed HTTP responses -> SALUS_NET_ERR_HTTP_PARSE */
    for (int k = 0; k < 12; ++k) {
        int32_t br = salus_rt_http_request("GET", "127.0.0.1", port, "/bad", "", "", 3000);
        CHECK(br < 0);
    }

    /* 6. Read timeout on stalling server */
    int32_t to = salus_rt_http_request("GET", "127.0.0.1", port, "/slow", "", "", 30);
    CHECK(to == SALUS_NET_ERR_TIMEOUT);

    CHECK(pthread_join(th, NULL) == 0);
    close(lfd);

    /* Invalid extra header guards & closed port connect error */
    CHECK(salus_rt_http_request_ex("GET", "127.0.0.1", port, "/", "", "X-A: 1\nX-B: 2", "", 0, 1000) == SALUS_NET_ERR_INVALID);
    CHECK(salus_rt_http_request_ex("GET", "127.0.0.1", port, "/", "", "X-A: 1\rX-B: 2", "", 0, 1000) == SALUS_NET_ERR_INVALID);
    CHECK(salus_rt_http_request_ex("GET", "127.0.0.1", port, "/", "", " fold: 1", "", 0, 1000) == SALUS_NET_ERR_INVALID);
    CHECK(salus_rt_http_request_ex("GET", "127.0.0.1", port, "/", "", "NoColon", "", 0, 1000) == SALUS_NET_ERR_INVALID);
    CHECK(salus_rt_http_request_ex("GET", "127.0.0.1", port, "/", "", "Bad Name: 1", "", 0, 1000) == SALUS_NET_ERR_INVALID);
    CHECK(salus_rt_http_request_ex("GET", "127.0.0.1", port, "/", "", "X-Ctl: \x01", "", 0, 1000) == SALUS_NET_ERR_INVALID);
    CHECK(salus_rt_http_request_ex("GET", "127.0.0.1", port, "/", "", "Content-Length: 0", "", 0, 1000) == SALUS_NET_ERR_INVALID);
    CHECK(salus_rt_http_request_ex("GET", "127.0.0.1", port, "/", "", "Transfer-Encoding: chunked", "", 0, 1000) == SALUS_NET_ERR_INVALID);
    CHECK(salus_rt_http_request_ex("GET", "127.0.0.1", port, "/", "", "Connection: keep-alive", "", 0, 1000) == SALUS_NET_ERR_INVALID);
    CHECK(salus_rt_http_request_ex("GET", "127.0.0.1", port, "/", "", "Content-Type: text/plain", "", 0, 1000) == SALUS_NET_ERR_INVALID);
    {
        char too_many[1024];
        size_t p = 0u;
        for (int i = 0; i < 66; ++i) {
            p += (size_t)snprintf(too_many + p, sizeof(too_many) - p, "X-H%d: 1\r\n", i);
        }
        CHECK(salus_rt_http_request_ex("GET", "127.0.0.1", port, "/", "", too_many, "", 0, 1000) == SALUS_NET_ERR_INVALID);
    }
    /* Now port is closed -> connect error */
    CHECK(salus_rt_http_request("GET", "127.0.0.1", port, "/", "", "", 1000) == SALUS_NET_ERR_CONNECT);

    /* parse_host_target + decode_hex_bytes + method/header tchar edge cases */
    CHECK(salus_rt_http_request("GET", "[::1", port, "/", "", "", 1000) == SALUS_NET_ERR_INVALID);
    CHECK(salus_rt_http_request("GET", "::1]", port, "/", "", "", 1000) == SALUS_NET_ERR_INVALID);
    CHECK(salus_rt_http_request("GET", "[]", port, "/", "", "", 1000) == SALUS_NET_ERR_INVALID);
    CHECK(salus_rt_http_request("GET", "[a[b]]", port, "/", "", "", 1000) == SALUS_NET_ERR_INVALID);
    CHECK(salus_rt_http_request("GET", "[::1%]", port, "/", "", "", 1000) == SALUS_NET_ERR_INVALID);
    CHECK(salus_rt_http_request("GET", "[notip]", port, "/", "", "", 1000) == SALUS_NET_ERR_INVALID);
    CHECK(salus_rt_http_request("GET", "a:b:c", port, "/", "", "", 1000) == SALUS_NET_ERR_INVALID);
    CHECK(salus_rt_http_request("GET", "[::1]", port, "/", "", "", 500) < 0);
    CHECK(salus_rt_http_request("GET", "[::1%lo0]", port, "/", "", "", 500) < 0);
    CHECK(salus_rt_http_request("GET", "::1", port, "/", "", "", 500) < 0);
    CHECK(salus_rt_http_request("GET", "bad host", port, "/", "", "", 500) == SALUS_NET_ERR_INVALID);
    CHECK(salus_rt_http_request("HEAX", "127.0.0.1", port, "/", "", "", 500) == SALUS_NET_ERR_CONNECT);
    CHECK(salus_rt_http_request_ex("POST", "127.0.0.1", port, "/", "text/plain", "", "abc", 1, 500) == SALUS_NET_ERR_INVALID);
    CHECK(salus_rt_http_request_ex("POST", "127.0.0.1", port, "/", "text/plain", "", "zz", 1, 500) == SALUS_NET_ERR_INVALID);
    CHECK(salus_rt_http_request_ex("POST", "127.0.0.1", port, "/", "text/plain", "", "0G", 1, 500) == SALUS_NET_ERR_INVALID);
    CHECK(salus_rt_http_request_ex(
        "POST", "127.0.0.1", port, "/", "text/plain", "X-!#$%&'*+-.^_`|~: v", "DEADBEEF", 1, 500) == SALUS_NET_ERR_CONNECT);
    return 0;
}

/* ---------------- TLS 1.3 / TLS 1.2-min / mTLS / Bounded HTTPS server ---------------- */

typedef struct {
    int32_t listener;
    int mode; /* 0 = raw TLS stream suite, 1 = HTTPS + bounded suite, 2 = TLS 1.2-min mTLS */
    int failed;
} TlsServerArg;

static void* tls_cov_server_main(void* raw) {
    TlsServerArg* a = (TlsServerArg*)raw;
    if (a->mode == 0) {
        /* Conn 1: raw write_str + write_bytes_hex + multibyte UTF-8 split + invalid UTF-8 + clean close */
        int32_t s = salus_rt_tls_accept(a->listener, 5000);
        if (s < 1) { a->failed = 1; return NULL; }
        const char* req = salus_rt_tls_read_str(s, 64, 3000);
        if (strcmp(req, "hello-tls") != 0) a->failed = 2;
        /* Send 2-byte UTF-8 (\xc3\xa9) + 3-byte checkmark (\xe2\x9c\x93) */
        if (salus_rt_tls_write_str(s, "ok-\xC3\xA9\xE2\x9C\x93", 3000) <= 0) a->failed = 3;
        /* Send 4-byte emoji (f0 9f 98 80) + raw bytes via hex */
        if (salus_rt_tls_write_bytes_hex(s, "F09F9880", 3000) != 4) a->failed = 4;
        /* Wait for client ack then send several invalid UTF-8 sequences and close */
        int32_t ack = salus_rt_tls_read_bytes_fetch(s, 8, 3000);
        if (ack != 2 || strcmp(salus_rt_tls_last_read_hex(s), "cafe") != 0) a->failed = 5;
        static const char* const kBadUtf8Hex[] = {
            "00", "ff", "c0af", "c220", "e080af", "eda080", "f0808080", "f4908080"
        };
        for (size_t k = 0; k < sizeof(kBadUtf8Hex) / sizeof(kBadUtf8Hex[0]); ++k) {
            if (salus_rt_tls_write_bytes_hex(s, kBadUtf8Hex[k], 3000) < 1) a->failed = 6;
            int32_t step_ack = salus_rt_tls_read_bytes_fetch(s, 4, 3000);
            if (step_ack != 1) a->failed = 60 + (int)k;
        }
        /* Send truncated 3-byte UTF-8 prefix then stall 80ms (triggering client read timeout with carry) then close (EOF with carry -> UTF8 error) */
        if (salus_rt_tls_write_bytes_hex(s, "e29c", 3000) != 2) a->failed = 69;
        {
            struct timespec ts = {0, 80000000L};
            (void)nanosleep(&ts, NULL);
        }
        (void)salus_rt_tls_close(s);

        /* Conn 2: localhost SNI + clean EOF */
        int32_t s2 = salus_rt_tls_accept(a->listener, 5000);
        if (s2 < 1) { a->failed = 7; return NULL; }
        (void)salus_rt_tls_read_str(s2, 32, 3000);
        (void)salus_rt_tls_write_str(s2, "sni-ok", 3000);
        (void)salus_rt_tls_close(s2);
        return NULL;
    }

    if (a->mode == 1) {
        /* 30 scripted HTTPS + bounded-secret connections */
        static const int32_t kReasonCodes[] = {
            202, 301, 302, 304, 400, 401, 403, 405, 409, 413, 422, 429, 502, 503, 504, 418
        };
        for (int step = 0; step < 30; ++step) {
            int32_t s = salus_rt_tls_accept(a->listener, 5000);
            if (s < 1) {
                /* Step 0 is expected untrusted-CA rejection by client; continue to next step. */
                if (step == 0) continue;
                a->failed = 100 + step;
                return NULL;
            }
            if (step == 0) {
                (void)salus_rt_tls_close(s);
                continue;
            }
            (void)salus_rt_tls_read_str(s, 4096, 3000);
            if (step == 1) {
                (void)salus_rt_http_send_response(s, 201, "application/json", "{\"ok\":1}", 3000);
            } else if (step == 2) {
                (void)salus_rt_http_send_response_ex(
                    s, 200, "application/octet-stream", "X-Bin: yes", "deadbeef", 1, 3000);
            } else if (step == 3) {
                (void)salus_rt_http_send_response(s, 204, "", "", 3000);
            } else if (step == 4) {
                (void)salus_rt_http_send_response_ex(
                    s, 200, "application/json", "X-Auth: ok", "{\"b\":1}", 0, 3000);
            } else if (step == 5) {
                /* Split across multiple TLS writes to exercise streaming loop in read_bounded_https_response */
                const char* p1 = "HTTP/1.1 100 Continue\r\n\r\nHTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n4;x=1\r\nab";
                const char* p2 = "cd\r\n3\r\nefg\r\n0\r\nX-End: 1\r\n\r\n";
                (void)salus_rt_tls_write_str(s, p1, 3000);
                struct timespec ts = {0, 10000000L};
                (void)nanosleep(&ts, NULL);
                (void)salus_rt_tls_write_str(s, p2, 3000);
            } else if (step == 6) {
                const char* r = "HTTP/1.1 200 OK\r\nX-Mode: eof\r\n\r\neof-sec";
                (void)salus_rt_tls_write_str(s, r, 3000);
            } else if (step == 7) {
                (void)salus_rt_http_send_response(s, 404, "text/plain", "", 3000);
            } else if (step == 8) {
                const char* r =
                    "HTTP/1.1 200 OK\r\nX-Big: 0123456789abcdef0123456789abcdef0123456789abcdef\r\n"
                    "Content-Length: 2\r\n\r\nok";
                (void)salus_rt_tls_write_str(s, r, 3000);
            } else if (step == 9) {
                (void)salus_rt_http_send_response(s, 200, "text/plain", "0123456789abcdef", 3000);
            } else if (step == 10) {
                const char* r =
                    "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n"
                    "10\r\n0123456789abcdef\r\n0\r\n\r\n";
                (void)salus_rt_tls_write_str(s, r, 3000);
            } else if (step == 11) {
                const char* r = "HTTP/1.1 200 OK\r\n\r\n0123456789abcdef";
                (void)salus_rt_tls_write_str(s, r, 3000);
            } else if (step == 12) {
                /* bounded bad status line */
                (void)salus_rt_tls_write_str(s, "BAD 200 OK\r\nContent-Length: 0\r\n\r\n", 3000);
            } else if (step == 13) {
                /* bounded >7 100-Continue interim responses */
                const char* r =
                    "HTTP/1.1 100 Continue\r\n\r\nHTTP/1.1 100 Continue\r\n\r\n"
                    "HTTP/1.1 100 Continue\r\n\r\nHTTP/1.1 100 Continue\r\n\r\n"
                    "HTTP/1.1 100 Continue\r\n\r\nHTTP/1.1 100 Continue\r\n\r\n"
                    "HTTP/1.1 100 Continue\r\n\r\nHTTP/1.1 100 Continue\r\n\r\n"
                    "HTTP/1.1 200 OK\r\nContent-Length: 0\r\n\r\n";
                (void)salus_rt_tls_write_str(s, r, 3000);
            } else if (step == 14) {
                /* bounded conflicting TE + CL */
                (void)salus_rt_tls_write_str(
                    s, "HTTP/1.1 200 OK\r\nContent-Length: 2\r\nTransfer-Encoding: chunked\r\n\r\n0\r\n\r\n", 3000);
            } else if (step == 15) {
                /* bounded bad chunk hex size */
                (void)salus_rt_tls_write_str(
                    s, "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\nZZ\r\nab\r\n0\r\n\r\n", 3000);
            } else if (step == 16) {
                /* bounded bad chunk data CRLF */
                (void)salus_rt_tls_write_str(
                    s, "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n2\r\nabXX0\r\n\r\n", 3000);
            } else if (step == 17) {
                /* bounded bad chunk extension (non-semicolon) */
                (void)salus_rt_tls_write_str(
                    s, "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n2 bad\r\nab\r\n0\r\n\r\n", 3000);
            } else if (step == 18) {
                /* bounded forbidden Content-Length trailer */
                (void)salus_rt_tls_write_str(
                    s, "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n0\r\nContent-Length: 1\r\n\r\n", 3000);
            } else if (step == 19) {
                /* bounded invalid trailer syntax (no colon) */
                (void)salus_rt_tls_write_str(
                    s, "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n0\r\nNoColon\r\n\r\n", 3000);
            } else if (step == 20) {
                /* bounded truncated Content-Length */
                (void)salus_rt_tls_write_str(s, "HTTP/1.1 200 OK\r\nContent-Length: 10\r\n\r\nhi", 3000);
            } else if (step == 21) {
                /* bounded extra body bytes beyond Content-Length */
                (void)salus_rt_tls_write_str(s, "HTTP/1.1 200 OK\r\nContent-Length: 2\r\n\r\nhiEXTRA", 3000);
            } else if (step == 22) {
                /* bounded invalid UTF-8 body with allow_binary=0 */
                (void)salus_rt_tls_write_str(s, "HTTP/1.1 200 OK\r\nContent-Length: 2\r\n\r\n", 3000);
                (void)salus_rt_tls_write_bytes_hex(s, "ffff", 3000);
            } else if (step == 23) {
                /* bounded valid binary body with allow_binary=1 + multi-read CL body */
                (void)salus_rt_tls_write_str(s, "HTTP/1.1 200 OK\r\nContent-Length: 4\r\n\r\n", 3000);
                struct timespec ts = {0, 10000000L};
                (void)nanosleep(&ts, NULL);
                (void)salus_rt_tls_write_bytes_hex(s, "00ff4180", 3000);
            } else if (step == 24) {
                /* bounded bare LF in header */
                (void)salus_rt_tls_write_str(s, "HTTP/1.1 200 OK\nContent-Length: 0\r\n\r\n", 3000);
            } else if (step == 25) {
                /* bounded chunked bare LF + chunk ext ctl */
                (void)salus_rt_tls_write_str(
                    s, "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n2;\x01\r\nab\r\n0\r\n\r\n", 3000);
            } else if (step == 26) {
                /* bounded chunked trailer too large */
                (void)salus_rt_tls_write_str(
                    s, "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n0\r\nX-Tr: 0123456789abcdef0123456789abcdef0123456789abcdef\r\n\r\n", 3000);
            } else if (step == 27) {
                /* standard https_request early parse error */
                (void)salus_rt_tls_write_str(s, "BAD/1.1 200 OK\r\nContent-Length: 0\r\n\r\n", 3000);
            } else if (step == 28) {
                /* standard https_request timeout */
                struct timespec ts = {0, 100000000L};
                (void)nanosleep(&ts, NULL);
            } else if (step == 29) {
                /* Cycle remaining HTTP status codes through send_response */
                for (size_t k = 0; k < sizeof(kReasonCodes) / sizeof(kReasonCodes[0]); ++k) {
                    (void)salus_rt_http_send_response(s, kReasonCodes[k], "text/plain", "r", 3000);
                }
            }
            (void)salus_rt_tls_close(s);
        }
        return NULL;
    }

    /* mode == 2: TLS 1.2-min + mTLS */
    int32_t s = salus_rt_tls_accept(a->listener, 5000);
    if (s < 1) { a->failed = 200; return NULL; }
    (void)salus_rt_tls_read_str(s, 4096, 3000);
    (void)salus_rt_http_send_response(s, 500, "text/plain", "mtls12", 3000);
    (void)salus_rt_tls_close(s);
    return NULL;
}

static int test_tls_http_live(const char* dir) {
    CHECK(test_http_plain_loopback() == 0);

    NetCovPki pki;
    CHECK(net_cov_gen_pki(dir, &pki) == 0);

    /* Negative TLS config & SSLKEYLOGFILE fail-closed checks */
    CHECK(salus_rt_tls_listen("", 0, pki.srv_cert, pki.srv_key, "", SALUS_TLS_PROFILE_TLS13) == SALUS_NET_ERR_INVALID);
    CHECK(salus_rt_tls_listen("[bad", 0, pki.srv_cert, pki.srv_key, "", SALUS_TLS_PROFILE_TLS13) == SALUS_NET_ERR_INVALID);
    CHECK(salus_rt_tls_listen("127.0.0.1", -1, pki.srv_cert, pki.srv_key, "", SALUS_TLS_PROFILE_TLS13) == SALUS_NET_ERR_INVALID);
    CHECK(salus_rt_tls_listen("127.0.0.1", 0, "/no/cert.pem", pki.srv_key, "", SALUS_TLS_PROFILE_TLS13) == SALUS_NET_ERR_TLS_HANDSHAKE);
    CHECK(salus_rt_tls_listen("127.0.0.1", 0, pki.srv_cert, pki.cli_key, "", SALUS_TLS_PROFILE_TLS13) == SALUS_NET_ERR_TLS_HANDSHAKE);
    CHECK(salus_rt_tls_listen("127.0.0.1", 0, pki.srv_cert, pki.srv_key, "/no/ca.pem", SALUS_TLS_PROFILE_TLS13) == SALUS_NET_ERR_TLS_VERIFY);
    CHECK(salus_rt_tls_listen("127.0.0.1", 0, pki.srv_cert, pki.srv_key, "", 99) == SALUS_NET_ERR_INVALID);
    CHECK(salus_rt_tls_listen("nonexistent.invalid", 0, pki.srv_cert, pki.srv_key, "", SALUS_TLS_PROFILE_TLS13) == SALUS_NET_ERR_CONNECT);
    CHECK(salus_rt_tls_connect("127.0.0.1", 443, pki.ca_pem, pki.cli_cert, "", SALUS_TLS_PROFILE_TLS13, 1000) == SALUS_NET_ERR_INVALID);
    CHECK(salus_rt_tls_connect("127.0.0.1", 443, pki.ca_pem, "", "", SALUS_TLS_PROFILE_TLS13, 0) == SALUS_NET_ERR_INVALID);
    CHECK(salus_rt_tls_connect("[bad", 443, pki.ca_pem, "", "", SALUS_TLS_PROFILE_TLS13, 1000) == SALUS_NET_ERR_INVALID);
    CHECK(salus_rt_tls_connect("127.0.0.1", 443, "/no/ca.pem", "", "", SALUS_TLS_PROFILE_TLS13, 1000) == SALUS_NET_ERR_TLS_VERIFY);
    CHECK(salus_rt_tls_connect("127.0.0.1", 443, pki.ca_pem, "/no/c.pem", "/no/k.pem", SALUS_TLS_PROFILE_TLS13, 1000) == SALUS_NET_ERR_TLS_HANDSHAKE);
    CHECK(salus_rt_tls_connect("127.0.0.1", 443, pki.ca_pem, "", "", 99, 1000) == SALUS_NET_ERR_INVALID);
    CHECK(salus_rt_tls_connect("127.0.0.1", 1, ":system:", "", "", SALUS_TLS_PROFILE_TLS13, 500) < 0);
    CHECK(salus_rt_tls_listener_port(99999) == SALUS_NET_ERR_NOT_FOUND);
    CHECK(salus_rt_tls_listener_port(0) == SALUS_NET_ERR_NOT_FOUND);
    CHECK(salus_rt_tls_accept(99999, 100) == SALUS_NET_ERR_NOT_FOUND);
    CHECK(salus_rt_tls_accept(99999, 0) == SALUS_NET_ERR_INVALID);
    CHECK(salus_rt_tls_write_str(99999, "a", 100) == SALUS_NET_ERR_NOT_FOUND);
    CHECK(salus_rt_tls_write_str(99999, NULL, 100) == SALUS_NET_ERR_INVALID);
    CHECK(salus_rt_tls_write_bytes_hex(99999, "zz", 100) == SALUS_NET_ERR_INVALID);
    CHECK(salus_rt_tls_write_bytes_hex(99999, "ab", 0) == SALUS_NET_ERR_INVALID);
    CHECK(salus_rt_tls_write_bytes_hex(99999, "ab", 100) == SALUS_NET_ERR_NOT_FOUND);
    CHECK(salus_rt_tls_read_str_fetch(99999, 0, 100) == SALUS_NET_ERR_INVALID);
    CHECK(salus_rt_tls_read_str_fetch(99999, 16, 0) == SALUS_NET_ERR_INVALID);
    CHECK(salus_rt_tls_read_str_fetch(99999, 16, 100) == SALUS_NET_ERR_NOT_FOUND);
    CHECK(salus_rt_tls_read_bytes_fetch(99999, 0, 100) == SALUS_NET_ERR_INVALID);
    CHECK(salus_rt_tls_read_bytes_fetch(99999, 16, 0) == SALUS_NET_ERR_INVALID);
    CHECK(salus_rt_tls_read_bytes_fetch(99999, 16, 100) == SALUS_NET_ERR_NOT_FOUND);
    CHECK(strcmp(salus_rt_tls_last_read_str(99999), "") == 0);
    CHECK(strcmp(salus_rt_tls_last_read_hex(99999), "") == 0);
    CHECK(strcmp(salus_rt_tls_protocol_version(99999), "") == 0);
    CHECK(salus_rt_http_send_response_ex(99999, 200, "text/plain", "", "ok", 0, 100) == SALUS_NET_ERR_NOT_FOUND);
    CHECK(salus_rt_http_send_response_ex(99999, 99, "text/plain", "", "ok", 0, 100) == SALUS_NET_ERR_INVALID);
    CHECK(salus_rt_http_send_response_ex(99999, 200, "text/plain", "Bad\x01: 1", "ok", 0, 100) == SALUS_NET_ERR_INVALID);
    CHECK(salus_rt_http_send_response_ex(99999, 200, "text/plain", "", "zz", 1, 100) == SALUS_NET_ERR_INVALID);
    CHECK(salus_rt_http_send_response_ex(99999, 200, "text/plain", "", "ok", 0, 0) == SALUS_NET_ERR_INVALID);

    CHECK(setenv("SSLKEYLOGFILE", "/tmp/salus_forbidden_keylog", 1) == 0);
    int32_t kl_rc = salus_rt_tls_listen("127.0.0.1", 0, pki.srv_cert, pki.srv_key, "", SALUS_TLS_PROFILE_TLS13);
    CHECK(unsetenv("SSLKEYLOGFILE") == 0);
    CHECK(kl_rc == SALUS_NET_ERR_TLS_HANDSHAKE);

    /* Best-effort IPv6 loopback bind/port coverage */
    {
        int32_t lh6 = salus_rt_tls_listen("[::1]", 0, pki.srv_cert, pki.srv_key, "", SALUS_TLS_PROFILE_TLS13);
        if (lh6 > 0) {
            CHECK(salus_rt_tls_listener_port(lh6) > 0);
            CHECK(salus_rt_tls_close(lh6) == SALUS_NET_OK);
        }
    }

    /* Part A: Raw TLS 1.3 stream I/O, UTF-8 carry buffering, binary hex, SNI, timeout, and EOF */
    {
        int32_t lh = salus_rt_tls_listen("127.0.0.1", 0, pki.srv_cert, pki.srv_key, "", SALUS_TLS_PROFILE_TLS13);
        CHECK(lh > 0);
        int32_t port = salus_rt_tls_listener_port(lh);
        CHECK(port > 0);
        /* Accept timeout before any client connects */
        CHECK(salus_rt_tls_accept(lh, 20) == SALUS_NET_ERR_TIMEOUT);

        TlsServerArg arg = {lh, 0, 0};
        pthread_t th;
        CHECK(pthread_create(&th, NULL, tls_cov_server_main, &arg) == 0);

        int32_t c = salus_rt_tls_connect("127.0.0.1", port, pki.ca_pem, "", "", SALUS_TLS_PROFILE_TLS13, 5000);
        CHECK(c > 0);
        CHECK(strcmp(salus_rt_tls_protocol_version(c), "TLSv1.3") == 0);
        CHECK(salus_rt_tls_write_str(c, "hello-tls", 3000) == 9);
        /* Read "ok-\xC3\xA9\xE2\x9C\x93" with max_bytes=6 -> returns "ok-\xC3\xA9" (5 bytes) and carries 0xE2 in utf8_carry */
        int32_t n1 = salus_rt_tls_read_str_fetch(c, 6, 3000);
        CHECK(n1 == 5 && strcmp(salus_rt_tls_last_read_str(c), "ok-\xC3\xA9") == 0);
        /* max_bytes=1 while carry_len==1 -> INVALID preserving carry */
        CHECK(salus_rt_tls_read_str_fetch(c, 1, 3000) == SALUS_NET_ERR_INVALID);
        /* Read rest of checkmark + partial emoji */
        int32_t n2 = salus_rt_tls_read_str_fetch(c, 5, 3000);
        CHECK(n2 == 3 && strcmp(salus_rt_tls_last_read_str(c), "\xE2\x9C\x93") == 0);
        /* Drain carried emoji prefix + remaining bytes via read_bytes_fetch */
        int32_t b1 = salus_rt_tls_read_bytes_fetch(c, 2, 3000);
        CHECK(b1 > 0 && strlen(salus_rt_tls_last_read_hex(c)) == (size_t)b1 * 2u);
        int32_t rem = 4 - b1;
        while (rem > 0) {
            int32_t bn = salus_rt_tls_read_bytes_fetch(c, rem, 3000);
            CHECK(bn > 0);
            rem -= bn;
        }
        /* Send ack hex -> server sends 8 invalid UTF-8 sequences -> each returns SALUS_NET_ERR_UTF8 */
        CHECK(salus_rt_tls_write_bytes_hex(c, "cafe", 3000) == 2);
        for (int k = 0; k < 8; ++k) {
            CHECK(salus_rt_tls_read_str_fetch(c, 16, 3000) == SALUS_NET_ERR_UTF8);
            CHECK(salus_rt_tls_write_bytes_hex(c, "01", 3000) == 1);
        }
        /* Server sends truncated 2-byte prefix of 3-byte UTF-8 and stalls 80ms -> read timeout preserving carry, then clean EOF -> UTF8 error, then 0 */
        CHECK(salus_rt_tls_read_str_fetch(c, 16, 20) == SALUS_NET_ERR_TIMEOUT);
        CHECK(salus_rt_tls_read_str_fetch(c, 16, 3000) == SALUS_NET_ERR_UTF8);
        CHECK(salus_rt_tls_read_str_fetch(c, 16, 3000) == 0);
        CHECK(salus_rt_tls_close(c) == SALUS_NET_OK);

        /* Conn 2: DNS hostname "localhost" exercises TLS SNI, host verify, and CL-09 idle timeout */
        CHECK(salus_rt_tls_set_idle_timeout(lh, 50) == SALUS_NET_ERR_NOT_FOUND);
        CHECK(salus_rt_tls_set_idle_timeout(lh, 0) == SALUS_NET_ERR_INVALID);
        CHECK(salus_rt_tls_set_idle_timeout(lh, SALUS_NET_MAX_TIMEOUT_MS + 1) == SALUS_NET_ERR_INVALID);
        int32_t c2 = salus_rt_tls_connect("localhost", port, pki.ca_pem, "", "", SALUS_TLS_PROFILE_TLS13, 5000);
        CHECK(c2 > 0);
        CHECK(salus_rt_tls_set_idle_timeout(c2, 5000) == SALUS_NET_OK);
        CHECK(salus_rt_tls_write_str(c2, "hi", 3000) == 2);
        CHECK(strcmp(salus_rt_tls_read_str(c2, 32, 3000), "sni-ok") == 0);
        CHECK(salus_rt_tls_set_idle_timeout(c2, 30) == SALUS_NET_OK);
        {
            struct timespec idle_ts = {0, 45000000L};
            nanosleep(&idle_ts, NULL);
        }
        CHECK(salus_rt_tls_read_bytes_fetch(c2, 16, 3000) == SALUS_NET_ERR_TIMEOUT);
        CHECK(salus_rt_tls_write_str(c2, "late", 3000) == SALUS_NET_ERR_TIMEOUT);
        CHECK(salus_rt_tls_read_str_fetch(c2, 16, 3000) == SALUS_NET_ERR_TIMEOUT);
        CHECK(salus_rt_tls_close(c2) == SALUS_NET_OK);

        CHECK(pthread_join(th, NULL) == 0);
        CHECK(arg.failed == 0);
        CHECK(salus_rt_tls_close(lh) == SALUS_NET_OK);
    }

    /* Part B: HTTPS + bounded_secret suite (12 connections) */
    {
        int32_t lh = salus_rt_tls_listen("127.0.0.1", 0, pki.srv_cert, pki.srv_key, "", SALUS_TLS_PROFILE_TLS13);
        CHECK(lh > 0);
        int32_t port = salus_rt_tls_listener_port(lh);
        CHECK(port > 0);

        TlsServerArg arg = {lh, 1, 0};
        pthread_t th;
        CHECK(pthread_create(&th, NULL, tls_cov_server_main, &arg) == 0);

        /* Step 0: untrusted CA -> TLS_VERIFY (-4) */
        int32_t r0 = salus_rt_https_request(
            "GET", "127.0.0.1", port, "/untrusted", "application/json", "", pki.bad_ca_pem, "", "", 3000);
        CHECK(r0 == SALUS_NET_ERR_TLS_VERIFY || r0 == SALUS_NET_ERR_TLS_HANDSHAKE);

        /* Step 1: https_request 201 */
        int32_t r1 = salus_rt_https_request(
            "POST", "127.0.0.1", port, "/ok", "application/json", "{\"a\":1}", pki.ca_pem, "", "", 5000);
        CHECK(r1 > 0 && salus_rt_http_response_status(r1) == 201);
        CHECK(strcmp(salus_rt_http_response_body(r1), "{\"ok\":1}") == 0);
        CHECK(salus_rt_http_response_close(r1) == SALUS_NET_OK);

        /* Step 2: https_request_ex binary */
        int32_t r2 = salus_rt_https_request_ex(
            "POST", "127.0.0.1", port, "/bin", "application/octet-stream", "X-Req: 1", "0102", 1,
            pki.ca_pem, "", "", 5000);
        CHECK(r2 > 0 && strcmp(salus_rt_http_response_body_hex(r2), "deadbeef") == 0);
        CHECK(strcmp(salus_rt_http_response_header(r2, "X-Bin"), "yes") == 0);
        CHECK(salus_rt_http_response_close(r2) == SALUS_NET_OK);

        /* Step 3: 204 */
        int32_t r3 = salus_rt_https_request("GET", "127.0.0.1", port, "/204", "", "", pki.ca_pem, "", "", 5000);
        CHECK(r3 > 0 && salus_rt_http_response_status(r3) == 204);
        CHECK(salus_rt_http_response_close(r3) == SALUS_NET_OK);

        /* Step 4: bounded_secret Content-Length with bearer token */
        int32_t r4 = salus_rt_https_request_bounded_secret(
            "POST", "127.0.0.1", port, "/bcl", "application/json", "X-T: 1", "tok-secret-123",
            "{}", 0, pki.ca_pem, "", "", SALUS_TLS_PROFILE_TLS13, 4096, 4096, 5000);
        CHECK(r4 > 0 && salus_rt_http_response_status(r4) == 200);
        CHECK(strcmp(salus_rt_http_response_body(r4), "{\"b\":1}") == 0);
        CHECK(salus_rt_http_response_close(r4) == SALUS_NET_OK);

        /* Step 5: bounded_secret 100 Continue + chunked + ext + trailer */
        int32_t r5 = salus_rt_https_request_bounded_secret(
            "GET", "127.0.0.1", port, "/bchk", "", "", "tok-secret-123",
            "", 0, pki.ca_pem, "", "", SALUS_TLS_PROFILE_TLS13, 4096, 4096, 5000);
        CHECK(r5 > 0 && strcmp(salus_rt_http_response_body(r5), "abcdefg") == 0);
        CHECK(salus_rt_http_response_close(r5) == SALUS_NET_OK);

        /* Step 6: bounded_secret EOF-delimited body */
        int32_t r6 = salus_rt_https_request_bounded_secret(
            "GET", "127.0.0.1", port, "/beof", "", "", "",
            "", 0, pki.ca_pem, "", "", SALUS_TLS_PROFILE_TLS13, 4096, 4096, 5000);
        CHECK(r6 > 0 && strcmp(salus_rt_http_response_body(r6), "eof-sec") == 0);
        CHECK(salus_rt_http_response_close(r6) == SALUS_NET_OK);

        /* Step 7: bounded_secret HEAD */
        int32_t r7 = salus_rt_https_request_bounded_secret(
            "HEAD", "127.0.0.1", port, "/bhead", "", "", "",
            "", 0, pki.ca_pem, "", "", SALUS_TLS_PROFILE_TLS13, 4096, 4096, 5000);
        CHECK(r7 > 0 && salus_rt_http_response_status(r7) == 404);
        CHECK(salus_rt_http_response_close(r7) == SALUS_NET_OK);

        /* Step 8: bounded_secret header too large (-13) */
        CHECK(salus_rt_https_request_bounded_secret(
            "GET", "127.0.0.1", port, "/bhdr", "", "", "",
            "", 0, pki.ca_pem, "", "", SALUS_TLS_PROFILE_TLS13, 32, 4096, 5000) == SALUS_NET_ERR_HEADER_TOO_LARGE);

        /* Step 9: bounded_secret Content-Length body too large (-12) */
        CHECK(salus_rt_https_request_bounded_secret(
            "GET", "127.0.0.1", port, "/bcl2", "", "", "",
            "", 0, pki.ca_pem, "", "", SALUS_TLS_PROFILE_TLS13, 4096, 8, 5000) == SALUS_NET_ERR_BODY_TOO_LARGE);

        /* Step 10: bounded_secret chunked body too large (-12) */
        CHECK(salus_rt_https_request_bounded_secret(
            "GET", "127.0.0.1", port, "/bchk2", "", "", "",
            "", 0, pki.ca_pem, "", "", SALUS_TLS_PROFILE_TLS13, 4096, 8, 5000) == SALUS_NET_ERR_BODY_TOO_LARGE);

        /* Step 11: bounded_secret EOF body too large (-12) */
        CHECK(salus_rt_https_request_bounded_secret(
            "GET", "127.0.0.1", port, "/beof2", "", "", "",
            "", 0, pki.ca_pem, "", "", SALUS_TLS_PROFILE_TLS13, 4096, 8, 5000) == SALUS_NET_ERR_BODY_TOO_LARGE);

        /* Steps 12..22: bounded_secret malformed status/headers/chunked/CL/UTF-8 errors */
        for (int step = 12; step <= 22; ++step) {
            int32_t err_rc = salus_rt_https_request_bounded_secret(
                "GET", "127.0.0.1", port, "/berr", "", "", "",
                "", 0, pki.ca_pem, "", "", SALUS_TLS_PROFILE_TLS13, 4096, 4096, 5000);
            CHECK(err_rc < 0);
        }

        /* Step 23: bounded_secret binary multi-read CL body */
        int32_t r23 = salus_rt_https_request_bounded_secret(
            "GET", "127.0.0.1", port, "/bbin", "", "", "",
            "", 1, pki.ca_pem, "", "", SALUS_TLS_PROFILE_TLS13, 4096, 4096, 5000);
        CHECK(r23 > 0 && strcmp(salus_rt_http_response_body_hex(r23), "00ff4180") == 0);
        CHECK(salus_rt_http_response_close(r23) == SALUS_NET_OK);

        /* Steps 24..26: bounded bare LF, chunk ext ctl, chunk trailer > max_header_bytes */
        CHECK(salus_rt_https_request_bounded_secret(
            "GET", "127.0.0.1", port, "/b24", "", "", "",
            "", 0, pki.ca_pem, "", "", SALUS_TLS_PROFILE_TLS13, 4096, 4096, 5000) == SALUS_NET_ERR_HTTP_PARSE);
        CHECK(salus_rt_https_request_bounded_secret(
            "GET", "127.0.0.1", port, "/b25", "", "", "",
            "", 0, pki.ca_pem, "", "", SALUS_TLS_PROFILE_TLS13, 4096, 4096, 5000) == SALUS_NET_ERR_HTTP_PARSE);
        CHECK(salus_rt_https_request_bounded_secret(
            "GET", "127.0.0.1", port, "/b26", "", "", "",
            "", 0, pki.ca_pem, "", "", SALUS_TLS_PROFILE_TLS13, 48, 4096, 5000) == SALUS_NET_ERR_HEADER_TOO_LARGE);

        /* Step 27: standard https_request early parse error */
        CHECK(salus_rt_https_request("GET", "127.0.0.1", port, "/h27", "", "", pki.ca_pem, "", "", 5000) == SALUS_NET_ERR_HTTP_PARSE);

        /* Step 28: standard https_request read timeout */
        CHECK(salus_rt_https_request("GET", "127.0.0.1", port, "/h28", "", "", pki.ca_pem, "", "", 30) == SALUS_NET_ERR_TIMEOUT);

        /* Step 29: drain remaining reason-code responses over raw TLS */
        {
            int32_t rc = salus_rt_tls_connect("127.0.0.1", port, pki.ca_pem, "", "", SALUS_TLS_PROFILE_TLS13, 5000);
            CHECK(rc > 0);
            CHECK(salus_rt_tls_write_str(rc, "GET /codes HTTP/1.1\r\n\r\n", 3000) > 0);
            while (salus_rt_tls_read_str_fetch(rc, 1024, 3000) > 0) {}
            CHECK(salus_rt_tls_close(rc) == SALUS_NET_OK);
        }

        /* Invalid bounded_secret arguments */
        CHECK(salus_rt_https_request_bounded_secret(
            "GET", "127.0.0.1", port, "/", "", "Authorization: Bearer dup", "tok",
            "", 0, pki.ca_pem, "", "", SALUS_TLS_PROFILE_TLS13, 4096, 4096, 5000) == SALUS_NET_ERR_INVALID);
        CHECK(salus_rt_https_request_bounded_secret(
            "GET", "127.0.0.1", port, "/", "", "", "",
            "", 0, pki.ca_pem, "", "", SALUS_TLS_PROFILE_TLS13, 0, 4096, 5000) == SALUS_NET_ERR_INVALID);
        CHECK(salus_rt_https_request_bounded_secret(
            "GET", "127.0.0.1", port, "/", "", "", "",
            "", 0, pki.ca_pem, "", "", 99, 4096, 4096, 5000) == SALUS_NET_ERR_INVALID);

        CHECK(pthread_join(th, NULL) == 0);
        CHECK(arg.failed == 0);
        CHECK(salus_rt_tls_close(lh) == SALUS_NET_OK);
    }

    /* Part C: TLS 1.2-min + mTLS via https_request_profile */
    {
        int32_t lh = salus_rt_tls_listen(
            "127.0.0.1", 0, pki.srv_cert, pki.srv_key, pki.ca_pem, SALUS_TLS_PROFILE_TLS12_MIN);
        CHECK(lh > 0);
        int32_t port = salus_rt_tls_listener_port(lh);
        CHECK(port > 0);
        TlsServerArg arg = {lh, 2, 0};
        pthread_t th;
        CHECK(pthread_create(&th, NULL, tls_cov_server_main, &arg) == 0);

        int32_t r = salus_rt_https_request_profile(
            "GET", "127.0.0.1", port, "/mtls", "text/plain", "", "", 0,
            pki.ca_pem, pki.cli_cert, pki.cli_key, SALUS_TLS_PROFILE_TLS12_MIN, 5000);
        CHECK(r > 0 && salus_rt_http_response_status(r) == 500);
        CHECK(strcmp(salus_rt_http_response_body(r), "mtls12") == 0);
        CHECK(salus_rt_http_response_close(r) == SALUS_NET_OK);

        CHECK(pthread_join(th, NULL) == 0);
        CHECK(arg.failed == 0);
        CHECK(salus_rt_tls_close(lh) == SALUS_NET_OK);
    }
    return 0;
}
