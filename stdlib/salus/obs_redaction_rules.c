#include "obs_shim_internal.h"

SALUS_OBS_INTERNAL int obs_buf_append(ObsStrBuf* b, const char* s, size_t n) {
    if (!b) return 1;
    if (b->len + n + 1u > b->cap) {
        size_t ncap = b->cap == 0u ? 128u : b->cap;
        while (ncap < b->len + n + 1u) {
            if (ncap > SIZE_MAX / 2u) return 0;
            ncap *= 2u;
        }
        char* p = (char*)realloc(b->data, ncap);
        if (!p) return 0;
        b->data = p;
        b->cap = ncap;
    }
    if (n > 0u) memcpy(b->data + b->len, s, n);
    b->len += n;
    b->data[b->len] = '\0';
    return 1;
}

SALUS_OBS_INTERNAL int obs_buf_append_cstr(ObsStrBuf* b, const char* lit) {
    return obs_buf_append(b, lit, strlen(lit));
}

static int is_unicode_phi_letter(uint32_t cp) {
    if (cp < 0x80u) return isalpha((unsigned char)cp) != 0;
    if (cp == 0x00A0u) return 0;
    if (cp >= 0x2000u && cp <= 0x206Fu) return 0;
    if (cp >= 0x3000u && cp <= 0x303Fu) return 0;
    if ((cp >= 0xFF01u && cp <= 0xFF0Fu) || (cp >= 0xFF1Au && cp <= 0xFF20u)) return 0;
    return 1;
}

static int decode_utf8_cp(const unsigned char* s, size_t n, size_t pos, uint32_t* out_cp) {
    if (pos >= n) return 0;
    unsigned char b0 = s[pos];
    if (b0 < 0x80u) {
        *out_cp = b0;
        return 1;
    }
    if ((b0 & 0xE0u) == 0xC0u) {
        if (b0 < 0xC2u || pos + 1u >= n) return 0;
        unsigned char b1 = s[pos + 1u];
        if ((b1 & 0xC0u) != 0x80u) return 0;
        *out_cp = ((uint32_t)(b0 & 0x1Fu) << 6) | (uint32_t)(b1 & 0x3Fu);
        return 2;
    }
    if ((b0 & 0xF0u) == 0xE0u) {
        if (pos + 2u >= n) return 0;
        unsigned char b1 = s[pos + 1u];
        unsigned char b2 = s[pos + 2u];
        if ((b1 & 0xC0u) != 0x80u || (b2 & 0xC0u) != 0x80u) return 0;
        if (b0 == 0xE0u && b1 < 0xA0u) return 0;
        uint32_t cp = ((uint32_t)(b0 & 0x0Fu) << 12) | ((uint32_t)(b1 & 0x3Fu) << 6) | (uint32_t)(b2 & 0x3Fu);
        if (cp >= 0xD800u && cp <= 0xDFFFu) return 0;
        *out_cp = cp;
        return 3;
    }
    if ((b0 & 0xF8u) == 0xF0u) {
        if (b0 > 0xF4u || pos + 3u >= n) return 0;
        unsigned char b1 = s[pos + 1u];
        unsigned char b2 = s[pos + 2u];
        unsigned char b3 = s[pos + 3u];
        if ((b1 & 0xC0u) != 0x80u || (b2 & 0xC0u) != 0x80u || (b3 & 0xC0u) != 0x80u) return 0;
        uint32_t cp = ((uint32_t)(b0 & 0x07u) << 18) | ((uint32_t)(b1 & 0x3Fu) << 12) |
                      ((uint32_t)(b2 & 0x3Fu) << 6) | (uint32_t)(b3 & 0x3Fu);
        if (cp < 0x10000u || cp > 0x10FFFFu) return 0;
        *out_cp = cp;
        return 4;
    }
    return 0;
}

SALUS_OBS_INTERNAL int is_preceded_by_phi_letter(const char* s, size_t pos) {
    if (pos == 0u) return 0;
    const unsigned char* u = (const unsigned char*)s;
    size_t start = pos - 1u;
    size_t back = 0u;
    while (start > 0u && back < 3u && (u[start] & 0xC0u) == 0x80u) {
        --start;
        ++back;
    }
    uint32_t cp_before = 0u;
    int len_before = decode_utf8_cp(u, pos, start, &cp_before);
    return len_before > 0 && start + (size_t)len_before == pos && is_unicode_phi_letter(cp_before);
}

SALUS_OBS_INTERNAL int is_phi_apostrophe_inner(const char* s, size_t n, size_t pos) {
    if (pos == 0u || pos + 1u >= n || !is_preceded_by_phi_letter(s, pos)) return 0;
    const unsigned char* u = (const unsigned char*)s;
    uint32_t cp_after = 0u;
    int len_after = decode_utf8_cp(u, n, pos + 1u, &cp_after);
    return len_after > 0 && is_unicode_phi_letter(cp_after);
}

SALUS_OBS_INTERNAL int is_phi_stop_delim(char ch) {
    return ch == ',' || ch == ';' || ch == '|' || ch == '}' || ch == ']' || ch == ')' ||
           ch == '\r' || ch == '\n';
}

SALUS_OBS_INTERNAL size_t match_escaped_htab_unit(const char* s, size_t n, size_t pos) {
    if (pos >= n || s[pos] != '\\') return 0u;
    size_t bs = pos;
    while (bs < n && s[bs] == '\\') ++bs;
    if (bs >= n) return 0u;
    if (s[bs] == 't') return (bs - pos) + 1u;
    if ((s[bs] == 'u' || s[bs] == 'U') && bs + 4u < n &&
        s[bs + 1u] == '0' && s[bs + 2u] == '0' &&
        ((s[bs + 3u] == '0' && s[bs + 4u] == '9') ||
         (s[bs + 3u] == '2' && s[bs + 4u] == '0'))) {
        return (bs - pos) + 5u;
    }
    return 0u;
}

SALUS_OBS_INTERNAL size_t match_auth_scheme_sep(const char* s, size_t n, size_t pos) {
    if (pos >= n) return 0u;
    if (s[pos] == ' ' || s[pos] == '\t') return 1u;
    return match_escaped_htab_unit(s, n, pos);
}

SALUS_OBS_INTERNAL size_t match_spaced_ssn_at(const char* s, size_t n, size_t pos) {
    size_t p = pos;
    if (p + 3u > n) return 0u;
    for (size_t k = 0u; k < 3u; ++k) {
        if (!isdigit((unsigned char)s[p++])) return 0u;
    }
    size_t ws1 = 0u;
    while (p < n) {
        if (s[p] == ' ' || s[p] == '\t') {
            ++p;
            ++ws1;
        } else {
            size_t step = match_escaped_htab_unit(s, n, p);
            if (step == 0u) break;
            p += step;
            ++ws1;
        }
    }
    if (ws1 == 0u || p + 2u > n) return 0u;
    for (size_t k = 0u; k < 2u; ++k) {
        if (!isdigit((unsigned char)s[p++])) return 0u;
    }
    size_t ws2 = 0u;
    while (p < n) {
        if (s[p] == ' ' || s[p] == '\t') {
            ++p;
            ++ws2;
        } else {
            size_t step = match_escaped_htab_unit(s, n, p);
            if (step == 0u) break;
            p += step;
            ++ws2;
        }
    }
    if (ws2 == 0u || p + 4u > n) return 0u;
    for (size_t k = 0u; k < 4u; ++k) {
        if (!isdigit((unsigned char)s[p++])) return 0u;
    }
    if (p < n && isalnum((unsigned char)s[p])) return 0u;
    return p - pos;
}

