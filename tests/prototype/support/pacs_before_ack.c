/* Test-only variant of pacs_bridge_shim.c. Stop the receiver after the real
 * Part 10 publication and directory sync, before DIMSE can send success. */
#define SALUS_PACS_UNITY_BUILD 1
#define SALUS_PACS_NO_TLS 1
#include "pacs_part10.c"
#include "pacs_charset_deid.c"

static int32_t stop_after_publish(const DicomDataset *ds, const char *path,
                                  const char *syntax, int *conflict) {
    int32_t status = write_part10_non_overwriting_locked(ds, path, syntax, conflict);
    if (status == SALUS_PACS_OK) raise(SIGKILL);
    return status;
}

#define write_part10_non_overwriting_locked stop_after_publish
#include "pacs_dimse.c"
