#include "obs_shim_internal.h"

int32_t salus_rt_log_open(const char* path) {
    if (!path || path[0] == '\0' || strlen(path) >= MAX_PATH_LEN) return SALUS_OBS_ERR_INVALID;
    char norm[MAX_PATH_LEN];
    normalize_obs_path(path, norm, sizeof(norm));
    pthread_mutex_lock(&g_obs_mu);
    if (path_in_audit_sinks(norm) || file_has_audit_magic(path)) {
        pthread_mutex_unlock(&g_obs_mu);
        return SALUS_OBS_ERR_CHANNEL_COLLISION;
    }
    struct stat pre_st;
    if (stat(path, &pre_st) == 0 && dev_ino_in_audit_sinks(pre_st.st_dev, pre_st.st_ino)) {
        pthread_mutex_unlock(&g_obs_mu);
        return SALUS_OBS_ERR_CHANNEL_COLLISION;
    }
    for (int i = 0; i < MAX_SINKS; ++i) {
        if (!g_logs[i].in_use) {
            int fd = open(path, O_WRONLY | O_CREAT | O_APPEND | O_NOFOLLOW, 0600);
            if (fd < 0) {
                pthread_mutex_unlock(&g_obs_mu);
                return SALUS_OBS_ERR_IO;
            }
            (void)fchmod(fd, 0600);
            FILE* fp = fdopen(fd, "a");
            if (!fp) {
                close(fd);
                pthread_mutex_unlock(&g_obs_mu);
                return SALUS_OBS_ERR_IO;
            }
            struct stat fd_st;
            if (fstat(fileno(fp), &fd_st) != 0) {
                fclose(fp);
                pthread_mutex_unlock(&g_obs_mu);
                return SALUS_OBS_ERR_IO;
            }
            if (dev_ino_in_audit_sinks(fd_st.st_dev, fd_st.st_ino)) {
                fclose(fp);
                pthread_mutex_unlock(&g_obs_mu);
                return SALUS_OBS_ERR_CHANNEL_COLLISION;
            }
            uint32_t next_gen = (g_logs[i].gen & 0x7FFFFFu) + 1u;
            if (next_gen == 0 || next_gen > 0x7FFFFFu) next_gen = 1u;
            g_logs[i].in_use = 1;
            g_logs[i].gen = next_gen;
            g_logs[i].fp = fp;
            snprintf(g_logs[i].path, sizeof(g_logs[i].path), "%s", norm);
            g_logs[i].has_dev_ino = 1;
            g_logs[i].dev = fd_st.st_dev;
            g_logs[i].ino = fd_st.st_ino;
            g_logs[i].redactions = 0;
            int32_t h = encode_obs_handle(i, next_gen);
            pthread_mutex_unlock(&g_obs_mu);
            return h;
        }
    }
    pthread_mutex_unlock(&g_obs_mu);
    return SALUS_OBS_ERR_FULL;
}

static int write_json_escaped(FILE* fp, const char* s) {
    for (const unsigned char* p = (const unsigned char*)s; *p; ++p) {
        unsigned char c = *p;
        if (c == '"') {
            if (fputs("\\\"", fp) == EOF) return -1;
        } else if (c == '\\') {
            if (fputs("\\\\", fp) == EOF) return -1;
        } else if (c == '\n') {
            if (fputs("\\n", fp) == EOF) return -1;
        } else if (c == '\r') {
            if (fputs("\\r", fp) == EOF) return -1;
        } else if (c == '\t') {
            if (fputs("\\t", fp) == EOF) return -1;
        } else if (c < 0x20) {
            if (fprintf(fp, "\\u%04x", (unsigned int)c) < 0) return -1;
        } else {
            if (fputc((int)c, fp) == EOF) return -1;
        }
    }
    return 0;
}

int32_t salus_rt_log_write(int32_t handle, int32_t level, const char* component, const char* message) {
    if (!component || !message || level < SALUS_LOG_INFO || level > SALUS_LOG_ERROR) {
        return SALUS_OBS_ERR_INVALID;
    }
    char* clean_comp = NULL;
    char* clean_msg = NULL;
    int64_t comp_matched = 0;
    int64_t matched = 0;
    if (scan_and_redact_text(component, &clean_comp, &comp_matched) != 0 ||
        scan_and_redact_text(message, &clean_msg, &matched) != 0) {
        free(clean_comp);
        free(clean_msg);
        return SALUS_OBS_ERR_IO;
    }
    pthread_mutex_lock(&g_obs_mu);
    LogSink* s = get_log_locked(handle);
    if (!s) {
        pthread_mutex_unlock(&g_obs_mu);
        free(clean_comp);
        free(clean_msg);
        return SALUS_OBS_ERR_NOT_FOUND;
    }
    const char* lvl = (level == SALUS_LOG_ERROR) ? "ERROR" : (level == SALUS_LOG_WARN ? "WARN" : "INFO");
    s->redactions += comp_matched + matched;
    if (fprintf(s->fp, "{\"level\":\"%s\",\"component\":\"", lvl) < 0 ||
        write_json_escaped(s->fp, clean_comp) < 0 ||
        fputs("\",\"msg\":\"", s->fp) == EOF ||
        write_json_escaped(s->fp, clean_msg) < 0 ||
        fputs("\"}\n", s->fp) == EOF) {
        free(clean_comp);
        free(clean_msg);
        pthread_mutex_unlock(&g_obs_mu);
        return SALUS_OBS_ERR_IO;
    }
    free(clean_comp);
    free(clean_msg);
    if (fflush(s->fp) != 0) {
        pthread_mutex_unlock(&g_obs_mu);
        return SALUS_OBS_ERR_IO;
    }
    pthread_mutex_unlock(&g_obs_mu);
    return SALUS_OBS_OK;
}