SALUS_OBS_INTERNAL int is_phi_next_field(const char* s, size_t n, size_t pos) {
    size_t k = pos;
    while (k < n && (isalnum((unsigned char)s[k]) || s[k] == '_' || s[k] == '.' || s[k] == '-')) {
        ++k;
    }
    return (k > pos && k < n && s[k] == '=') ||
           ci_starts_with(s + pos, n - pos, "phi:", 4) ||
           (ci_starts_with(s + pos, n - pos, "bearer", 6) &&
            match_auth_scheme_sep(s, n, pos + 6u) > 0u) ||
           (ci_starts_with(s + pos, n - pos, "basic", 5) &&
            match_auth_scheme_sep(s, n, pos + 5u) > 0u) ||
           ci_starts_with(s + pos, n - pos, "pid|", 4) ||
           ci_starts_with(s + pos, n - pos, "nk1|", 4);
}

SALUS_OBS_INTERNAL int is_phi_boundary_after_quote(const char* s, size_t n, size_t pos) {
    if (pos >= n || is_phi_stop_delim(s[pos])) return 1;
    if (s[pos] == ' ' || s[pos] == '\t') {
        size_t next = pos;
        while (next < n && (s[next] == ' ' || s[next] == '\t')) ++next;
        return next >= n || is_phi_stop_delim(s[next]) || is_phi_next_field(s, n, next);
    }
    return 0;
}

SALUS_OBS_INTERNAL int is_phi_strict_outer_close(const char* s, size_t n, size_t pos) {
    if (pos >= n) return 1;
    char ch = s[pos];
    if (ch == '\r' || ch == '\n') return 1;
    if (ch == '}' || ch == ']' || ch == ')') {
        size_t next = pos;
        while (next < n && (s[next] == '}' || s[next] == ']' || s[next] == ')' ||
                            s[next] == ' ' || s[next] == '\t')) {
            ++next;
        }
        if (next >= n || s[next] == '\r' || s[next] == '\n' ||
            is_phi_next_field(s, n, next)) {
            return 1;
        }
        if (s[next] == ',' || s[next] == ';' || s[next] == '|') {
            ++next;
            while (next < n && (s[next] == ' ' || s[next] == '\t')) ++next;
            return next >= n || s[next] == '\r' || s[next] == '\n' ||
                   is_phi_next_field(s, n, next);
        }
        return 0;
    }
    if (ch == ' ' || ch == '\t') {
        size_t next = pos;
        while (next < n && (s[next] == ' ' || s[next] == '\t')) ++next;
        return next >= n || s[next] == '\r' || s[next] == '\n' ||
               ((s[next] == '}' || s[next] == ']' || s[next] == ')') &&
                is_phi_strict_outer_close(s, n, next)) ||
               is_phi_next_field(s, n, next);
    }
    if (ch == ',' || ch == ';' || ch == '|') {
        size_t next = pos + 1u;
        while (next < n && (s[next] == ' ' || s[next] == '\t')) ++next;
        return next >= n || s[next] == '\r' || s[next] == '\n' ||
               ((s[next] == '}' || s[next] == ']' || s[next] == ')') &&
                is_phi_strict_outer_close(s, n, next)) ||
               is_phi_next_field(s, n, next);
    }
    return 0;
}

static int has_structured_json_sensitive_key_at_impl(const char* s, size_t n, size_t pos, int allow_tail);

static int is_sensitive_field_start_impl(const char* s, size_t n, size_t pos, int allow_tail) {
    return ci_starts_with(s + pos, n - pos, "phi:", 4) ||
           ci_starts_with(s + pos, n - pos, "patientname=", 12) ||
           ci_starts_with(s + pos, n - pos, "patient_name=", 13) ||
           ci_starts_with(s + pos, n - pos, "pid|", 4) ||
           ci_starts_with(s + pos, n - pos, "nk1|", 4) ||
           (ci_starts_with(s + pos, n - pos, "bearer", 6) &&
            match_auth_scheme_sep(s, n, pos + 6u) > 0u) ||
           (ci_starts_with(s + pos, n - pos, "basic", 5) &&
            match_auth_scheme_sep(s, n, pos + 5u) > 0u) ||
           ci_starts_with(s + pos, n - pos, "ssn=", 4) ||
           ci_starts_with(s + pos, n - pos, "rrn=", 4) ||
           ci_starts_with(s + pos, n - pos, "rrn:", 4) ||
           has_structured_json_sensitive_key_at_impl(s, n, pos, allow_tail);
}

SALUS_OBS_INTERNAL size_t match_escaped_ws_unit(const char* s, size_t n, size_t pos) {
    if (pos >= n || s[pos] != '\\') return 0u;
    size_t bs = pos;
    while (bs < n && s[bs] == '\\') ++bs;
    if (bs >= n) return 0u;
    if (s[bs] == 'r' || s[bs] == 'n' || s[bs] == 't' || s[bs] == 'f') {
        return (bs - pos) + 1u;
    }
    if ((s[bs] == 'u' || s[bs] == 'U') && bs + 4u < n &&
        s[bs + 1u] == '0' && s[bs + 2u] == '0') {
        char h = (char)tolower((unsigned char)s[bs + 4u]);
        if ((s[bs + 3u] == '0' && (h == '9' || h == 'a' || h == 'c' || h == 'd')) ||
            (s[bs + 3u] == '2' && h == '0')) {
            return (bs - pos) + 5u;
        }
    }
    return 0u;
}

SALUS_OBS_INTERNAL int is_hl7_start_boundary_at(const char* s, size_t n, size_t pos) {
    (void)n;
    if (pos == 0u) return 1;
    char prev = s[pos - 1u];
    char prev_l = (char)tolower((unsigned char)prev);
    return prev == '\r' || prev == '\n' || isspace((unsigned char)prev) ||
           prev == ';' || prev == ',' || prev == '|' || prev == '}' ||
           prev == ']' || prev == ')' || prev == '"' || prev == '\'' ||
           prev == '=' || prev == ':' || prev == '(' || prev == '[' || prev == '{' ||
           (pos >= 2u && s[pos - 2u] == '\\' &&
            (prev == 'r' || prev == 'n' || prev == 't' || prev == 'f')) ||
           (pos >= 6u && s[pos - 6u] == '\\' &&
            (s[pos - 5u] == 'u' || s[pos - 5u] == 'U') &&
            s[pos - 4u] == '0' && s[pos - 3u] == '0' &&
            ((s[pos - 2u] == '0' &&
              (prev_l == '9' || prev_l == 'a' || prev_l == 'c' || prev_l == 'd')) ||
             (s[pos - 2u] == '2' && prev_l == '0')));
}

static int is_restart_sensitive_field_at_impl(const char* s, size_t n, size_t pos, int allow_tail) {
    if (pos >= n || !is_sensitive_field_start_impl(s, n, pos, allow_tail)) return 0;
    if (ci_starts_with(s + pos, n - pos, "pid|", 4) ||
        ci_starts_with(s + pos, n - pos, "nk1|", 4)) {
        return is_hl7_start_boundary_at(s, n, pos);
    }
    return 1;
}

SALUS_OBS_INTERNAL int is_restart_sensitive_field_at(const char* s, size_t n, size_t pos) {
    return is_restart_sensitive_field_at_impl(s, n, pos, 1);
}

