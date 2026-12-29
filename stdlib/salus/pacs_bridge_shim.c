/* Standalone C99 DICOM Part 10, charset/PS3.15 de-identification/HL7 MWL bridge,
 * and PS3.7/PS3.8 DIMSE C-ECHO & C-STORE SCP/SCU over TCP and TLS 1.3 / mTLS.
 *
 * Unity entry point combining the modular translation units so existing single-file
 * compiler, fuzzer, sanitizer, and SBOM build invocations continue unchanged.
 */

#ifndef SALUS_PACS_UNITY_BUILD
#define SALUS_PACS_UNITY_BUILD 1
#endif

#include "pacs_part10.c"
#include "pacs_charset_deid.c"
#include "pacs_dimse.c"
