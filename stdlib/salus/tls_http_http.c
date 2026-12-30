#include "tls_http_internal.h"

static int is_tchar_byte(unsigned char c) {
    if ((c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z')) return 1;
    switch (c) {
        case '!': case '#': case '$': case '%': case '&': case '\'': case '*':
        case '+': case '-': case '.': case '^': case '_': case '`': case '|': case '~':
            return 1;
        default:
            return 0;
    }
}

static int ci_ascii_eq(const char* a, size_t alen, const char* b_lower) {
    size_t blen = strlen(b_lower);
    if (alen != blen) return 0;
    for (size_t i = 0; i < alen; ++i) {
        unsigned char c = (unsigned char)a[i];
        if (c >= 'A' && c <= 'Z') c = (unsigned char)(c - 'A' + 'a');
        if (c != (unsigned char)b_lower[i]) return 0;
    }
    return 1;
}

static int parse_http_status_line(const char* cur, size_t line_len, int* out_status) {
    if (line_len < 12) return -1;
    if (memcmp(cur, "HTTP/1.", 7) != 0) return -1;
    if (cur[7] != '0' && cur[7] != '1') return -1;
    if (cur[8] != ' ') return -1;
    if (cur[9] < '1' || cur[9] > '5' || cur[10] < '0' || cur[10] > '9' ||
        cur[11] < '0' || cur[11] > '9') {
        return -1;
    }
    if (line_len > 12 && cur[12] != ' ') return -1;
    for (size_t i = 0; i < line_len; ++i) {
        unsigned char c = (unsigned char)cur[i];
        if (c < 0x20u || c == 0x7Fu) return -1;
    }
    *out_status = (cur[9] - '0') * 100 + (cur[10] - '0') * 10 + (cur[11] - '0');
    return 0;
}

static int is_forbidden_override_header(const char* name, size_t nlen, int forbid_ct, int forbid_auth) {
    return ci_ascii_eq(name, nlen, "host") ||
           ci_ascii_eq(name, nlen, "content-length") ||
           ci_ascii_eq(name, nlen, "transfer-encoding") ||
           ci_ascii_eq(name, nlen, "connection") ||
           (forbid_ct && ci_ascii_eq(name, nlen, "content-type")) ||
           (forbid_auth && ci_ascii_eq(name, nlen, "authorization"));
}

static int parse_extra_headers_canonical_ex(
    const char* extra_headers_crlf,
    int forbid_ct,
    int forbid_auth,
    char** out_crlf,
    size_t* out_len) {
    if (!out_crlf || !out_len) return -1;
    *out_crlf = NULL;
    *out_len = 0u;
    if (!extra_headers_crlf || extra_headers_crlf[0] == '\0') {
        char* empty = (char*)malloc(1u);
        if (!empty) return SALUS_NET_ERR_IO;
        empty[0] = '\0';
        *out_crlf = empty;
        return SALUS_NET_OK;
    }
    size_t len = strlen(extra_headers_crlf);
    if (len > (size_t)SALUS_NET_MAX_EXTRA_HEADER_BYTES) return SALUS_NET_ERR_INVALID;
    size_t cap = len + 128u;
    char* buf = (char*)malloc(cap);
    if (!buf) return SALUS_NET_ERR_IO;
    size_t out_pos = 0u;
    size_t count = 0u;
    size_t pos = 0u;
    while (pos < len) {
        size_t line_end = pos;
        int saw_crlf = 0;
        while (line_end < len) {
            char c = extra_headers_crlf[line_end];
            if (c == '\r') {
                if (line_end + 1u < len && extra_headers_crlf[line_end + 1u] == '\n') {
                    saw_crlf = 1;
                    break;
                }
                free(buf);
                return SALUS_NET_ERR_INVALID;
            }
            if (c == '\n') {
                free(buf);
                return SALUS_NET_ERR_INVALID;
            }
            ++line_end;
        }
        size_t llen = line_end - pos;
        const char* line = extra_headers_crlf + pos;
        if (llen == 0u || line[0] == ' ' || line[0] == '\t') {
            free(buf);
            return SALUS_NET_ERR_INVALID;
        }
        const char* colon = (const char*)memchr(line, ':', llen);
        if (!colon || colon == line) {
            free(buf);
            return SALUS_NET_ERR_INVALID;
        }
        size_t nlen = (size_t)(colon - line);
        for (size_t i = 0u; i < nlen; ++i) {
            if (!is_tchar_byte((unsigned char)line[i])) {
                free(buf);
                return SALUS_NET_ERR_INVALID;
            }
        }
        if (is_forbidden_override_header(line, nlen, forbid_ct, forbid_auth)) {
            free(buf);
            return SALUS_NET_ERR_INVALID;
        }
        const char* v = colon + 1;
        const char* le = line + llen;
        for (const char* vc = v; vc < le; ++vc) {
            unsigned char uc = (unsigned char)*vc;
            if (uc != '\t' && (uc < 0x20u || uc == 0x7Fu)) {
                free(buf);
                return SALUS_NET_ERR_INVALID;
            }
        }
        while (v < le && (*v == ' ' || *v == '\t')) ++v;
        const char* ve = le;
        while (ve > v && (ve[-1] == ' ' || ve[-1] == '\t')) --ve;
        size_t vlen = (size_t)(ve - v);
        if (count >= (size_t)SALUS_NET_MAX_EXTRA_HEADERS) {
            free(buf);
            return SALUS_NET_ERR_INVALID;
        }
        count++;
        size_t add = nlen + 2u + vlen + 2u;
        if (out_pos + add + 1u > cap) {
            size_t ncap = cap * 2u;
            while (ncap < out_pos + add + 1u) ncap *= 2u;
            char* grown = (char*)realloc(buf, ncap);
            if (!grown) {
                free(buf);
                return SALUS_NET_ERR_IO;
            }
            buf = grown;
            cap = ncap;
        }
        memcpy(buf + out_pos, line, nlen);
        out_pos += nlen;
        buf[out_pos++] = ':';
        buf[out_pos++] = ' ';
        if (vlen > 0u) memcpy(buf + out_pos, v, vlen);
        out_pos += vlen;
        buf[out_pos++] = '\r';
        buf[out_pos++] = '\n';
        pos = saw_crlf ? (line_end + 2u) : len;
    }
    buf[out_pos] = '\0';
    *out_crlf = buf;
    *out_len = out_pos;
    return SALUS_NET_OK;
}

static int validate_and_parse_response_headers_bounded(
    const char* headers,
    size_t hdr_len,
    size_t max_body_bytes,
    int* out_body_too_large,
    int* has_cl,
    size_t* out_cl,
    int* is_chunked,
    HttpHeaderPair** out_hdrs,
    size_t* out_hdr_count,
    char** out_hdrs_crlf) {
    if (out_body_too_large) *out_body_too_large = 0;
    *has_cl = 0;
    *out_cl = 0;
    *is_chunked = 0;
    if (out_hdrs) *out_hdrs = NULL;
    if (out_hdr_count) *out_hdr_count = 0u;
    if (out_hdrs_crlf) *out_hdrs_crlf = NULL;
    if (hdr_len > 0u && memchr(headers, '\0', hdr_len) != NULL) return -1;

    HttpHeaderPair* pairs = NULL;
    size_t pairs_len = 0u;
    size_t pairs_cap = 0u;
    char* crlf_buf = NULL;
    size_t crlf_len = 0u;
    size_t crlf_cap = 0u;
    const int collect = (out_hdrs && out_hdr_count && out_hdrs_crlf);

    int seen_te = 0;
    const char* p = headers;
    const char* end = headers + hdr_len;
    int line_idx = 0;
    while (p <= end) {
        const char* crlf = NULL;
        for (const char* q = p; q < end; ++q) {
            if (*q == '\r') {
                if (q + 1 < end && q[1] == '\n') {
                    crlf = q;
                    break;
                }
                free_header_pairs(pairs, pairs_len);
                free(crlf_buf);
                return -1; /* bare CR forbidden */
            }
            if (*q == '\n') {
                free_header_pairs(pairs, pairs_len);
                free(crlf_buf);
                return -1; /* bare LF forbidden */
            }
        }
        const char* line_end = crlf ? crlf : end;
        size_t llen = (size_t)(line_end - p);
        if (line_idx > 0 && llen > 0) {
            if (p[0] == ' ' || p[0] == '\t') {
                free_header_pairs(pairs, pairs_len);
                free(crlf_buf);
                return -1; /* obs-fold forbidden */
            }
            const char* colon = (const char*)memchr(p, ':', llen);
            if (!colon || colon == p) {
                free_header_pairs(pairs, pairs_len);
                free(crlf_buf);
                return -1;
            }
            size_t nlen = (size_t)(colon - p);
            for (size_t i = 0; i < nlen; ++i) {
                if (!is_tchar_byte((unsigned char)p[i])) {
                    free_header_pairs(pairs, pairs_len);
                    free(crlf_buf);
                    return -1;
                }
            }
            const char* val_start = colon + 1;
            for (const char* vc = val_start; vc < line_end; ++vc) {
                unsigned char c = (unsigned char)*vc;
                if (c != '\t' && (c < 0x20u || c == 0x7Fu)) {
                    free_header_pairs(pairs, pairs_len);
                    free(crlf_buf);
                    return -1;
                }
            }
            const char* v = val_start;
            while (v < line_end && (*v == ' ' || *v == '\t')) ++v;
            const char* ve = line_end;
            while (ve > v && (ve[-1] == ' ' || ve[-1] == '\t')) --ve;
            if (ci_ascii_eq(p, nlen, "content-length")) {
                if (v >= ve || *v < '0' || *v > '9') {
                    free_header_pairs(pairs, pairs_len);
                    free(crlf_buf);
                    return -1;
                }
                size_t val = 0;
                for (const char* d = v; d < ve; ++d) {
                    if (*d < '0' || *d > '9') {
                        free_header_pairs(pairs, pairs_len);
                        free(crlf_buf);
                        return -1;
                    }
                    size_t digit = (size_t)(*d - '0');
                    if (val > (SIZE_MAX - digit) / 10u || val * 10u + digit > max_body_bytes) {
                        if (out_body_too_large) *out_body_too_large = 1;
                        free_header_pairs(pairs, pairs_len);
                        free(crlf_buf);
                        return -1;
                    }
                    val = val * 10u + digit;
                }
                if (*has_cl && *out_cl != val) {
                    free_header_pairs(pairs, pairs_len);
                    free(crlf_buf);
                    return -1;
                }
                *has_cl = 1;
                *out_cl = val;
            } else if (ci_ascii_eq(p, nlen, "transfer-encoding")) {
                if ((size_t)(ve - v) != 7 || !ci_ascii_eq(v, 7, "chunked")) {
                    free_header_pairs(pairs, pairs_len);
                    free(crlf_buf);
                    return -1;
                }
                if (seen_te) {
                    free_header_pairs(pairs, pairs_len);
                    free(crlf_buf);
                    return -1;
                }
                seen_te = 1;
                *is_chunked = 1;
            }
            if (collect) {
                size_t vlen = (size_t)(ve - v);
                if (pairs_len == pairs_cap) {
                    size_t ncap = pairs_cap == 0u ? 16u : pairs_cap * 2u;
                    HttpHeaderPair* np = (HttpHeaderPair*)realloc(pairs, ncap * sizeof(HttpHeaderPair));
                    if (!np) {
                        free_header_pairs(pairs, pairs_len);
                        free(crlf_buf);
                        return -1;
                    }
                    pairs = np;
                    pairs_cap = ncap;
                }
                char* hname = dup_range(p, nlen);
                char* hval = dup_range(v, vlen);
                if (!hname || !hval) {
                    free(hname);
                    free(hval);
                    free_header_pairs(pairs, pairs_len);
                    free(crlf_buf);
                    return -1;
                }
                pairs[pairs_len].name = hname;
                pairs[pairs_len].value = hval;
                pairs_len++;
                size_t add = nlen + 2u + vlen + 2u;
                if (crlf_len + add + 1u > crlf_cap) {
                    size_t ncap = crlf_cap == 0u ? (add + 128u) : crlf_cap * 2u;
                    while (ncap < crlf_len + add + 1u) ncap *= 2u;
                    char* nb = (char*)realloc(crlf_buf, ncap);
                    if (!nb) {
                        free_header_pairs(pairs, pairs_len);
                        free(crlf_buf);
                        return -1;
                    }
                    crlf_buf = nb;
                    crlf_cap = ncap;
                }
                memcpy(crlf_buf + crlf_len, p, nlen);
                crlf_len += nlen;
                crlf_buf[crlf_len++] = ':';
                crlf_buf[crlf_len++] = ' ';
                if (vlen > 0u) memcpy(crlf_buf + crlf_len, v, vlen);
                crlf_len += vlen;
                crlf_buf[crlf_len++] = '\r';
                crlf_buf[crlf_len++] = '\n';
                crlf_buf[crlf_len] = '\0';
            }
        }
        ++line_idx;
        if (!crlf) break;
        p = crlf + 2;
    }
    if (collect) {
        if (!crlf_buf) {
            crlf_buf = dup_range("", 0u);
            if (!crlf_buf) {
                free_header_pairs(pairs, pairs_len);
                return -1;
            }
        }
        *out_hdrs = pairs;
        *out_hdr_count = pairs_len;
        *out_hdrs_crlf = crlf_buf;
    }
    return 0;
}

static int validate_and_parse_response_headers(
    const char* headers,
    size_t hdr_len,
    int* has_cl,
    size_t* out_cl,
    int* is_chunked,
    HttpHeaderPair** out_hdrs,
    size_t* out_hdr_count,
    char** out_hdrs_crlf) {
    return validate_and_parse_response_headers_bounded(
        headers, hdr_len, (size_t)MAX_IO_BYTES, NULL,
        has_cl, out_cl, is_chunked, out_hdrs, out_hdr_count, out_hdrs_crlf);
}

static int decode_chunked_body_bytes(
    const char* src,
    size_t src_len,
    int allow_binary,
    uint8_t** out_bytes,
    size_t* out_body_len) {
    size_t pos = 0;
    size_t cap = 256;
    size_t out_len = 0;
    uint8_t* buf = (uint8_t*)malloc(cap);
    if (!buf) return SALUS_NET_ERR_IO;

    for (;;) {
        if (pos >= src_len) {
            free(buf);
            return SALUS_NET_ERR_HTTP_PARSE;
        }
        size_t chunk_size = 0;
        int digits = 0;
        while (pos < src_len) {
            unsigned char c = (unsigned char)src[pos];
            size_t d = 0;
            if (c >= '0' && c <= '9') d = (size_t)(c - '0');
            else if (c >= 'a' && c <= 'f') d = (size_t)(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F') d = (size_t)(c - 'A' + 10);
            else break;
            if (chunk_size > (MAX_IO_BYTES - d) / 16) {
                free(buf);
                return SALUS_NET_ERR_HTTP_PARSE;
            }
            chunk_size = chunk_size * 16 + d;
            digits = 1;
            ++pos;
        }
        if (!digits) {
            free(buf);
            return SALUS_NET_ERR_HTTP_PARSE;
        }
        /* RFC 9112 §7.1.1: reject OWS before ';' or CRLF; validate chunk-ext has no CTL/bare LF. */
        if (pos < src_len && src[pos] == ';') {
            while (pos < src_len && src[pos] != '\r' && src[pos] != '\n') {
                unsigned char ec = (unsigned char)src[pos];
                if (ec != '\t' && (ec < 0x20u || ec == 0x7Fu)) {
                    free(buf);
                    return SALUS_NET_ERR_HTTP_PARSE;
                }
                ++pos;
            }
        }
        if (pos + 1 >= src_len || src[pos] != '\r' || src[pos + 1] != '\n') {
            free(buf);
            return SALUS_NET_ERR_HTTP_PARSE;
        }
        pos += 2;

        if (chunk_size == 0) {
            /* Consume optional trailer lines ending with an empty CRLF line, validating syntax
             * and rejecting trailing bytes past 0\\r\\n[trailers\\r\\n]\\r\\n. */
            for (;;) {
                if (pos + 1 < src_len && src[pos] == '\r' && src[pos + 1] == '\n') {
                    pos += 2;
                    break;
                }
                const char* crlf = NULL;
                for (size_t q = pos; q + 1 < src_len; ++q) {
                    if (src[q] == '\r') {
                        if (src[q + 1] == '\n') {
                            crlf = src + q;
                            break;
                        }
                        free(buf);
                        return SALUS_NET_ERR_HTTP_PARSE;
                    }
                    if (src[q] == '\n') {
                        free(buf);
                        return SALUS_NET_ERR_HTTP_PARSE;
                    }
                }
                if (!crlf) {
                    free(buf);
                    return SALUS_NET_ERR_HTTP_PARSE;
                }
                size_t tlen = (size_t)(crlf - (src + pos));
                const char* colon = (const char*)memchr(src + pos, ':', tlen);
                if (!colon || colon == src + pos) {
                    free(buf);
                    return SALUS_NET_ERR_HTTP_PARSE;
                }
                size_t tnlen = (size_t)(colon - (src + pos));
                for (size_t k = 0; k < tnlen; ++k) {
                    if (!is_tchar_byte((unsigned char)src[pos + k])) {
                        free(buf);
                        return SALUS_NET_ERR_HTTP_PARSE;
                    }
                }
                if (ci_ascii_eq(src + pos, tnlen, "content-length") ||
                    ci_ascii_eq(src + pos, tnlen, "transfer-encoding")) {
                    free(buf);
                    return SALUS_NET_ERR_HTTP_PARSE;
                }
                pos = (size_t)(crlf - src) + 2;
            }
            if (pos != src_len) {
                free(buf);
                return SALUS_NET_ERR_HTTP_PARSE;
            }
            buf[out_len] = '\0';
            *out_bytes = buf;
            *out_body_len = out_len;
            return SALUS_NET_OK;
        }

        if (chunk_size > src_len - pos || src_len - pos - chunk_size < 2) {
            free(buf);
            return SALUS_NET_ERR_HTTP_PARSE;
        }
        if (chunk_size > MAX_IO_BYTES - out_len) {
            free(buf);
            return SALUS_NET_ERR_HTTP_PARSE;
        }
        if (!allow_binary && memchr(src + pos, '\0', chunk_size) != NULL) {
            free(buf);
            return SALUS_NET_ERR_HTTP_PARSE;
        }
        if (out_len + chunk_size + 1 > cap) {
            size_t new_cap = cap;
            while (new_cap < out_len + chunk_size + 1) {
                if (new_cap > MAX_IO_BYTES / 2) {
                    new_cap = out_len + chunk_size + 1;
                    break;
                }
                new_cap *= 2;
            }
            uint8_t* grown = (uint8_t*)realloc(buf, new_cap);
            if (!grown) {
                free(buf);
                return SALUS_NET_ERR_IO;
            }
            buf = grown;
            cap = new_cap;
        }
        memcpy(buf + out_len, src + pos, chunk_size);
        out_len += chunk_size;
        pos += chunk_size;
        if (src[pos] != '\r' || src[pos + 1] != '\n') {
            free(buf);
            return SALUS_NET_ERR_HTTP_PARSE;
        }
        pos += 2;
    }
}

static int parse_http_response_ex(
    const char* raw,
    size_t raw_len,
    int is_head,
    int require_explicit_framing,
    int allow_binary,
    int32_t* out_status,
    uint8_t** out_body_bytes,
    size_t* out_body_len,
    int* out_is_utf8,
    HttpHeaderPair** out_hdrs,
    size_t* out_hdr_count,
    char** out_hdrs_crlf) {
    const char* cur = raw;
    size_t rem_len = raw_len;
    const char* hdr_end = NULL;
    int status = 0;
    for (int interim = 0; interim < 8; ++interim) {
        hdr_end = find_crlfcrlf_span(cur, rem_len);
        if (!hdr_end) return SALUS_NET_ERR_HTTP_PARSE;
        const char* first_crlf = NULL;
        for (const char* p = cur; p + 1 < hdr_end + 2; ++p) {
            if (p[0] == '\r' && p[1] == '\n') {
                first_crlf = p;
                break;
            }
            if (p[0] == '\r' || p[0] == '\n') return SALUS_NET_ERR_HTTP_PARSE;
        }
        if (!first_crlf) first_crlf = hdr_end;
        status = 0;
        if (parse_http_status_line(cur, (size_t)(first_crlf - cur), &status) != 0) {
            return SALUS_NET_ERR_HTTP_PARSE;
        }
        if (status >= 100 && status <= 199 && status != 101) {
            const char* next = hdr_end + 4;
            size_t consumed = (size_t)(next - cur);
            if (consumed >= rem_len) return SALUS_NET_ERR_HTTP_PARSE;
            cur = next;
            rem_len -= consumed;
            continue;
        }
        break;
    }
    if (status >= 100 && status <= 199 && status != 101) {
        return SALUS_NET_ERR_HTTP_PARSE;
    }
    int has_cl = 0;
    size_t expected_cl = 0;
    int is_chunked = 0;
    HttpHeaderPair* hdrs = NULL;
    size_t hdr_count = 0u;
    char* hdrs_crlf = NULL;
    if (validate_and_parse_response_headers(
            cur,
            (size_t)(hdr_end - cur),
            &has_cl,
            &expected_cl,
            &is_chunked,
            out_hdrs ? &hdrs : NULL,
            out_hdr_count ? &hdr_count : NULL,
            out_hdrs_crlf ? &hdrs_crlf : NULL) != 0) {
        return SALUS_NET_ERR_HTTP_PARSE;
    }
    if (has_cl && is_chunked) {
        free_header_pairs(hdrs, hdr_count);
        free(hdrs_crlf);
        return SALUS_NET_ERR_HTTP_PARSE;
    }
    if (is_head || status == 204 || status == 304) {
        uint8_t* empty = (uint8_t*)malloc(1u);
        if (!empty) {
            free_header_pairs(hdrs, hdr_count);
            free(hdrs_crlf);
            return SALUS_NET_ERR_IO;
        }
        empty[0] = '\0';
        *out_status = status;
        *out_body_bytes = empty;
        *out_body_len = 0u;
        if (out_is_utf8) *out_is_utf8 = 1;
        if (out_hdrs) *out_hdrs = hdrs;
        if (out_hdr_count) *out_hdr_count = hdr_count;
        if (out_hdrs_crlf) *out_hdrs_crlf = hdrs_crlf;
        return SALUS_NET_OK;
    }
    const char* body_start = hdr_end + 4;
    size_t body_len = rem_len - (size_t)(body_start - cur);
    if (is_chunked) {
        uint8_t* decoded = NULL;
        size_t dec_len = 0u;
        int rc = decode_chunked_body_bytes(body_start, body_len, allow_binary, &decoded, &dec_len);
        if (rc != SALUS_NET_OK) {
            free_header_pairs(hdrs, hdr_count);
            free(hdrs_crlf);
            return rc;
        }
        int utf8_ok = is_valid_utf8_no_nul(decoded, dec_len);
        if (!allow_binary && !utf8_ok) {
            free(decoded);
            free_header_pairs(hdrs, hdr_count);
            free(hdrs_crlf);
            return SALUS_NET_ERR_HTTP_PARSE;
        }
        *out_status = status;
        *out_body_bytes = decoded;
        *out_body_len = dec_len;
        if (out_is_utf8) *out_is_utf8 = utf8_ok;
        if (out_hdrs) *out_hdrs = hdrs;
        if (out_hdr_count) *out_hdr_count = hdr_count;
        if (out_hdrs_crlf) *out_hdrs_crlf = hdrs_crlf;
        return SALUS_NET_OK;
    }
    if (has_cl) {
        if (body_len != expected_cl) {
            free_header_pairs(hdrs, hdr_count);
            free(hdrs_crlf);
            return SALUS_NET_ERR_HTTP_PARSE;
        }
    } else if (require_explicit_framing) {
        free_header_pairs(hdrs, hdr_count);
        free(hdrs_crlf);
        return SALUS_NET_ERR_IO;
    }
    int utf8_ok = is_valid_utf8_no_nul((const unsigned char*)body_start, body_len);
    if (!allow_binary && !utf8_ok) {
        free_header_pairs(hdrs, hdr_count);
        free(hdrs_crlf);
        return SALUS_NET_ERR_HTTP_PARSE;
    }
    uint8_t* copy = (uint8_t*)malloc(body_len + 1u);
    if (!copy) {
        free_header_pairs(hdrs, hdr_count);
        free(hdrs_crlf);
        return SALUS_NET_ERR_IO;
    }
    if (body_len > 0u) memcpy(copy, body_start, body_len);
    copy[body_len] = '\0';
    *out_status = status;
    *out_body_bytes = copy;
    *out_body_len = body_len;
    if (out_is_utf8) *out_is_utf8 = utf8_ok;
    if (out_hdrs) *out_hdrs = hdrs;
    if (out_hdr_count) *out_hdr_count = hdr_count;
    if (out_hdrs_crlf) *out_hdrs_crlf = hdrs_crlf;
    return SALUS_NET_OK;
}

static char* build_http_request_bytes_ex(
    const char* method,
    const char* host,
    int32_t port,
    const char* path,
    const char* content_type,
    const char* extra_headers_crlf,
    const char* bearer_token_secret,
    const char* body_or_hex,
    int binary_body,
    size_t* out_len) {
    const char* ct = (content_type && content_type[0] != '\0') ? content_type : "application/json";
    if (has_crlf_or_ctl(method, 1) || has_crlf_or_ctl(host, 1) ||
        has_crlf_or_ctl(path, 1) || has_crlf_or_ctl(ct, 0)) {
        return NULL;
    }
    int has_bearer = (bearer_token_secret && bearer_token_secret[0] != '\0');
    if (has_bearer && has_crlf_or_ctl(bearer_token_secret, 1)) {
        return NULL;
    }
    char bare_host[512];
    char ip_only[512];
    int is_ipv6 = 0;
    if (!parse_host_target(host, bare_host, sizeof(bare_host), ip_only, sizeof(ip_only), NULL, &is_ipv6)) {
        return NULL;
    }
    char* extra_canon = NULL;
    size_t extra_len = 0u;
    if (parse_extra_headers_canonical_ex(extra_headers_crlf, 1, has_bearer, &extra_canon, &extra_len) != SALUS_NET_OK) {
        return NULL;
    }
    uint8_t* decoded_bin = NULL;
    size_t blen = 0u;
    const uint8_t* body_ptr = NULL;
    if (binary_body) {
        if (decode_hex_bytes(body_or_hex, &decoded_bin, &blen) != SALUS_NET_OK) {
            free(extra_canon);
            return NULL;
        }
        body_ptr = decoded_bin;
    } else {
        const char* b = body_or_hex ? body_or_hex : "";
        blen = strlen(b);
        if (blen > (size_t)MAX_IO_BYTES) {
            free(extra_canon);
            return NULL;
        }
        body_ptr = (const uint8_t*)b;
    }

    const char* host_hdr = is_ipv6 ? ip_only : bare_host;
    size_t bearer_len = has_bearer ? strlen(bearer_token_secret) : 0u;
    size_t auth_cap = has_bearer ? (bearer_len + 32u) : 0u;
    size_t hdr_cap = extra_len + auth_cap + 516u + strlen(host_hdr) + strlen(path) + strlen(ct);
    char* hdr_buf = (char*)malloc(hdr_cap);
    if (!hdr_buf) {
        free(extra_canon);
        free(decoded_bin);
        return NULL;
    }
    int hn = has_bearer
        ? snprintf(
            hdr_buf, hdr_cap,
            is_ipv6
                ? "%s %s HTTP/1.1\r\nHost: [%s]:%d\r\nContent-Type: %s\r\nAuthorization: Bearer %s\r\n%sContent-Length: %zu\r\nConnection: close\r\n\r\n"
                : "%s %s HTTP/1.1\r\nHost: %s:%d\r\nContent-Type: %s\r\nAuthorization: Bearer %s\r\n%sContent-Length: %zu\r\nConnection: close\r\n\r\n",
            method, path, host_hdr, port, ct, bearer_token_secret, extra_canon, blen)
        : snprintf(
            hdr_buf, hdr_cap,
            is_ipv6
                ? "%s %s HTTP/1.1\r\nHost: [%s]:%d\r\nContent-Type: %s\r\n%sContent-Length: %zu\r\nConnection: close\r\n\r\n"
                : "%s %s HTTP/1.1\r\nHost: %s:%d\r\nContent-Type: %s\r\n%sContent-Length: %zu\r\nConnection: close\r\n\r\n",
            method, path, host_hdr, port, ct, extra_canon, blen);
    free(extra_canon);
    if (hn < 0 || (size_t)hn >= hdr_cap) {
        secure_zero_mem(hdr_buf, hdr_cap);
        free(hdr_buf);
        free(decoded_bin);
        return NULL;
    }
    size_t hlen = (size_t)hn;
    char* req = (char*)malloc(hlen + blen + 1u);
    if (!req) {
        secure_zero_mem(hdr_buf, hdr_cap);
        free(hdr_buf);
        free(decoded_bin);
        return NULL;
    }
    memcpy(req, hdr_buf, hlen);
    if (blen > 0u && body_ptr) memcpy(req + hlen, body_ptr, blen);
    req[hlen + blen] = '\0';
    secure_zero_mem(hdr_buf, hdr_cap);
    free(hdr_buf);
    free(decoded_bin);
    *out_len = hlen + blen;
    return req;
}

static char* build_http_request_bytes(
    const char* method,
    const char* host,
    int32_t port,
    const char* path,
    const char* content_type,
    const char* extra_headers_crlf,
    const char* body_or_hex,
    int binary_body,
    size_t* out_len) {
    return build_http_request_bytes_ex(
        method, host, port, path, content_type, extra_headers_crlf, NULL, body_or_hex, binary_body, out_len);
}

#if !defined(SALUS_NET_PARSER_ONLY)
static int chunked_body_is_complete(const char* src, size_t src_len, int* out_early_error) {
    *out_early_error = 0;
    size_t pos = 0u;
    size_t out_len = 0u;
    for (;;) {
        if (pos >= src_len) return 0;
        size_t chunk_size = 0u;
        int digits = 0;
        while (pos < src_len) {
            unsigned char c = (unsigned char)src[pos];
            size_t d = 0u;
            if (c >= '0' && c <= '9') d = (size_t)(c - '0');
            else if (c >= 'a' && c <= 'f') d = (size_t)(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F') d = (size_t)(c - 'A' + 10);
            else break;
            if (chunk_size > ((size_t)MAX_IO_BYTES - d) / 16u) {
                *out_early_error = 1;
                return 0;
            }
            chunk_size = chunk_size * 16u + d;
            digits = 1;
            ++pos;
        }
        if (!digits) {
            *out_early_error = 1;
            return 0;
        }
        if (pos < src_len && src[pos] == ';') {
            while (pos < src_len && src[pos] != '\r' && src[pos] != '\n') {
                unsigned char ec = (unsigned char)src[pos];
                if (ec != '\t' && (ec < 0x20u || ec == 0x7Fu)) {
                    *out_early_error = 1;
                    return 0;
                }
                ++pos;
            }
        }
        if (pos == src_len) return 0;
        if (src[pos] != '\r') {
            *out_early_error = 1;
            return 0;
        }
        if (pos + 1u >= src_len) return 0;
        if (src[pos + 1u] != '\n') {
            *out_early_error = 1;
            return 0;
        }
        pos += 2u;

        if (chunk_size == 0u) {
            for (;;) {
                if (pos >= src_len) return 0;
                if (src[pos] == '\r') {
                    if (pos + 1u >= src_len) return 0;
                    if (src[pos + 1u] != '\n') {
                        *out_early_error = 1;
                        return 0;
                    }
                    pos += 2u;
                    return 1;
                }
                if (src[pos] == '\n') {
                    *out_early_error = 1;
                    return 0;
                }
                const char* crlf = NULL;
                for (size_t q = pos; q < src_len; ++q) {
                    if (src[q] == '\r') {
                        if (q + 1u >= src_len) return 0;
                        if (src[q + 1u] != '\n') {
                            *out_early_error = 1;
                            return 0;
                        }
                        crlf = src + q;
                        break;
                    }
                    if (src[q] == '\n') {
                        *out_early_error = 1;
                        return 0;
                    }
                }
                if (!crlf) return 0;
                pos = (size_t)(crlf - src) + 2u;
            }
        }

        if (chunk_size > (size_t)MAX_IO_BYTES - out_len) {
            *out_early_error = 1;
            return 0;
        }
        if (chunk_size > src_len - pos || (src_len - pos - chunk_size) < 2u) {
            return 0;
        }
        pos += chunk_size;
        if (src[pos] != '\r' || src[pos + 1u] != '\n') {
            *out_early_error = 1;
            return 0;
        }
        pos += 2u;
        out_len += chunk_size;
    }
}

static int http_response_framing_complete(const char* raw, size_t raw_len, int is_head, int* out_early_error) {
    *out_early_error = 0;
    const char* cur = raw;
    size_t rem_len = raw_len;
    const char* hdr_end = NULL;
    int status = 0;
    for (int interim = 0; interim < 8; ++interim) {
        hdr_end = find_crlfcrlf_span(cur, rem_len);
        if (!hdr_end) return 0;
        const char* first_crlf = NULL;
        for (const char* p = cur; p + 1 < hdr_end + 2; ++p) {
            if (p[0] == '\r' && p[1] == '\n') {
                first_crlf = p;
                break;
            }
            if (p[0] == '\r' || p[0] == '\n') {
                *out_early_error = 1;
                return 0;
            }
        }
        if (!first_crlf) first_crlf = hdr_end;
        status = 0;
        if (parse_http_status_line(cur, (size_t)(first_crlf - cur), &status) != 0) {
            *out_early_error = 1;
            return 0;
        }
        if (status >= 100 && status <= 199 && status != 101) {
            const char* next = hdr_end + 4;
            size_t consumed = (size_t)(next - cur);
            cur = next;
            rem_len -= consumed;
            continue;
        }
        break;
    }
    if (status >= 100 && status <= 199 && status != 101) {
        *out_early_error = 1;
        return 0;
    }
    int has_cl = 0;
    size_t expected_cl = 0u;
    int is_chunked = 0;
    if (validate_and_parse_response_headers(
            cur, (size_t)(hdr_end - cur), &has_cl, &expected_cl, &is_chunked, NULL, NULL, NULL) != 0) {
        *out_early_error = 1;
        return 0;
    }
    if (has_cl && is_chunked) {
        *out_early_error = 1;
        return 0;
    }
    if (is_head || status == 204 || status == 304) return 1;
    const char* body_start = hdr_end + 4;
    size_t body_len = rem_len - (size_t)(body_start - cur);
    if (is_chunked) {
        return chunked_body_is_complete(body_start, body_len, out_early_error);
    }
    if (has_cl) {
        return (body_len >= expected_cl) ? 1 : 0;
    }
    return 0;
}

static int32_t http_request_impl(
    const char* method,
    const char* host,
    int32_t port,
    const char* path,
    const char* content_type,
    const char* extra_headers_crlf,
    const char* body_or_hex,
    int32_t binary_body,
    int32_t timeout_ms) {
    if (!method || method[0] == '\0' || !host || host[0] == '\0' || !path || path[0] == '\0' ||
        port < 1 || port > 65535 || !valid_timeout(timeout_ms)) {
        return SALUS_NET_ERR_INVALID;
    }
    size_t req_len = 0;
    char* req = build_http_request_bytes(
        method, host, port, path, content_type, extra_headers_crlf, body_or_hex, binary_body != 0, &req_len);
    if (!req) return SALUS_NET_ERR_INVALID;

    int64_t deadline_ms = monotonic_now_ms() + (int64_t)timeout_ms;
    int fd = tcp_connect_deadline(host, port, deadline_ms);
    if (fd < 0) {
        free(req);
        return fd;
    }
    size_t sent = 0;
    while (sent < req_len) {
        int wrc = poll_fd_deadline(fd, POLLOUT, deadline_ms);
        if (wrc != SALUS_NET_OK) {
            free(req);
            close(fd);
            return wrc;
        }
        size_t rem_bytes = req_len - sent;
        size_t chunk = rem_bytes > 65536u ? 65536u : rem_bytes;
        errno = 0;
#ifdef MSG_NOSIGNAL
        ssize_t n = send(fd, req + sent, chunk, MSG_NOSIGNAL);
#else
        ssize_t n = send(fd, req + sent, chunk, 0);
#endif
        if (n <= 0) {
            if (n < 0 && (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK || errno == ETIMEDOUT)) {
                if (deadline_ms - monotonic_now_ms() <= 0) {
                    free(req);
                    close(fd);
                    return SALUS_NET_ERR_TIMEOUT;
                }
                continue;
            }
            free(req);
            close(fd);
            return SALUS_NET_ERR_IO;
        }
        sent += (size_t)n;
    }
    free(req);

    size_t cap = 65536;
    size_t len = 0;
    char* resp = (char*)malloc(cap);
    if (!resp) {
        close(fd);
        return SALUS_NET_ERR_IO;
    }
    int is_head_req = is_method_head(method);
    int got_eof = 0;
    int framed_complete = 0;
    int early_parse_err = 0;
    while (len + 1 < MAX_IO_BYTES) {
        int prc = poll_fd_deadline(fd, POLLIN, deadline_ms);
        if (prc != SALUS_NET_OK) {
            free(resp);
            close(fd);
            return prc;
        }
        if (len + 4096 >= cap) {
            size_t ncap = cap * 2;
            if (ncap > MAX_IO_BYTES) ncap = MAX_IO_BYTES;
            char* tmp = (char*)realloc(resp, ncap);
            if (!tmp) {
                free(resp);
                close(fd);
                return SALUS_NET_ERR_IO;
            }
            resp = tmp;
            cap = ncap;
        }
        errno = 0;
        ssize_t n = recv(fd, resp + len, cap - len - 1, 0);
        if (n == 0) {
            got_eof = 1;
            break;
        }
        if (n < 0) {
            if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK || errno == ETIMEDOUT) {
                if (deadline_ms - monotonic_now_ms() <= 0) {
                    free(resp);
                    close(fd);
                    return SALUS_NET_ERR_TIMEOUT;
                }
                continue;
            }
            free(resp);
            close(fd);
            return SALUS_NET_ERR_IO;
        }
        len += (size_t)n;
        int early_err = 0;
        if (http_response_framing_complete(resp, len, is_head_req, &early_err)) {
            framed_complete = 1;
            break;
        }
        if (early_err) {
            early_parse_err = 1;
            break;
        }
    }
    close(fd);
    if (early_parse_err || (!got_eof && !framed_complete)) {
        free(resp);
        return SALUS_NET_ERR_HTTP_PARSE;
    }
    resp[len] = '\0';

    int32_t status = 0;
    uint8_t* body_bytes = NULL;
    size_t body_len = 0u;
    int body_utf8 = 0;
    HttpHeaderPair* hdrs = NULL;
    size_t hdr_count = 0u;
    char* hdrs_crlf = NULL;
    int prc = parse_http_response_ex(
        resp, len, is_head_req, 0, binary_body != 0,
        &status, &body_bytes, &body_len, &body_utf8, &hdrs, &hdr_count, &hdrs_crlf);
    free(resp);
    if (prc != SALUS_NET_OK) return prc;
    return alloc_resp_slot_ex(status, body_bytes, body_len, body_utf8, hdrs, hdr_count, hdrs_crlf);
}

static int32_t https_request_impl(
    const char* method,
    const char* host,
    int32_t port,
    const char* path,
    const char* content_type,
    const char* extra_headers_crlf,
    const char* body_or_hex,
    int32_t binary_body,
    const char* ca_pem,
    const char* client_cert_pem,
    const char* client_key_pem,
    int32_t tls_profile,
    int32_t timeout_ms) {
    if (!method || method[0] == '\0' || !host || host[0] == '\0' || !path || path[0] == '\0' ||
        !ca_pem || ca_pem[0] == '\0' || port < 1 || port > 65535 || !valid_timeout(timeout_ms)) {
        return SALUS_NET_ERR_INVALID;
    }
    if (tls_profile != SALUS_TLS_PROFILE_TLS13 && tls_profile != SALUS_TLS_PROFILE_TLS12_MIN) {
        return SALUS_NET_ERR_INVALID;
    }
    size_t req_len = 0;
    char* req = build_http_request_bytes(
        method, host, port, path, content_type, extra_headers_crlf, body_or_hex, binary_body != 0, &req_len);
    if (!req) return SALUS_NET_ERR_INVALID;

    int64_t deadline_ms = monotonic_now_ms() + (int64_t)timeout_ms;
    int32_t stream = tls_connect_deadline(
        host, port, ca_pem, client_cert_pem, client_key_pem, tls_profile, deadline_ms);
    if (stream < 1) {
        free(req);
        return stream;
    }

    pthread_mutex_lock(&g_net_mu);
    TlsSlot* slot = get_tls_slot_locked(stream);
    SSL* ssl = (slot && !slot->is_listener && slot->ssl) ? slot->ssl : NULL;
    int idx = (stream & 0xFF) - 1;
    int sfd = ssl ? slot->fd : -1;
    if (ssl) {
        slot->active_ops += 1;
    }
    pthread_mutex_unlock(&g_net_mu);
    if (!ssl) {
        free(req);
        salus_rt_tls_close(stream);
        return SALUS_NET_ERR_NOT_FOUND;
    }

    pthread_mutex_lock(&g_tls_io_mu[idx]);
    int32_t wrc = ssl_write_all_deadline(ssl, sfd, req, req_len, deadline_ms);
    free(req);
    if (wrc < 0) {
        pthread_mutex_unlock(&g_tls_io_mu[idx]);
        release_tls_op_and_maybe_free(stream);
        salus_rt_tls_close(stream);
        return wrc;
    }

    size_t cap = 65536;
    size_t len = 0;
    char* resp = (char*)malloc(cap);
    if (!resp) {
        pthread_mutex_unlock(&g_tls_io_mu[idx]);
        release_tls_op_and_maybe_free(stream);
        salus_rt_tls_close(stream);
        return SALUS_NET_ERR_IO;
    }
    int is_head_req = is_method_head(method);
    int got_eof = 0;
    int clean_eof = 0;
    int timed_out = 0;
    int framed_complete = 0;
    int early_parse_err = 0;
    while (len + 1 < MAX_IO_BYTES) {
        if (len + 4096 >= cap) {
            size_t ncap = cap * 2;
            if (ncap > MAX_IO_BYTES) ncap = MAX_IO_BYTES;
            char* tmp = (char*)realloc(resp, ncap);
            if (!tmp) {
                free(resp);
                pthread_mutex_unlock(&g_tls_io_mu[idx]);
                release_tls_op_and_maybe_free(stream);
                salus_rt_tls_close(stream);
                return SALUS_NET_ERR_IO;
            }
            resp = tmp;
            cap = ncap;
        }
        int step_timed_out = 0;
        int step_clean_eof = 0;
        int n = drive_ssl_read_once_deadline(
            ssl, sfd, resp + len, (int)(cap - len - 1), deadline_ms, &step_timed_out, &step_clean_eof);
        if (n > 0) {
            len += (size_t)n;
            int early_err = 0;
            if (http_response_framing_complete(resp, len, is_head_req, &early_err)) {
                framed_complete = 1;
                break;
            }
            if (early_err) {
                early_parse_err = 1;
                break;
            }
            continue;
        }
        if (n == 0) {
            got_eof = 1;
            clean_eof = step_clean_eof;
            break;
        }
        timed_out = step_timed_out;
        break;
    }
    pthread_mutex_unlock(&g_tls_io_mu[idx]);
    release_tls_op_and_maybe_free(stream);
    salus_rt_tls_close(stream);
    if (early_parse_err) {
        free(resp);
        return SALUS_NET_ERR_HTTP_PARSE;
    }
    if (!got_eof && !framed_complete) {
        free(resp);
        if (timed_out) return SALUS_NET_ERR_TIMEOUT;
        return (len + 1 >= MAX_IO_BYTES) ? SALUS_NET_ERR_HTTP_PARSE : SALUS_NET_ERR_IO;
    }
    resp[len] = '\0';

    int32_t status = 0;
    uint8_t* body_bytes = NULL;
    size_t body_len = 0u;
    int body_utf8 = 0;
    HttpHeaderPair* hdrs = NULL;
    size_t hdr_count = 0u;
    char* hdrs_crlf = NULL;
    int prc = parse_http_response_ex(
        resp, len, is_head_req, (!framed_complete && !clean_eof), binary_body != 0,
        &status, &body_bytes, &body_len, &body_utf8, &hdrs, &hdr_count, &hdrs_crlf);
    free(resp);
    if (prc != SALUS_NET_OK) return prc;
    return alloc_resp_slot_ex(status, body_bytes, body_len, body_utf8, hdrs, hdr_count, hdrs_crlf);
}

enum {
    BCHUNK_SIZE_LINE = 0,
    BCHUNK_DATA = 1,
    BCHUNK_DATA_CRLF = 2,
    BCHUNK_TRAILER_LINE = 3,
    BCHUNK_DONE = 4
};

typedef struct {
    int state;
    size_t chunk_rem;
    int crlf_step;
    int saw_cr;
    char* line;
    size_t line_len;
    size_t line_cap;
    size_t trailer_bytes;
} BoundedChunkCtx;

static int ensure_body_cap_bounded(uint8_t** buf, size_t* cap, size_t need, size_t max_body) {
    if (need > max_body + 1u) return SALUS_NET_ERR_BODY_TOO_LARGE;
    if (*buf && need <= *cap) return SALUS_NET_OK;
    size_t ncap = (*cap == 0u) ? ((max_body + 1u < 16384u) ? (max_body + 1u) : 16384u) : *cap;
    if (ncap == 0u) ncap = 1u;
    while (ncap < need) {
        if (ncap > (max_body + 1u) / 2u) {
            ncap = max_body + 1u;
            break;
        }
        ncap *= 2u;
    }
    if (ncap > max_body + 1u) ncap = max_body + 1u;
    uint8_t* grown = (uint8_t*)realloc(*buf, ncap);
    if (!grown) return SALUS_NET_ERR_IO;
    *buf = grown;
    *cap = ncap;
    return SALUS_NET_OK;
}

static int validate_chunk_trailer_line(const char* line, size_t len) {
    const char* colon = (const char*)memchr(line, ':', len);
    if (!colon || colon == line) return SALUS_NET_ERR_HTTP_PARSE;
    size_t nlen = (size_t)(colon - line);
    for (size_t k = 0u; k < nlen; ++k) {
        if (!is_tchar_byte((unsigned char)line[k])) return SALUS_NET_ERR_HTTP_PARSE;
    }
    for (const char* vc = colon + 1; vc < line + len; ++vc) {
        unsigned char c = (unsigned char)*vc;
        if (c != '\t' && (c < 0x20u || c == 0x7Fu)) return SALUS_NET_ERR_HTTP_PARSE;
    }
    if (ci_ascii_eq(line, nlen, "content-length") || ci_ascii_eq(line, nlen, "transfer-encoding")) {
        return SALUS_NET_ERR_HTTP_PARSE;
    }
    return SALUS_NET_OK;
}

static int feed_bounded_chunk_bytes(
    BoundedChunkCtx* ctx,
    const char* src,
    size_t len,
    uint8_t** body_buf,
    size_t* body_len,
    size_t* body_cap,
    size_t max_header_bytes,
    size_t max_body_bytes) {
    size_t pos = 0u;
    while (pos < len) {
        if (ctx->state == BCHUNK_DONE) return SALUS_NET_ERR_HTTP_PARSE;
        if (ctx->state == BCHUNK_DATA) {
            size_t avail = len - pos;
            size_t take = (avail < ctx->chunk_rem) ? avail : ctx->chunk_rem;
            int crc = ensure_body_cap_bounded(body_buf, body_cap, *body_len + take + 1u, max_body_bytes);
            if (crc != SALUS_NET_OK) return crc;
            if (take > 0u) memcpy(*body_buf + *body_len, src + pos, take);
            *body_len += take;
            pos += take;
            ctx->chunk_rem -= take;
            if (ctx->chunk_rem == 0u) {
                ctx->state = BCHUNK_DATA_CRLF;
                ctx->crlf_step = 0;
            }
            continue;
        }
        unsigned char ch = (unsigned char)src[pos++];
        if (ctx->state == BCHUNK_DATA_CRLF) {
            if (ctx->crlf_step == 0) {
                if (ch != '\r') return SALUS_NET_ERR_HTTP_PARSE;
                ctx->crlf_step = 1;
            } else {
                if (ch != '\n') return SALUS_NET_ERR_HTTP_PARSE;
                ctx->state = BCHUNK_SIZE_LINE;
                ctx->line_len = 0u;
                ctx->saw_cr = 0;
            }
            continue;
        }
        if (ctx->saw_cr) {
            if (ch != '\n') return SALUS_NET_ERR_HTTP_PARSE;
            ctx->saw_cr = 0;
            if (ctx->state == BCHUNK_SIZE_LINE) {
                size_t lpos = 0u;
                size_t chunk_size = 0u;
                size_t budget = max_body_bytes - *body_len;
                int digits = 0;
                int over_limit = 0;
                while (lpos < ctx->line_len) {
                    unsigned char hc = (unsigned char)ctx->line[lpos];
                    size_t d = 0u;
                    if (hc >= '0' && hc <= '9') d = (size_t)(hc - '0');
                    else if (hc >= 'a' && hc <= 'f') d = (size_t)(hc - 'a' + 10);
                    else if (hc >= 'A' && hc <= 'F') d = (size_t)(hc - 'A' + 10);
                    else break;
                    digits = 1;
                    if (d > budget || chunk_size > (budget - d) / 16u) over_limit = 1;
                    else chunk_size = chunk_size * 16u + d;
                    ++lpos;
                }
                if (!digits) return SALUS_NET_ERR_HTTP_PARSE;
                if (lpos < ctx->line_len) {
                    if (ctx->line[lpos] != ';') return SALUS_NET_ERR_HTTP_PARSE;
                    for (size_t k = lpos; k < ctx->line_len; ++k) {
                        unsigned char ec = (unsigned char)ctx->line[k];
                        if (ec != '\t' && (ec < 0x20u || ec == 0x7Fu)) return SALUS_NET_ERR_HTTP_PARSE;
                    }
                }
                ctx->line_len = 0u;
                if (over_limit || chunk_size > budget) return SALUS_NET_ERR_BODY_TOO_LARGE;
                if (chunk_size == 0u) {
                    ctx->state = BCHUNK_TRAILER_LINE;
                } else {
                    ctx->chunk_rem = chunk_size;
                    int crc = ensure_body_cap_bounded(body_buf, body_cap, *body_len + chunk_size + 1u, max_body_bytes);
                    if (crc != SALUS_NET_OK) return crc;
                    ctx->state = BCHUNK_DATA;
                }
            } else {
                if (ctx->line_len == 0u) {
                    ctx->state = BCHUNK_DONE;
                } else {
                    int trc = validate_chunk_trailer_line(ctx->line, ctx->line_len);
                    ctx->line_len = 0u;
                    if (trc != SALUS_NET_OK) return trc;
                }
            }
            continue;
        }
        if (ch == '\r') {
            ctx->saw_cr = 1;
            continue;
        }
        if (ch == '\n') return SALUS_NET_ERR_HTTP_PARSE;
        if (ctx->line_len >= max_header_bytes) return SALUS_NET_ERR_HEADER_TOO_LARGE;
        if (ctx->state == BCHUNK_TRAILER_LINE) {
            if (ctx->trailer_bytes >= max_header_bytes) return SALUS_NET_ERR_HEADER_TOO_LARGE;
            ctx->trailer_bytes++;
        }
        if (ctx->line_len + 1u >= ctx->line_cap) {
            size_t ncap = ctx->line_cap == 0u ? 256u : ctx->line_cap * 2u;
            if (ncap > max_header_bytes + 1u) ncap = max_header_bytes + 1u;
            char* grown = (char*)realloc(ctx->line, ncap);
            if (!grown) return SALUS_NET_ERR_IO;
            ctx->line = grown;
            ctx->line_cap = ncap;
        }
        ctx->line[ctx->line_len++] = (char)ch;
    }
    return SALUS_NET_OK;
}

static int32_t read_bounded_https_response(
    SSL* ssl,
    int sfd,
    int is_head_req,
    int allow_binary,
    size_t max_header_bytes,
    size_t max_body_bytes,
    int64_t deadline_ms) {
    size_t hdr_max_cap = max_header_bytes + 4u + 4096u;
    size_t hdr_cap = (hdr_max_cap < 4096u) ? hdr_max_cap : 4096u;
    size_t hdr_len = 0u;
    char* hdr_buf = (char*)malloc(hdr_cap);
    if (!hdr_buf) return SALUS_NET_ERR_IO;

    const char* hdr_end = NULL;
    int status = 0;
    for (int interim = 0; ; ) {
        hdr_end = find_crlfcrlf_span(hdr_buf, hdr_len);
        if (!hdr_end) {
            if (hdr_len >= max_header_bytes + 4u) {
                secure_zero_mem(hdr_buf, hdr_len);
                free(hdr_buf);
                return SALUS_NET_ERR_HEADER_TOO_LARGE;
            }
            if (hdr_len + 1u >= hdr_cap) {
                size_t ncap = hdr_cap * 2u;
                if (ncap > hdr_max_cap) ncap = hdr_max_cap;
                char* tmp = (char*)realloc(hdr_buf, ncap);
                if (!tmp) {
                    secure_zero_mem(hdr_buf, hdr_len);
                    free(hdr_buf);
                    return SALUS_NET_ERR_IO;
                }
                hdr_buf = tmp;
                hdr_cap = ncap;
            }
            int step_to = 0, step_eof = 0;
            int n = drive_ssl_read_once_deadline(
                ssl, sfd, hdr_buf + hdr_len, (int)(hdr_cap - hdr_len - 1u), deadline_ms, &step_to, &step_eof);
            if (n > 0) {
                hdr_len += (size_t)n;
                continue;
            }
            secure_zero_mem(hdr_buf, hdr_len);
            free(hdr_buf);
            if (n == 0) return step_eof ? SALUS_NET_ERR_HTTP_PARSE : SALUS_NET_ERR_IO;
            return step_to ? SALUS_NET_ERR_TIMEOUT : SALUS_NET_ERR_IO;
        }
        size_t block_len = (size_t)(hdr_end - hdr_buf);
        if (block_len > max_header_bytes) {
            secure_zero_mem(hdr_buf, hdr_len);
            free(hdr_buf);
            return SALUS_NET_ERR_HEADER_TOO_LARGE;
        }
        const char* first_crlf = NULL;
        for (const char* p = hdr_buf; p + 1 < hdr_end + 2; ++p) {
            if (p[0] == '\r' && p[1] == '\n') { first_crlf = p; break; }
            if (p[0] == '\r' || p[0] == '\n') {
                secure_zero_mem(hdr_buf, hdr_len);
                free(hdr_buf);
                return SALUS_NET_ERR_HTTP_PARSE;
            }
        }
        if (!first_crlf) first_crlf = hdr_end;
        status = 0;
        if (parse_http_status_line(hdr_buf, (size_t)(first_crlf - hdr_buf), &status) != 0) {
            secure_zero_mem(hdr_buf, hdr_len);
            free(hdr_buf);
            return SALUS_NET_ERR_HTTP_PARSE;
        }
        if (status >= 100 && status <= 199 && status != 101) {
            if (interim >= 7) {
                secure_zero_mem(hdr_buf, hdr_len);
                free(hdr_buf);
                return SALUS_NET_ERR_HTTP_PARSE;
            }
            size_t consumed = block_len + 4u;
            size_t remain = hdr_len - consumed;
            if (remain > 0u) memmove(hdr_buf, hdr_buf + consumed, remain);
            secure_zero_mem(hdr_buf + remain, consumed);
            hdr_len = remain;
            interim++;
            continue;
        }
        break;
    }

    int has_cl = 0, is_chunked = 0, cl_too_large = 0;
    size_t expected_cl = 0u, hdr_count = 0u;
    HttpHeaderPair* hdrs = NULL;
    char* hdrs_crlf = NULL;
    size_t block_len = (size_t)(hdr_end - hdr_buf);
    if (validate_and_parse_response_headers_bounded(
            hdr_buf, block_len, max_body_bytes, &cl_too_large,
            &has_cl, &expected_cl, &is_chunked, &hdrs, &hdr_count, &hdrs_crlf) != 0 ||
        (has_cl && is_chunked)) {
        free_header_pairs(hdrs, hdr_count);
        if (hdrs_crlf) { secure_zero_mem(hdrs_crlf, strlen(hdrs_crlf)); free(hdrs_crlf); }
        secure_zero_mem(hdr_buf, hdr_len);
        free(hdr_buf);
        return cl_too_large ? SALUS_NET_ERR_BODY_TOO_LARGE : SALUS_NET_ERR_HTTP_PARSE;
    }

    const char* rem_ptr = hdr_end + 4;
    size_t rem_len = hdr_len - (block_len + 4u);

    if (is_head_req || status == 204 || status == 304) {
        secure_zero_mem(hdr_buf, hdr_len);
        free(hdr_buf);
        uint8_t* empty = (uint8_t*)malloc(1u);
        if (!empty) {
            free_header_pairs(hdrs, hdr_count);
            if (hdrs_crlf) { secure_zero_mem(hdrs_crlf, strlen(hdrs_crlf)); free(hdrs_crlf); }
            return SALUS_NET_ERR_IO;
        }
        empty[0] = '\0';
        return alloc_resp_slot_ex(status, empty, 0u, 1, hdrs, hdr_count, hdrs_crlf);
    }

    uint8_t* body_buf = NULL;
    size_t body_len = 0u;
    size_t body_cap = 0u;
    int32_t err = SALUS_NET_OK;
    const size_t wire_cap = 8192u;
    char* wire = (char*)malloc(wire_cap);
    if (!wire) {
        free_header_pairs(hdrs, hdr_count);
        if (hdrs_crlf) { secure_zero_mem(hdrs_crlf, strlen(hdrs_crlf)); free(hdrs_crlf); }
        secure_zero_mem(hdr_buf, hdr_len);
        free(hdr_buf);
        return SALUS_NET_ERR_IO;
    }

    if (is_chunked) {
        BoundedChunkCtx cctx;
        memset(&cctx, 0, sizeof(cctx));
        err = ensure_body_cap_bounded(&body_buf, &body_cap, 1u, max_body_bytes);
        if (err == SALUS_NET_OK && rem_len > 0u) {
            err = feed_bounded_chunk_bytes(
                &cctx, rem_ptr, rem_len, &body_buf, &body_len, &body_cap, max_header_bytes, max_body_bytes);
        }
        secure_zero_mem(hdr_buf, hdr_len);
        free(hdr_buf);
        hdr_buf = NULL;
        while (err == SALUS_NET_OK && cctx.state != BCHUNK_DONE) {
            int step_to = 0, step_eof = 0;
            int n = drive_ssl_read_once_deadline(ssl, sfd, wire, (int)wire_cap, deadline_ms, &step_to, &step_eof);
            if (n > 0) {
                err = feed_bounded_chunk_bytes(
                    &cctx, wire, (size_t)n, &body_buf, &body_len, &body_cap, max_header_bytes, max_body_bytes);
            } else if (n == 0) {
                err = step_eof ? SALUS_NET_ERR_HTTP_PARSE : SALUS_NET_ERR_IO;
                break;
            } else {
                err = step_to ? SALUS_NET_ERR_TIMEOUT : SALUS_NET_ERR_IO;
                break;
            }
        }
        if (err == SALUS_NET_OK && cctx.state != BCHUNK_DONE) err = SALUS_NET_ERR_HTTP_PARSE;
        if (cctx.line) { secure_zero_mem(cctx.line, cctx.line_cap); free(cctx.line); }
    } else if (has_cl) {
        if (rem_len > expected_cl) {
            err = SALUS_NET_ERR_HTTP_PARSE;
        } else {
            err = ensure_body_cap_bounded(&body_buf, &body_cap, rem_len + 1u, max_body_bytes);
            if (err == SALUS_NET_OK && rem_len > 0u) {
                memcpy(body_buf, rem_ptr, rem_len);
                body_len = rem_len;
            }
        }
        secure_zero_mem(hdr_buf, hdr_len);
        free(hdr_buf);
        hdr_buf = NULL;
        while (err == SALUS_NET_OK && body_len < expected_cl) {
            int step_to = 0, step_eof = 0;
            int n = drive_ssl_read_once_deadline(ssl, sfd, wire, (int)wire_cap, deadline_ms, &step_to, &step_eof);
            if (n > 0) {
                if ((size_t)n > expected_cl - body_len) {
                    err = SALUS_NET_ERR_HTTP_PARSE;
                    break;
                }
                err = ensure_body_cap_bounded(&body_buf, &body_cap, body_len + (size_t)n + 1u, max_body_bytes);
                if (err != SALUS_NET_OK) break;
                memcpy(body_buf + body_len, wire, (size_t)n);
                body_len += (size_t)n;
            } else if (n == 0) {
                err = step_eof ? SALUS_NET_ERR_HTTP_PARSE : SALUS_NET_ERR_IO;
                break;
            } else {
                err = step_to ? SALUS_NET_ERR_TIMEOUT : SALUS_NET_ERR_IO;
                break;
            }
        }
        if (err == SALUS_NET_OK && body_len == expected_cl && SSL_pending(ssl) > 0) {
            char extra_probe = 0;
            int step_to = 0, step_eof = 0;
            int pn = drive_ssl_read_once_deadline(ssl, sfd, &extra_probe, 1, deadline_ms, &step_to, &step_eof);
            if (pn > 0) err = SALUS_NET_ERR_HTTP_PARSE;
        }
    } else {
        if (rem_len > max_body_bytes) {
            err = SALUS_NET_ERR_BODY_TOO_LARGE;
        } else {
            err = ensure_body_cap_bounded(&body_buf, &body_cap, rem_len + 1u, max_body_bytes);
            if (err == SALUS_NET_OK && rem_len > 0u) {
                memcpy(body_buf, rem_ptr, rem_len);
                body_len = rem_len;
            }
        }
        secure_zero_mem(hdr_buf, hdr_len);
        free(hdr_buf);
        hdr_buf = NULL;
        while (err == SALUS_NET_OK) {
            size_t avail_budget = max_body_bytes - body_len;
            size_t want = avail_budget > 0u ? (avail_budget < wire_cap ? avail_budget : wire_cap) : 1u;
            int step_to = 0, step_eof = 0;
            int n = drive_ssl_read_once_deadline(ssl, sfd, wire, (int)want, deadline_ms, &step_to, &step_eof);
            if (n > 0) {
                if (avail_budget == 0u || (size_t)n > avail_budget) {
                    err = SALUS_NET_ERR_BODY_TOO_LARGE;
                    break;
                }
                err = ensure_body_cap_bounded(&body_buf, &body_cap, body_len + (size_t)n + 1u, max_body_bytes);
                if (err != SALUS_NET_OK) break;
                memcpy(body_buf + body_len, wire, (size_t)n);
                body_len += (size_t)n;
            } else if (n == 0) {
                if (!step_eof) err = SALUS_NET_ERR_IO;
                break;
            } else {
                err = step_to ? SALUS_NET_ERR_TIMEOUT : SALUS_NET_ERR_IO;
                break;
            }
        }
    }
    secure_zero_mem(wire, wire_cap);
    free(wire);
    if (hdr_buf) { secure_zero_mem(hdr_buf, hdr_len); free(hdr_buf); }

    if (err != SALUS_NET_OK) {
        free_resp_payload(body_buf, body_cap, NULL, hdrs, hdr_count, hdrs_crlf);
        return err;
    }
    body_buf[body_len] = '\0';
    int utf8_ok = is_valid_utf8_no_nul(body_buf, body_len);
    if (!allow_binary && !utf8_ok) {
        free_resp_payload(body_buf, body_cap, NULL, hdrs, hdr_count, hdrs_crlf);
        return SALUS_NET_ERR_HTTP_PARSE;
    }
    if (!allow_binary) {
        for (size_t i = 0u; i < body_len; ++i) {
            if (body_buf[i] == 0u) {
                free_resp_payload(body_buf, body_cap, NULL, hdrs, hdr_count, hdrs_crlf);
                return SALUS_NET_ERR_HTTP_PARSE;
            }
        }
    }
    return alloc_resp_slot_ex(status, body_buf, body_len, utf8_ok, hdrs, hdr_count, hdrs_crlf);
}

static int32_t https_request_bounded_impl(
    const char* method,
    const char* host,
    int32_t port,
    const char* path,
    const char* content_type,
    const char* extra_headers_crlf,
    const char* bearer_token_secret,
    const char* body_or_hex,
    int32_t binary_body,
    const char* ca_pem,
    const char* client_cert_pem,
    const char* client_key_pem,
    int32_t tls_profile,
    int32_t max_header_bytes,
    int32_t max_response_body_bytes,
    int32_t timeout_ms) {
    if (!method || method[0] == '\0' || !host || host[0] == '\0' || !path || path[0] == '\0' ||
        !ca_pem || ca_pem[0] == '\0' || port < 1 || port > 65535 || !valid_timeout(timeout_ms) ||
        max_header_bytes < 1 || max_header_bytes > MAX_IO_BYTES ||
        max_response_body_bytes < 0 || max_response_body_bytes > MAX_IO_BYTES) {
        return SALUS_NET_ERR_INVALID;
    }
    if (tls_profile != SALUS_TLS_PROFILE_TLS13 && tls_profile != SALUS_TLS_PROFILE_TLS12_MIN) {
        return SALUS_NET_ERR_INVALID;
    }
    size_t req_len = 0u;
    char* req = build_http_request_bytes_ex(
        method, host, port, path, content_type, extra_headers_crlf,
        bearer_token_secret, body_or_hex, binary_body != 0, &req_len);
    if (!req) return SALUS_NET_ERR_INVALID;

    int64_t deadline_ms = monotonic_now_ms() + (int64_t)timeout_ms;
    int32_t stream = tls_connect_deadline(
        host, port, ca_pem, client_cert_pem, client_key_pem, tls_profile, deadline_ms);
    if (stream < 1) {
        secure_zero_mem(req, req_len);
        free(req);
        return stream;
    }

    pthread_mutex_lock(&g_net_mu);
    TlsSlot* slot = get_tls_slot_locked(stream);
    SSL* ssl = (slot && !slot->is_listener && slot->ssl) ? slot->ssl : NULL;
    int idx = (stream & 0xFF) - 1;
    int sfd = ssl ? slot->fd : -1;
    if (ssl) slot->active_ops += 1;
    pthread_mutex_unlock(&g_net_mu);
    if (!ssl) {
        secure_zero_mem(req, req_len);
        free(req);
        salus_rt_tls_close(stream);
        return SALUS_NET_ERR_NOT_FOUND;
    }

    pthread_mutex_lock(&g_tls_io_mu[idx]);
    int32_t wrc = ssl_write_all_deadline(ssl, sfd, req, req_len, deadline_ms);
    secure_zero_mem(req, req_len);
    free(req);
    int32_t rc = wrc;
    if (wrc >= 0) {
        rc = read_bounded_https_response(
            ssl, sfd, is_method_head(method), binary_body != 0,
            (size_t)max_header_bytes, (size_t)max_response_body_bytes, deadline_ms);
    }
    pthread_mutex_unlock(&g_tls_io_mu[idx]);
    release_tls_op_and_maybe_free(stream);
    salus_rt_tls_close(stream);
    return rc;
}

int32_t salus_rt_http_request(
    const char* method,
    const char* host,
    int32_t port,
    const char* path,
    const char* content_type,
    const char* body,
    int32_t timeout_ms) {
    return http_request_impl(method, host, port, path, content_type, NULL, body, 0, timeout_ms);
}

int32_t salus_rt_http_request_ex(
    const char* method,
    const char* host,
    int32_t port,
    const char* path,
    const char* content_type,
    const char* extra_headers_crlf,
    const char* body_or_hex,
    int32_t binary_body,
    int32_t timeout_ms) {
    return http_request_impl(
        method, host, port, path, content_type, extra_headers_crlf, body_or_hex, binary_body, timeout_ms);
}

int32_t salus_rt_https_request(
    const char* method,
    const char* host,
    int32_t port,
    const char* path,
    const char* content_type,
    const char* body,
    const char* ca_pem,
    const char* client_cert_pem,
    const char* client_key_pem,
    int32_t timeout_ms) {
    return https_request_impl(
        method, host, port, path, content_type, NULL, body, 0,
        ca_pem, client_cert_pem, client_key_pem, SALUS_TLS_PROFILE_TLS13, timeout_ms);
}

int32_t salus_rt_https_request_ex(
    const char* method,
    const char* host,
    int32_t port,
    const char* path,
    const char* content_type,
    const char* extra_headers_crlf,
    const char* body_or_hex,
    int32_t binary_body,
    const char* ca_pem,
    const char* client_cert_pem,
    const char* client_key_pem,
    int32_t timeout_ms) {
    return https_request_impl(
        method, host, port, path, content_type, extra_headers_crlf, body_or_hex, binary_body,
        ca_pem, client_cert_pem, client_key_pem, SALUS_TLS_PROFILE_TLS13, timeout_ms);
}

int32_t salus_rt_https_request_profile(
    const char* method,
    const char* host,
    int32_t port,
    const char* path,
    const char* content_type,
    const char* extra_headers_crlf,
    const char* body_or_hex,
    int32_t binary_body,
    const char* ca_pem,
    const char* client_cert_pem,
    const char* client_key_pem,
    int32_t tls_profile,
    int32_t timeout_ms) {
    return https_request_impl(
        method, host, port, path, content_type, extra_headers_crlf, body_or_hex, binary_body,
        ca_pem, client_cert_pem, client_key_pem, tls_profile, timeout_ms);
}

int32_t salus_rt_https_request_bounded_secret(
    const char* method,
    const char* host,
    int32_t port,
    const char* path,
    const char* content_type,
    const char* extra_headers_crlf,
    const char* bearer_token_secret,
    const char* body_or_hex,
    int32_t binary_body,
    const char* ca_pem,
    const char* client_cert_pem,
    const char* client_key_pem,
    int32_t tls_profile,
    int32_t max_header_bytes,
    int32_t max_response_body_bytes,
    int32_t timeout_ms) {
    return https_request_bounded_impl(
        method, host, port, path, content_type, extra_headers_crlf, bearer_token_secret,
        body_or_hex, binary_body, ca_pem, client_cert_pem, client_key_pem, tls_profile,
        max_header_bytes, max_response_body_bytes, timeout_ms);
}

int32_t salus_rt_http_response_status(int32_t resp_handle) {
    pthread_mutex_lock(&g_net_mu);
    HttpRespSlot* s = get_resp_slot_locked(resp_handle);
    int32_t rc = s ? s->status : SALUS_NET_ERR_NOT_FOUND;
    pthread_mutex_unlock(&g_net_mu);
    return rc;
}

const char* salus_rt_http_response_body(int32_t resp_handle) {
    pthread_mutex_lock(&g_net_mu);
    HttpRespSlot* s = get_resp_slot_locked(resp_handle);
    const char* body = (s && s->body_text) ? net_copy_thread_local(s->body_text) : "";
    pthread_mutex_unlock(&g_net_mu);
    return body;
}

const char* salus_rt_http_response_header(int32_t resp_handle, const char* name) {
    if (!name || name[0] == '\0') return "";
    size_t want_len = strlen(name);
    char* name_lower = (char*)malloc(want_len + 1u);
    if (!name_lower) return "";
    for (size_t i = 0u; i < want_len; ++i) {
        char c = name[i];
        name_lower[i] = (c >= 'A' && c <= 'Z') ? (char)(c - 'A' + 'a') : c;
    }
    name_lower[want_len] = '\0';

    pthread_mutex_lock(&g_net_mu);
    HttpRespSlot* s = get_resp_slot_locked(resp_handle);
    const char* res = "";
    if (s && s->headers) {
        for (size_t i = 0u; i < s->header_count; ++i) {
            if (ci_ascii_eq(s->headers[i].name, strlen(s->headers[i].name), name_lower)) {
                res = net_copy_thread_local(s->headers[i].value);
                break;
            }
        }
    }
    pthread_mutex_unlock(&g_net_mu);
    free(name_lower);
    return res;
}

const char* salus_rt_http_response_headers(int32_t resp_handle) {
    pthread_mutex_lock(&g_net_mu);
    HttpRespSlot* s = get_resp_slot_locked(resp_handle);
    const char* out = (s && s->headers_crlf) ? net_copy_thread_local(s->headers_crlf) : "";
    pthread_mutex_unlock(&g_net_mu);
    return out;
}

int32_t salus_rt_http_response_body_len(int32_t resp_handle) {
    pthread_mutex_lock(&g_net_mu);
    HttpRespSlot* s = get_resp_slot_locked(resp_handle);
    int32_t rc = s ? (int32_t)s->body_len : SALUS_NET_ERR_NOT_FOUND;
    pthread_mutex_unlock(&g_net_mu);
    return rc;
}

const char* salus_rt_http_response_body_hex(int32_t resp_handle) {
    static const char kHex[] = "0123456789abcdef";
    pthread_mutex_lock(&g_net_mu);
    HttpRespSlot* s = get_resp_slot_locked(resp_handle);
    if (!s || !s->body_bytes || s->body_len == 0u) {
        pthread_mutex_unlock(&g_net_mu);
        return "";
    }
    char* hex_out = net_alloc_thread_local(s->body_len * 2u + 1u);
    if (!hex_out) {
        pthread_mutex_unlock(&g_net_mu);
        return "";
    }
    for (size_t i = 0u; i < s->body_len; ++i) {
        hex_out[i * 2u] = kHex[(s->body_bytes[i] >> 4) & 0x0Fu];
        hex_out[i * 2u + 1u] = kHex[s->body_bytes[i] & 0x0Fu];
    }
    hex_out[s->body_len * 2u] = '\0';
    pthread_mutex_unlock(&g_net_mu);
    return hex_out;
}

int32_t salus_rt_http_response_close(int32_t resp_handle) {
    pthread_mutex_lock(&g_net_mu);
    HttpRespSlot* s = get_resp_slot_locked(resp_handle);
    if (!s) {
        pthread_mutex_unlock(&g_net_mu);
        return SALUS_NET_ERR_NOT_FOUND;
    }
    uint8_t* body_bytes = s->body_bytes;
    size_t body_len = s->body_len;
    char* body_text = s->body_text;
    HttpHeaderPair* headers = s->headers;
    size_t header_count = s->header_count;
    char* headers_crlf = s->headers_crlf;
    uint32_t prev_gen = s->gen;
    memset(s, 0, sizeof(*s));
    s->gen = prev_gen;
    pthread_mutex_unlock(&g_net_mu);
    free_resp_payload(body_bytes, body_len, body_text, headers, header_count, headers_crlf);
    net_clear_thread_local_ret();
    return SALUS_NET_OK;
}

int32_t salus_rt_http_response_active_count(void) {
    pthread_mutex_lock(&g_net_mu);
    int32_t count = 0;
    for (int i = 0; i < MAX_RESP_SLOTS; ++i) {
        if (g_resp[i].in_use) count++;
    }
    pthread_mutex_unlock(&g_net_mu);
    return count;
}

int32_t salus_rt_http_send_response_ex(
    int32_t tls_stream_handle,
    int32_t status_code,
    const char* content_type,
    const char* extra_headers_crlf,
    const char* body_or_hex,
    int32_t binary_body,
    int32_t timeout_ms) {
    if (status_code < 100 || status_code > 599 || !valid_timeout(timeout_ms)) {
        return SALUS_NET_ERR_INVALID;
    }
    const char* ct = (content_type && content_type[0] != '\0') ? content_type : "application/json";
    if (has_crlf_or_ctl(ct, 0)) return SALUS_NET_ERR_INVALID;
    char* extra_canon = NULL;
    size_t extra_len = 0u;
    int32_t hrc = parse_extra_headers_canonical_ex(extra_headers_crlf, 1, 0, &extra_canon, &extra_len);
    if (hrc != SALUS_NET_OK) return hrc;

    uint8_t* decoded_bin = NULL;
    size_t blen = 0u;
    const uint8_t* body_ptr = NULL;
    if (binary_body != 0) {
        int drc = decode_hex_bytes(body_or_hex, &decoded_bin, &blen);
        if (drc != SALUS_NET_OK) {
            free(extra_canon);
            return drc;
        }
        body_ptr = decoded_bin;
    } else {
        const char* b = body_or_hex ? body_or_hex : "";
        blen = strlen(b);
        if (blen > (size_t)MAX_IO_BYTES) {
            free(extra_canon);
            return SALUS_NET_ERR_INVALID;
        }
        body_ptr = (const uint8_t*)b;
    }
    int bodyless = (status_code >= 100 && status_code <= 199) || status_code == 204 || status_code == 304;
    if (bodyless && blen > 0u) {
        free(extra_canon);
        free(decoded_bin);
        return SALUS_NET_ERR_INVALID;
    }

    const char* reason = http_reason_phrase(status_code);
    size_t hdr_cap = extra_len + 256u + strlen(ct) + strlen(reason);
    char* hdr = (char*)malloc(hdr_cap);
    if (!hdr) {
        free(extra_canon);
        free(decoded_bin);
        return SALUS_NET_ERR_IO;
    }
    int hn = bodyless
        ? snprintf(hdr, hdr_cap, "HTTP/1.1 %d %s\r\n%sConnection: close\r\n\r\n", status_code, reason, extra_canon)
        : snprintf(
            hdr, hdr_cap,
            "HTTP/1.1 %d %s\r\nContent-Type: %s\r\n%sContent-Length: %zu\r\nConnection: close\r\n\r\n",
            status_code, reason, ct, extra_canon, blen);
    free(extra_canon);
    if (hn < 0 || (size_t)hn >= hdr_cap) {
        free(hdr);
        free(decoded_bin);
        return SALUS_NET_ERR_IO;
    }
    size_t hlen = (size_t)hn;
    if (blen > (size_t)MAX_IO_BYTES - hlen) {
        free(hdr);
        free(decoded_bin);
        return SALUS_NET_ERR_INVALID;
    }
    char* wire = (char*)malloc(hlen + blen);
    if (!wire) {
        free(hdr);
        free(decoded_bin);
        return SALUS_NET_ERR_IO;
    }
    memcpy(wire, hdr, hlen);
    if (blen > 0u && body_ptr) memcpy(wire + hlen, body_ptr, blen);
    free(hdr);
    free(decoded_bin);

    int32_t rc = tls_write_bytes_deadline(tls_stream_handle, wire, hlen + blen, timeout_ms);
    free(wire);
    return rc;
}

int32_t salus_rt_http_send_response(
    int32_t tls_stream_handle,
    int32_t status_code,
    const char* content_type,
    const char* body,
    int32_t timeout_ms) {
    return salus_rt_http_send_response_ex(tls_stream_handle, status_code, content_type, NULL, body, 0, timeout_ms);
}

#endif /* !SALUS_NET_PARSER_ONLY */
#if defined(SALUS_ENABLE_NET_FUZZ_HOOKS)
int32_t salus_rt_net_fuzz_parse_http_response(
    const char* raw,
    size_t raw_len,
    int32_t is_head,
    int32_t require_explicit_framing,
    int32_t* out_status) {
    if (!raw || raw_len > (size_t)MAX_IO_BYTES) {
        return SALUS_NET_ERR_INVALID;
    }
    char* buf = (char*)malloc(raw_len + 1u);
    if (!buf) return SALUS_NET_ERR_IO;
    if (raw_len > 0) memcpy(buf, raw, raw_len);
    buf[raw_len] = '\0';
    int32_t status = 0;
    uint8_t* body_bytes = NULL;
    size_t body_len = 0u;
    int body_utf8 = 0;
    HttpHeaderPair* hdrs = NULL;
    size_t hdr_count = 0u;
    char* hdrs_crlf = NULL;
    int rc = parse_http_response_ex(
        buf, raw_len, is_head != 0, require_explicit_framing != 0, 0,
        &status, &body_bytes, &body_len, &body_utf8, &hdrs, &hdr_count, &hdrs_crlf);
    free(buf);
    free(body_bytes);
    free_header_pairs(hdrs, hdr_count);
    free(hdrs_crlf);
    if (out_status) *out_status = status;
    return rc;
}

int32_t salus_rt_net_fuzz_build_http_request(
    const char* method,
    const char* host,
    int32_t port,
    const char* path,
    const char* content_type,
    const char* body) {
    if (!method || method[0] == '\0' || !host || host[0] == '\0' ||
        !path || path[0] == '\0' || port < 1 || port > 65535) {
        return SALUS_NET_ERR_INVALID;
    }
    size_t req_len = 0;
    char* req = build_http_request_bytes(method, host, port, path, content_type, NULL, body, 0, &req_len);
    if (!req) return SALUS_NET_ERR_INVALID;
    free(req);
    return SALUS_NET_OK;
}

int32_t salus_rt_net_fuzz_utf8_stream(
    const unsigned char* data,
    size_t len,
    size_t* out_valid,
    size_t* out_pending) {
    if (!data && len > 0) return SALUS_NET_ERR_INVALID;
    static const unsigned char empty_byte = 0;
    const unsigned char* ptr = data ? data : &empty_byte;
    size_t valid = 0;
    size_t pending = 0;
    int ok = validate_utf8_stream_prefix(ptr, len, &valid, &pending);
    if (out_valid) *out_valid = valid;
    if (out_pending) *out_pending = pending;
    return ok ? SALUS_NET_OK : SALUS_NET_ERR_HTTP_PARSE;
}

#endif /* SALUS_ENABLE_NET_FUZZ_HOOKS */