SALUS_OBS_INTERNAL int is_escaped_ws_sensitive_at(const char* s, size_t n, size_t pos, size_t* checked_end) {
    if (pos >= n || s[pos] != '\\') return 0;
    if (checked_end && pos < *checked_end) return 0;
    size_t k = pos;
    int saw_esc = 0;
    while (k < n) {
        if (s[k] == '\\') {
            size_t step = match_escaped_ws_unit(s, n, k);
            if (step > 0u) {
                k += step;
                saw_esc = 1;
                continue;
            }
            break;
        }
        if (saw_esc && (s[k] == ' ' || s[k] == '\t')) {
            ++k;
            continue;
        }
        break;
    }
    if (!saw_esc) {
        if (checked_end) {
            size_t bs = pos;
            while (bs < n && s[bs] == '\\') ++bs;
            if (bs > *checked_end) *checked_end = bs;
        }
        return 0;
    }
    if (k < n && is_restart_sensitive_field_at(s, n, k)) {
        return 1;
    }
    if (checked_end && k > *checked_end) {
        *checked_end = k;
    }
    return 0;
}

static int is_json_key_at(const char* s, size_t n, size_t pos) {
    if (pos >= n || (s[pos] != '"' && s[pos] != '\'')) return 0;
    const char q = s[pos];
    size_t j = pos + 1u;
    size_t len = 0u;
    while (j < n && s[j] != '\r' && s[j] != '\n' && s[j] != '|') {
        if (s[j] == '\\' && j + 1u < n && s[j + 1u] != '\r' && s[j + 1u] != '\n') {
            j += 2u;
            ++len;
            continue;
        }
        if (s[j] == q) {
            if (len == 0u) return 0;
            ++j;
            while (j < n && (s[j] == ' ' || s[j] == '\t')) ++j;
            return j < n && s[j] == ':';
        }
        ++j;
        ++len;
    }
    return 0;
}

static int is_hl7_bracket_close(const char* s, size_t n, size_t pos) {
    size_t next = pos;
    while (next < n && (s[next] == '}' || s[next] == ']' || s[next] == ')' ||
                        s[next] == ' ' || s[next] == '\t')) {
        ++next;
    }
    if (next >= n || s[next] == '\r' || s[next] == '\n' ||
        is_phi_next_field(s, n, next)) {
        return 1;
    }
    if (s[next] == ',' || s[next] == ';') {
        ++next;
        while (next < n && (s[next] == ' ' || s[next] == '\t')) ++next;
        return next >= n || s[next] == '\r' || s[next] == '\n' ||
               is_phi_next_field(s, n, next) || is_json_key_at(s, n, next);
    }
    return 0;
}

static int is_hl7_comma_close(const char* s, size_t n, size_t pos) {
    size_t next = pos + 1u;
    while (next < n && (s[next] == ' ' || s[next] == '\t')) ++next;
    return next >= n || s[next] == '\r' || s[next] == '\n' ||
           ((s[next] == '}' || s[next] == ']' || s[next] == ')') &&
            is_hl7_bracket_close(s, n, next)) ||
           is_phi_next_field(s, n, next) ||
           is_json_key_at(s, n, next);
}

SALUS_OBS_INTERNAL int is_hl7_outer_quote_close(const char* s, size_t n, size_t pos) {
    if (pos >= n || s[pos] == '\r' || s[pos] == '\n') return 1;
    if (s[pos] == '}' || s[pos] == ']' || s[pos] == ')') {
        return is_hl7_bracket_close(s, n, pos);
    }
    if (s[pos] == ' ' || s[pos] == '\t') {
        size_t next = pos;
        while (next < n && (s[next] == ' ' || s[next] == '\t')) ++next;
        if (next < n && (s[next] == ',' || s[next] == ';')) {
            return is_hl7_comma_close(s, n, next);
        }
        return next >= n || s[next] == '\r' || s[next] == '\n' ||
               ((s[next] == '}' || s[next] == ']' || s[next] == ')') &&
                is_hl7_bracket_close(s, n, next)) ||
               is_phi_next_field(s, n, next);
    }
    if (s[pos] == ',' || s[pos] == ';') {
        return is_hl7_comma_close(s, n, pos);
    }
    return 0;
}

SALUS_OBS_INTERNAL int is_closing_line_quote_at(const char* s, size_t n, size_t pos, char line_quote) {
    if (line_quote == '\0' || pos >= n || s[pos] != line_quote) return 0;
    size_t qrun = 1u;
    while (pos + qrun < n && s[pos + qrun] == line_quote) ++qrun;
    const size_t after = pos + qrun;
    if ((qrun % 2u) == 1u) {
        return after >= n || isspace((unsigned char)s[after]) || is_phi_stop_delim(s[after]);
    }
    return after >= n || s[after] == '\r' || s[after] == '\n' || is_phi_stop_delim(s[after]);
}

SALUS_OBS_INTERNAL int is_esc_outer_close_boundary(const char* s, size_t n, size_t pos, char line_quote) {
    if (pos >= n || s[pos] == '\r' || s[pos] == '\n' || is_phi_stop_delim(s[pos]) ||
        is_closing_line_quote_at(s, n, pos, line_quote) ||
        is_phi_boundary_after_quote(s, n, pos)) {
        return 1;
    }
    if ((s[pos] == '.' || s[pos] == '!' || s[pos] == '?') &&
        (pos + 1u >= n || isspace((unsigned char)s[pos + 1u]) ||
         is_phi_stop_delim(s[pos + 1u]) ||
         is_closing_line_quote_at(s, n, pos + 1u, line_quote))) {
        return 1;
    }
    return 0;
}

SALUS_OBS_INTERNAL int is_esc_strict_outer_close_boundary(const char* s, size_t n, size_t pos, char line_quote) {
    if (pos >= n || s[pos] == '\r' || s[pos] == '\n' ||
        is_closing_line_quote_at(s, n, pos, line_quote) ||
        is_phi_strict_outer_close(s, n, pos)) {
        return 1;
    }
    if ((s[pos] == '.' || s[pos] == '!' || s[pos] == '?') &&
        (pos + 1u >= n || is_closing_line_quote_at(s, n, pos + 1u, line_quote) ||
         is_phi_strict_outer_close(s, n, pos + 1u))) {
        return 1;
    }
    return 0;
}

