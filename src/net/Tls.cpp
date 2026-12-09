/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

#include "solar/net/Tls.h"

#include <openssl/bio.h>
#include <openssl/err.h>
#include <openssl/ssl.h>
#include <openssl/x509v3.h>

#include <brotli/decode.h>

#include <algorithm>
#include <cstring>

namespace solar::net {

// What the BIO and the layer share: the ciphertext being consumed, and the ciphertext to send.
struct TlsState {
  SSL* ssl = nullptr;
  std::span<const uint8_t> input;
  std::string outgoing;
  uint8_t plaintext[16 * 1024];
};

namespace {

int BioRead(BIO* bio, char* out, int length) {
  auto* state = static_cast<TlsState*>(BIO_get_data(bio));
  BIO_clear_retry_flags(bio);
  if (state->input.empty()) {
    BIO_set_retry_read(bio);
    return -1;
  }
  const size_t count = std::min(static_cast<size_t>(length), state->input.size());
  std::memcpy(out, state->input.data(), count);
  state->input = state->input.subspan(count);
  return static_cast<int>(count);
}

int BioWrite(BIO* bio, const char* data, int length) {
  auto* state = static_cast<TlsState*>(BIO_get_data(bio));
  state->outgoing.append(data, static_cast<size_t>(length));
  return length;
}

long BioControl(BIO*, int command, long, void*) { return command == BIO_CTRL_FLUSH ? 1 : 0; }

int BioCreate(BIO* bio) {
  BIO_set_init(bio, 1);
  return 1;
}

BIO_METHOD* BioMethod() {
  static BIO_METHOD* method = [] {
    BIO_METHOD* m = BIO_meth_new(BIO_get_new_index() | BIO_TYPE_SOURCE_SINK, "solar");
    BIO_meth_set_read(m, BioRead);
    BIO_meth_set_write(m, BioWrite);
    BIO_meth_set_ctrl(m, BioControl);
    BIO_meth_set_create(m, BioCreate);
    return m;
  }();
  return method;
}

std::string DescribeFailure(SSL* ssl) {
  const long verify = SSL_get_verify_result(ssl);
  if (verify != X509_V_OK) return std::string("certificate verify failed: ") + X509_verify_cert_error_string(verify);

  char buffer[256];
  const unsigned long code = ERR_get_error();
  ERR_clear_error();
  if (code == 0) return "TLS handshake failed";
  ERR_error_string_n(code, buffer, sizeof(buffer));
  return std::string("TLS failure: ") + buffer;
}

bool IsIpLiteral(const std::string& name) {
  ASN1_OCTET_STRING* parsed = a2i_IPADDRESS(name.c_str());
  if (!parsed) return false;
  ASN1_OCTET_STRING_free(parsed);
  return true;
}

}  // namespace

TlsContext::~TlsContext() { SSL_CTX_free(context_); }

std::shared_ptr<TlsContext> TlsContext::Create(const TlsOptions& options) {
  SSL_CTX* context = SSL_CTX_new(TLS_client_method());
  if (!context) return nullptr;

  SSL_CTX_set_min_proto_version(context, TLS1_2_VERSION);
  SSL_CTX_set_max_proto_version(context, TLS1_3_VERSION);

  // The ClientHello of Chrome's BoringSSL: GREASE values, shuffled extensions, the cipher suites, groups and signature algorithms it offers, certificate compression
  // (brotli), signed certificate timestamps, OCSP stapling. A server that tells browsers from other programs by this message sees a browser.
  SSL_CTX_set_grease_enabled(context, 1);
  SSL_CTX_set_permute_extensions(context, 1);
  SSL_CTX_set_cipher_list(context,
                          "ECDHE-ECDSA-AES128-GCM-SHA256:ECDHE-RSA-AES128-GCM-SHA256:ECDHE-ECDSA-AES256-GCM-SHA384:ECDHE-RSA-AES256-GCM-SHA384:"
                          "ECDHE-ECDSA-CHACHA20-POLY1305:ECDHE-RSA-CHACHA20-POLY1305:ECDHE-RSA-AES128-SHA:ECDHE-RSA-AES256-SHA:"
                          "AES128-GCM-SHA256:AES256-GCM-SHA384:AES128-SHA:AES256-SHA");
  static const uint16_t kGroups[] = {SSL_GROUP_X25519_MLKEM768, SSL_GROUP_X25519, SSL_GROUP_SECP256R1, SSL_GROUP_SECP384R1};
  SSL_CTX_set1_group_ids(context, kGroups, sizeof(kGroups) / sizeof(kGroups[0]));
  static const uint16_t kSigAlgs[] = {SSL_SIGN_ML_DSA_44, SSL_SIGN_ML_DSA_65, SSL_SIGN_ML_DSA_87, SSL_SIGN_ECDSA_SECP256R1_SHA256, SSL_SIGN_RSA_PSS_RSAE_SHA256, SSL_SIGN_RSA_PKCS1_SHA256,
                                      SSL_SIGN_ECDSA_SECP384R1_SHA384, SSL_SIGN_RSA_PSS_RSAE_SHA384, SSL_SIGN_RSA_PKCS1_SHA384,
                                      SSL_SIGN_RSA_PSS_RSAE_SHA512, SSL_SIGN_RSA_PKCS1_SHA512};
  SSL_CTX_set_verify_algorithm_prefs(context, kSigAlgs, sizeof(kSigAlgs) / sizeof(kSigAlgs[0]));
  static const uint8_t kNoTrustAnchors[1] = {0};
  SSL_CTX_set1_requested_trust_anchors(context, kNoTrustAnchors, 0);  // Chrome sends the (empty) trust_anchors extension
  SSL_CTX_enable_signed_cert_timestamps(context);
  SSL_CTX_enable_ocsp_stapling(context);
  SSL_CTX_add_cert_compression_alg(
      context, TLSEXT_cert_compression_brotli, nullptr,
      [](SSL*, CRYPTO_BUFFER** out, size_t uncompressedLength, const uint8_t* in, size_t length) -> int {
        uint8_t* data;
        CRYPTO_BUFFER* buffer = CRYPTO_BUFFER_alloc(&data, uncompressedLength);
        if (!buffer) return 0;
        size_t decoded = uncompressedLength;
        if (BrotliDecoderDecompress(length, in, &decoded, data) != BROTLI_DECODER_RESULT_SUCCESS || decoded != uncompressedLength) {
          CRYPTO_BUFFER_free(buffer);
          return 0;
        }
        *out = buffer;
        return 1;
      });
  SSL_CTX_set_verify(context, SSL_VERIFY_PEER, nullptr);
  SSL_CTX_set_default_verify_paths(context);

  if (!options.extraRootsPem.empty()) {
    BIO* pem = BIO_new_mem_buf(options.extraRootsPem.data(), static_cast<int>(options.extraRootsPem.size()));
    X509_STORE* store = SSL_CTX_get_cert_store(context);
    while (X509* certificate = PEM_read_bio_X509(pem, nullptr, nullptr, nullptr)) {
      X509_STORE_add_cert(store, certificate);
      X509_free(certificate);
    }
    ERR_clear_error();  // the loop ends on the "no more certificates" error
    BIO_free(pem);
  }
  return std::shared_ptr<TlsContext>(new TlsContext(context));
}

std::shared_ptr<TlsContext> DefaultTlsContext() {
  static std::shared_ptr<TlsContext> context = TlsContext::Create();
  return context;
}

TlsLayer::TlsLayer(std::shared_ptr<TlsContext> context, std::string serverName, ConnectionHandler& upper)
    : context_(std::move(context)), serverName_(std::move(serverName)), upper_(upper), state_(std::make_unique<TlsState>()) {}

TlsLayer::~TlsLayer() {
  if (state_->ssl) SSL_free(state_->ssl);
}

void TlsLayer::OnConnected() {
  SSL* ssl = SSL_new(context_->native());
  state_->ssl = ssl;
  BIO* bio = BIO_new(BioMethod());
  BIO_set_data(bio, state_.get());
  SSL_set_bio(ssl, bio, bio);
  SSL_set_connect_state(ssl);
  SSL_set_renegotiate_mode(ssl, ssl_renegotiate_never);  // HTTP/2 forbids it, and nothing here wants it
  SSL_set_enable_ech_grease(ssl, 1);

  if (IsIpLiteral(serverName_)) {
    X509_VERIFY_PARAM_set1_ip_asc(SSL_get0_param(ssl), serverName_.c_str());
  } else {
    SSL_set_tlsext_host_name(ssl, serverName_.c_str());  // an IP literal may not be sent as a name
    X509_VERIFY_PARAM_set_hostflags(SSL_get0_param(ssl), X509_CHECK_FLAG_NO_PARTIAL_WILDCARDS);
    X509_VERIFY_PARAM_set1_host(SSL_get0_param(ssl), serverName_.c_str(), serverName_.size());
  }
  static const unsigned char kHttp1[] = {8, 'h', 't', 't', 'p', '/', '1', '.', '1'};
  static const unsigned char kBoth[] = {2, 'h', '2', 8, 'h', 't', 't', 'p', '/', '1', '.', '1'};
  if (offerHttp2_) {
    SSL_set_alpn_protos(ssl, kBoth, sizeof(kBoth));
    static const uint8_t kH2[] = {'h', '2'};
    SSL_add_application_settings(ssl, kH2, sizeof(kH2), nullptr, 0);  // ALPS, as Chrome offers it for h2
  } else {
    SSL_set_alpn_protos(ssl, kHttp1, sizeof(kHttp1));
  }

  Pump();
}

std::string TlsLayer::negotiatedProtocol() const {
  const unsigned char* name = nullptr;
  unsigned int length = 0;
  if (state_ && state_->ssl) SSL_get0_alpn_selected(state_->ssl, &name, &length);
  return name ? std::string(reinterpret_cast<const char*>(name), length) : std::string();
}

void TlsLayer::OnData(std::span<const uint8_t> data) {
  if (!state_->ssl || !failure_.empty() || closing_) return;
  state_->input = data;
  Pump();
  state_->input = {};
}

void TlsLayer::Flush() {
  if (state_->outgoing.empty() || !lower_) return;
  lower_->Send(std::move(state_->outgoing));
  state_->outgoing.clear();
}

void TlsLayer::Fail(std::string message) {
  if (!failure_.empty()) return;
  failure_ = std::move(message);
  closing_ = true;
  Flush();  // the alert OpenSSL queued
  lower_->Close();
}

// Runs the handshake and then reads whatever is decryptable, until more ciphertext is needed.
void TlsLayer::Pump() {
  SSL* ssl = state_->ssl;
  while (failure_.empty() && !closing_) {
    ERR_clear_error();  // the queue is per thread, and a stale entry would name the wrong failure
    if (!handshaken_) {
      const int result = SSL_do_handshake(ssl);
      if (result == 1) {
        handshaken_ = true;
        Flush();
        upper_.OnConnected();
        continue;
      }
      const int error = SSL_get_error(ssl, result);
      if (error == SSL_ERROR_WANT_READ || error == SSL_ERROR_WANT_WRITE) {
        Flush();
        return;
      }
      Fail(DescribeFailure(ssl));
      return;
    }

    const int count = SSL_read(ssl, state_->plaintext, sizeof(state_->plaintext));
    if (count > 0) {
      upper_.OnData(std::span<const uint8_t>(state_->plaintext, static_cast<size_t>(count)));
      continue;
    }
    const int error = SSL_get_error(ssl, count);
    if (error == SSL_ERROR_WANT_READ) {
      Flush();
      return;
    }
    if (error == SSL_ERROR_ZERO_RETURN) {
      peerClosedCleanly_ = true;
      Close();
      return;
    }
    Fail(DescribeFailure(ssl));
    return;
  }
}

void TlsLayer::Send(std::string data) {
  if (!handshaken_ || closing_ || !failure_.empty() || data.empty()) return;
  if (SSL_write(state_->ssl, data.data(), static_cast<int>(data.size())) <= 0) {
    Fail(DescribeFailure(state_->ssl));
    return;
  }
  Flush();
}

void TlsLayer::Close() {
  if (closing_) return;
  closing_ = true;
  if (handshaken_ && failure_.empty()) {
    SSL_shutdown(state_->ssl);  // queues our close_notify
    Flush();
  }
  lower_->Close();
}

void TlsLayer::OnClosed(int error) {
  int reported = error;
  if (failure_.empty() && error == 0 && !closing_) {
    // The peer closed the TCP connection first. Without a close_notify the data may have been cut
    // short, which TLS exists to make detectable.
    if (!handshaken_) {
      failure_ = "connection closed during the TLS handshake";
    } else if (!peerClosedCleanly_) {
      failure_ = "connection closed without a TLS close_notify";
    }
  }
  if (!failure_.empty() && reported == 0) reported = kProtocolError;
  upper_.OnClosed(reported);
}

}  // namespace solar::net
