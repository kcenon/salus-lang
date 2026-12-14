/* Live ASan/UBSan runtime harness exercising all 5 standalone C shims:
 *   - framing_shim.c
 *   - observability_shim.c
 *   - pacs_bridge_shim.c
 *   - tls_http_shim.c
 *   - sqlite_shim.c
 */
#if !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif

#include "salus_rt_bytes.h"
#include "salus_rt_db.h"
#include "salus_rt_net.h"
#include "salus_rt_observability.h"
#include "salus_rt_pacs.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

extern int32_t salus_sqlite_open_wal(const char* path);
extern int32_t salus_sqlite_put(int32_t handle, const char* key, const char* val, int64_t ts);
extern const char* salus_sqlite_get(int32_t handle, const char* key);
extern int32_t salus_sqlite_count(int32_t handle);
extern int32_t salus_sqlite_close(int32_t handle);

#define CHECK(cond)                                                              \
    do {                                                                         \
        if (!(cond)) {                                                           \
            fprintf(stderr, "SANITIZER HARNESS FAIL at %s:%d: %s\n", __FILE__,   \
                    __LINE__, #cond);                                            \
            return 1;                                                            \
        }                                                                        \
    } while (0)

static int test_framing(void) {
    CHECK(strcmp(salus_rt_bytes_backend_name(), "standalone-framing") == 0);
    int32_t h1 = salus_rt_bytes_new(1024);
    CHECK(h1 > 0);
    CHECK(salus_rt_bytes_mllp_encode(h1, "MSH|^~\\&|A|B") > 0);
    CHECK(salus_rt_bytes_mllp_validate(h1) == SALUS_BYTES_OK);
    CHECK(strcmp(salus_rt_bytes_mllp_decode(h1), "MSH|^~\\&|A|B") == 0);
    CHECK(salus_rt_bytes_dicom_pdu_encode(h1, SALUS_PDU_P_DATA_TF, "hello") > 0);
    CHECK(salus_rt_bytes_dicom_pdu_type(h1) == SALUS_PDU_P_DATA_TF);
    CHECK(salus_rt_bytes_dicom_pdu_payload_len(h1) == 5);
    CHECK(strcmp(salus_rt_bytes_dicom_pdu_payload_str(h1), "hello") == 0);
    /* N9-L3: invalid UTF-8 bytes in MLLP / DICOM PDU getters must return "" fail-closed. */
    CHECK(salus_rt_bytes_mllp_encode(h1, "\xB0" "C") > 0);
    CHECK(strcmp(salus_rt_bytes_mllp_decode(h1), "") == 0);
    CHECK(salus_rt_bytes_dicom_pdu_encode(h1, SALUS_PDU_P_DATA_TF, "\xB0" "C") > 0);
    CHECK(strcmp(salus_rt_bytes_dicom_pdu_payload_str(h1), "") == 0);
    CHECK(salus_rt_bytes_free(h1) == SALUS_BYTES_OK);
    /* Stale generational handle must not alias reopened slot. */
    int32_t h2 = salus_rt_bytes_new(256);
    CHECK(h2 > 0 && h2 != h1);
    CHECK(salus_rt_bytes_len(h1) == SALUS_BYTES_ERR_NOT_FOUND);
    CHECK(salus_rt_bytes_free(h2) == SALUS_BYTES_OK);
    return 0;
}

static int test_observability(const char* dir) {
    char audit_path[512];
    char log_path[512];
    snprintf(audit_path, sizeof(audit_path), "%s/audit.log", dir);
    snprintf(log_path, sizeof(log_path), "%s/ops.log", dir);

    CHECK(strcmp(salus_rt_obs_backend_name(), "standalone-obs") == 0);
    int32_t ah = salus_rt_audit_open(audit_path);
    CHECK(ah > 0);
    CHECK(salus_rt_audit_open(audit_path) == SALUS_OBS_ERR_CHANNEL_COLLISION);
    CHECK(salus_rt_log_open(audit_path) == SALUS_OBS_ERR_CHANNEL_COLLISION);
    /* N8-L4 & N9-L6: path-alias collision via ./, sub/../, symlink, and hardlink caught by (st_dev, st_ino). */
    {
        char dot_alias[512];
        char sub_dir[512];
        char dotdot_alias[512];
        char sym_alias[512];
        char hard_alias[512];
        snprintf(dot_alias, sizeof(dot_alias), "%s/./audit.log", dir);
        snprintf(sub_dir, sizeof(sub_dir), "%s/sub", dir);
        (void)mkdir(sub_dir, 0700);
        snprintf(dotdot_alias, sizeof(dotdot_alias), "%s/sub/../audit.log", dir);
        snprintf(sym_alias, sizeof(sym_alias), "%s/audit_symlink.log", dir);
        snprintf(hard_alias, sizeof(hard_alias), "%s/audit_hardlink.log", dir);
        (void)unlink(sym_alias);
        (void)unlink(hard_alias);
        CHECK(symlink(audit_path, sym_alias) == 0);
        CHECK(link(audit_path, hard_alias) == 0);
        CHECK(salus_rt_log_open(dot_alias) == SALUS_OBS_ERR_CHANNEL_COLLISION);
        CHECK(salus_rt_log_open(dotdot_alias) == SALUS_OBS_ERR_CHANNEL_COLLISION);
        CHECK(salus_rt_log_open(sym_alias) == SALUS_OBS_ERR_CHANNEL_COLLISION);
        CHECK(salus_rt_log_open(hard_alias) == SALUS_OBS_ERR_CHANNEL_COLLISION);
        CHECK(salus_rt_audit_open(dot_alias) == SALUS_OBS_ERR_CHANNEL_COLLISION);
        CHECK(salus_rt_audit_open(sym_alias) == SALUS_OBS_ERR_CHANNEL_COLLISION);
        CHECK(salus_rt_audit_open(hard_alias) == SALUS_OBS_ERR_CHANNEL_COLLISION);
    }
    /* N8-L5(a) & N8-L11: empty fields and over-limit fields (257B actor/action, 1025B resource) rejected. */
    CHECK(salus_rt_audit_append(ah, "", "WRITE", "res", 1000) == SALUS_OBS_ERR_INVALID);
    CHECK(salus_rt_audit_append(ah, "svc", "", "res", 1000) == SALUS_OBS_ERR_INVALID);
    CHECK(salus_rt_audit_append(ah, "svc", "WRITE", "", 1000) == SALUS_OBS_ERR_INVALID);
    {
        char bad_257[258];
        char bad_1025[1026];
        memset(bad_257, 'A', 257);
        bad_257[257] = '\0';
        memset(bad_1025, 'R', 1025);
        bad_1025[1025] = '\0';
        CHECK(salus_rt_audit_append(ah, bad_257, "WRITE", "res", 1000) == SALUS_OBS_ERR_INVALID);
        CHECK(salus_rt_audit_append(ah, "svc", bad_257, "res", 1000) == SALUS_OBS_ERR_INVALID);
        CHECK(salus_rt_audit_append(ah, "svc", "WRITE", bad_1025, 1000) == SALUS_OBS_ERR_INVALID);
    }
    /* N8-L5(d): paths >= 1024 bytes rejected by open & verify_chain. */
    {
        char huge_path[1026];
        memset(huge_path, 'x', 1024);
        huge_path[0] = '/';
        huge_path[1024] = '\0';
        CHECK(salus_rt_audit_open(huge_path) == SALUS_OBS_ERR_INVALID);
        CHECK(salus_rt_log_open(huge_path) == SALUS_OBS_ERR_INVALID);
        CHECK(salus_rt_audit_verify_chain(huge_path) == SALUS_OBS_ERR_INVALID);
    }

    char long_res[601];
    memset(long_res, 'R', 600);
    long_res[600] = '\0';
    CHECK(salus_rt_audit_append(ah, "svc", "WRITE", long_res, 1000) == SALUS_OBS_OK);
    CHECK(salus_rt_audit_close(ah) == SALUS_OBS_OK);

    int32_t ah2 = salus_rt_audit_open(audit_path);
    CHECK(ah2 > 0 && ah2 != ah);
    CHECK(salus_rt_audit_append(ah, "svc", "STALE", "x", 1001) == SALUS_OBS_ERR_NOT_FOUND);
    CHECK(salus_rt_audit_append(ah2, "svc", "READ", "Patient/1", 1002) == SALUS_OBS_OK);
    CHECK(salus_rt_audit_close(ah2) == SALUS_OBS_OK);
    CHECK(salus_rt_audit_verify_chain(audit_path) == SALUS_OBS_OK);

    // N5-L3: non-canonical numeric tampering ("01", "+1", "1 junk") must be rejected as TAMPERED.
    {
        char tamper_path[512];
        snprintf(tamper_path, sizeof(tamper_path), "%s/audit_tamper.log", dir);
        FILE* src = fopen(audit_path, "r");
        CHECK(src != NULL);
        char first_line[1024] = {0};
        CHECK(fgets(first_line, sizeof(first_line), src) != NULL);
        fclose(src);
        const char* prefixes[3] = {"0", "+", "1 junk"};
        for (int k = 0; k < 3; ++k) {
            FILE* dst = fopen(tamper_path, "w");
            CHECK(dst != NULL);
            if (k < 2) {
                fprintf(dst, "%s%s", prefixes[k], first_line);
            } else {
                fprintf(dst, "1 junk%s", first_line + 1);
            }
            fclose(dst);
            CHECK(salus_rt_audit_verify_chain(tamper_path) == SALUS_OBS_ERR_TAMPERED);
            CHECK(salus_rt_audit_open(tamper_path) == SALUS_OBS_ERR_TAMPERED);
        }
        // N6-L4: directory path must fail closed with SALUS_OBS_ERR_IO; embedded NUL must fail with TAMPERED.
        CHECK(salus_rt_audit_verify_chain(dir) == SALUS_OBS_ERR_IO);
        {
            char nul_path[512];
            snprintf(nul_path, sizeof(nul_path), "%s/audit_nul.log", dir);
            FILE* nf = fopen(nul_path, "wb");
            CHECK(nf != NULL);
            size_t flen = strlen(first_line);
            while (flen > 0 && (first_line[flen - 1] == '\n' || first_line[flen - 1] == '\r')) --flen;
            CHECK(fwrite(first_line, 1, flen, nf) == flen);
            const char tail_nul[5] = {'\0', 'X', 'Y', 'Z', '\n'};
            CHECK(fwrite(tail_nul, 1, sizeof(tail_nul), nf) == sizeof(tail_nul));
            fclose(nf);
            CHECK(salus_rt_audit_verify_chain(nul_path) == SALUS_OBS_ERR_TAMPERED);
            CHECK(salus_rt_audit_open(nul_path) == SALUS_OBS_ERR_TAMPERED);
        }
        /* N8-L11 / N7-L2: overlong (>=4096B) line & 257B actor on disk rejected as TAMPERED. */
        {
            char over_path[512];
            snprintf(over_path, sizeof(over_path), "%s/audit_overlong.log", dir);
            FILE* of = fopen(over_path, "wb");
            CHECK(of != NULL);
            for (int k = 0; k < 4100; ++k) fputc('A', of);
            fputc('\n', of);
            fclose(of);
            CHECK(salus_rt_audit_verify_chain(over_path) == SALUS_OBS_ERR_TAMPERED);
            CHECK(salus_rt_audit_open(over_path) == SALUS_OBS_ERR_TAMPERED);

            char big_actor_path[512];
            snprintf(big_actor_path, sizeof(big_actor_path), "%s/audit_big_actor.log", dir);
            FILE* bf = fopen(big_actor_path, "wb");
            CHECK(bf != NULL);
            char actor257[258];
            memset(actor257, 'X', 257);
            actor257[257] = '\0';
            fprintf(bf, "1|1000|%s|ACT|RES|0000000000000000|0000000000000000\n", actor257);
            fclose(bf);
            CHECK(salus_rt_audit_verify_chain(big_actor_path) == SALUS_OBS_ERR_TAMPERED);
            CHECK(salus_rt_audit_open(big_actor_path) == SALUS_OBS_ERR_TAMPERED);
        }
    }

    int32_t lh = salus_rt_log_open(log_path);
    CHECK(lh > 0);
    CHECK(salus_rt_log_write(lh, SALUS_LOG_INFO, "comp\"x", "line1\nPHI:Secret") == SALUS_OBS_OK);
    CHECK(salus_rt_log_redaction_count(lh) == 1);
    /* N8-L5(b): multi-pattern message counts all 4 sensitive patterns identically to kcenon backend. */
    CHECK(salus_rt_log_write(lh, SALUS_LOG_INFO, "gw",
                             "req PHI:Kim ssn=123-45-6789 rrn=900101-1234567 Bearer secret-jwt-xyz") == SALUS_OBS_OK);
    CHECK(salus_rt_log_redaction_count(lh) == 5);
    /* N9-L5: CL-04 redaction also applies to component field and accumulates count. */
    CHECK(salus_rt_log_write(lh, SALUS_LOG_INFO, "gw PHI:CompLeak 900101-1234567", "clean") == SALUS_OBS_OK);
    CHECK(salus_rt_log_redaction_count(lh) == 7);
    CHECK(salus_rt_log_close(lh) == SALUS_OBS_OK);
    {
        FILE* lf = fopen(log_path, "r");
        CHECK(lf != NULL);
        char lbuf[4096];
        size_t lread = fread(lbuf, 1, sizeof(lbuf) - 1, lf);
        lbuf[lread] = '\0';
        fclose(lf);
        CHECK(strstr(lbuf, "CompLeak") == NULL);
        CHECK(strstr(lbuf, "900101-1234567") == NULL);
    }

    CHECK(salus_rt_metric_counter_inc("req_total", 3) == SALUS_OBS_OK);
    CHECK(salus_rt_metric_counter_get("req_total") == 3);
    CHECK(salus_rt_metric_counter_inc("ovf_pos", INT64_MAX) == SALUS_OBS_OK);
    CHECK(salus_rt_metric_counter_inc("ovf_pos", 1) == SALUS_OBS_ERR_INVALID);
    CHECK(salus_rt_metric_counter_get("ovf_pos") == INT64_MAX);
    CHECK(salus_rt_metric_counter_inc("ovf_neg", INT64_MIN) == SALUS_OBS_OK);
    CHECK(salus_rt_metric_counter_inc("ovf_neg", -1) == SALUS_OBS_ERR_INVALID);
    CHECK(salus_rt_metric_counter_get("ovf_neg") == INT64_MIN);
    CHECK(salus_rt_metric_hist_observe_ms("lat_ms", 42) == SALUS_OBS_OK);
    CHECK(salus_rt_metric_hist_count("lat_ms") == 1);
    CHECK(salus_rt_metric_hist_max_ms("lat_ms") == 42);
    CHECK(salus_rt_metric_hist_count("") == 0);
    CHECK(salus_rt_metric_hist_max_ms("") == 0);
    /* N8-L5(c): value_ms exceeding SALUS_OBS_MAX_HIST_MS rejected without signed overflow UB. */
    CHECK(salus_rt_metric_hist_observe_ms("lat_ms", SALUS_OBS_MAX_HIST_MS + 1LL) == SALUS_OBS_ERR_INVALID);
    return 0;
}

static int test_pacs_bridge(const char* dir) {
    char dcm_path[512];
    snprintf(dcm_path, sizeof(dcm_path), "%s/sample.dcm", dir);

    CHECK(strcmp(salus_rt_pacs_backend_name(), "standalone-dicom") == 0);
    int32_t ds = salus_rt_dicom_new();
    CHECK(ds > 0);
    CHECK(salus_rt_dicom_set_tag(ds, "00100010", "PN", "Kim^Minsu") == SALUS_PACS_OK);
    CHECK(salus_rt_dicom_set_tag(ds, "00100020", "LO", "P-1234") == SALUS_PACS_OK);
    CHECK(salus_rt_dicom_deidentify_ps315(ds) == SALUS_PACS_OK);
    CHECK(strcmp(salus_rt_dicom_get_tag(ds, "00100010"), "ANONYMIZED") == 0);
    CHECK(strcmp(salus_rt_dicom_get_tag(ds, "00120062"), "YES") == 0);
    CHECK(strcmp(salus_rt_dicom_get_tag(ds, "00120063"), "PS3.15-Basic-Profile") == 0);
    CHECK(salus_rt_dicom_write_part10(ds, dcm_path) == SALUS_PACS_OK);

    const char* hl7 =
        "MSH|^~\\&|HIS|HOSP|RIS|RAD|20260417||ORM^O01|1|P|2.5\r"
        "PID|1||PAT-99^^^HOSP||Doe^Jane||19850101|F\r"
        "OBR|1||ACC-77^HIS|CTCHEST||||||||||||||||||||MR^MRI\r";
    CHECK(salus_rt_bridge_hl7_orm_to_mwl(hl7, ds) == SALUS_PACS_OK);
    CHECK(strcmp(salus_rt_dicom_get_tag(ds, "00100020"), "PAT-99") == 0);
    CHECK(strcmp(salus_rt_dicom_get_tag(ds, "00100010"), "Doe^Jane") == 0);
    CHECK(strcmp(salus_rt_dicom_get_tag(ds, "00080050"), "ACC-77") == 0);
    CHECK(strcmp(salus_rt_dicom_get_tag(ds, "00080060"), "MR") == 0);

    const char* esc_xpn_hl7 =
        "MSH|^~\\&|HIS|HOSP|RIS|RAD|20260417||ORM^O01|1b|P|2.5\r"
        "PID|1||PAT-99^^^HOSP||Doe\\S\\Jane||19850101|F\r"
        "OBR|1||ACC-77^HIS|CTCHEST||||||||||||||||||||MR^MRI\r";
    CHECK(salus_rt_bridge_hl7_orm_to_mwl(esc_xpn_hl7, ds) == SALUS_PACS_ERR_INVALID);

    const char* eq_xpn_hl7 =
        "MSH|^~\\&|HIS|HOSP|RIS|RAD|20260417||ORM^O01|1c|P|2.5\r"
        "PID|1||PAT-99^^^HOSP||Doe=X^Jane||19850101|F\r"
        "OBR|1||ACC-77^HIS|CTCHEST||||||||||||||||||||MR^MRI\r";
    CHECK(salus_rt_bridge_hl7_orm_to_mwl(eq_xpn_hl7, ds) == SALUS_PACS_ERR_INVALID);

    const char* cancelled_hl7 =
        "MSH|^~\\&|HIS|HOSP|RIS|RAD|20260417||ORM^O01|2|P|2.5\r"
        "PID|1||PAT-99^^^HOSP||Doe^Jane||19850101|F\r"
        "ORC|CA|ORD-1\r"
        "OBR|1||ACC-77^HIS|CTCHEST||||||||||||||||||||MR^MRI\r";
    CHECK(salus_rt_bridge_hl7_orm_to_mwl(cancelled_hl7, ds) == SALUS_PACS_ERR_INVALID);

    const char* adt_hl7 =
        "MSH|^~\\&|HIS|HOSP|RIS|RAD|20260417||ADT^A01|3|P|2.5\r"
        "PID|1||PAT-99^^^HOSP||Doe^Jane||19850101|F\r"
        "OBR|1||ACC-77^HIS|CTCHEST||||||||||||||||||||MR^MRI\r";
    CHECK(salus_rt_bridge_hl7_orm_to_mwl(adt_hl7, ds) == SALUS_PACS_ERR_INVALID);

    /* N9-L4: non-ASCII payload under non-UTF-8 MSH-18 must fail closed with SALUS_PACS_ERR_CHARSET. */
    const char* latin1_utf8_hl7 =
        "MSH|^~\\&|HIS|HOSP|RIS|RAD|20260417||ORM^O01|4|P|2.5||||||8859/1\r"
        "PID|1||PAT-99^^^HOSP||M\xC3\xBCller^Hans||19850101|M\r"
        "OBR|1||ACC-77^HIS|CTCHEST||||||||||||||||||||MR^MRI\r";
    CHECK(salus_rt_bridge_hl7_orm_to_mwl(latin1_utf8_hl7, ds) == SALUS_PACS_ERR_CHARSET);
    const char* euckr_utf8_hl7 =
        "MSH|^~\\&|HIS|HOSP|RIS|RAD|20260417||ORM^O01|5|P|2.5||||||EUC-KR\r"
        "PID|1||PAT-99^^^HOSP||\xED\x99\x8D\xEA\xB8\xB8\xEB\x8F\x99^Hong||19850101|M\r"
        "OBR|1||ACC-77^HIS|CTCHEST||||||||||||||||||||MR^MRI\r";
    CHECK(salus_rt_bridge_hl7_orm_to_mwl(euckr_utf8_hl7, ds) == SALUS_PACS_ERR_CHARSET);

    /* N9-L3: binary VR tags and non-UTF-8 string tags must return "" fail-closed from get_tag. */
    CHECK(salus_rt_dicom_set_tag(ds, "00280010", "US", "AB") == SALUS_PACS_OK);
    CHECK(strcmp(salus_rt_dicom_get_tag(ds, "00280010"), "") == 0);
    CHECK(salus_rt_dicom_set_tag(ds, "00100010", "PN", "M\xFCller") == SALUS_PACS_OK);
    CHECK(strcmp(salus_rt_dicom_get_tag(ds, "00100010"), "") == 0);

    CHECK(salus_rt_dicom_free(ds) == SALUS_PACS_OK);

    int32_t ds2 = salus_rt_dicom_read_part10(dcm_path);
    CHECK(ds2 > 0 && ds2 != ds);
    CHECK(salus_rt_dicom_set_tag(ds, "00100010", "PN", "X") == SALUS_PACS_ERR_NOT_FOUND);
    CHECK(salus_rt_dicom_free(ds2) == SALUS_PACS_OK);
    return 0;
}

static int test_sqlite(const char* dir) {
    char db_path[512];
    snprintf(db_path, sizeof(db_path), "%s/journal.db", dir);

    CHECK(strcmp(salus_rt_db_backend_name(), "standalone-sqlite3") == 0);
    int32_t h1 = salus_sqlite_open_wal(db_path);
    CHECK(h1 > 0);
    CHECK(salus_sqlite_put(h1, "k1", "v1", 100) == 0);
    CHECK(strcmp(salus_sqlite_get(h1, "k1"), "v1") == 0);
    /* N9-L3: non-UTF-8 values stored in SQLite must return "" fail-closed from salus_sqlite_get. */
    CHECK(salus_sqlite_put(h1, "bad_utf8", "\xB0" "C", 100) == 0);
    CHECK(strcmp(salus_sqlite_get(h1, "bad_utf8"), "") == 0);
    CHECK(salus_sqlite_count(h1) == 2);
    CHECK(salus_rt_db_begin(h1) == SALUS_DB_OK);
    CHECK(salus_rt_db_journal_append(h1, "idem-1", "payload", 101) == 1);
    CHECK(salus_rt_db_journal_append(h1, "idem-1", "payload", 101) == 0);
    CHECK(salus_rt_db_journal_mark_done(h1, "idem-1") == SALUS_DB_OK);
    CHECK(salus_rt_db_commit(h1) == SALUS_DB_OK);
    CHECK(salus_rt_db_journal_state(h1, "idem-1") == SALUS_JOURNAL_DONE);
    CHECK(salus_sqlite_close(h1) == 0);

    int32_t h2 = salus_sqlite_open_wal(db_path);
    CHECK(h2 > 0 && h2 != h1);
    CHECK(salus_sqlite_count(h1) < 0);
    CHECK(salus_sqlite_close(h2) == 0);
    return 0;
}

static int test_tls_http_guards(void) {
    CHECK(strcmp(salus_rt_net_backend_name(), "standalone-openssl") == 0);
    CHECK(salus_rt_tls_close(999) == SALUS_NET_ERR_NOT_FOUND);
    CHECK(salus_rt_tls_write_str(999, "hi", 1000) == SALUS_NET_ERR_NOT_FOUND);
    CHECK(salus_rt_http_request("GET\r\nBad", "127.0.0.1", 80, "/", "text/plain", "", 1000) ==
          SALUS_NET_ERR_INVALID);
    CHECK(salus_rt_http_request("GET", "127.0.0.1", 80, "/a HTTP/1.1\r\nX-Inj: 1", "", "", 1000) ==
          SALUS_NET_ERR_INVALID);
    CHECK(salus_rt_http_request("GET", "127.0.0.1", 80, "/", "text/plain", "", SALUS_NET_MAX_TIMEOUT_MS + 1) ==
          SALUS_NET_ERR_INVALID);
    CHECK(strcmp(salus_rt_tls_read_str(999, SALUS_NET_MAX_IO_BYTES + 1, 1000), "") == 0);
    CHECK(salus_rt_http_send_response(999, 204, "", "nonempty", 1000) == SALUS_NET_ERR_INVALID);
    return 0;
}

int main(int argc, char** argv) {
    const char* dir = (argc > 1 && argv[1][0] != '\0') ? argv[1] : "/tmp";
    if (test_framing() != 0) return 1;
    if (test_observability(dir) != 0) return 2;
    if (test_pacs_bridge(dir) != 0) return 3;
    if (test_sqlite(dir) != 0) return 4;
    if (test_tls_http_guards() != 0) return 5;
    printf("shim_sanitizer_harness: all 5 shims OK under ASan/UBSan\n");
    return 0;
}