SALUS_OBS_INTERNAL int is_kv_assignment_at(const char* s, size_t n, size_t pos, char line_quote,
                               size_t* esc_checked_end) {
    size_t k = pos;
    while (k < n && (isalnum((unsigned char)s[k]) || s[k] == '_' || s[k] == '.' || s[k] == '-')) {
        ++k;
    }
    if (k == pos || k >= n || s[k] != '=') return 0;
    size_t v = k + 1u;
    if (v >= n || s[v] == '=' || isspace((unsigned char)s[v]) || is_phi_stop_delim(s[v]) ||
        match_escaped_ws_unit(s, n, v) > 0u) {
        return 0;
    }
    size_t p = v;
    int saw_quote = 0;
    char first_q = '\0';
    size_t first_bs = 0u;
    while (p < n) {
        if (s[p] == '"' || s[p] == '\'') {
            if (!saw_quote) { first_q = s[p]; first_bs = 0u; }
            saw_quote = 1;
            ++p;
            continue;
        }
        if (s[p] == '\\') {
            size_t bs = 0u;
            while (p + bs < n && s[p + bs] == '\\') ++bs;
            if (p + bs < n &&
                (((bs % 2u) == 1u && (s[p + bs] == '"' || s[p + bs] == '\'')) ||
                 ((bs % 2u) == 0u && bs >= 2u && line_quote != '\'' && s[p + bs] == '\''))) {
                if (!saw_quote) { first_q = s[p + bs]; first_bs = bs; }
                saw_quote = 1;
                p += bs + 1u;
                continue;
            }
        }
        break;
    }
    if (!saw_quote) {
        size_t u = v;
        while (u < n && (s[u] == '.' || s[u] == '!' || s[u] == '?' || s[u] == ':')) ++u;
        if (u > v) {
            int at_quote_end = (u < n && (s[u] == '"' || s[u] == '\''));
            if (!at_quote_end && u < n && s[u] == '\\') {
                size_t qbs = 0u;
                while (u + qbs < n && s[u + qbs] == '\\') ++qbs;
                if (qbs > 0u && u + qbs < n && (s[u + qbs] == '"' || s[u + qbs] == '\'')) {
                    at_quote_end = 1;
                }
            }
            if (at_quote_end || u >= n || isspace((unsigned char)s[u]) || is_phi_stop_delim(s[u]) ||
                match_escaped_ws_unit(s, n, u) > 0u ||
                is_closing_line_quote_at(s, n, u, line_quote) ||
                is_restart_sensitive_field_at(s, n, u)) {
                return 0;
            }
        }
        return 1;
    }
    if (p >= n || isspace((unsigned char)s[p]) || is_phi_stop_delim(s[p]) ||
        match_escaped_ws_unit(s, n, p) > 0u ||
        is_restart_sensitive_field_at(s, n, p) ||
        s[p] == '.' || s[p] == '!' || s[p] == '?' || s[p] == ':') {
        return 0;
    }
    size_t qscan = p;
    while (qscan < n && s[qscan] != '\r' && s[qscan] != '\n') {
        if (is_phi_stop_delim(s[qscan]) ||
            is_escaped_ws_sensitive_at(s, n, qscan, esc_checked_end) ||
            is_restart_sensitive_field_at(s, n, qscan)) {
            return 0;
        }
        if (first_bs > 0u) {
            if (line_quote != '\0' && s[qscan] == line_quote &&
                is_closing_line_quote_at(s, n, qscan, line_quote)) {
                return 0;
            }
            if (s[qscan] == '\\') {
                size_t cbs = 0u;
                while (qscan + cbs < n && s[qscan + cbs] == '\\') ++cbs;
                if ((cbs % 2u) == (first_bs % 2u) && cbs >= first_bs && qscan + cbs < n &&
                    s[qscan + cbs] == first_q) {
                    return 1;
                }
                if ((cbs % 2u) == 0u) { qscan += cbs; continue; }
                if (qscan + cbs < n && s[qscan + cbs] != '\r' && s[qscan + cbs] != '\n') {
                    qscan += cbs + 1u;
                } else {
                    qscan += cbs;
                }
                continue;
            }
            if (line_quote != '\0' && s[qscan] == line_quote) {
                size_t qr = 1u;
                while (qscan + qr < n && s[qscan + qr] == line_quote) ++qr;
                qscan += qr;
                continue;
            }
        } else {
            if (s[qscan] == '\\' && qscan + 1u < n &&
                (s[qscan + 1u] == '\\' || s[qscan + 1u] == first_q)) {
                qscan += 2u;
                continue;
            }
            if (s[qscan] == first_q) {
                return 1;
            }
        }
        ++qscan;
    }
    return 0;
}

SALUS_OBS_INTERNAL size_t match_esc_quote_unit_at(const char* s, size_t n, size_t pos, size_t min_bs,
                                      int exact_bs, char esc_q, size_t q_mult,
                                      size_t tail_bs, size_t tail_count,
                                      int* out_extra_quotes) {
    (void)exact_bs;
    if (out_extra_quotes) *out_extra_quotes = 0;
    if (pos >= n || s[pos] != '\\') return 0u;
    size_t bs = 0u;
    while (pos + bs < n && bs <= min_bs && s[pos + bs] == '\\') ++bs;
    if (bs == 0u || bs != min_bs) return 0u;
    if (pos + bs >= n || s[pos + bs] != esc_q) return 0u;
    size_t q = 0u;
    while (pos + bs + q < n && q <= q_mult && s[pos + bs + q] == esc_q) ++q;
    if (q < q_mult) return 0u;
    size_t cur = pos + bs + q_mult;
    if (q > q_mult) {
        if (tail_count > 0u) return 0u;
        if (out_extra_quotes) *out_extra_quotes = 1;
        return cur;
    }
    for (size_t t = 0u; t < tail_count; ++t) {
        if (cur >= n || s[cur] != '\\') return 0u;
        size_t tb = 0u;
        while (cur + tb < n && tb <= tail_bs && s[cur + tb] == '\\') ++tb;
        if (tb != tail_bs || cur + tb >= n || s[cur + tb] != esc_q) return 0u;
        size_t tq = 0u;
        while (cur + tb + tq < n && tq <= q_mult && s[cur + tb + tq] == esc_q) ++tq;
        if (tq < q_mult) return 0u;
        cur += tb + q_mult;
        if (tq > q_mult) {
            if (t + 1u < tail_count) return 0u;
            if (out_extra_quotes) *out_extra_quotes = 1;
            return cur;
        }
    }
    return cur;
}

static int is_after_delim_json_key_impl(const char* s, size_t n, size_t pos, int allow_tail);

static int is_escaped_ws_sensitive_bounded_at(const char* s, size_t n, size_t pos) {
    if (pos >= n || s[pos] != '\\') return 0;
    size_t k = pos;
    int saw_esc = 0;
    size_t steps = 0u;
    while (k < n && steps < 16u) {
        if (s[k] == '\\') {
            size_t step = match_escaped_ws_unit(s, n, k);
            if (step > 0u) {
                k += step;
                saw_esc = 1;
                ++steps;
                continue;
            }
            break;
        }
        if (saw_esc && (s[k] == ' ' || s[k] == '\t')) {
            ++k;
            ++steps;
            continue;
        }
        break;
    }
    return saw_esc && k < n && is_restart_sensitive_field_at_impl(s, n, k, 0);
}

