#include "obs_shim_internal.h"

static size_t consume_token_value(const char* s, size_t n, size_t i, char line_quote,
                                    int allow_spaced_ssn, size_t* esc_checked_end) {
    const size_t start = i;
    int saw_esc_ws = 0;
    int saw_esc_non_tab = 0;
    while (i < n) {
        if (s[i] == ' ' || s[i] == '\t') {
            ++i;
            continue;
        }
        if (s[i] == '\\') {
            if (is_escaped_ws_sensitive_at(s, n, i, esc_checked_end)) return start;
            size_t wstep = match_escaped_ws_unit(s, n, i);
            if (wstep > 0u) {
                if (match_escaped_htab_unit(s, n, i) == 0u) saw_esc_non_tab = 1;
                saw_esc_ws = 1;
                i += wstep;
                continue;
            }
        }
        break;
    }
    if (i >= n || is_phi_stop_delim(s[i]) ||
        (saw_esc_ws && is_closing_line_quote_at(s, n, i, line_quote))) {
        return start;
    }
    if (is_escaped_ws_sensitive_at(s, n, i, esc_checked_end) ||
        is_restart_sensitive_field_at(s, n, i)) {
        return start;
    }
    if (saw_esc_non_tab && is_kv_assignment_at(s, n, i, line_quote, esc_checked_end)) {
        return start;
    }
    if (allow_spaced_ssn) {
        size_t ssn_len = match_spaced_ssn_at(s, n, i);
        if (ssn_len > 0u) return i + ssn_len;
    }
    EscQuoteSpec esc;
    if (parse_esc_quote_open_at(s, n, i, line_quote, 1, &esc)) {
        const size_t bs_run = esc.bs_run;
        const char esc_q = esc.esc_q;
        const size_t q_mult = esc.q_mult;
        const size_t tail_bs = esc.tail_bs;
        const size_t tail_count = esc.tail_count;
        const size_t unit_count = esc.unit_count;
        const size_t last_unit_start = esc.last_unit_start;
        const size_t after_open = esc.after_open;
        if (is_token_quote_close_at(s, n, after_open, line_quote, esc_checked_end)) {
            return ((unit_count % 2u) == 1u) ? last_unit_start : after_open;
        }
        if (s[after_open] == ' ' || s[after_open] == '\t') {
            size_t next = after_open;
            while (next < n && (s[next] == ' ' || s[next] == '\t')) ++next;
            if (is_token_quote_close_at(s, n, next, line_quote, esc_checked_end) ||
                is_escaped_ws_sensitive_at(s, n, next, esc_checked_end) ||
                is_restart_sensitive_field_at(s, n, next) ||
                is_kv_assignment_at(s, n, next, line_quote, esc_checked_end)) {
                return ((unit_count % 2u) == 1u) ? last_unit_start : after_open;
            }
        }
        const int balanced_sp =
            ((unit_count % 2u) == 0u && tail_count == 0u &&
             (s[after_open] == ' ' || s[after_open] == '\t'));
        size_t j = after_open;
        while (j < n && s[j] != '\r' && s[j] != '\n') {
            if (is_escaped_ws_sensitive_at(s, n, j, esc_checked_end)) return j;
            if (balanced_sp && is_phi_stop_delim(s[j])) {
                size_t np = j + 1u;
                while (np < n && (s[np] == ' ' || s[np] == '\t')) ++np;
                if (np < n && (is_restart_sensitive_field_at(s, n, np) ||
                               is_kv_assignment_at(s, n, np, line_quote, esc_checked_end))) {
                    return j;
                }
            }
            if (s[j] == '\\') {
                int extra_q = 0;
                size_t first_end = match_esc_quote_unit_at(
                    s, n, j, bs_run, 0, esc_q, q_mult, tail_bs, tail_count, &extra_q);
                if (first_end > 0u) {
                    size_t c_end = first_end;
                    size_t last_close_start = j;
                    size_t close_units = 1u;
                    if (!extra_q) {
                        for (;;) {
                            int nx_extra = 0;
                            size_t next_end = match_esc_quote_unit_at(
                                s, n, c_end, bs_run, 0, esc_q, q_mult,
                                tail_bs, tail_count, &nx_extra);
                            if (next_end == 0u) break;
                            last_close_start = c_end;
                            c_end = next_end;
                            ++close_units;
                            if (nx_extra) break;
                        }
                    }
                    if (close_units >= unit_count) {
                        if ((unit_count % 2u) == 1u) {
                            if ((close_units % 2u) == 0u) {
                                if (is_esc_strict_outer_close_boundary(s, n, c_end, line_quote)) {
                                    return last_close_start;
                                }
                                j = c_end;
                                continue;
                            }
                            return c_end;
                        }
                        if ((close_units % 2u) == 1u) {
                            if (is_esc_outer_close_boundary(s, n, c_end, line_quote)) {
                                return last_close_start;
                            }
                            j = c_end;
                            continue;
                        }
                        if ((close_units % (2u * unit_count)) == 0u) {
                            j = c_end;
                            continue;
                        }
                        if (c_end >= n || isspace((unsigned char)s[c_end]) ||
                            is_esc_outer_close_boundary(s, n, c_end, line_quote)) {
                            return c_end;
                        }
                        j = c_end;
                        continue;
                    }
                    if (((unit_count > 1u && (unit_count % 2u) == 1u && close_units == 1u) ||
                         (unit_count > 2u && (unit_count % 4u) == 2u && close_units == 2u)) &&
                        is_esc_strict_outer_close_boundary(s, n, c_end, line_quote)) {
                        return c_end;
                    }
                    j = c_end;
                    continue;
                }
                size_t next_j = j;
                if (skip_esc_quote_nonclose_backslash_run(
                        s, n, j, bs_run, esc_q, q_mult, tail_bs, tail_count,
                        unit_count, line_quote, 0, &next_j)) {
                    return next_j;
                }
                j = next_j;
                continue;
            }
            if (line_quote != '\0' && s[j] == line_quote) {
                if (line_quote == '\'' && is_phi_apostrophe_inner(s, n, j)) {
                    ++j;
                    continue;
                }
                size_t qrun = 1u;
                while (j + qrun < n && s[j + qrun] == line_quote) ++qrun;
                const size_t after = j + qrun;
                if ((qrun % 2u) == 1u &&
                    (after >= n || isspace((unsigned char)s[after]) ||
                     is_phi_stop_delim(s[after]))) {
                    return j + qrun - 1u;
                }
                if ((qrun % 2u) == 0u &&
                    (after >= n || s[after] == '\r' || s[after] == '\n' ||
                     is_phi_stop_delim(s[after]))) {
                    return after;
                }
                j += qrun;
                continue;
            }
            if (is_restart_sensitive_field_at(s, n, j)) return j;
            ++j;
        }
        return j;
    }
    if ((s[i] == '"' || s[i] == '\'') && s[i] != line_quote) {
        const char q = s[i];
        size_t run = 1u;
        while (i + run < n && s[i + run] == q) ++run;
        const size_t after_open = i + run;
        if (is_token_quote_close_at(s, n, after_open, line_quote, esc_checked_end)) {
            return after_open;
        }
        if ((run % 2u) == 0u && (s[after_open] == ' ' || s[after_open] == '\t')) {
            size_t next = after_open;
            while (next < n && (s[next] == ' ' || s[next] == '\t')) ++next;
            if (is_token_quote_close_at(s, n, next, line_quote, esc_checked_end) ||
                is_escaped_ws_sensitive_at(s, n, next, esc_checked_end) ||
                is_restart_sensitive_field_at(s, n, next) ||
                is_kv_assignment_at(s, n, next, line_quote, esc_checked_end)) {
                return after_open;
            }
        }
        const int balanced_sp =
            ((run % 2u) == 0u && (s[after_open] == ' ' || s[after_open] == '\t'));
        size_t j = after_open;
        while (j < n && s[j] != '\r' && s[j] != '\n') {
            if (is_escaped_ws_sensitive_at(s, n, j, esc_checked_end)) return j;
            if (balanced_sp && is_phi_stop_delim(s[j])) {
                size_t np = j + 1u;
                while (np < n && (s[np] == ' ' || s[np] == '\t')) ++np;
                if (np < n && (is_restart_sensitive_field_at(s, n, np) ||
                               is_kv_assignment_at(s, n, np, line_quote, esc_checked_end))) {
                    return j;
                }
            }
            if (line_quote != '\0' && s[j] == line_quote) {
                if (line_quote == '\'' && is_phi_apostrophe_inner(s, n, j)) {
                    ++j;
                    continue;
                }
                size_t qrun = 1u;
                while (j + qrun < n && s[j + qrun] == line_quote) ++qrun;
                const size_t after = j + qrun;
                if ((qrun % 2u) == 1u &&
                    (after >= n || isspace((unsigned char)s[after]) ||
                     is_phi_stop_delim(s[after]))) {
                    return j + qrun - 1u;
                }
                j += qrun;
                continue;
            }
            if (s[j] == '\\') {
                j = skip_plain_quote_backslash_run(s, n, j, q, run, line_quote);
                continue;
            }
            if (s[j] == q) {
                if (q == '\'' && run == 1u && is_phi_apostrophe_inner(s, n, j)) {
                    ++j;
                    continue;
                }
                size_t qrun = 1u;
                while (j + qrun < n && s[j + qrun] == q) ++qrun;
                if (qrun >= run) {
                    if ((run % 2u) == 1u) {
                        if ((qrun % 2u) == 0u) {
                            if (is_esc_strict_outer_close_boundary(s, n, j + qrun, line_quote)) {
                                return j + qrun;
                            }
                            j += qrun;
                            continue;
                        }
                        return j + qrun;
                    }
                    if ((qrun % 2u) == 1u) {
                        if (is_esc_outer_close_boundary(s, n, j + qrun, line_quote)) {
                            return j + qrun - 1u;
                        }
                        j += qrun;
                        continue;
                    }
                    if ((qrun % (2u * run)) == 0u) {
                        j += qrun;
                        continue;
                    }
                    if (j + qrun >= n || isspace((unsigned char)s[j + qrun]) ||
                        is_esc_outer_close_boundary(s, n, j + qrun, line_quote)) {
                        return j + qrun;
                    }
                    j += qrun;
                    continue;
                }
                if (run > 1u && (run % 2u) == 1u && qrun == 1u &&
                    is_esc_strict_outer_close_boundary(s, n, j + 1u, line_quote)) {
                    return j + 1u;
                }
                j += qrun;
                continue;
            }
            if (is_restart_sensitive_field_at(s, n, j)) return j;
            ++j;
        }
        return j;
    }
    if (line_quote != '\0' && s[i] == line_quote) {
        size_t run = 1u;
        while (i + run < n && s[i + run] == line_quote) ++run;
        const size_t after_open = i + run;
        if ((run % 2u) == 1u) {
            if (is_token_quote_close_at(s, n, after_open, '\0', esc_checked_end)) {
                return i + run - 1u;
            }
            if (s[after_open] == ' ' || s[after_open] == '\t') {
                size_t next = after_open;
                while (next < n && (s[next] == ' ' || s[next] == '\t')) ++next;
                if (is_token_quote_close_at(s, n, next, '\0', esc_checked_end) ||
                    is_escaped_ws_sensitive_at(s, n, next, esc_checked_end) ||
                    is_restart_sensitive_field_at(s, n, next) ||
                    is_kv_assignment_at(s, n, next, line_quote, esc_checked_end)) {
                    return i + run - 1u;
                }
            }
        } else {
            if (((run % 4u) == 0u && after_open < n && is_phi_stop_delim(s[after_open])) ||
                is_token_quote_close_at(s, n, after_open, '\0', esc_checked_end)) {
                return after_open;
            }
            if (s[after_open] == ' ' || s[after_open] == '\t') {
                size_t next = after_open;
                while (next < n && (s[next] == ' ' || s[next] == '\t')) ++next;
                if (((run % 4u) == 0u && next < n && is_phi_stop_delim(s[next])) ||
                    is_token_quote_close_at(s, n, next, '\0', esc_checked_end) ||
                    is_escaped_ws_sensitive_at(s, n, next, esc_checked_end) ||
                    is_restart_sensitive_field_at(s, n, next) ||
                    ((run % 4u) == 0u &&
                     is_kv_assignment_at(s, n, next, line_quote, esc_checked_end))) {
                    return after_open;
                }
            }
        }
        const int balanced_sp =
            ((run % 4u) == 0u && (s[after_open] == ' ' || s[after_open] == '\t'));
        size_t j = after_open;
        while (j < n && s[j] != '\r' && s[j] != '\n') {
            if (is_escaped_ws_sensitive_at(s, n, j, esc_checked_end)) return j;
            if (balanced_sp && is_phi_stop_delim(s[j])) {
                size_t np = j + 1u;
                while (np < n && (s[np] == ' ' || s[np] == '\t')) ++np;
                if (np < n && (is_restart_sensitive_field_at(s, n, np) ||
                               is_kv_assignment_at(s, n, np, line_quote, esc_checked_end))) {
                    return j;
                }
            }
            if (s[j] == '\\') {
                j = skip_plain_quote_backslash_run(s, n, j, line_quote, run, '\0');
                continue;
            }
            if (s[j] == line_quote) {
                if (line_quote == '\'' && is_phi_apostrophe_inner(s, n, j)) {
                    ++j;
                    continue;
                }
                size_t qrun = 1u;
                while (j + qrun < n && s[j + qrun] == line_quote) ++qrun;
                const size_t after = j + qrun;
                if ((run % 2u) == 0u && (qrun % (2u * run)) == 0u) {
                    j += qrun;
                    continue;
                }
                if ((run % 2u) == 1u && (qrun % 2u) == 0u &&
                    !is_esc_strict_outer_close_boundary(s, n, after, '\0')) {
                    j += qrun;
                    continue;
                }
                if (after >= n || isspace((unsigned char)s[after]) ||
                    is_phi_stop_delim(s[after])) {
                    if ((run % 2u) == 0u && (qrun % 2u) == 0u) {
                        if ((run % 4u) == 2u && run > 2u && qrun == 2u &&
                            !is_esc_strict_outer_close_boundary(s, n, after, '\0')) {
                            j += qrun;
                            continue;
                        }
                        return after;
                    }
                    return j + qrun - 1u;
                }
                j += qrun;
                continue;
            }
            if (is_restart_sensitive_field_at(s, n, j)) return j;
            ++j;
        }
        return j;
    }
    while (i < n && !isspace((unsigned char)s[i]) && !is_phi_stop_delim(s[i])) {
        if (is_escaped_ws_sensitive_at(s, n, i, esc_checked_end) ||
            is_restart_sensitive_field_at(s, n, i)) {
            break;
        }
        if (line_quote != '\0') {
            if (s[i] == '\\' && i + 1u < n &&
                (s[i + 1u] == '\\' || s[i + 1u] == line_quote)) {
                i += 2u;
                continue;
            }
            if (s[i] == line_quote) {
                if (line_quote == '\'' && is_phi_apostrophe_inner(s, n, i)) {
                    ++i;
                    continue;
                }
                size_t qrun = 1u;
                while (i + qrun < n && s[i + qrun] == line_quote) ++qrun;
                const size_t after = i + qrun;
                if (after >= n || isspace((unsigned char)s[after]) || is_phi_stop_delim(s[after])) {
                    i += qrun - 1u;
                    break;
                }
                i += qrun;
                continue;
            }
        }
        ++i;
    }
    return i;
}

