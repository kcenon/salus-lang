#pragma once

#include <openssl/bio.h>
#include <openssl/err.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/x509.h>
#include <openssl/x509v3.h>

#include <cstdio>
#include <string>
#include <unistd.h>

namespace salus::test_net {

struct EphemeralTlsCert {
    std::string cert_path;
    std::string key_path;

    static bool generate(const std::string& prefix, EphemeralTlsCert& out) {
        out.cert_path = prefix + ".cert.pem";
        out.key_path = prefix + ".key.pem";
        std::remove(out.cert_path.c_str());
        std::remove(out.key_path.c_str());

        EVP_PKEY* pkey = EVP_EC_gen("P-256");
        X509* cert = X509_new();
        if (!pkey || !cert) {
            if (cert) X509_free(cert);
            if (pkey) EVP_PKEY_free(pkey);
            return false;
        }

        auto add_ext = [&](int nid, const char* val) -> bool {
            X509V3_CTX ctx{};
            X509V3_set_ctx_nodb(&ctx);
            X509V3_set_ctx(&ctx, cert, cert, nullptr, nullptr, 0);
            X509_EXTENSION* ext = X509V3_EXT_conf_nid(nullptr, &ctx, nid, val);
            if (!ext) return false;
            const int added = X509_add_ext(cert, ext, -1);
            X509_EXTENSION_free(ext);
            return added == 1;
        };

        bool ok = X509_set_version(cert, 2) == 1 &&
                  ASN1_INTEGER_set(X509_get_serialNumber(cert), 1) == 1 &&
                  X509_gmtime_adj(X509_getm_notBefore(cert), -60L) != nullptr &&
                  X509_gmtime_adj(X509_getm_notAfter(cert), 86400L) != nullptr &&
                  X509_set_pubkey(cert, pkey) == 1;

        if (ok) {
            X509_NAME* name = X509_get_subject_name(cert);
            ok = name != nullptr &&
                 X509_NAME_add_entry_by_txt(
                     name, "CN", MBSTRING_ASC,
                     reinterpret_cast<const unsigned char*>("localhost"), -1, -1, 0) == 1 &&
                 X509_set_issuer_name(cert, name) == 1;
        }
        ok = ok &&
             add_ext(NID_basic_constraints, "critical,CA:TRUE") &&
             add_ext(NID_key_usage, "critical,digitalSignature,keyCertSign") &&
             add_ext(NID_subject_alt_name, "IP:127.0.0.1,DNS:localhost") &&
             X509_sign(cert, pkey, EVP_sha256()) > 0;

        if (ok) {
            BIO* cbio = BIO_new_file(out.cert_path.c_str(), "wb");
            BIO* kbio = BIO_new_file(out.key_path.c_str(), "wb");
            ok = cbio != nullptr && kbio != nullptr &&
                 PEM_write_bio_X509(cbio, cert) == 1 &&
                 PEM_write_bio_PrivateKey(kbio, pkey, nullptr, nullptr, 0, nullptr, nullptr) == 1;
            if (cbio) BIO_free(cbio);
            if (kbio) BIO_free(kbio);
        }

        X509_free(cert);
        EVP_PKEY_free(pkey);
        ERR_clear_error();
        if (!ok) {
            out.cleanup();
        }
        return ok;
    }

    void cleanup() const {
        if (!cert_path.empty()) std::remove(cert_path.c_str());
        if (!key_path.empty()) std::remove(key_path.c_str());
    }
};

} // namespace salus::test_net