static int is_kv_assignment_bounded_at(const char* s, size_t n, size_t pos, char line_quote) {
    size_t k = pos;
    size_t klen = 0u;
    while (k < n && klen < 64u &&
           (isalnum((unsigned char)s[k]) || s[k] == '_' || s[k] == '.' || s[k] == '-')) {
        ++k;
        ++klen;
    }
    if (k == pos || k >= n || s[k] != '=') return 0;
    size_t v = k + 1u;
    if (v >= n || s[v] == '=' || isspace((unsigned char)s[v]) || is_phi_stop_delim(s[v]) ||
        match_escaped_ws_unit(s, n, v) > 0u) {
        return 0;
    }
    size_t p = v;
    int saw_quote = 0;
    char first_q = '\0';
    size_t first_bs = 0u;
    size_t p_steps = 0u;
    while (p < n && p_steps < 16u) {
        if (s[p] == '"' || s[p] == '\'') {
            if (!saw_quote) { first_q = s[p]; first_bs = 0u; }
            saw_quote = 1;
            ++p;
            ++p_steps;
            continue;
        }
        if (s[p] == '\\') {
            size_t bs = 0u;
            while (p + bs < n && bs <= 1024u && s[p + bs] == '\\') ++bs;
            if (bs <= 1024u && p + bs < n &&
                (((bs % 2u) == 1u && (s[p + bs] == '"' || s[p + bs] == '\'')) ||
                 ((bs % 2u) == 0u && bs >= 2u && line_quote != '\'' && s[p + bs] == '\''))) {
                if (!saw_quote) { first_q = s[p + bs]; first_bs = bs; }
                saw_quote = 1;
                p += bs + 1u;
                ++p_steps;
                continue;
            }
        }
        break;
    }
    if (!saw_quote) {
        size_t u = v;
        size_t u_steps = 0u;
        while (u < n && u_steps < 16u &&
               (s[u] == '.' || s[u] == '!' || s[u] == '?' || s[u] == ':')) {
            ++u;
            ++u_steps;
        }
        if (u > v) {
            int at_quote_end = (u < n && (s[u] == '"' || s[u] == '\''));
            if (!at_quote_end && u < n && s[u] == '\\') {
                size_t qbs = 0u;
                while (u + qbs < n && qbs <= 1024u && s[u + qbs] == '\\') ++qbs;
                if (qbs > 0u && qbs <= 1024u && u + qbs < n &&
                    (s[u + qbs] == '"' || s[u + qbs] == '\'')) {
                    at_quote_end = 1;
                }
            }
            if (at_quote_end || u >= n || isspace((unsigned char)s[u]) || is_phi_stop_delim(s[u]) ||
                match_escaped_ws_unit(s, n, u) > 0u ||
                is_closing_line_quote_at(s, n, u, line_quote) ||
                is_restart_sensitive_field_at_impl(s, n, u, 0)) {
                return 0;
            }
        }
        return 1;
    }
    if (p >= n || isspace((unsigned char)s[p]) || is_phi_stop_delim(s[p]) ||
        match_escaped_ws_unit(s, n, p) > 0u ||
        is_restart_sensitive_field_at_impl(s, n, p, 0) ||
        s[p] == '.' || s[p] == '!' || s[p] == '?' || s[p] == ':') {
        return 0;
    }
    size_t qscan = p;
    size_t qsteps = 0u;
    while (qscan < n && qsteps < 128u && s[qscan] != '\r' && s[qscan] != '\n') {
        ++qsteps;
        if (is_phi_stop_delim(s[qscan]) ||
            is_escaped_ws_sensitive_bounded_at(s, n, qscan) ||
            is_restart_sensitive_field_at_impl(s, n, qscan, 0)) {
            return 0;
        }
        if (first_bs > 0u) {
            if (line_quote != '\0' && s[qscan] == line_quote &&
                is_closing_line_quote_at(s, n, qscan, line_quote)) {
                return 0;
            }
            if (s[qscan] == '\\') {
                size_t cbs = 0u;
                while (qscan + cbs < n && cbs <= 1024u && s[qscan + cbs] == '\\') ++cbs;
                if ((cbs % 2u) == (first_bs % 2u) && cbs >= first_bs && qscan + cbs < n &&
                    s[qscan + cbs] == first_q) {
                    return 1;
                }
                if ((cbs % 2u) == 0u) { qscan += cbs; continue; }
                if (qscan + cbs < n && s[qscan + cbs] != '\r' && s[qscan + cbs] != '\n') {
                    qscan += cbs + 1u;
                } else {
                    qscan += cbs;
                }
                continue;
            }
            if (line_quote != '\0' && s[qscan] == line_quote) {
                size_t qr = 1u;
                while (qscan + qr < n && qr < 17u && s[qscan + qr] == line_quote) ++qr;
                qscan += qr;
                continue;
            }
        } else {
            if (s[qscan] == '\\' && qscan + 1u < n &&
                (s[qscan + 1u] == '\\' || s[qscan + 1u] == first_q)) {
                qscan += 2u;
                continue;
            }
            if (s[qscan] == first_q) {
                return 1;
            }
        }
        ++qscan;
    }
    return 0;
}

static int is_esc_tail_close_at(const char* s, size_t n, size_t pos, char line_quote) {
    if (pos >= n || s[pos] == '\r' || s[pos] == '\n') return 1;
    if (line_quote != '\0' && is_closing_line_quote_at(s, n, pos, line_quote)) return 1;
    if (s[pos] == ' ' || s[pos] == '\t') return 0;
    if (s[pos] == ',' || s[pos] == ';' || s[pos] == '|') {
        if ((s[pos] == ',' || s[pos] == ';') && is_after_delim_json_key_impl(s, n, pos + 1u, 0)) {
            return 1;
        }
        size_t np = pos + 1u;
        size_t ws = 0u;
        while (np < n && ws < 16u && (s[np] == ' ' || s[np] == '\t')) {
            ++np;
            ++ws;
        }
        return np >= n || s[np] == '\r' || s[np] == '\n' ||
               s[np] == '}' || s[np] == ']' || s[np] == ')' ||
               is_restart_sensitive_field_at_impl(s, n, np, 0) ||
               is_kv_assignment_bounded_at(s, n, np, line_quote);
    }
    return is_esc_strict_outer_close_boundary(s, n, pos, line_quote);
}

static int parse_esc_quote_open_at_impl(const char* s, size_t n, size_t i, char line_quote,
                                        int allow_apostrophe_after_letter,
                                        size_t max_units, size_t* out_skip_until,
                                        int allow_tail, EscQuoteSpec* out) {
    if (i >= n || s[i] != '\\') return 0;
    size_t bs_run = 0u;
    while (i + bs_run < n && s[i + bs_run] == '\\') {
        ++bs_run;
        if (max_units > 0u && !out_skip_until && bs_run > 1024u) return 0;
    }
    if (i + bs_run >= n || (s[i + bs_run] != '"' && s[i + bs_run] != '\'')) {
        return 0;
    }
    if (max_units > 0u && bs_run > 1024u) {
        if (out_skip_until && i + bs_run > *out_skip_until) {
            *out_skip_until = i + bs_run;
        }
        return 0;
    }
    const char esc_q = s[i + bs_run];
    const int even_single_q = ((bs_run % 2u) == 0u && bs_run >= 2u && esc_q == '\'' && line_quote != '\'');
    if ((bs_run % 2u) != 1u && !even_single_q) {
        return 0;
    }
    if (!allow_apostrophe_after_letter && esc_q == '\'' && is_preceded_by_phi_letter(s, i)) {
        return 0;
    }
    size_t q_mult = 0u;
    while (i + bs_run + q_mult < n && s[i + bs_run + q_mult] == esc_q) {
        ++q_mult;
        if (max_units > 0u && !out_skip_until && q_mult > 16u) return 0;
    }
    if (max_units > 0u && q_mult > 16u) {
        if (out_skip_until && i + bs_run + q_mult > 16u &&
            i + bs_run + q_mult - 16u > *out_skip_until) {
            *out_skip_until = i + bs_run + q_mult - 16u;
        }
        return 0;
    }
    size_t tail_bs = 0u;
    size_t tail_count = 0u;
    size_t p = i + bs_run + q_mult;
    if (allow_tail && bs_run > 1u && p < n && s[p] == '\\') {
        size_t tb = 0u;
        while (p + tb < n && tb < bs_run && s[p + tb] == '\\') ++tb;
        if ((tb % 2u) == (bs_run % 2u) && tb < bs_run && p + tb < n && s[p + tb] == esc_q) {
            size_t tq = 0u;
            while (p + tb + tq < n && tq <= q_mult && s[p + tb + tq] == esc_q) ++tq;
            if (tq >= q_mult) {
                size_t cand_end = p;
                size_t cand_cnt = 0u;
                while (cand_end < n && s[cand_end] == '\\') {
                    size_t cb = 0u;
                    while (cand_end + cb < n && cb <= tb && s[cand_end + cb] == '\\') ++cb;
                    if (cb != tb || cand_end + cb >= n || s[cand_end + cb] != esc_q) break;
                    size_t cq = 0u;
                    while (cand_end + cb + cq < n && cq <= q_mult && s[cand_end + cb + cq] == esc_q) ++cq;
                    if (cq < q_mult) break;
                    cand_end += cb + q_mult;
                    ++cand_cnt;
                    if (max_units > 0u && cand_cnt > max_units) {
                        if (out_skip_until && cand_end > *out_skip_until) {
                            *out_skip_until = cand_end;
                        }
                        return 0;
                    }
                    if (cq > q_mult) break;
                }
                if (cand_cnt > 0u && cand_end < n &&
                    !is_esc_tail_close_at(s, n, cand_end, line_quote)) {
                    tail_bs = tb;
                    tail_count = cand_cnt;
                    p = cand_end;
                }
            }
        }
    }
    size_t ring[16];
    const size_t ring_cap = (max_units > 0u && max_units <= 16u) ? max_units : 16u;
    ring[0] = i;
    size_t unit_count = 1u;
    size_t last_unit_start = i;
    for (;;) {
        int extra_q = 0;
        size_t next_p = match_esc_quote_unit_at(
            s, n, p, bs_run, 1, esc_q, q_mult, tail_bs, tail_count, &extra_q);
        if (next_p == 0u) break;
        if (max_units > 0u) {
            ring[unit_count % ring_cap] = p;
        }
        last_unit_start = p;
        p = next_p;
        ++unit_count;
        if (max_units > 0u && unit_count > max_units && !out_skip_until) {
            return 0;
        }
        if (extra_q) break;
    }
    if (max_units > 0u && unit_count > max_units) {
        if (out_skip_until) {
            const size_t keep_pos = ring[unit_count % ring_cap];
            if (keep_pos > *out_skip_until) *out_skip_until = keep_pos;
        }
        return 0;
    }
    out->bs_run = bs_run;
    out->esc_q = esc_q;
    out->q_mult = q_mult;
    out->tail_bs = tail_bs;
    out->tail_count = tail_count;
    out->unit_count = unit_count;
    out->last_unit_start = last_unit_start;
    out->after_open = p;
    return 1;
}

