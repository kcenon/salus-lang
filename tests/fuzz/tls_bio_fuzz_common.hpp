#pragma once

#include <openssl/bio.h>
#include <openssl/err.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/ssl.h>
#include <openssl/x509.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>

namespace salus::fuzz {

class TlsMemBioFuzzer {
public:
    TlsMemBioFuzzer() {
        EVP_PKEY* pkey = EVP_EC_gen("P-256");
        X509* cert = X509_new();
        if (pkey && cert) {
            X509_set_version(cert, 2);
            ASN1_INTEGER_set(X509_get_serialNumber(cert), 1);
            X509_gmtime_adj(X509_getm_notBefore(cert), 0);
            X509_gmtime_adj(X509_getm_notAfter(cert), 86400L);
            X509_set_pubkey(cert, pkey);
            X509_NAME* name = X509_NAME_new();
            if (name) {
                X509_NAME_add_entry_by_txt(
                    name, "CN", MBSTRING_ASC,
                    reinterpret_cast<const unsigned char*>("localhost"), -1, -1, 0);
                (void)X509_set_subject_name(cert, name);
                (void)X509_set_issuer_name(cert, name);
                X509_NAME_free(name);
            }
            (void)X509_sign(cert, pkey, EVP_sha256());

            server_ctx_ = SSL_CTX_new(TLS_server_method());
            if (server_ctx_) {
                (void)SSL_CTX_set_min_proto_version(server_ctx_, TLS1_3_VERSION);
                (void)SSL_CTX_use_certificate(server_ctx_, cert);
                (void)SSL_CTX_use_PrivateKey(server_ctx_, pkey);
                (void)SSL_CTX_check_private_key(server_ctx_);
            }
        }
        if (cert) X509_free(cert);
        if (pkey) EVP_PKEY_free(pkey);

        client_ctx_ = SSL_CTX_new(TLS_client_method());
        if (client_ctx_) {
            (void)SSL_CTX_set_min_proto_version(client_ctx_, TLS1_3_VERSION);
        }
        ERR_clear_error();
    }

    ~TlsMemBioFuzzer() {
        if (server_ctx_) SSL_CTX_free(server_ctx_);
        if (client_ctx_) SSL_CTX_free(client_ctx_);
    }

    TlsMemBioFuzzer(const TlsMemBioFuzzer&) = delete;
    TlsMemBioFuzzer& operator=(const TlsMemBioFuzzer&) = delete;

    void fuzz(const uint8_t* data, size_t size) const {
        if (!data || size == 0) return;
        const size_t capped = std::min<size_t>(size, 16384u);

        if (server_ctx_) {
            SSL* srv = SSL_new(server_ctx_);
            BIO* rbio = BIO_new(BIO_s_mem());
            BIO* wbio = BIO_new(BIO_s_mem());
            if (srv && rbio && wbio) {
                SSL_set_bio(srv, rbio, wbio);
                SSL_set_accept_state(srv);
                (void)BIO_write(rbio, data, static_cast<int>(capped));
                (void)SSL_do_handshake(srv);
                char tmp[64];
                (void)SSL_read(srv, tmp, static_cast<int>(sizeof(tmp)));
                SSL_free(srv);
            } else {
                if (srv) SSL_free(srv);
                if (rbio) BIO_free(rbio);
                if (wbio) BIO_free(wbio);
            }
            ERR_clear_error();
        }

        if (client_ctx_) {
            SSL* cli = SSL_new(client_ctx_);
            BIO* rbio = BIO_new(BIO_s_mem());
            BIO* wbio = BIO_new(BIO_s_mem());
            if (cli && rbio && wbio) {
                SSL_set_bio(cli, rbio, wbio);
                SSL_set_connect_state(cli);
                (void)SSL_do_handshake(cli);
                (void)BIO_write(rbio, data, static_cast<int>(capped));
                (void)SSL_do_handshake(cli);
                SSL_free(cli);
            } else {
                if (cli) SSL_free(cli);
                if (rbio) BIO_free(rbio);
                if (wbio) BIO_free(wbio);
            }
            ERR_clear_error();
        }

        if (BIO* mem = BIO_new_mem_buf(data, static_cast<int>(capped))) {
            X509* pem_cert = PEM_read_bio_X509(mem, nullptr, nullptr, nullptr);
            if (pem_cert) X509_free(pem_cert);
            BIO_free(mem);
        }
        const unsigned char* der_ptr = data;
        X509* der_cert = d2i_X509(nullptr, &der_ptr, static_cast<long>(capped));
        if (der_cert) X509_free(der_cert);
        ERR_clear_error();
    }

private:
    SSL_CTX* server_ctx_ = nullptr;
    SSL_CTX* client_ctx_ = nullptr;
};

inline void fuzz_openssl_memory_bio(const uint8_t* data, size_t size) {
    static const TlsMemBioFuzzer fuzzer;
    fuzzer.fuzz(data, size);
}

} // namespace salus::fuzz
