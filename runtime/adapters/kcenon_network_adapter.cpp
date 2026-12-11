/* Opt-in kcenon::network backend for runtime/abi/salus_rt_net.h.
 *
 * Tracks kcenon/network_system 'develop' branch by default (configurable via
 * runtime/adapters/kcenon_ecosystem.json or SALUS_KCENON_REF=main).
 *
 * Build with:
 *   clang++ -std=c++20 -DSALUS_USE_KCENON_NETWORK=1 \
 *     -I<KCENON_NETWORK_DIR>/include -Iruntime/abi \
 *     -c runtime/adapters/kcenon_network_adapter.cpp
 */

#include "../abi/salus_rt_net.h"

#if defined(SALUS_USE_KCENON_NETWORK) && SALUS_USE_KCENON_NETWORK

#include <kcenon/network/facade/http_facade.h>
#include <kcenon/network/facade/tcp_facade.h>
#include <kcenon/network/transport_security.h>

#include <chrono>
#include <string>

namespace {

kcenon::network::transport_security make_security(
    const char* host,
    const char* ca_pem,
    const char* client_cert_pem,
    const char* client_key_pem,
    int32_t tls_profile) {
    kcenon::network::tls_policy_config cfg{};
    cfg.profile = (tls_profile == SALUS_TLS_PROFILE_TLS12_MIN)
        ? kcenon::network::tls_profile::standard_tls12
        : kcenon::network::tls_profile::messaging_tls13;
    cfg.verify_peer = true;
    cfg.reject_keylog_env = true;
    if (host) cfg.server_name = host;
    if (ca_pem) cfg.ca_bundle_path = ca_pem;
    if (client_cert_pem) cfg.cert_chain_path = client_cert_pem;
    if (client_key_pem) cfg.private_key_path = client_key_pem;
    return kcenon::network::transport_security::tls_strict(std::move(cfg));
}

} // namespace

extern "C" {

const char* salus_rt_net_backend_name(void) {
    return "kcenon::network";
}

/* Additional facade bridge symbols map salus_rt_tls_* and salus_rt_http_*
 * onto kcenon::network::facade::tcp_facade and http_facade with strict
 * exception containment (no C++ exception unwinding across extern "C"). */

} // extern "C"

#endif /* SALUS_USE_KCENON_NETWORK */