static int parse_esc_quote_open_at_bounded(const char* s, size_t n, size_t i, char line_quote,
                                           int allow_apostrophe_after_letter,
                                           size_t max_units, size_t* out_skip_until,
                                           EscQuoteSpec* out) {
    return parse_esc_quote_open_at_impl(
        s, n, i, line_quote, allow_apostrophe_after_letter, max_units, out_skip_until, 1, out);
}

SALUS_OBS_INTERNAL int parse_esc_quote_open_at(const char* s, size_t n, size_t i, char line_quote,
                                   int allow_apostrophe_after_letter, EscQuoteSpec* out) {
    return parse_esc_quote_open_at_impl(
        s, n, i, line_quote, allow_apostrophe_after_letter, 0u, NULL, 1, out);
}

SALUS_OBS_INTERNAL size_t skip_esc_ws_bounded(const char* s, size_t n, size_t pos) {
    while (pos < n) {
        if (s[pos] == ' ' || s[pos] == '\t') {
            ++pos;
            continue;
        }
        if (s[pos] == '\\') {
            size_t wstep = match_escaped_ws_unit(s, n, pos);
            if (wstep > 0u) {
                pos += wstep;
                continue;
            }
        }
        break;
    }
    return pos;
}

static int is_esc_container_close_after(const char* s, size_t n, size_t pos) {
    size_t p = skip_esc_ws_bounded(s, n, pos);
    if (p >= n) return 0;
    if (s[p] == ':' || s[p] == '}' || s[p] == ']') return 1;
    if (s[p] == ',') {
        size_t q = skip_esc_ws_bounded(s, n, p + 1u);
        if (q >= n) return 0;
        const char ch = s[q];
        return ch == '\\' || ch == '"' || ch == '\'' || ch == '{' || ch == '[' ||
               ch == '-' || (ch >= '0' && ch <= '9') || ch == 't' || ch == 'f' || ch == 'n';
    }
    return 0;
}

static size_t skip_esc_closing_brackets_and_ws(const char* s, size_t n, size_t pos) {
    size_t steps = 0u;
    size_t p = skip_esc_ws_bounded(s, n, pos);
    while (p < n && steps < 64u && (s[p] == '}' || s[p] == ']')) {
        ++p;
        ++steps;
        p = skip_esc_ws_bounded(s, n, p);
    }
    return p;
}

static int is_esc_json_close_after(const char* s, size_t n, size_t pos, char line_quote) {
    size_t p = skip_esc_ws_bounded(s, n, pos);
    if (p >= n) return 0;
    if (s[p] == ',') {
        return is_after_delim_json_key(s, n, p + 1u);
    }
    if (s[p] == '}' || s[p] == ']') {
        p = skip_esc_closing_brackets_and_ws(s, n, p);
        if (p < n && s[p] == '\\') {
            EscQuoteSpec ks;
            if (parse_esc_quote_open_at_bounded(s, n, p, '\0', 1, 16u, NULL, &ks)) {
                size_t ap = skip_esc_closing_brackets_and_ws(s, n, ks.after_open);
                if (ap >= n || s[ap] == '\r' || s[ap] == '\n' ||
                    is_closing_line_quote_at(s, n, ap, line_quote) ||
                    (s[ap] == ',' && is_after_delim_json_key(s, n, ap + 1u))) {
                    return 1;
                }
            }
        }
        if (p >= n || s[p] == '\r' || s[p] == '\n' ||
            is_closing_line_quote_at(s, n, p, line_quote)) {
            return 1;
        }
        if (s[p] == ',') {
            return is_after_delim_json_key(s, n, p + 1u);
        }
    }
    return 0;
}

SALUS_OBS_INTERNAL int skip_esc_quote_nonclose_backslash_run(const char* s, size_t n, size_t pos,
                                               size_t bs_run, char esc_q, size_t q_mult,
                                               size_t tail_bs, size_t tail_count,
                                               size_t unit_count, char line_quote,
                                               int in_container, size_t* out_next) {
    size_t cbs = 0u;
    while (pos + cbs < n && s[pos + cbs] == '\\') ++cbs;
    const int has_next = (pos + cbs < n);
    if ((cbs % 2u) == (bs_run % 2u) && cbs < bs_run && has_next && s[pos + cbs] == esc_q) {
        *out_next = pos;
        return 1;
    }
    if (cbs > bs_run && (cbs % 2u) == (bs_run % 2u) && has_next && s[pos + cbs] == esc_q) {
        size_t eq = 0u;
        while (pos + cbs + eq < n && s[pos + cbs + eq] == esc_q) ++eq;
        if (eq >= q_mult) {
            size_t cur = pos + cbs + q_mult;
            size_t matched_tail = 0u;
            if (eq == q_mult && tail_count > 0u) {
                for (size_t t = 0u; t < tail_count; ++t) {
                    if (cur >= n || s[cur] != '\\') break;
                    size_t tb = 0u;
                    while (cur + tb < n && s[cur + tb] == '\\') ++tb;
                    if (tb != tail_bs || cur + tb >= n || s[cur + tb] != esc_q) break;
                    size_t tq = 0u;
                    while (cur + tb + tq < n && s[cur + tb + tq] == esc_q) ++tq;
                    if (tq < q_mult) break;
                    cur += tb + q_mult;
                    if (tq == q_mult) ++matched_tail;
                    if (tq > q_mult) break;
                }
            }
            const size_t close_mod = ((bs_run % 2u) == 1u) ? (2u * (bs_run + 1u)) : (4u * bs_run);
            if (eq == q_mult && matched_tail == tail_count &&
                ((cbs - bs_run) % close_mod) == 0u) {
                size_t close_units = 1u;
                size_t after_units = cur;
                while (close_units < unit_count) {
                    int nx_extra = 0;
                    size_t nx = match_esc_quote_unit_at(
                        s, n, after_units, bs_run, 1, esc_q, q_mult,
                        tail_bs, tail_count, &nx_extra);
                    if (nx == 0u || nx_extra) break;
                    after_units = nx;
                    ++close_units;
                }
                if (close_units == unit_count &&
                    (is_esc_strict_outer_close_boundary(s, n, after_units, line_quote) ||
                     is_esc_json_close_after(s, n, after_units, line_quote) ||
                     (in_container && is_esc_container_close_after(s, n, after_units)))) {
                    *out_next = after_units;
                    return 1;
                }
                if (unit_count > 1u && (unit_count % 2u) == 1u && close_units == 1u &&
                    (is_esc_strict_outer_close_boundary(s, n, cur, line_quote) ||
                     (in_container && is_esc_container_close_after(s, n, cur)))) {
                    *out_next = cur;
                    return 1;
                }
            }
            *out_next = cur;
            return 0;
        }
    }
    if ((cbs % 2u) == 0u) {
        *out_next = pos + cbs;
        return 0;
    }
    if (has_next && s[pos + cbs] != '\r' && s[pos + cbs] != '\n') {
        *out_next = pos + cbs + 1u;
    } else {
        *out_next = pos + cbs;
    }
    return 0;
}