int64_t salus_rt_log_redaction_count(int32_t handle) {
    pthread_mutex_lock(&g_obs_mu);
    LogSink* s = get_log_locked(handle);
    int64_t rc = s ? s->redactions : (int64_t)SALUS_OBS_ERR_NOT_FOUND;
    pthread_mutex_unlock(&g_obs_mu);
    return rc;
}

int32_t salus_rt_log_close(int32_t handle) {
    pthread_mutex_lock(&g_obs_mu);
    LogSink* s = get_log_locked(handle);
    if (!s) {
        pthread_mutex_unlock(&g_obs_mu);
        return SALUS_OBS_ERR_NOT_FOUND;
    }
    uint32_t prev_gen = s->gen;
    fclose(s->fp);
    memset(s, 0, sizeof(*s));
    s->gen = prev_gen;
    pthread_mutex_unlock(&g_obs_mu);
    return SALUS_OBS_OK;
}

int32_t salus_rt_metric_counter_inc(const char* name, int64_t delta) {
    if (!name || name[0] == '\0' || strlen(name) >= 128) return SALUS_OBS_ERR_INVALID;
    pthread_mutex_lock(&g_obs_mu);
    for (int i = 0; i < MAX_METRICS; ++i) {
        if (g_counters[i].in_use && strcmp(g_counters[i].name, name) == 0) {
            if ((delta > 0 && g_counters[i].value > INT64_MAX - delta) ||
                (delta < 0 && g_counters[i].value < INT64_MIN - delta)) {
                pthread_mutex_unlock(&g_obs_mu);
                return SALUS_OBS_ERR_INVALID;
            }
            g_counters[i].value += delta;
            pthread_mutex_unlock(&g_obs_mu);
            return SALUS_OBS_OK;
        }
    }
    for (int i = 0; i < MAX_METRICS; ++i) {
        if (!g_counters[i].in_use) {
            g_counters[i].in_use = 1;
            snprintf(g_counters[i].name, sizeof(g_counters[i].name), "%s", name);
            g_counters[i].value = delta;
            pthread_mutex_unlock(&g_obs_mu);
            return SALUS_OBS_OK;
        }
    }
    pthread_mutex_unlock(&g_obs_mu);
    return SALUS_OBS_ERR_FULL;
}

int64_t salus_rt_metric_counter_get(const char* name) {
    if (!name || name[0] == '\0') return 0;
    pthread_mutex_lock(&g_obs_mu);
    int64_t val = 0;
    for (int i = 0; i < MAX_METRICS; ++i) {
        if (g_counters[i].in_use && strcmp(g_counters[i].name, name) == 0) {
            val = g_counters[i].value;
            break;
        }
    }
    pthread_mutex_unlock(&g_obs_mu);
    return val;
}

int32_t salus_rt_metric_hist_observe_ms(const char* name, int64_t value_ms) {
    if (!name || name[0] == '\0' || strlen(name) >= 128 ||
        value_ms < 0 || value_ms > SALUS_OBS_MAX_HIST_MS) {
        return SALUS_OBS_ERR_INVALID;
    }
    pthread_mutex_lock(&g_obs_mu);
    for (int i = 0; i < MAX_METRICS; ++i) {
        if (g_hists[i].in_use && strcmp(g_hists[i].name, name) == 0) {
            g_hists[i].count++;
            if (value_ms > g_hists[i].max_ms) g_hists[i].max_ms = value_ms;
            pthread_mutex_unlock(&g_obs_mu);
            return SALUS_OBS_OK;
        }
    }
    for (int i = 0; i < MAX_METRICS; ++i) {
        if (!g_hists[i].in_use) {
            g_hists[i].in_use = 1;
            snprintf(g_hists[i].name, sizeof(g_hists[i].name), "%s", name);
            g_hists[i].count = 1;
            g_hists[i].max_ms = value_ms;
            pthread_mutex_unlock(&g_obs_mu);
            return SALUS_OBS_OK;
        }
    }
    pthread_mutex_unlock(&g_obs_mu);
    return SALUS_OBS_ERR_FULL;
}

int64_t salus_rt_metric_hist_count(const char* name) {
    if (!name || name[0] == '\0') return 0;
    pthread_mutex_lock(&g_obs_mu);
    int64_t val = 0;
    for (int i = 0; i < MAX_METRICS; ++i) {
        if (g_hists[i].in_use && strcmp(g_hists[i].name, name) == 0) {
            val = g_hists[i].count;
            break;
        }
    }
    pthread_mutex_unlock(&g_obs_mu);
    return val;
}

int64_t salus_rt_metric_hist_max_ms(const char* name) {
    if (!name || name[0] == '\0') return 0;
    pthread_mutex_lock(&g_obs_mu);
    int64_t val = 0;
    for (int i = 0; i < MAX_METRICS; ++i) {
        if (g_hists[i].in_use && strcmp(g_hists[i].name, name) == 0) {
            val = g_hists[i].max_ms;
            break;
        }
    }
    pthread_mutex_unlock(&g_obs_mu);
    return val;
}