static int try_consume_phi_embedded_id(const char* msg, size_t n, size_t next,
                                       ObsStrBuf* dst, int64_t* count, size_t* out_i) {
    if (is_ssn_at(msg, n, next) &&
        (next + 11u == n || !isalnum((unsigned char)msg[next + 11u]))) {
        if (!obs_buf_append_cstr(dst, " [REDACTED_SSN]")) return -1;
        (*count)++;
        *out_i = next + 11u;
        return 1;
    }
    if (is_rrn_dash_at(msg, n, next) &&
        (next + 14u == n || !isalnum((unsigned char)msg[next + 14u]))) {
        if (!obs_buf_append_cstr(dst, " [REDACTED_RRN]")) return -1;
        (*count)++;
        *out_i = next + 14u;
        return 1;
    }
    if (is_kr_rrn13_at(msg, n, next)) {
        if (!obs_buf_append_cstr(dst, " [REDACTED_RRN]")) return -1;
        (*count)++;
        *out_i = next + 13u;
        return 1;
    }
    return 0;
}

SALUS_OBS_INTERNAL int scan_and_redact_text(const char* msg, char** out_alloc, int64_t* out_count) {
    if (out_count) *out_count = 0;
    if (out_alloc) *out_alloc = NULL;
    if (!msg) return 0;
    size_t n = strlen(msg);
    ObsStrBuf sb = {NULL, 0u, 0u};
    ObsStrBuf* dst = out_alloc ? &sb : NULL;
    if (dst) {
        size_t init_cap = n + 32u;
        sb.data = (char*)malloc(init_cap);
        if (!sb.data) return -1;
        sb.cap = init_cap;
        sb.data[0] = '\0';
    }
    int64_t count = 0;
    size_t i = 0;
    size_t esc_checked_end = 0u;
    size_t esc_key_skip_end = 0u;
    size_t plain_key_skip_end = 0u;
    char line_quote = '\0';
    while (i < n) {
        {
            StructuredJsonKey jk;
            if (match_structured_json_sensitive_key(
                    msg, n, i, line_quote, &jk, &esc_key_skip_end, &plain_key_skip_end)) {
                if (!obs_buf_append(dst, msg + i, jk.after_colon - i)) {
                    free(sb.data);
                    return -1;
                }
                size_t v = jk.after_colon;
                while (v < n) {
                    if (msg[v] == ' ' || msg[v] == '\t' || msg[v] == '\r' || msg[v] == '\n') {
                        if (!obs_buf_append(dst, msg + v, 1u)) { free(sb.data); return -1; }
                        ++v;
                        continue;
                    }
                    if (jk.bs_run > 0u && msg[v] == '\\') {
                        size_t wstep = match_escaped_ws_unit(msg, n, v);
                        if (wstep > 0u) {
                            if (!obs_buf_append(dst, msg + v, wstep)) { free(sb.data); return -1; }
                            v += wstep;
                            continue;
                        }
                    }
                    break;
                }
                count++;
                int consumed_structured = 0;
                size_t v_bs_run = jk.bs_run;
                char v_q = jk.quote;
                size_t v_q_mult = jk.q_mult;
                size_t v_tail_bs = jk.tail_bs;
                size_t v_tail_count = jk.tail_count;
                size_t v_unit_count = jk.unit_count;
                int v_use_esc = (jk.bs_run > 0u && v < n && msg[v] == '\\');
                if (!v_use_esc && jk.bs_run == 0u && v < n && msg[v] == '\\') {
                    EscQuoteSpec vq_spec;
                    if (parse_esc_quote_open_at(msg, n, v, line_quote, 1, &vq_spec)) {
                        v_bs_run = vq_spec.bs_run;
                        v_q = vq_spec.esc_q;
                        v_q_mult = vq_spec.q_mult;
                        v_tail_bs = vq_spec.tail_bs;
                        v_tail_count = vq_spec.tail_count;
                        v_unit_count = vq_spec.unit_count;
                        if ((v_unit_count % 2u) == 0u) {
                            size_t ap = skip_esc_ws_bounded(msg, n, vq_spec.after_open);
                            if (ap >= n || msg[ap] == '}' || msg[ap] == ']' ||
                                msg[ap] == '\r' || msg[ap] == '\n' ||
                                is_closing_line_quote_at(msg, n, ap, line_quote) ||
                                (msg[ap] == ',' && is_after_delim_json_key(msg, n, ap + 1u))) {
                                v_unit_count /= 2u;
                            }
                        }
                        v_use_esc = 1;
                    }
                }
                if (v_use_esc) {
                    size_t open_end = v;
                    size_t matched_open = 0u;
                    for (size_t u = 0u; u < v_unit_count; ++u) {
                        int extra = 0;
                        size_t nx = match_esc_quote_unit_at(
                            msg, n, open_end, v_bs_run, 1, v_q, v_q_mult,
                            v_tail_bs, v_tail_count, &extra);
                        if (nx == 0u || extra) break;
                        open_end = nx;
                        ++matched_open;
                    }
                    if (matched_open == v_unit_count) {
                        if (!obs_buf_append(dst, msg + v, open_end - v) ||
                            !obs_buf_append_cstr(dst, jk.tag)) {
                            free(sb.data);
                            return -1;
                        }
                        size_t cur = open_end;
                        while (cur < n && msg[cur] != '\r' && msg[cur] != '\n') {
                            if (msg[cur] == '\\') {
                                int extra_q = 0;
                                size_t first_end = match_esc_quote_unit_at(
                                    msg, n, cur, v_bs_run, 0, v_q, v_q_mult,
                                    v_tail_bs, v_tail_count, &extra_q);
                                if (first_end > 0u) {
                                    size_t c_end = first_end;
                                    size_t close_units = 1u;
                                    size_t emit_start = cur;
                                    if (!extra_q) {
                                        while (close_units < v_unit_count || (v_unit_count > 1u && (close_units % (2u * v_unit_count)) != 0u)) {
                                            int nx_extra = 0;
                                            size_t nx = match_esc_quote_unit_at(
                                                msg, n, c_end, v_bs_run, 0, v_q, v_q_mult,
                                                v_tail_bs, v_tail_count, &nx_extra);
                                            if (nx == 0u) break;
                                            c_end = nx;
                                            ++close_units;
                                            if (close_units == v_unit_count || nx_extra) {
                                                if (v_unit_count == 1u) break;
                                            }
                                        }
                                        if (v_unit_count > 1u) {
                                            for (;;) {
                                                int nx_extra = 0;
                                                size_t nx = match_esc_quote_unit_at(
                                                    msg, n, c_end, v_bs_run, 0, v_q, v_q_mult,
                                                    v_tail_bs, v_tail_count, &nx_extra);
                                                if (nx == 0u) break;
                                                c_end = nx;
                                                ++close_units;
                                                if (nx_extra) break;
                                            }
                                        }
                                    }
                                    if (v_unit_count == 1u ||
                                        (close_units >= v_unit_count && (close_units % (2u * v_unit_count)) != 0u)) {
                                        if (!obs_buf_append(dst, msg + emit_start,
                                                            (v_unit_count == 1u) ? (first_end - cur)
                                                                                 : (open_end - v))) {
                                            free(sb.data);
                                            return -1;
                                        }
                                        cur = (v_unit_count == 1u) ? first_end : c_end;
                                        break;
                                    }
                                    cur = c_end;
                                    continue;
                                }
                                size_t next_cur = cur;
                                if (skip_esc_quote_nonclose_backslash_run(
                                        msg, n, cur, v_bs_run, v_q, v_q_mult,
                                        v_tail_bs, v_tail_count, v_unit_count, line_quote, 0, &next_cur)) {
                                    const size_t unit_span = open_end - v;
                                    if (next_cur >= cur + unit_span) {
                                        if (!obs_buf_append(dst, msg + next_cur - unit_span,
                                                            unit_span)) {
                                            free(sb.data);
                                            return -1;
                                        }
                                    }
                                    cur = next_cur;
                                    break;
                                }
                                cur = next_cur;
                                continue;
                            }
                            if (line_quote != '\0' && msg[cur] == line_quote) {
                                size_t lq_run = 1u;
                                while (cur + lq_run < n && msg[cur + lq_run] == line_quote) ++lq_run;
                                const size_t after = cur + lq_run;
                                const int is_close = ((lq_run % 2u) == 1u)
                                    ? (after >= n || isspace((unsigned char)msg[after]) ||
                                       is_phi_stop_delim(msg[after]))
                                    : (after >= n || msg[after] == '\r' || msg[after] == '\n' ||
                                       is_phi_stop_delim(msg[after]));
                                if (is_close) break;
                                cur = after;
                                continue;
                            }
                            ++cur;
                        }
                        i = cur;
                        consumed_structured = 1;
                    }
                }
                if (!consumed_structured && v < n && (msg[v] == '"' || msg[v] == '\'')) {
                    const char vq = msg[v];
                    size_t vrun = 0u;
                    while (v + vrun < n && msg[v + vrun] == vq) ++vrun;
                    size_t vq_mult = 1u;
                    if (vq == jk.quote && jk.bs_run == 0u) {
                        vq_mult = jk.q_mult;
                    } else if (line_quote != '\0' && vq == line_quote) {
                        if (vrun >= 4u) {
                            vq_mult = 2u;
                        } else if (vrun == 2u) {
                            size_t sp = skip_esc_ws_bounded(msg, n, v + 2u);
                            if (sp < n && msg[sp] != ',' && msg[sp] != '}' &&
                                msg[sp] != ']' && msg[sp] != '\r' && msg[sp] != '\n' &&
                                !is_closing_line_quote_at(msg, n, sp, line_quote)) {
                                vq_mult = 2u;
                            }
                        }
                    }
                    if (vrun >= vq_mult) {
                        if (!obs_buf_append(dst, msg + v, vq_mult) ||
                            !obs_buf_append_cstr(dst, jk.tag)) {
                            free(sb.data);
                            return -1;
                        }
                        const char inner_lq = (vq_mult == 1u && line_quote != vq) ? line_quote : '\0';
                        size_t cur = v + vq_mult;
                        while (cur < n && msg[cur] != '\r' && msg[cur] != '\n') {
                            if (msg[cur] == '\\') {
                                cur = skip_plain_quote_backslash_run(msg, n, cur, vq, vq_mult, inner_lq);
                                continue;
                            }
                            if (msg[cur] == vq) {
                                size_t qrun = 0u;
                                while (cur + qrun < n && msg[cur + qrun] == vq) ++qrun;
                                if (vq_mult == 1u) {
                                    if (!obs_buf_append(dst, msg + cur, 1u)) {
                                        free(sb.data);
                                        return -1;
                                    }
                                    cur += 1u;
                                    break;
                                }
                                if ((qrun % (2u * vq_mult)) == 0u) {
                                    cur += qrun;
                                    continue;
                                }
                                if (qrun >= vq_mult) {
                                    if (!obs_buf_append(dst, msg + cur, vq_mult)) {
                                        free(sb.data);
                                        return -1;
                                    }
                                    cur += ((qrun % 2u) == 0u) ? qrun : (qrun - 1u);
                                    break;
                                }
                                cur += qrun;
                                continue;
                            }
                            ++cur;
                        }
                        i = cur;
                        consumed_structured = 1;
                    }
                }
                if (!consumed_structured && v < n && (msg[v] == '{' || msg[v] == '[')) {
                    if (!obs_buf_append_cstr(dst, jk.tag)) { free(sb.data); return -1; }
                    size_t depth = 1u;
                    size_t cur = v + 1u;
                    size_t lq_scan_end = 0u;
                    int lq_scan_boundary = 0;
                    int in_str = 0;
                    char str_q = '\0';
                    while (cur < n && depth > 0u) {
                        if (in_str) {
                            if (jk.bs_run > 0u && msg[cur] == '\\') {
                                size_t c_end = cur;
                                size_t close_units = 0u;
                                int extra_q = 0;
                                while (close_units < 2u * jk.unit_count) {
                                    size_t nx = match_esc_quote_unit_at(
                                        msg, n, c_end, jk.bs_run, 1, str_q, jk.q_mult,
                                        jk.tail_bs, jk.tail_count, &extra_q);
                                    if (nx == 0u || extra_q) break;
                                    c_end = nx;
                                    ++close_units;
                                }
                                if (close_units >= jk.unit_count) {
                                    if ((close_units % (2u * jk.unit_count)) != 0u) {
                                        size_t odd_end = cur;
                                        for (size_t u = 0u; u < jk.unit_count; ++u) {
                                            int ex = 0;
                                            odd_end = match_esc_quote_unit_at(
                                                msg, n, odd_end, jk.bs_run, 1, str_q, jk.q_mult,
                                                jk.tail_bs, jk.tail_count, &ex);
                                        }
                                        cur = odd_end;
                                        in_str = 0;
                                        continue;
                                    }
                                    cur = c_end;
                                    continue;
                                }
                                size_t next_cur = cur;
                                if (skip_esc_quote_nonclose_backslash_run(
                                        msg, n, cur, jk.bs_run, str_q, jk.q_mult,
                                        jk.tail_bs, jk.tail_count, jk.unit_count, line_quote, 1, &next_cur)) {
                                    if (next_cur == cur) {
                                        depth = 0u;
                                        break;
                                    }
                                    cur = next_cur;
                                    in_str = 0;
                                    continue;
                                }
                                cur = next_cur;
                                continue;
                            }
                            if (jk.bs_run == 0u) {
                                if (msg[cur] == '\\') {
                                    cur = skip_plain_quote_backslash_run(msg, n, cur, str_q, jk.q_mult, '\0');
                                    continue;
                                }
                                if (msg[cur] == str_q) {
                                    if (jk.q_mult == 1u) {
                                        cur += 1u;
                                        in_str = 0;
                                        continue;
                                    }
                                    size_t qrun = 0u;
                                    while (cur + qrun < n && msg[cur + qrun] == str_q) ++qrun;
                                    if ((qrun % (2u * jk.q_mult)) != 0u && qrun >= jk.q_mult) {
                                        cur += ((qrun % 2u) == 0u) ? qrun : (qrun - 1u);
                                        in_str = 0;
                                        continue;
                                    }
                                    cur += qrun;
                                    continue;
                                }
                            }
                            if (msg[cur] == '\r' || msg[cur] == '\n') break;
                            ++cur;
                            continue;
                        }
                        if (line_quote != '\0' && msg[cur] == line_quote) {
                            if (cur >= lq_scan_end) {
                                lq_scan_end = cur;
                                while (lq_scan_end < n && msg[lq_scan_end] == line_quote) ++lq_scan_end;
                                lq_scan_boundary =
                                    is_esc_strict_outer_close_boundary(msg, n, lq_scan_end, '\0');
                            }
                            const size_t lq_run = lq_scan_end - cur;
                            if ((lq_run % 2u) == 1u && lq_scan_boundary) {
                                break;
                            }
                            if (jk.bs_run > 0u) {
                                cur = lq_scan_end;
                                continue;
                            }
                        }
                        if (jk.bs_run > 0u && msg[cur] == '\\') {
                            size_t open_end = cur;
                            size_t matched_open = 0u;
                            int extra_q = 0;
                            for (size_t u = 0u; u < jk.unit_count; ++u) {
                                size_t nx = match_esc_quote_unit_at(
                                    msg, n, open_end, jk.bs_run, 1, jk.quote, jk.q_mult,
                                    jk.tail_bs, jk.tail_count, &extra_q);
                                if (nx == 0u || extra_q) break;
                                open_end = nx;
                                ++matched_open;
                            }
                            if (matched_open == jk.unit_count) {
                                in_str = 1;
                                str_q = jk.quote;
                                cur = open_end;
                                continue;
                            }
                            while (cur < n && msg[cur] == '\\') ++cur;
                            continue;
                        } else if (jk.bs_run == 0u && (msg[cur] == '"' || msg[cur] == '\'')) {
                            const char cq = msg[cur];
                            size_t qrun = 0u;
                            while (cur + qrun < n && qrun < jk.q_mult && msg[cur + qrun] == cq) {
                                ++qrun;
                            }
                            if (qrun >= jk.q_mult) {
                                in_str = 1;
                                str_q = cq;
                                cur += jk.q_mult;
                                continue;
                            }
                            cur += qrun;
                            continue;
                        }
                        if (msg[cur] == '{' || msg[cur] == '[') {
                            ++depth;
                        } else if (msg[cur] == '}' || msg[cur] == ']') {
                            --depth;
                        }
                        ++cur;
                    }
                    i = cur;
                    consumed_structured = 1;
                }
                if (!consumed_structured) {
                    if (!obs_buf_append_cstr(dst, jk.tag)) { free(sb.data); return -1; }
                    if (v >= n || msg[v] == ',' || msg[v] == '}' || msg[v] == ']') {
                        i = v;
                    } else {
                        i = consume_token_value(msg, n, v, line_quote, jk.is_ssn, &esc_checked_end);
                    }
                }
                continue;
            }
        }
        if (ci_starts_with(msg + i, n - i, "phi:", 4) ||
            ci_starts_with(msg + i, n - i, "patientname=", 12) ||
            ci_starts_with(msg + i, n - i, "patient_name=", 13)) {
            size_t prefix_len = ci_starts_with(msg + i, n - i, "phi:", 4)
                ? 4u
                : (ci_starts_with(msg + i, n - i, "patientname=", 12) ? 12u : 13u);
            char outer_q = (line_quote != '\0')
                ? line_quote
                : ((i > 0u && (msg[i - 1u] == '"' || msg[i - 1u] == '\'')) ? msg[i - 1u] : '\0');
            if (!obs_buf_append_cstr(dst, "[REDACTED_PHI]")) { free(sb.data); return -1; }
            count++;
            i += prefix_len;
            size_t ws_pos = i;
            int saw_esc_ws = 0;
            int saw_esc_non_tab = 0;
            while (ws_pos < n) {
                if (msg[ws_pos] == ' ' || msg[ws_pos] == '\t') {
                    ++ws_pos;
                    continue;
                }
                if (msg[ws_pos] == '\\') {
                    if (is_escaped_ws_sensitive_at(msg, n, ws_pos, &esc_checked_end)) break;
                    size_t wstep = match_escaped_ws_unit(msg, n, ws_pos);
                    if (wstep > 0u) {
                        if (match_escaped_htab_unit(msg, n, ws_pos) == 0u) saw_esc_non_tab = 1;
                        saw_esc_ws = 1;
                        ws_pos += wstep;
                        continue;
                    }
                }
                break;
            }
            if (saw_esc_ws) {
                int stop_before_ws =
                    (ws_pos >= n || msg[ws_pos] == '\r' || msg[ws_pos] == '\n' ||
                     is_phi_stop_delim(msg[ws_pos]) ||
                     is_escaped_ws_sensitive_at(msg, n, ws_pos, &esc_checked_end) ||
                     is_restart_sensitive_field_at(msg, n, ws_pos) ||
                     (saw_esc_non_tab && is_phi_next_field(msg, n, ws_pos)));
                if (!stop_before_ws && outer_q != '\0' && msg[ws_pos] == outer_q) {
                    size_t nrun = 1u;
                    while (ws_pos + nrun < n && msg[ws_pos + nrun] == outer_q) ++nrun;
                    if ((nrun % 2u) == 1u && is_phi_boundary_after_quote(msg, n, ws_pos + nrun)) {
                        stop_before_ws = 1;
                    }
                }
                if (stop_before_ws) {
                    continue;
                }
                i = ws_pos;
            }
            size_t val_start = i;
            size_t first_non_ws = ws_pos;
            while (i < n) {
                char ch = msg[i];
                if (ch == ',' || ch == ';' || ch == '|' || ch == '\r' || ch == '\n' ||
                    is_escaped_ws_sensitive_at(msg, n, i, &esc_checked_end) ||
                    is_restart_sensitive_field_at(msg, n, i)) {
                    break;
                }
                if (ch == '\\') {
                    EscQuoteSpec spec;
                    if (parse_esc_quote_open_at(msg, n, i, outer_q, (i == first_non_ws), &spec)) {
                        const int is_outer_esc_open = (i == first_non_ws);
                        const int at_esc_empty_close =
                            (spec.after_open >= n || msg[spec.after_open] == '\r' ||
                             msg[spec.after_open] == '\n' ||
                             is_closing_line_quote_at(msg, n, spec.after_open, outer_q) ||
                             is_esc_strict_outer_close_boundary(msg, n, spec.after_open, outer_q) ||
                             ((msg[spec.after_open] == ',' || msg[spec.after_open] == ';') &&
                              is_after_delim_json_key(msg, n, spec.after_open + 1u)));
                        if (at_esc_empty_close) {
                            if ((spec.unit_count % 2u) == 1u) {
                                i = spec.last_unit_start;
                                break;
                            }
                            if (i > first_non_ws) break;
                            i = spec.after_open;
                            break;
                        }
                        i = spec.after_open;
                        size_t span_start = i;
                        int closed_outer = 0;
                        while (i < n) {
                            char qch = msg[i];
                            if (qch == '\r' || qch == '\n' ||
                                is_escaped_ws_sensitive_at(msg, n, i, &esc_checked_end)) {
                                break;
                            }
                            if (qch == '\\') {
                                int extra_q = 0;
                                size_t first_end = match_esc_quote_unit_at(
                                    msg, n, i, spec.bs_run, 0, spec.esc_q, spec.q_mult,
                                    spec.tail_bs, spec.tail_count, &extra_q);
                                if (first_end > 0u) {
                                    size_t c_end = first_end;
                                    size_t last_close_start = i;
                                    size_t close_units = 1u;
                                    if (!extra_q) {
                                        for (;;) {
                                            int nx_extra = 0;
                                            size_t next_end = match_esc_quote_unit_at(
                                                msg, n, c_end, spec.bs_run, 0, spec.esc_q,
                                                spec.q_mult, spec.tail_bs, spec.tail_count,
                                                &nx_extra);
                                            if (next_end == 0u) break;
                                            last_close_start = c_end;
                                            c_end = next_end;
                                            ++close_units;
                                            if (nx_extra) break;
                                        }
                                    }
                                    if (close_units >= spec.unit_count) {
                                        if ((spec.unit_count % 2u) == 1u) {
                                            if ((close_units % 2u) == 0u) {
                                                if (is_esc_strict_outer_close_boundary(msg, n, c_end, outer_q)) {
                                                    i = last_close_start;
                                                    closed_outer = 1;
                                                    break;
                                                }
                                                i = c_end;
                                                continue;
                                            }
                                            int at_outer_close =
                                                is_esc_outer_close_boundary(msg, n, c_end, outer_q);
                                            if (!at_outer_close && outer_q != '\0' &&
                                                c_end < n && msg[c_end] == outer_q) {
                                                size_t qrun = 1u;
                                                while (c_end + qrun < n && msg[c_end + qrun] == outer_q) ++qrun;
                                                if (is_phi_boundary_after_quote(msg, n, c_end + qrun)) {
                                                    at_outer_close = 1;
                                                }
                                            }
                                            i = c_end;
                                            closed_outer = is_outer_esc_open && at_outer_close;
                                            break;
                                        }
                                        if ((close_units % 2u) == 1u) {
                                            if (is_esc_outer_close_boundary(msg, n, c_end, outer_q)) {
                                                i = last_close_start;
                                                closed_outer = 1;
                                                break;
                                            }
                                            i = c_end;
                                            continue;
                                        }
                                        if ((close_units % (2u * spec.unit_count)) == 0u) {
                                            i = c_end;
                                            continue;
                                        }
                                        if ((close_units % spec.unit_count) != 0u) {
                                            if (is_esc_outer_close_boundary(msg, n, c_end, outer_q)) {
                                                i = c_end;
                                                closed_outer = 1;
                                                break;
                                            }
                                            i = c_end;
                                            continue;
                                        }
                                        if (is_esc_strict_outer_close_boundary(msg, n, c_end, outer_q)) {
                                            i = c_end;
                                            closed_outer = is_outer_esc_open;
                                            break;
                                        }
                                        i = c_end;
                                        continue;
                                    }
                                    if (((spec.unit_count > 1u && (spec.unit_count % 2u) == 1u && close_units == 1u) ||
                                         (spec.unit_count > 2u && (spec.unit_count % 4u) == 2u && close_units == 2u)) &&
                                        is_esc_strict_outer_close_boundary(msg, n, c_end, outer_q)) {
                                        i = c_end;
                                        closed_outer = is_outer_esc_open;
                                        break;
                                    }
                                    i = c_end;
                                    continue;
                                }
                                size_t next_i = i;
                                if (skip_esc_quote_nonclose_backslash_run(
                                        msg, n, i, spec.bs_run, spec.esc_q, spec.q_mult,
                                        spec.tail_bs, spec.tail_count, spec.unit_count, outer_q, 0, &next_i)) {
                                    i = next_i;
                                    closed_outer = 1;
                                    break;
                                }
                                i = next_i;
                                continue;
                            }
                            if (outer_q != '\0' && qch == outer_q) {
                                if (qch == '\'' && is_phi_apostrophe_inner(msg, n, i)) {
                                    ++i;
                                    continue;
                                }
                                size_t qrun = 1u;
                                while (i + qrun < n && msg[i + qrun] == outer_q) ++qrun;
                                if ((qrun % 2u) == 1u &&
                                    is_phi_boundary_after_quote(msg, n, i + qrun)) {
                                    i += qrun - 1u;
                                    closed_outer = 1;
                                    break;
                                }
                                if ((qrun % 2u) == 0u &&
                                    is_phi_boundary_after_quote(msg, n, i + qrun)) {
                                    i += qrun;
                                    closed_outer = 1;
                                    break;
                                }
                                if (qrun > 1u) {
                                    i += qrun;
                                    continue;
                                }
                            }
                            if (qch == ' ' || qch == '\t' || i == span_start) {
                                size_t next = (qch == ' ' || qch == '\t') ? i : span_start;
                                while (next < n && (msg[next] == ' ' || msg[next] == '\t')) ++next;
                                size_t new_i = next;
                                int id_rc = try_consume_phi_embedded_id(msg, n, next, dst, &count, &new_i);
                                if (id_rc < 0) { free(sb.data); return -1; }
                                if (id_rc > 0) { i = new_i; continue; }
                                if (qch == ' ' || qch == '\t') { i = next; continue; }
                            }
                            ++i;
                        }
                        if (closed_outer) break;
                        continue;
                    }
                    size_t cbs = 0u;
                    while (i + cbs < n && msg[i + cbs] == '\\') ++cbs;
                    if ((cbs % 2u) == 0u) {
                        i += cbs;
                        continue;
                    }
                    if (i + cbs < n && msg[i + cbs] != '\r' && msg[i + cbs] != '\n') {
                        i += cbs + 1u;
                        continue;
                    }
                    i += cbs;
                    continue;
                }
                if (ch == '"' || ch == '\'') {
                    char q = ch;
                    if (q == '\'' && i > first_non_ws && is_phi_apostrophe_inner(msg, n, i)) {
                        ++i;
                        continue;
                    }
                    if (q == '\'' && q != outer_q && i > val_start && is_preceded_by_phi_letter(msg, i)) {
                        ++i;
                        continue;
                    }
                    size_t run = 1u;
                    while (i + run < n && msg[i + run] == q) ++run;
                    int is_csv_outer = 0;
                    if (q == outer_q) {
                        const int at_plain_empty_close = (i > first_non_ws)
                            ? is_phi_boundary_after_quote(msg, n, i + run)
                            : (is_esc_strict_outer_close_boundary(msg, n, i + run, outer_q) ||
                               (i + run < n && (msg[i + run] == ',' || msg[i + run] == ';') &&
                                (is_after_delim_json_key(msg, n, i + run + 1u) ||
                                 (msg[i + run] == ',' && i + run + 1u < n &&
                                  (msg[i + run + 1u] == outer_q ||
                                   isdigit((unsigned char)msg[i + run + 1u]))))));
                        if ((run % 2u) == 1u && at_plain_empty_close) {
                            i += run - 1u;
                            break;
                        }
                        if (run >= 2u && is_esc_strict_outer_close_boundary(msg, n, i + run, outer_q)) {
                            i += run;
                            continue;
                        }
                        if (run == 1u && i != first_non_ws) {
                            ++i;
                            continue;
                        }
                        if (run >= 2u && (run % 2u) == 0u) is_csv_outer = 1;
                    } else {
                        if (run == 1u && i > first_non_ws &&
                            msg[i - 1u] != ' ' && msg[i - 1u] != '\t' &&
                            is_phi_boundary_after_quote(msg, n, i + 1u)) {
                            break;
                        }
                        if (run >= 2u && is_esc_strict_outer_close_boundary(msg, n, i + run, outer_q)) {
                            i += run;
                            continue;
                        }
                    }
                    i += run;
                    size_t span_start = i;
                    while (i < n) {
                        char qch = msg[i];
                        if (qch == '\r' || qch == '\n' ||
                            is_escaped_ws_sensitive_at(msg, n, i, &esc_checked_end)) {
                            break;
                        }
                        if (qch == '\\') {
                            i = skip_plain_quote_backslash_run(msg, n, i, q, run, outer_q);
                            continue;
                        }
                        if (!is_csv_outer && outer_q != '\0' && q != outer_q && qch == outer_q) {
                            if (qch == '\'' && is_phi_apostrophe_inner(msg, n, i)) {
                                ++i;
                                continue;
                            }
                            size_t qrun = 1u;
                            while (i + qrun < n && msg[i + qrun] == outer_q) ++qrun;
                            const size_t after = i + qrun;
                            if ((qrun % 2u) == 1u && is_phi_boundary_after_quote(msg, n, after)) {
                                i += qrun - 1u;
                                break;
                            }
                            if ((qrun % 2u) == 0u &&
                                (after >= n || msg[after] == '\r' || msg[after] == '\n' ||
                                 msg[after] == '}' || msg[after] == ']' || msg[after] == ')')) {
                                break;
                            }
                            i += qrun;
                            continue;
                        }
                        if (qch == q) {
                            if (q == '\'' && is_phi_apostrophe_inner(msg, n, i)) {
                                ++i;
                                continue;
                            }
                            size_t qrun = 1u;
                            while (i + qrun < n && msg[i + qrun] == q) ++qrun;
                            if (is_csv_outer) {
                                if ((qrun % 2u) == 1u && is_phi_boundary_after_quote(msg, n, i + qrun)) {
                                    i += qrun - 1u;
                                    break;
                                }
                                if ((qrun % (2u * run)) == 0u) {
                                    i += qrun;
                                    continue;
                                }
                                if (qrun >= run && (qrun % 2u) == 0u) {
                                    if ((qrun % run) != 0u) {
                                        if (is_phi_boundary_after_quote(msg, n, i + qrun)) {
                                            i += qrun;
                                            break;
                                        }
                                    } else if (is_esc_strict_outer_close_boundary(msg, n, i + qrun, outer_q)) {
                                        i += qrun;
                                        break;
                                    }
                                }
                                i += qrun;
                                continue;
                            } else if (q == outer_q) {
                                if ((qrun % 2u) == 0u) {
                                    if (is_phi_strict_outer_close(msg, n, i + qrun)) {
                                        i += qrun - 1u;
                                        break;
                                    }
                                    i += qrun;
                                    continue;
                                }
                                i += qrun;
                                break;
                            } else {
                                if ((run % 2u) == 1u && (qrun % 2u) == 0u) {
                                    i += qrun;
                                    continue;
                                }
                                if ((run % 2u) == 0u) {
                                    if ((qrun % (2u * run)) == 0u) {
                                        i += qrun;
                                        continue;
                                    }
                                    if (qrun >= run) {
                                        if ((qrun % 2u) == 1u || (qrun % run) != 0u) {
                                            if (is_phi_boundary_after_quote(msg, n, i + qrun)) {
                                                i += qrun;
                                                break;
                                            }
                                        } else if (is_esc_strict_outer_close_boundary(msg, n, i + qrun, outer_q)) {
                                            i += qrun;
                                            break;
                                        }
                                    }
                                    i += qrun;
                                    continue;
                                }
                                if (qrun >= run ||
                                    (run > 1u && (run % 2u) == 1u && qrun == 1u &&
                                     is_phi_strict_outer_close(msg, n, i + 1u))) {
                                    i += qrun;
                                    break;
                                }
                                i += qrun;
                                continue;
                            }
                        }
                        if (qch == ' ' || qch == '\t' || i == span_start) {
                            size_t next = (qch == ' ' || qch == '\t') ? i : span_start;
                            while (next < n && (msg[next] == ' ' || msg[next] == '\t')) ++next;
                            size_t new_i = next;
                            int id_rc = try_consume_phi_embedded_id(msg, n, next, dst, &count, &new_i);
                            if (id_rc < 0) { free(sb.data); return -1; }
                            if (id_rc > 0) { i = new_i; continue; }
                            if (qch == ' ' || qch == '\t') { i = next; continue; }
                        }
                        ++i;
                    }
                    continue;
                }
                if (ch == ' ' || ch == '\t') {
                    size_t next = i;
                    while (next < n && (msg[next] == ' ' || msg[next] == '\t')) ++next;
                    if (next >= n || msg[next] == ',' || msg[next] == ';' || msg[next] == '|' ||
                        msg[next] == '\r' || msg[next] == '\n') {
                        break;
                    }
                    if (outer_q != '\0' && msg[next] == outer_q) {
                        size_t nrun = 1u;
                        while (next + nrun < n && msg[next + nrun] == outer_q) ++nrun;
                        if ((nrun % 2u) == 1u && is_phi_boundary_after_quote(msg, n, next + nrun)) {
                            i = next + nrun - 1u;
                            break;
                        }
                    }
                    if (msg[next] == '"' || msg[next] == '\'') {
                        i = next;
                        continue;
                    }
                    if (is_phi_next_field(msg, n, next) ||
                        is_escaped_ws_sensitive_at(msg, n, next, &esc_checked_end) ||
                        is_restart_sensitive_field_at(msg, n, next)) {
                        break;
                    }
                    size_t new_i = next;
                    int id_rc = try_consume_phi_embedded_id(msg, n, next, dst, &count, &new_i);
                    if (id_rc < 0) { free(sb.data); return -1; }
                    if (id_rc > 0) {
                        i = new_i;
                        continue;
                    }
                    i = next;
                    continue;
                }
                ++i;
            }
            continue;
        }
        if (is_hl7_start_boundary_at(msg, n, i) &&
            (ci_starts_with(msg + i, n - i, "pid|", 4) ||
             ci_starts_with(msg + i, n - i, "nk1|", 4))) {
            if (!obs_buf_append_cstr(dst, "[REDACTED_PHI]")) { free(sb.data); return -1; }
            count++;
            i += 4;
            while (i < n && msg[i] != '\r' && msg[i] != '\n') {
                if (line_quote != '\0') {
                    if (msg[i] == '\\' && i + 1u < n &&
                        (msg[i + 1u] == '\\' || msg[i + 1u] == line_quote)) {
                        i += 2u;
                        continue;
                    }
                    if (msg[i] == line_quote) {
                        if (line_quote == '\'' && is_phi_apostrophe_inner(msg, n, i)) {
                            ++i;
                            continue;
                        }
                        size_t qrun = 1u;
                        while (i + qrun < n && msg[i + qrun] == line_quote) ++qrun;
                        const size_t after = i + qrun;
                        if (after >= n ||
                            ((qrun % 2u) == 1u && is_hl7_outer_quote_close(msg, n, after))) {
                            i += qrun - 1u;
                            break;
                        }
                        i += qrun;
                        continue;
                    }
                }
                ++i;
            }
            continue;
        }
        if (ci_starts_with(msg + i, n - i, "bearer", 6)) {
            size_t sep = match_auth_scheme_sep(msg, n, i + 6u);
            if (sep > 0u) {
                if (!obs_buf_append_cstr(dst, "Bearer [REDACTED_TOKEN]")) { free(sb.data); return -1; }
                count++;
                i = consume_token_value(msg, n, i + 6u + sep, line_quote, 0, &esc_checked_end);
                continue;
            }
        }
        if (ci_starts_with(msg + i, n - i, "basic", 5)) {
            size_t sep = match_auth_scheme_sep(msg, n, i + 5u);
            if (sep > 0u) {
                if (!obs_buf_append_cstr(dst, "Basic [REDACTED_TOKEN]")) { free(sb.data); return -1; }
                count++;
                i = consume_token_value(msg, n, i + 5u + sep, line_quote, 0, &esc_checked_end);
                continue;
            }
        }
        if (ci_starts_with(msg + i, n - i, "ssn=", 4)) {
            if (!obs_buf_append_cstr(dst, "ssn=[REDACTED_SSN]")) { free(sb.data); return -1; }
            count++;
            i = consume_token_value(msg, n, i + 4u, line_quote, 1, &esc_checked_end);
            continue;
        }
        if (ci_starts_with(msg + i, n - i, "rrn=", 4) || ci_starts_with(msg + i, n - i, "rrn:", 4)) {
            if (!obs_buf_append_cstr(dst, "[REDACTED_RRN]")) { free(sb.data); return -1; }
            count++;
            i = consume_token_value(msg, n, i + 4u, line_quote, 0, &esc_checked_end);
            continue;
        }
        if (is_ssn_at(msg, n, i)) {
            if (!obs_buf_append_cstr(dst, "[REDACTED_SSN]")) { free(sb.data); return -1; }
            count++;
            i += 11;
            continue;
        }
        if (is_rrn_dash_at(msg, n, i)) {
            if (!obs_buf_append_cstr(dst, "[REDACTED_RRN]")) { free(sb.data); return -1; }
            count++;
            i += 14;
            continue;
        }
        if (is_kr_rrn13_at(msg, n, i)) {
            if (!obs_buf_append_cstr(dst, "[REDACTED_RRN]")) { free(sb.data); return -1; }
            count++;
            i += 13;
            continue;
        }
        if (msg[i] == '\r' || msg[i] == '\n') {
            line_quote = '\0';
        } else if (line_quote != '\0') {
            if (msg[i] == '\\' && i + 1u < n &&
                (msg[i + 1u] == '\\' || msg[i + 1u] == line_quote)) {
                if (!obs_buf_append(dst, msg + i, 2u)) { free(sb.data); return -1; }
                i += 2u;
                continue;
            }
            if (msg[i] == line_quote) {
                if (line_quote == '\'' && is_phi_apostrophe_inner(msg, n, i)) {
                    if (!obs_buf_append(dst, msg + i, 1u)) { free(sb.data); return -1; }
                    ++i;
                    continue;
                }
                if (i + 1u < n && msg[i + 1u] == line_quote &&
                    !is_phi_boundary_after_quote(msg, n, i + 2u)) {
                    if (i + 2u < n &&
                        match_structured_json_sensitive_key(
                            msg, n, i + 1u, line_quote, NULL, &esc_key_skip_end,
                            &plain_key_skip_end)) {
                        if (!obs_buf_append(dst, msg + i, 1u)) { free(sb.data); return -1; }
                        ++i;
                        continue;
                    }
                    if (!obs_buf_append(dst, msg + i, 2u)) { free(sb.data); return -1; }
                    i += 2u;
                    continue;
                }
                line_quote = '\0';
            }
        } else if (msg[i] == '"' ||
                   (msg[i] == '\'' && !(i > 0u && is_preceded_by_phi_letter(msg, i)))) {
            line_quote = msg[i];
        }
        if (!obs_buf_append(dst, msg + i, 1u)) { free(sb.data); return -1; }
        ++i;
    }
    if (out_count) *out_count = count;
    if (out_alloc) *out_alloc = sb.data;
    return 0;
}

SALUS_OBS_INTERNAL int64_t count_sensitive_patterns(const char* msg) {
    int64_t count = 0;
    (void)scan_and_redact_text(msg, NULL, &count);
    return count;
}