static int is_esc_plain_close_after(const char* s, size_t n, size_t pos, char line_quote) {
    if (is_esc_strict_outer_close_boundary(s, n, pos, line_quote)) return 1;
    if (line_quote != '\0' && pos < n && s[pos] == '\\') {
        size_t bs = 0u;
        while (pos + bs < n && s[pos + bs] == '\\') ++bs;
        if ((bs % 2u) == 1u && pos + bs < n && s[pos + bs] == line_quote) {
            size_t q = 0u;
            while (pos + bs + q < n && s[pos + bs + q] == line_quote) ++q;
            if (is_esc_strict_outer_close_boundary(s, n, pos + bs + q, line_quote)) {
                return 1;
            }
        }
    }
    return 0;
}

SALUS_OBS_INTERNAL size_t skip_plain_quote_backslash_run(const char* s, size_t n, size_t pos,
                                             char active_q, size_t run, char line_quote) {
    size_t cbs = 0u;
    while (pos + cbs < n && s[pos + cbs] == '\\') ++cbs;
    if ((cbs % 2u) == 0u) {
        if (cbs >= 2u && line_quote != '\0' && active_q != line_quote &&
            pos + cbs < n && s[pos + cbs] == active_q) {
            size_t eq = 0u;
            while (pos + cbs + eq < n && s[pos + cbs + eq] == active_q) ++eq;
            const size_t step = (run > 1u && eq >= run) ? run : 1u;
            if ((line_quote == '\'' && (cbs % 4u) != 0u) ||
                !is_esc_plain_close_after(s, n, pos + cbs + step, line_quote)) {
                return pos + cbs + step;
            }
        }
        return pos + cbs;
    }
    if (pos + cbs < n) {
        if (run > 1u && s[pos + cbs] == active_q) {
            size_t eq = 0u;
            while (pos + cbs + eq < n && s[pos + cbs + eq] == active_q) ++eq;
            if (eq >= run) return pos + cbs + run;
        }
        if (line_quote != '\0' && line_quote != active_q && s[pos + cbs] == line_quote) {
            size_t lq = 0u;
            while (pos + cbs + lq < n && s[pos + cbs + lq] == line_quote) ++lq;
            if ((lq % 2u) == 0u) return pos + cbs + lq;
            if (lq > 1u) return pos + cbs + lq - 1u;
        }
        if (s[pos + cbs] != '\r' && s[pos + cbs] != '\n') {
            return pos + cbs + 1u;
        }
    }
    return pos + cbs;
}

static size_t consume_json_key_ident_chars(const char* s, size_t n, size_t pos, size_t* out_klen) {
    size_t klen = out_klen ? *out_klen : 0u;
    while (pos < n && klen < 64u) {
        if (isalnum((unsigned char)s[pos]) || s[pos] == '_' || s[pos] == '-' || s[pos] == '.') {
            ++pos;
            ++klen;
            continue;
        }
        if (s[pos] == '\\') {
            size_t cbs = 0u;
            while (pos + cbs < n && cbs <= 1024u && s[pos + cbs] == '\\') ++cbs;
            if (cbs >= 1u && cbs <= 1024u && pos + cbs + 5u <= n &&
                (s[pos + cbs] == 'u' || s[pos + cbs] == 'U')) {
                unsigned cp = 0u;
                int hex_ok = 1;
                for (size_t h = 0u; h < 4u; ++h) {
                    char hc = s[pos + cbs + 1u + h];
                    unsigned nib = 0u;
                    if (hc >= '0' && hc <= '9') nib = (unsigned)(hc - '0');
                    else if (hc >= 'a' && hc <= 'f') nib = 10u + (unsigned)(hc - 'a');
                    else if (hc >= 'A' && hc <= 'F') nib = 10u + (unsigned)(hc - 'A');
                    else { hex_ok = 0; break; }
                    cp = (cp << 4) | nib;
                }
                if (hex_ok && cp <= 0x7Fu &&
                    (isalnum((int)cp) || cp == '_' || cp == '-' || cp == '.')) {
                    pos += cbs + 5u;
                    ++klen;
                    continue;
                }
            }
        }
        break;
    }
    if (out_klen) *out_klen = klen;
    return pos;
}

static int is_after_delim_json_key_impl(const char* s, size_t n, size_t pos, int allow_tail) {
    pos = skip_esc_ws_bounded(s, n, pos);
    if (pos >= n) return 0;
    if (s[pos] == '"' || s[pos] == '\'') {
        const char q = s[pos];
        size_t q_mult = 0u;
        while (pos + q_mult < n && q_mult < 16u && s[pos + q_mult] == q) ++q_mult;
        if (q_mult == 0u || pos + q_mult >= n || s[pos + q_mult] == q) return 0;
        size_t k = pos + q_mult;
        size_t klen = 0u;
        k = consume_json_key_ident_chars(s, n, k, &klen);
        if (klen == 0u || k + q_mult > n) return 0;
        for (size_t u = 0u; u < q_mult; ++u) {
            if (s[k + u] != q) return 0;
        }
        k += q_mult;
        if (k < n && s[k] == q) return 0;
        k = skip_esc_ws_bounded(s, n, k);
        return k < n && s[k] == ':';
    }
    if (s[pos] == '\\') {
        EscQuoteSpec ks;
        if (!parse_esc_quote_open_at_impl(s, n, pos, '\0', 1, 16u, NULL, allow_tail, &ks)) return 0;
        size_t k = ks.after_open;
        size_t klen = 0u;
        k = consume_json_key_ident_chars(s, n, k, &klen);
        if (klen == 0u) return 0;
        for (size_t u = 0u; u < ks.unit_count; ++u) {
            int extra = 0;
            size_t nx = match_esc_quote_unit_at(
                s, n, k, ks.bs_run, 1, ks.esc_q, ks.q_mult, ks.tail_bs, ks.tail_count, &extra);
            if (nx == 0u || extra) return 0;
            k = nx;
        }
        k = skip_esc_ws_bounded(s, n, k);
        return k < n && s[k] == ':';
    }
    return 0;
}

SALUS_OBS_INTERNAL int is_after_delim_json_key(const char* s, size_t n, size_t pos) {
    return is_after_delim_json_key_impl(s, n, pos, 1);
}

