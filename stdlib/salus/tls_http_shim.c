/* Standalone POSIX + OpenSSL 3 implementation of runtime/abi/salus_rt_net.h.
 * Enforces TLS 1.3 minimum by default, strict peer certificate verification,
 * optional mTLS client certificate authentication, and CL-09 mandatory timeouts.
 *
 * Unity entry point combining the modular translation units so existing single-file
 * compiler, fuzzer, sanitizer, and SBOM build invocations continue unchanged.
 */

#ifndef SALUS_NET_UNITY_BUILD
#define SALUS_NET_UNITY_BUILD 1
#endif

#include "tls_http_tls.c"
#include "tls_http_http.c"
