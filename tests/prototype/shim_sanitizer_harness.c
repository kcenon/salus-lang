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

#include <pthread.h>
#include <sqlite3.h>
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
    /* Streaming MLLP reassembly: split 0x1C|0x0D + memmove pipelining + 0x0B smuggling + bounds check. */
    CHECK(salus_rt_bytes_clear(h1) == SALUS_BYTES_OK);
    CHECK(salus_rt_bytes_append_hex(h1, "0b") > 0);
    CHECK(salus_rt_bytes_append_str(h1, "MSH|1") > 0);
    CHECK(salus_rt_bytes_append_hex(h1, "1c") > 0);
    CHECK(salus_rt_bytes_mllp_pop_status(h1) == SALUS_BYTES_ERR_TRUNCATED);
    CHECK(salus_rt_bytes_append_hex(h1, "0d0b") > 0);
    CHECK(salus_rt_bytes_append_str(h1, "PID|2") > 0);
    CHECK(salus_rt_bytes_mllp_pop_status(h1) == 5);
    CHECK(strcmp(salus_rt_bytes_mllp_pop_payload(h1), "MSH|1") == 0);
    CHECK(salus_rt_bytes_append_hex(h1, "1c0d") > 0);
    CHECK(salus_rt_bytes_mllp_pop_status(h1) == 5);
    CHECK(strcmp(salus_rt_bytes_mllp_pop_payload(h1), "PID|2") == 0);
    CHECK(salus_rt_bytes_len(h1) == 0);
    CHECK(salus_rt_bytes_append_hex(h1, "0b410b421c0d") > 0);
    CHECK(salus_rt_bytes_mllp_pop_status(h1) == SALUS_BYTES_ERR_BAD_MAGIC);
    CHECK(salus_rt_bytes_clear(h1) == SALUS_BYTES_OK);
    CHECK(salus_rt_bytes_append_hex(h1, "0b801c0d") > 0);
    CHECK(salus_rt_bytes_mllp_pop_status(h1) == SALUS_BYTES_ERR_INVALID);
    CHECK(salus_rt_bytes_clear(h1) == SALUS_BYTES_OK);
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
    /* N10-M1: audit sink created with 0600 permissions. */
    {
        struct stat ast;
        CHECK(stat(audit_path, &ast) == 0);
        CHECK((ast.st_mode & 0777) == 0600);
    }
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
    /* N10-M1: operational log created with 0600 permissions. */
    {
        struct stat lst;
        CHECK(stat(log_path, &lst) == 0);
        CHECK((lst.st_mode & 0777) == 0600);
    }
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
        CHECK(strstr(lbuf, "[REDACTED_PHI]") != NULL);
        CHECK(strstr(lbuf, "ssn=[REDACTED_SSN]") != NULL);
        CHECK(strstr(lbuf, "Bearer [REDACTED_TOKEN]") != NULL);
    }
    /* CL-54: signed audit checkpoint creation, tamper/key mismatch, and collision checks. */
    {
        char cp_path[512];
        snprintf(cp_path, sizeof(cp_path), "%s/audit.cp", dir);
        const char* cp_key = "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";
        const char* bad_key = "fedcba9876543210fedcba9876543210fedcba9876543210fedcba9876543210";
        CHECK(salus_rt_audit_write_checkpoint(audit_path, audit_path, cp_key) == SALUS_OBS_ERR_CHANNEL_COLLISION);
        CHECK(salus_rt_audit_write_checkpoint(audit_path, cp_path, "short") == SALUS_OBS_ERR_INVALID);
        CHECK(salus_rt_audit_write_checkpoint(audit_path, cp_path, cp_key) == SALUS_OBS_OK);
        struct stat cst;
        CHECK(stat(cp_path, &cst) == 0);
        CHECK((cst.st_mode & 0777) == 0600);
        CHECK(salus_rt_audit_verify_with_checkpoint(audit_path, cp_path, cp_key) == SALUS_OBS_OK);
        CHECK(salus_rt_audit_verify_with_checkpoint(audit_path, cp_path, bad_key) == SALUS_OBS_ERR_TAMPERED);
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
    CHECK(salus_rt_dicom_set_tag(ds, "00280301", "CS", "NO") == SALUS_PACS_OK);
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

    /* N10-L7: set_tag must reject non-string VRs ("US", "OB", "SQ") and unknown VRs ("ZZ"). */
    CHECK(salus_rt_dicom_set_tag(ds, "00280010", "US", "512") == SALUS_PACS_ERR_INVALID);
    CHECK(salus_rt_dicom_set_tag(ds, "00100010", "ZZ", "bad") == SALUS_PACS_ERR_INVALID);
    CHECK(salus_rt_dicom_set_tag(ds, "7FE00010", "OB", "raw") == SALUS_PACS_ERR_INVALID);
    /* N9-L3: reading external Part 10 DICOM with binary US tag and ISO_IR 100 Latin-1 PN tag
     * must return "" fail-closed from salus_rt_dicom_get_tag. */
    {
        char ext_dcm[512];
        snprintf(ext_dcm, sizeof(ext_dcm), "%s/ext_latin1_us.dcm", dir);
        FILE* ef = fopen(ext_dcm, "wb");
        CHECK(ef != NULL);
        unsigned char pre[132];
        memset(pre, 0, sizeof(pre));
        memcpy(pre + 128, "DICM", 4);
        CHECK(fwrite(pre, 1, sizeof(pre), ef) == sizeof(pre));
        /* (0002,0010) UI "1.2.840.10008.1.2.1\0" (20B Explicit VR Little Endian) */
        const unsigned char t_ts[] = {0x02,0x00, 0x10,0x00, 'U','I', 0x14,0x00,
                                      '1','.','2','.','8','4','0','.','1','0','0','0','8','.','1','.','2','.','1',0x00};
        /* (0008,0005) CS "ISO_IR 100" (10B) */
        const unsigned char t_cs[] = {0x08,0x00, 0x05,0x00, 'C','S', 0x0A,0x00,
                                      'I','S','O','_','I','R',' ','1','0','0'};
        /* (0010,0010) PN "M\xFCller" (6B, Latin-1 invalid UTF-8) */
        const unsigned char t_pn[] = {0x10,0x00, 0x10,0x00, 'P','N', 0x06,0x00,
                                      'M',0xFC,'l','l','e','r'};
        /* (0028,0010) US 512 (2B binary little-endian) */
        const unsigned char t_us[] = {0x28,0x00, 0x10,0x00, 'U','S', 0x02,0x00, 0x00,0x02};
        /* (5000,3000) OB 4B curve data and (6000,3000) OB 4B overlay data (4-byte length VR) */
        const unsigned char t_curve[] = {0x00,0x50, 0x00,0x30, 'O','B', 0x00,0x00, 0x04,0x00,0x00,0x00,
                                         'C','R','V','!'};
        const unsigned char t_ovl[] = {0x00,0x60, 0x00,0x30, 'O','B', 0x00,0x00, 0x04,0x00,0x00,0x00,
                                       'O','V','L','!'};
        CHECK(fwrite(t_ts, 1, sizeof(t_ts), ef) == sizeof(t_ts));
        CHECK(fwrite(t_cs, 1, sizeof(t_cs), ef) == sizeof(t_cs));
        CHECK(fwrite(t_pn, 1, sizeof(t_pn), ef) == sizeof(t_pn));
        CHECK(fwrite(t_us, 1, sizeof(t_us), ef) == sizeof(t_us));
        CHECK(fwrite(t_curve, 1, sizeof(t_curve), ef) == sizeof(t_curve));
        CHECK(fwrite(t_ovl, 1, sizeof(t_ovl), ef) == sizeof(t_ovl));
        fclose(ef);
        int32_t ds_ext = salus_rt_dicom_read_part10(ext_dcm);
        CHECK(ds_ext > 0);
        CHECK(strcmp(salus_rt_dicom_get_tag(ds_ext, "00080005"), "ISO_IR 100") == 0);
        CHECK(strcmp(salus_rt_dicom_get_tag(ds_ext, "00100010"), "M\xC3\xBCller") == 0);
        CHECK(salus_rt_dicom_tag_state(ds_ext, "00100010") == SALUS_TAG_VALUE);
        CHECK(salus_rt_dicom_get_tag_str_status(ds_ext, "00100010") == SALUS_TAG_VALUE);
        CHECK(salus_rt_dicom_get_tag_str_status(ds_ext, "00280010") == SALUS_PACS_ERR_INVALID);
        CHECK(strcmp(salus_rt_dicom_get_tag_vr(ds_ext, "00280010"), "US") == 0);
        CHECK(salus_rt_dicom_get_tag_len(ds_ext, "00280010") == 2);
        CHECK(salus_rt_dicom_get_tag_u16(ds_ext, "00280010") == 512);
        CHECK(strcmp(salus_rt_dicom_get_tag(ds_ext, "00280010"), "") == 0);
        CHECK(strcmp(salus_rt_dicom_get_tag(ds_ext, "50003000"), "") == 0);
        CHECK(strcmp(salus_rt_dicom_get_tag(ds_ext, "60003000"), "") == 0);
        /* Explicit (0028,0301) = NO required by fail-closed CL-57 before deidentify. */
        CHECK(salus_rt_dicom_set_tag(ds_ext, "00280301", "CS", "NO") == SALUS_PACS_OK);
        /* De-identify must strip binary 50xx curve and 60xx overlay elements too, preserving US Rows. */
        CHECK(salus_rt_dicom_deidentify_ps315(ds_ext) == SALUS_PACS_OK);
        CHECK(salus_rt_dicom_get_tag_u16(ds_ext, "00280010") == 512);
        char deid_dcm[512];
        snprintf(deid_dcm, sizeof(deid_dcm), "%s/ext_deid.dcm", dir);
        CHECK(salus_rt_dicom_write_part10_ts(ds_ext, deid_dcm, "1.2.840.10008.1.2") == SALUS_PACS_OK);
        FILE* df = fopen(deid_dcm, "rb");
        CHECK(df != NULL);
        unsigned char dbuf[4096];
        size_t dn = fread(dbuf, 1, sizeof(dbuf), df);
        fclose(df);
        CHECK(dn > 132);
        for (size_t k = 0; k + 4 <= dn; ++k) {
            CHECK(!(dbuf[k] == 'C' && dbuf[k + 1] == 'R' && dbuf[k + 2] == 'V' && dbuf[k + 3] == '!'));
            CHECK(!(dbuf[k] == 'O' && dbuf[k + 1] == 'V' && dbuf[k + 2] == 'L' && dbuf[k + 3] == '!'));
        }
        int32_t ds_imp = salus_rt_dicom_read_part10(deid_dcm);
        CHECK(ds_imp > 0);
        CHECK(salus_rt_dicom_get_tag_u16(ds_imp, "00280010") == 512);
        CHECK(salus_rt_dicom_free(ds_imp) == SALUS_PACS_OK);
        CHECK(salus_rt_dicom_free(ds_ext) == SALUS_PACS_OK);
    }

    /* Extended harness: malformed Latin-1 C1 byte (-4), numeric VRs, SQ PS3.15, >2 MiB PixelData, live C-STORE SCP/SCU. */
    {
        int32_t dx = salus_rt_dicom_new();
        CHECK(dx > 0);
        CHECK(salus_rt_dicom_set_tag(dx, "00080005", "CS", "ISO_IR 100") == SALUS_PACS_OK);
        CHECK(salus_rt_dicom_set_tag_bytes_hex(dx, "00100010", "UN", "80") == SALUS_PACS_OK);
        CHECK(salus_rt_dicom_set_tag_u32(dx, "00280002", 1) == SALUS_PACS_OK);
        CHECK(salus_rt_dicom_set_tag_i16(dx, "00280120", -1024) == SALUS_PACS_OK);
        CHECK(salus_rt_dicom_set_tag_i32(dx, "00200013", -7) == SALUS_PACS_OK);
        CHECK(salus_rt_dicom_set_tag_f32(dx, "00180050", 2.5) == SALUS_PACS_OK);
        CHECK(salus_rt_dicom_set_tag_f64(dx, "00181160", 120.25) == SALUS_PACS_OK);
        CHECK(salus_rt_dicom_set_tag_at(dx, "00280009", "00200013") == SALUS_PACS_OK);
        CHECK(salus_rt_dicom_get_tag_i64(dx, "00280120") == -1024);
        CHECK(salus_rt_dicom_get_tag_i64(dx, "00200013") == -7);
        CHECK(strcmp(salus_rt_dicom_get_tag_at(dx, "00280009"), "00200013") == 0);
        /* Checked fetch ABI: distinguish 0 / 0.0 / "" from absent (-6) and invalid VR / NaN / malformed (-1). */
        CHECK(salus_rt_dicom_fetch_tag_i64(dx, "00280120") == SALUS_PACS_OK);
        CHECK(salus_rt_dicom_last_i64() == -1024);
        CHECK(salus_rt_dicom_fetch_tag_f64(dx, "00181160") == SALUS_PACS_OK);
        CHECK(salus_rt_dicom_last_f64() > 120.2 && salus_rt_dicom_last_f64() < 120.3);
        CHECK(salus_rt_dicom_fetch_tag_at(dx, "00280009") == SALUS_PACS_OK);
        CHECK(strcmp(salus_rt_dicom_last_str(), "00200013") == 0);
        CHECK(salus_rt_dicom_set_tag_i16(dx, "00280121", 0) == SALUS_PACS_OK);
        CHECK(salus_rt_dicom_set_tag_f64(dx, "00181161", 0.0) == SALUS_PACS_OK);
        CHECK(salus_rt_dicom_set_tag_bytes_hex(dx, "00180051", "FL", "0000c07f") == SALUS_PACS_OK);
        CHECK(salus_rt_dicom_fetch_tag_i64(dx, "00280121") == SALUS_PACS_OK && salus_rt_dicom_last_i64() == 0);
        CHECK(salus_rt_dicom_fetch_tag_f64(dx, "00181161") == SALUS_PACS_OK && salus_rt_dicom_last_f64() == 0.0);
        CHECK(salus_rt_dicom_fetch_tag_f64(dx, "00180051") == SALUS_PACS_ERR_INVALID);
        CHECK(salus_rt_dicom_fetch_tag_i64(dx, "00089999") == SALUS_PACS_ERR_NOT_FOUND);
        CHECK(salus_rt_dicom_fetch_tag_f64(dx, "00089999") == SALUS_PACS_ERR_NOT_FOUND);
        CHECK(salus_rt_dicom_fetch_tag_at(dx, "00089999") == SALUS_PACS_ERR_NOT_FOUND);
        CHECK(salus_rt_dicom_fetch_tag_bytes_hex(dx, "00089999") == SALUS_PACS_ERR_NOT_FOUND);
        CHECK(salus_rt_dicom_fetch_tag_sha256(dx, "00089999") == SALUS_PACS_ERR_NOT_FOUND);
        CHECK(salus_rt_dicom_fetch_tag_i64(999999, "00280120") == SALUS_PACS_ERR_NOT_FOUND);
        CHECK(salus_rt_dicom_fetch_tag_i64(dx, "00181160") == SALUS_PACS_ERR_INVALID);
        CHECK(salus_rt_dicom_fetch_tag_f64(dx, "00280120") == SALUS_PACS_ERR_INVALID);
        CHECK(salus_rt_dicom_fetch_tag_at(dx, "00280120") == SALUS_PACS_ERR_INVALID);
        CHECK(salus_rt_dicom_fetch_tag_i64(dx, "BADTAG") == SALUS_PACS_ERR_INVALID);
        /* Technical SQ preserved, unsafe SQ dropped across PS3.15 deidentify. */
        int32_t sidx = salus_rt_dicom_seq_add_item(dx, "00081115");
        CHECK(sidx == 0);
        CHECK(salus_rt_dicom_seq_set_tag(dx, "00081115", 0, "00081150", "UI", "1.2.840.10008.5.1.4.1.1.2") == SALUS_PACS_OK);
        CHECK(salus_rt_dicom_seq_set_tag(dx, "00081115", 0, "00100010", "PN", "LEAK^PHI") == SALUS_PACS_OK);
        CHECK(salus_rt_dicom_seq_add_item(dx, "00400275") == 0);
        CHECK(salus_rt_dicom_seq_set_tag(dx, "00400275", 0, "00400007", "LO", "REQ-PHI") == SALUS_PACS_OK);
        CHECK(salus_rt_dicom_set_tag(dx, "00080005", "CS", "ISO_IR 192") == SALUS_PACS_OK);
        CHECK(salus_rt_dicom_set_tag(dx, "00100010", "PN", "Park^Seo") == SALUS_PACS_OK);
        CHECK(salus_rt_dicom_set_tag(dx, "00280301", "CS", "NO") == SALUS_PACS_OK);

        char raw_px[512];
        snprintf(raw_px, sizeof(raw_px), "%s/pixel_2m.raw", dir);
        FILE* pf = fopen(raw_px, "wb");
        CHECK(pf != NULL);
        size_t px_len = 2200000u;
        unsigned char* px = (unsigned char*)malloc(px_len);
        CHECK(px != NULL);
        for (size_t i = 0; i < px_len; ++i) px[i] = (unsigned char)((i * 31u + 7u) & 0xFFu);
        CHECK(fwrite(px, 1, px_len, pf) == px_len);
        fclose(pf);
        free(px);
        CHECK(salus_rt_dicom_set_tag_bytes_from_file(dx, "7FE00010", "OW", raw_px) == SALUS_PACS_OK);
        char orig_sha[65];
        snprintf(orig_sha, sizeof(orig_sha), "%s", salus_rt_dicom_get_tag_sha256(dx, "7FE00010"));
        CHECK(strlen(orig_sha) == 64u);

        CHECK(salus_rt_dicom_deidentify_ps315(dx) == SALUS_PACS_OK);
        CHECK(salus_rt_dicom_seq_count(dx, "00081115") == 1);
        CHECK(strcmp(salus_rt_dicom_seq_get_tag(dx, "00081115", 0, "00100010"), "") == 0);
        CHECK(salus_rt_dicom_seq_count(dx, "00400275") == 0);
        CHECK(strcmp(salus_rt_dicom_get_tag_sha256(dx, "7FE00010"), orig_sha) == 0);

        char scp_dir[512];
        snprintf(scp_dir, sizeof(scp_dir), "%s/scp_store", dir);
        (void)mkdir(scp_dir, 0700);
        int32_t srv = salus_rt_dimse_store_scp_start("SALUS_SAN_SCP", 0, scp_dir);
        CHECK(srv > 0);
        int32_t sport = salus_rt_dimse_scp_port(srv);
        CHECK(sport > 0);
        CHECK(salus_rt_dimse_c_echo("127.0.0.1", sport, "SAN_SCU", "SALUS_SAN_SCP", 5000) == SALUS_PACS_OK);
        CHECK(salus_rt_dimse_c_store("127.0.0.1", sport, "SAN_SCU", "SALUS_SAN_SCP", dx, 10000) == SALUS_PACS_OK);
        CHECK(salus_rt_dimse_scp_received_count(srv) == 1);
        CHECK(salus_rt_dimse_scp_stop(srv) == SALUS_PACS_OK);
        CHECK(salus_rt_dicom_free(dx) == SALUS_PACS_OK);

        /* Bad Latin-1 byte (0x80) inside Explicit VR Part 10 must return -4 from tag_state. */
        char bad_cs_dcm[512];
        snprintf(bad_cs_dcm, sizeof(bad_cs_dcm), "%s/bad_l1.dcm", dir);
        FILE* bf = fopen(bad_cs_dcm, "wb");
        CHECK(bf != NULL);
        unsigned char pre2[132];
        memset(pre2, 0, sizeof(pre2));
        memcpy(pre2 + 128, "DICM", 4);
        CHECK(fwrite(pre2, 1, sizeof(pre2), bf) == sizeof(pre2));
        const unsigned char b_ts[] = {0x02,0x00, 0x10,0x00, 'U','I', 0x14,0x00,
                                      '1','.','2','.','8','4','0','.','1','0','0','0','8','.','1','.','2','.','1',0x00};
        const unsigned char b_cs[] = {0x08,0x00, 0x05,0x00, 'C','S', 0x0A,0x00,
                                      'I','S','O','_','I','R',' ','1','0','0'};
        const unsigned char b_pn[] = {0x10,0x00, 0x10,0x00, 'P','N', 0x02,0x00, 0x80, 'X'};
        CHECK(fwrite(b_ts, 1, sizeof(b_ts), bf) == sizeof(b_ts));
        CHECK(fwrite(b_cs, 1, sizeof(b_cs), bf) == sizeof(b_cs));
        CHECK(fwrite(b_pn, 1, sizeof(b_pn), bf) == sizeof(b_pn));
        fclose(bf);
        int32_t d_bad = salus_rt_dicom_read_part10(bad_cs_dcm);
        CHECK(d_bad > 0);
        CHECK(salus_rt_dicom_tag_state(d_bad, "00100010") == SALUS_PACS_ERR_CHARSET);
        CHECK(strcmp(salus_rt_dicom_get_tag(d_bad, "00100010"), "") == 0);
        CHECK(salus_rt_dicom_free(d_bad) == SALUS_PACS_OK);
    }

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
    /* N10-L6: missing key mark_done and invalid-handle errors match SALUS_DB_ERR_NOT_FOUND. */
    CHECK(salus_rt_db_journal_mark_done(h1, "no-such-key") == SALUS_DB_ERR_NOT_FOUND);
    CHECK(salus_sqlite_put(999, "k", "v", 1) == SALUS_DB_ERR_NOT_FOUND);
    CHECK(salus_sqlite_count(999) == SALUS_DB_ERR_NOT_FOUND);
    CHECK(salus_sqlite_close(999) == SALUS_DB_ERR_NOT_FOUND);
    CHECK(salus_rt_db_commit(h1) == SALUS_DB_OK);
    CHECK(salus_rt_db_journal_state(h1, "idem-1") == SALUS_JOURNAL_DONE);
    {
        struct stat dst;
        CHECK(stat(db_path, &dst) == 0);
        CHECK((dst.st_mode & 0777) == 0600);
        char wal_path[528];
        char shm_path[528];
        snprintf(wal_path, sizeof(wal_path), "%s-wal", db_path);
        snprintf(shm_path, sizeof(shm_path), "%s-shm", db_path);
        struct stat wst;
        CHECK(stat(wal_path, &wst) == 0);
        CHECK((wst.st_mode & 0777) == 0600);
        struct stat sst;
        if (stat(shm_path, &sst) == 0) {
            CHECK((sst.st_mode & 0777) == 0600);
        }
    }
    CHECK(salus_sqlite_close(h1) == 0);

    /* N12-L2: non-integer storage classes and 64-bit truncated integers must normalize to MISSING (0). */
    {
        sqlite3* raw = NULL;
        CHECK(sqlite3_open(db_path, &raw) == SQLITE_OK);
        const char* corrupt_sql =
            "INSERT INTO workflow_journal (idempotency_key, payload, state, ts) VALUES "
            "('bad-text-hex', 'p', '0x1', 200),"
            "('bad-text-pfx', 'p', '1abc', 200),"
            "('bad-float', 'p', 1.9, 200),"
            "('bad-blob', 'p', X'31', 200),"
            "('bad-i64-trunc1', 'p', 4294967297, 200),"
            "('bad-i64-trunc2', 'p', 4294967298, 200);";
        CHECK(sqlite3_exec(raw, corrupt_sql, NULL, NULL, NULL) == SQLITE_OK);
        CHECK(sqlite3_close(raw) == SQLITE_OK);
    }

    int32_t h2 = salus_sqlite_open_wal(db_path);
    CHECK(h2 > 0 && h2 != h1);
    CHECK(salus_sqlite_count(h1) < 0);
    CHECK(salus_rt_db_journal_state(h2, "idem-1") == SALUS_JOURNAL_DONE);
    CHECK(salus_rt_db_journal_state(h2, "bad-text-hex") == SALUS_JOURNAL_MISSING);
    CHECK(salus_rt_db_journal_state(h2, "bad-text-pfx") == SALUS_JOURNAL_MISSING);
    CHECK(salus_rt_db_journal_state(h2, "bad-float") == SALUS_JOURNAL_MISSING);
    CHECK(salus_rt_db_journal_state(h2, "bad-blob") == SALUS_JOURNAL_MISSING);
    CHECK(salus_rt_db_journal_state(h2, "bad-i64-trunc1") == SALUS_JOURNAL_MISSING);
    CHECK(salus_rt_db_journal_state(h2, "bad-i64-trunc2") == SALUS_JOURNAL_MISSING);
    CHECK(salus_rt_db_journal_pending_count(h2) == 0);
    CHECK(salus_rt_db_journal_done_count(h2) == 1);
    /* Checked KV distinction & ordered pending scan (ignoring bogus rows). */
    CHECK(salus_sqlite_put(h2, "empty_kv", "", 201) == SALUS_DB_OK);
    CHECK(salus_rt_db_kv_fetch(h2, "empty_kv") == SALUS_DB_OK);
    CHECK(strcmp(salus_rt_db_kv_last_value(h2), "") == 0);
    CHECK(salus_rt_db_kv_fetch(h2, "never_set") == SALUS_DB_ERR_NOT_FOUND);
    CHECK(salus_rt_db_kv_fetch(h1, "k1") == SALUS_DB_ERR_INVALID);
    CHECK(salus_rt_db_begin(h2) == SALUS_DB_OK);
    CHECK(salus_rt_db_journal_append(h2, "pend-b", "pb", 302) == 1);
    CHECK(salus_rt_db_journal_append(h2, "pend-a", "pa", 301) == 1);
    CHECK(salus_rt_db_commit(h2) == SALUS_DB_OK);
    CHECK(salus_rt_db_journal_snapshot_pending(h2) == 2);
    CHECK(strcmp(salus_rt_db_journal_snapshot_key(h2, 0), "pend-a") == 0);
    CHECK(strcmp(salus_rt_db_journal_snapshot_payload(h2, 0), "pa") == 0);
    CHECK(strcmp(salus_rt_db_journal_snapshot_key(h2, 1), "pend-b") == 0);
    CHECK(strcmp(salus_rt_db_journal_snapshot_key(h2, 99), "") == 0);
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
    /* N12-L1: malformed IPv6 brackets or colons in non-IPv6 hosts must fail closed with INVALID. */
    CHECK(salus_rt_http_request("GET", "[127.0.0.1]", 80, "/", "text/plain", "", 1000) == SALUS_NET_ERR_INVALID);
    CHECK(salus_rt_http_request("GET", "[::1", 80, "/", "text/plain", "", 1000) == SALUS_NET_ERR_INVALID);
    CHECK(salus_rt_http_request("GET", "bad:host", 80, "/", "text/plain", "", 1000) == SALUS_NET_ERR_INVALID);
    CHECK(salus_rt_tls_connect("[127.0.0.1]", 443, "/nonexistent", "", "", 1, 1000) == SALUS_NET_ERR_INVALID);
    CHECK(salus_rt_http_request_ex("POST", "127.0.0.1", 80, "/", "application/json",
                                   "Host: override.example", "{}", 0, 1000) == SALUS_NET_ERR_INVALID);
    CHECK(salus_rt_http_request_ex("POST", "127.0.0.1", 80, "/", "application/octet-stream",
                                   "Authorization: Bearer x", "0", 1, 1000) == SALUS_NET_ERR_INVALID);
    CHECK(strcmp(salus_rt_http_response_header(999, "Location"), "") == 0);
    CHECK(strcmp(salus_rt_http_response_headers(999), "") == 0);
    CHECK(salus_rt_http_response_body_len(999) == SALUS_NET_ERR_NOT_FOUND);
    CHECK(strcmp(salus_rt_http_response_body_hex(999), "") == 0);
    CHECK(salus_rt_tls_write_bytes_hex(999, "00ff", 1000) == SALUS_NET_ERR_NOT_FOUND);
    CHECK(salus_rt_tls_write_bytes_hex(999, "zz", 1000) == SALUS_NET_ERR_INVALID);
    CHECK(salus_rt_tls_write_bytes_hex(999, "0", 1000) == SALUS_NET_ERR_INVALID);
    CHECK(salus_rt_tls_read_bytes_fetch(999, 16, 1000) == SALUS_NET_ERR_NOT_FOUND);
    CHECK(strcmp(salus_rt_tls_last_read_hex(999), "") == 0);
    CHECK(salus_rt_tls_read_str_fetch(999, 16, 1000) == SALUS_NET_ERR_NOT_FOUND);
    CHECK(strcmp(salus_rt_tls_last_read_str(999), "") == 0);
    CHECK(salus_rt_https_request_profile("GET", "127.0.0.1", 443, "/", "application/json", "", "", 0,
                                         "ca", "", "", 2, 1000) == SALUS_NET_ERR_INVALID);
    {
        CHECK(salus_rt_dimse_echo_scp_start_bind("", "SAN_BIND", 0) == SALUS_PACS_ERR_INVALID);
        CHECK(salus_rt_dimse_echo_scp_start_bind("[::1", "SAN_BIND", 0) == SALUS_PACS_ERR_INVALID);
        CHECK(salus_rt_dimse_echo_scp_start_bind("bad host", "SAN_BIND", 0) == SALUS_PACS_ERR_INVALID);
        int32_t srv = salus_rt_dimse_echo_scp_start_bind("127.0.0.1", "SAN_BIND", 0);
        CHECK(srv > 0);
        int32_t port = salus_rt_dimse_scp_port(srv);
        CHECK(port > 0);
        CHECK(salus_rt_dimse_c_echo("127.0.0.1", port, "SAN_SCU", "SAN_BIND", 2000) == SALUS_PACS_OK);
        CHECK(salus_rt_dimse_scp_stop(srv) == SALUS_PACS_OK);
    }
    return 0;
}

