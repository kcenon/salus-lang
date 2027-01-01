/* Internal shared declarations for the modularized Salus PACS/DICOM C99 shim.
 * Supports both unity builds (via pacs_bridge_shim.c with SALUS_PACS_UNITY_BUILD)
 * and standalone per-TU C99 compilation.
 */
#ifndef SALUS_PACS_SHIM_INTERNAL_H
#define SALUS_PACS_SHIM_INTERNAL_H

#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE
#endif
#if !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif

#include "../../runtime/abi/salus_rt_pacs.h"
#include "../../runtime/abi/salus_rt_sha256.h"

#include <arpa/inet.h>
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#if defined(__linux__)
#include <sys/prctl.h>
#endif

#if !defined(SALUS_PACS_NO_TLS)
#include <openssl/err.h>
#include <openssl/ssl.h>
#include <openssl/x509v3.h>
#endif

#ifdef SALUS_PACS_UNITY_BUILD
#define SALUS_PACS_INTERNAL static
#else
#define SALUS_PACS_INTERNAL
#endif

#define MAX_DATASETS SALUS_PACS_MAX_DATASETS
#define MAX_SERVERS 16
#define MAX_TAGS_PER_DS 4096
#define MAX_TAG_VAL_BYTES (16u * 1024u * 1024u)
#define MAX_PIXEL_VAL_BYTES (64u * 1024u * 1024u)
#define MAX_DIMSE_BYTES (64u * 1024u * 1024u)
#define MAX_SQ_DEPTH 16
#define MAX_SQ_ITEMS 256
#define DEFAULT_MAX_PDU_SIZE 16384u

#define kDicomAppContextUid "1.2.840.10008.3.1.1.1"
#define kDicomTsImplicitLe "1.2.840.10008.1.2"
#define kDicomTsExplicitLe "1.2.840.10008.1.2.1"
#define kDicomVerificationSop "1.2.840.10008.1.1"
#define kDicomCtStorageSop "1.2.840.10008.5.1.4.1.1.2"
#define kSalusImplUid "2.25.3141592653589793238462643383279"
#define kSalusImplVer "SALUS_PACS_01"

typedef struct DicomDataset DicomDataset;

typedef struct {
    uint16_t group;
    uint16_t elem;
    char tag_hex[9];
    char vr[3];
    char* value;
    size_t len;
    DicomDataset* seq_items;
    size_t seq_count;
    size_t seq_cap;
} DicomTag;

struct DicomDataset {
    int in_use;
    uint32_t gen;
    DicomTag* tags;
    size_t count;
    size_t cap;
    uint32_t* idx_keys;
    size_t* idx_slots;
    size_t idx_cap;
};

typedef struct {
    char* ret_str;
    char* fetched_str;
    int64_t last_i64;
    double last_f64;
} SalusPacsTlsState;

typedef struct {
    uint8_t* data;
    size_t len;
    size_t cap;
} ByteBuf;

typedef struct {
    FILE* fp;
    ByteBuf* buf;
} OutSink;

typedef struct {
    const uint8_t* p;
    size_t len;
    size_t pos;
} SpanReader;

#ifndef SALUS_PACS_UNITY_BUILD
extern DicomDataset g_ds[MAX_DATASETS];
extern pthread_mutex_t g_pacs_mu;
extern pthread_mutex_t g_uid_mu;
extern int g_uid_key_ready;
extern uint8_t g_uid_key[32];
extern pthread_key_t g_pacs_tls_key;
extern pthread_once_t g_pacs_tls_once;
extern int g_pacs_tls_ready;
#endif

SALUS_PACS_INTERNAL DicomDataset* get_ds_locked(int32_t handle);
SALUS_PACS_INTERNAL void free_dataset_tags_locked(DicomDataset* ds);
SALUS_PACS_INTERNAL int is_string_vr(const char* vr);
SALUS_PACS_INTERNAL int vr_eq(const char* a, const char* b);
SALUS_PACS_INTERNAL int tag_index_rebuild(DicomDataset* ds, size_t new_cap);
SALUS_PACS_INTERNAL int32_t set_tag_bytes_locked(DicomDataset* ds, const char* tag_hex, const char* vr,
                                    const void* data, size_t vlen);
SALUS_PACS_INTERNAL int32_t set_tag_locked(DicomDataset* ds, const char* tag_hex, const char* vr, const char* value);
SALUS_PACS_INTERNAL int32_t add_sq_item_locked(DicomDataset* ds, const char* seq_tag_hex, DicomDataset** out_item);
SALUS_PACS_INTERNAL const DicomTag* find_tag_locked(const DicomDataset* ds, uint16_t g, uint16_t e);
SALUS_PACS_INTERNAL int has_non_ascii_bytes(const char* s);
SALUS_PACS_INTERNAL int hex_val(unsigned char c);
SALUS_PACS_INTERNAL uint16_t read_u16_le_mem(const void* p);
SALUS_PACS_INTERNAL void write_u16_le_mem(void* p, uint16_t v);
SALUS_PACS_INTERNAL void write_u32_le_mem(void* p, uint32_t v);
SALUS_PACS_INTERNAL int buf_reserve(ByteBuf* b, size_t add);
SALUS_PACS_INTERNAL int buf_append(ByteBuf* b, const void* src, size_t n);
SALUS_PACS_INTERNAL int buf_append_le16(ByteBuf* b, uint16_t v);
SALUS_PACS_INTERNAL int buf_append_le32(ByteBuf* b, uint32_t v);
SALUS_PACS_INTERNAL int buf_append_be16(ByteBuf* b, uint16_t v);
SALUS_PACS_INTERNAL int buf_append_be32(ByteBuf* b, uint32_t v);
SALUS_PACS_INTERNAL int encode_dataset_body(const DicomDataset* ds, int explicit_vr, int skip_group2,
                               int depth, OutSink* sink);
SALUS_PACS_INTERNAL int copy_uid_key(uint8_t out_key[32]);
SALUS_PACS_INTERNAL void format_hmac_patient_id(const uint8_t key[32], const char* input, char out[32]);
SALUS_PACS_INTERNAL void format_hmac_uid(const uint8_t key[32], const char* domain, const char* input,
                            char out[64]);
SALUS_PACS_INTERNAL int32_t write_part10_non_overwriting_locked(const DicomDataset* ds, const char* path,
                                                   const char* ts_uid, int* out_conflict);
SALUS_PACS_INTERNAL int parse_command_set_span(SpanReader* r, DicomDataset* out_cmd, int* out_cmd_bad);
SALUS_PACS_INTERNAL SalusPacsTlsState* get_pacs_tls_state(int create);
SALUS_PACS_INTERNAL int32_t pacs_store_fetched_str_n(const char* src, size_t len);
SALUS_PACS_INTERNAL int32_t parse_part10_bytes(const uint8_t* raw, size_t raw_len, int strict_sorted);
SALUS_PACS_INTERNAL int parse_dataset_span(SpanReader* r, int explicit_vr, int depth, int stop_at_item_delim,
                              int strict_sorted, DicomDataset* ds, int* out_dup_uid,
                              int* out_dup_tag);
SALUS_PACS_INTERNAL int32_t decode_tag_string_locked(const DicomDataset* root_ds, const DicomDataset* cur_ds,
                                        const DicomTag* t, char** out_utf8, size_t* out_len);

#endif /* SALUS_PACS_SHIM_INTERNAL_H */