static int match_json_sensitive_key_name(const char* s, size_t n, size_t kpos,
                                         size_t* out_end, const char** out_tag, int* out_is_ssn) {
    char decoded[14];
    size_t dec_len = 0u;
    size_t p = kpos;
    while (dec_len < 13u && p < n) {
        if (s[p] == '\\') {
            size_t cbs = 0u;
            while (p + cbs < n && cbs <= 1024u && s[p + cbs] == '\\') ++cbs;
            if (cbs == 0u || cbs > 1024u) break;
            if (p + cbs + 4u < n && (s[p + cbs] == 'u' || s[p + cbs] == 'U')) {
                uint32_t cp = 0u;
                int hex_ok = 1;
                for (size_t h = 0u; h < 4u; ++h) {
                    char hc = s[p + cbs + 1u + h];
                    uint32_t nib = 0u;
                    if (hc >= '0' && hc <= '9') nib = (uint32_t)(hc - '0');
                    else if (hc >= 'a' && hc <= 'f') nib = 10u + (uint32_t)(hc - 'a');
                    else if (hc >= 'A' && hc <= 'F') nib = 10u + (uint32_t)(hc - 'A');
                    else { hex_ok = 0; break; }
                    cp = (cp << 4) | nib;
                }
                if (hex_ok && cp <= 0x7Fu && (isalpha((unsigned char)cp) || cp == '_')) {
                    decoded[dec_len++] = (char)tolower((unsigned char)cp);
                    p += cbs + 5u;
                    continue;
                }
            }
            break;
        }
        if (isalpha((unsigned char)s[p]) || s[p] == '_') {
            decoded[dec_len++] = (char)tolower((unsigned char)s[p]);
            ++p;
            continue;
        }
        break;
    }
    const char* tag = NULL;
    int is_ssn = 0;
    if (dec_len == 12u && memcmp(decoded, "patient_name", 12u) == 0) {
        tag = "[REDACTED_PHI]";
    } else if (dec_len == 11u && memcmp(decoded, "patientname", 11u) == 0) {
        tag = "[REDACTED_PHI]";
    } else if (dec_len == 3u && memcmp(decoded, "phi", 3u) == 0) {
        tag = "[REDACTED_PHI]";
    } else if (dec_len == 3u && memcmp(decoded, "ssn", 3u) == 0) {
        tag = "[REDACTED_SSN]";
        is_ssn = 1;
    } else if (dec_len == 3u && memcmp(decoded, "rrn", 3u) == 0) {
        tag = "[REDACTED_RRN]";
    } else {
        return 0;
    }
    if (out_end) *out_end = p;
    if (out_tag) *out_tag = tag;
    if (out_is_ssn) *out_is_ssn = is_ssn;
    return 1;
}

static int match_structured_json_sensitive_key_impl(const char* s, size_t n, size_t pos,
                                                    char line_quote, int allow_tail,
                                                    StructuredJsonKey* out,
                                                    size_t* esc_key_skip_end,
                                                    size_t* plain_key_skip_end) {
    if (pos >= n) return 0;
    size_t bs_run = 0u;
    char quote = '\0';
    size_t q_mult = 0u;
    size_t tail_bs = 0u;
    size_t tail_count = 0u;
    size_t unit_count = 1u;
    size_t kpos = 0u;
    if (s[pos] == '\\') {
        if (esc_key_skip_end && pos < *esc_key_skip_end) return 0;
        if (pos > 0u && s[pos - 1u] == '\\') return 0;
        EscQuoteSpec spec;
        if (!parse_esc_quote_open_at_impl(
                s, n, pos, line_quote, 1, 16u, esc_key_skip_end, allow_tail, &spec)) {
            return 0;
        }
        if (spec.bs_run > 1024u || spec.q_mult > 16u) return 0;
        bs_run = spec.bs_run;
        quote = spec.esc_q;
        q_mult = spec.q_mult;
        tail_bs = spec.tail_bs;
        tail_count = spec.tail_count;
        unit_count = spec.unit_count;
        kpos = spec.after_open;
    } else if (s[pos] == '"' || s[pos] == '\'') {
        if (plain_key_skip_end && pos < *plain_key_skip_end) return 0;
        if (pos > 0u &&
            (s[pos - 1u] == '\\' || isalnum((unsigned char)s[pos - 1u]) || s[pos - 1u] == '_')) {
            return 0;
        }
        quote = s[pos];
        while (pos + q_mult < n && q_mult < 17u && s[pos + q_mult] == quote) ++q_mult;
        if (q_mult > 16u) {
            if (plain_key_skip_end) {
                size_t qend = pos + q_mult;
                while (qend < n && s[qend] == quote) ++qend;
                if (qend > 16u && qend - 16u > *plain_key_skip_end) {
                    *plain_key_skip_end = qend - 16u;
                }
            }
            return 0;
        }
        if (q_mult == 0u || pos + q_mult >= n || s[pos + q_mult] == quote) return 0;
        kpos = pos + q_mult;
    } else {
        return 0;
    }
    const char* tag = NULL;
    size_t key_end = 0u;
    int is_ssn = 0;
    if (!match_json_sensitive_key_name(s, n, kpos, &key_end, &tag, &is_ssn)) {
        return 0;
    }
    kpos = key_end;
    if (bs_run == 0u) {
        if (kpos + q_mult > n) return 0;
        for (size_t u = 0u; u < q_mult; ++u) {
            if (s[kpos + u] != quote) return 0;
        }
        kpos += q_mult;
        if (kpos < n && s[kpos] == quote) return 0;
    } else {
        for (size_t u = 0u; u < unit_count; ++u) {
            int extra = 0;
            size_t nx = match_esc_quote_unit_at(
                s, n, kpos, bs_run, 1, quote, q_mult, tail_bs, tail_count, &extra);
            if (nx == 0u || extra) return 0;
            kpos = nx;
        }
    }
    while (kpos < n) {
        if (s[kpos] == ' ' || s[kpos] == '\t' || s[kpos] == '\r' || s[kpos] == '\n') {
            ++kpos;
            continue;
        }
        if (bs_run > 0u && s[kpos] == '\\') {
            size_t wstep = match_escaped_ws_unit(s, n, kpos);
            if (wstep > 0u) {
                kpos += wstep;
                continue;
            }
        }
        break;
    }
    if (kpos >= n || s[kpos] != ':') return 0;
    if (out) {
        out->bs_run = bs_run;
        out->quote = quote;
        out->q_mult = q_mult;
        out->tail_bs = tail_bs;
        out->tail_count = tail_count;
        out->unit_count = unit_count;
        out->after_colon = kpos + 1u;
        out->tag = tag;
        out->is_ssn = is_ssn;
    }
    return 1;
}

SALUS_OBS_INTERNAL int match_structured_json_sensitive_key(const char* s, size_t n, size_t pos,
                                               char line_quote, StructuredJsonKey* out,
                                               size_t* esc_key_skip_end,
                                               size_t* plain_key_skip_end) {
    return match_structured_json_sensitive_key_impl(
        s, n, pos, line_quote, 1, out, esc_key_skip_end, plain_key_skip_end);
}

static int has_structured_json_sensitive_key_at_impl(const char* s, size_t n, size_t pos, int allow_tail) {
    return match_structured_json_sensitive_key_impl(s, n, pos, '\0', allow_tail, NULL, NULL, NULL);
}

SALUS_OBS_INTERNAL int is_token_quote_close_at(const char* s, size_t n, size_t pos, char line_quote,
                                   size_t* esc_checked_end) {
    if (pos >= n || s[pos] == '\r' || s[pos] == '\n') return 1;
    if (line_quote != '\0' && is_closing_line_quote_at(s, n, pos, line_quote)) return 1;
    if (s[pos] == ' ' || s[pos] == '\t') return 0;
    if (s[pos] == ',' || s[pos] == ';' || s[pos] == '|') {
        if ((s[pos] == ',' || s[pos] == ';') && is_after_delim_json_key(s, n, pos + 1u)) return 1;
        size_t np = pos + 1u;
        while (np < n && (s[np] == ' ' || s[np] == '\t')) ++np;
        return np >= n || s[np] == '\r' || s[np] == '\n' ||
               s[np] == '}' || s[np] == ']' || s[np] == ')' ||
               is_restart_sensitive_field_at(s, n, np) ||
               is_kv_assignment_at(s, n, np, line_quote, esc_checked_end);
    }
    return is_esc_strict_outer_close_boundary(s, n, pos, line_quote);
}