typedef struct {
    int32_t handle;
    int tid;
    int failed;
} DbSanWorkerArg;

static void* db_san_worker(void* raw) {
    DbSanWorkerArg* a = (DbSanWorkerArg*)raw;
    char key[32];
    char expect[32];
    snprintf(key, sizeof(key), "thr_k_%d", a->tid);
    snprintf(expect, sizeof(expect), "thr_val_%d", a->tid);
    for (int iter = 0; iter < 40; ++iter) {
        if (salus_rt_db_kv_fetch(a->handle, key) != SALUS_DB_OK ||
            strcmp(salus_rt_db_kv_last_value(a->handle), expect) != 0) {
            a->failed = 1;
            return NULL;
        }
        int32_t cnt = salus_rt_db_journal_snapshot_pending(a->handle);
        if (cnt != 2 ||
            strcmp(salus_rt_db_journal_snapshot_key(a->handle, 0), "pend-a") != 0 ||
            strcmp(salus_rt_db_journal_snapshot_payload(a->handle, 0), "pa") != 0 ||
            strcmp(salus_rt_db_journal_snapshot_key(a->handle, 1), "pend-b") != 0) {
            a->failed = 1;
            return NULL;
        }
    }
    return NULL;
}

static int test_db_multithread_tls(const char* dir) {
    char db_path[512];
    snprintf(db_path, sizeof(db_path), "%s/san_mt.db", dir);
    int32_t h = salus_sqlite_open_wal(db_path);
    CHECK(h > 0);
    for (int i = 0; i < 4; ++i) {
        char k[32], v[32];
        snprintf(k, sizeof(k), "thr_k_%d", i);
        snprintf(v, sizeof(v), "thr_val_%d", i);
        CHECK(salus_sqlite_put(h, k, v, 100 + i) == SALUS_DB_OK);
    }
    CHECK(salus_rt_db_begin(h) == SALUS_DB_OK);
    CHECK(salus_rt_db_journal_append(h, "pend-b", "pb", 302) == 1);
    CHECK(salus_rt_db_journal_append(h, "pend-a", "pa", 301) == 1);
    CHECK(salus_rt_db_commit(h) == SALUS_DB_OK);

    pthread_t th[4];
    DbSanWorkerArg args[4];
    for (int i = 0; i < 4; ++i) {
        args[i].handle = h;
        args[i].tid = i;
        args[i].failed = 0;
        CHECK(pthread_create(&th[i], NULL, db_san_worker, &args[i]) == 0);
    }
    for (int i = 0; i < 4; ++i) {
        CHECK(pthread_join(th[i], NULL) == 0);
        CHECK(args[i].failed == 0);
    }
    CHECK(salus_sqlite_close(h) == SALUS_DB_OK);
    return 0;
}

#include "shim_cov_obs_extra.inc"
#include "shim_cov_net_extra.inc"

static int test_pacs_sandbox_and_det(const char* dir) {
    char dcm_path[512];
    char bad_path[512];
    snprintf(dcm_path, sizeof(dcm_path), "%s/cl75_frame.dcm", dir);
    snprintf(bad_path, sizeof(bad_path), "%s/cl75_missing.dcm", dir);

    int32_t ds = salus_rt_dicom_new();
    CHECK(ds > 0);
    CHECK(salus_rt_dicom_set_tag(ds, "00080016", "UI", "1.2.840.10008.5.1.4.1.1.2") == SALUS_PACS_OK);
    CHECK(salus_rt_dicom_set_tag(ds, "00080018", "UI", "1.2.840.999.75.1") == SALUS_PACS_OK);
    CHECK(salus_rt_dicom_set_tag_u16(ds, "00280010", 2) == SALUS_PACS_OK);
    CHECK(salus_rt_dicom_set_tag_u16(ds, "00280011", 2) == SALUS_PACS_OK);
    CHECK(salus_rt_dicom_set_tag_u16(ds, "00280100", 16) == SALUS_PACS_OK);
    CHECK(salus_rt_dicom_set_tag(ds, "00280008", "IS", "2") == SALUS_PACS_OK);
    /* Two 2x2 16-bit LE frames: frame0 = [1000, 1024, 1048, 1072], frame1 = [2000, 2024, 2048, 2072] */
    CHECK(salus_rt_dicom_set_tag_bytes_hex(
              ds, "7FE00010", "OW",
              "e803000418043004d007e80700081808") == SALUS_PACS_OK);
    CHECK(salus_rt_dicom_write_part10(ds, dcm_path) == SALUS_PACS_OK);
    CHECK(salus_rt_dicom_free(ds) == SALUS_PACS_OK);

    /* Invalid args */
    CHECK(salus_rt_dicom_decode_frame_sandboxed(NULL, 0, 1000, 0) == SALUS_PACS_ERR_INVALID);
    CHECK(salus_rt_dicom_decode_frame_sandboxed(dcm_path, -1, 1000, 0) == SALUS_PACS_ERR_INVALID);
    CHECK(salus_rt_dicom_decode_frame_sandboxed(dcm_path, 0, 5, 0) == SALUS_PACS_ERR_INVALID);
    CHECK(salus_rt_dicom_decode_frame_sandboxed(dcm_path, 0, 1000, 9) == SALUS_PACS_ERR_INVALID);
    CHECK(salus_rt_dicom_decode_frame_sandboxed(bad_path, 0, 1000, 0) == SALUS_PACS_ERR_IO);

    /* Valid sandboxed frame decode in separate child process */
    int32_t flen0 = salus_rt_dicom_decode_frame_sandboxed(dcm_path, 0, 5000, 0);
    CHECK(flen0 == 8);
    CHECK(salus_rt_dicom_last_i64() > 0 && salus_rt_dicom_last_i64() != (int64_t)getpid());
    CHECK(strcmp(salus_rt_dicom_last_str(), "e803000418043004") == 0);

    int32_t flen1 = salus_rt_dicom_decode_frame_sandboxed(dcm_path, 1, 5000, 0);
    CHECK(flen1 == 8);
    CHECK(strcmp(salus_rt_dicom_last_str(), "d007e80700081808") == 0);

    /* Out-of-range frame rejected by child */
    CHECK(salus_rt_dicom_decode_frame_sandboxed(dcm_path, 2, 5000, 0) == SALUS_PACS_ERR_INVALID);

    /* Child crash (fault_mode=1): parent survives and gets SALUS_PACS_ERR_SANDBOX */
    CHECK(salus_rt_dicom_decode_frame_sandboxed(dcm_path, 0, 5000, 1) == SALUS_PACS_ERR_SANDBOX);
    CHECK(strcmp(salus_rt_dicom_last_str(), "SANDBOX_CHILD_CRASHED") == 0);

    /* Unauthorized file open inside sandbox (fault_mode=2): denied with EMFILE */
    CHECK(salus_rt_dicom_decode_frame_sandboxed(dcm_path, 0, 5000, 2) == SALUS_PACS_ERR_SANDBOX);
    CHECK(strcmp(salus_rt_dicom_last_str(), "SANDBOX_ACCESS_DENIED") == 0);

    /* Child hang timeout (fault_mode=3): parent SIGKILLs child and recovers */
    CHECK(salus_rt_dicom_decode_frame_sandboxed(dcm_path, 0, 120, 3) == SALUS_PACS_ERR_SANDBOX);
    CHECK(strcmp(salus_rt_dicom_last_str(), "SANDBOX_TIMEOUT") == 0);

    /* Deterministic CPU ROI mean HU & 3D distance kernels (CL-68) */
    CHECK(salus_rt_pacs_det_roi_mean_hu(NULL, 0, 1.0, -1024.0) == SALUS_PACS_ERR_INVALID);
    CHECK(salus_rt_pacs_det_roi_mean_hu("00", 0, 1.0, -1024.0) == SALUS_PACS_ERR_INVALID);
    CHECK(salus_rt_pacs_det_roi_mean_hu("zzzz", 0, 1.0, -1024.0) == SALUS_PACS_ERR_INVALID);
    CHECK(salus_rt_pacs_det_roi_mean_hu("e803000418043004", 2, 1.0, -1024.0) == SALUS_PACS_ERR_INVALID);
    CHECK(salus_rt_pacs_det_roi_mean_hu("e803000418043004", 0, 1.0, -1024.0) == SALUS_PACS_OK);
    CHECK(salus_rt_dicom_last_f64() == 12.0);
    /* Signed i16 sample: -10 -> 0xfff6 -> f6ff */
    CHECK(salus_rt_pacs_det_roi_mean_hu("f6ff", 1, 1.0, 0.0) == SALUS_PACS_OK);
    CHECK(salus_rt_dicom_last_f64() == -10.0);

    CHECK(salus_rt_pacs_det_distance3_mm(0.0, 0.0, 0.0, 3.0, 4.0, 12.0) == SALUS_PACS_OK);
    CHECK(salus_rt_dicom_last_f64() == 13.0);
    {
        uint64_t nan_bits = 0x7ff8000000000000ULL;
        double qnan = 0.0;
        memcpy(&qnan, &nan_bits, sizeof(qnan));
        CHECK(salus_rt_pacs_det_distance3_mm(qnan, 0.0, 0.0, 1.0, 1.0, 1.0) == SALUS_PACS_ERR_INVALID);
    }
    return 0;
}

int main(int argc, char** argv) {
    const char* dir = (argc > 1 && argv[1][0] != '\0') ? argv[1] : "/tmp";
    if (test_framing() != 0) return 1;
    if (test_observability(dir) != 0) return 2;
    if (test_pacs_bridge(dir) != 0) return 3;
    if (test_sqlite(dir) != 0) return 4;
    if (test_tls_http_guards() != 0) return 5;
    if (test_db_multithread_tls(dir) != 0) return 6;
    if (test_obs_redaction_matrix(dir) != 0) return 7;
    if (test_tls_http_live(dir) != 0) return 8;
    if (test_pacs_sandbox_and_det(dir) != 0) return 9;
    printf("shim_sanitizer_harness: all 5 shims OK under ASan/UBSan\n");
    return 0;
}
