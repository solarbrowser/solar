#include "TlsTestServer.h"

#include "SocketCompat.h"

#include <openssl/bio.h>
#include <openssl/err.h>
#include <openssl/pem.h>
#include <openssl/ssl.h>

#ifndef _WIN32
#include <csignal>
#endif

namespace solar::test {

int ServerNameCallback(ssl_st* ssl, int*, void* argument) {
  auto* server = static_cast<TlsTestServer*>(argument);
  const char* name = SSL_get_servername(ssl, TLSEXT_NAMETYPE_host_name);
  std::lock_guard<std::mutex> lock(server->mutex_);
  server->serverName_ = name ? name : "";
  return SSL_TLSEXT_ERR_OK;
}

int AlpnCallback(ssl_st* ssl, const unsigned char** out, unsigned char* outLength, const unsigned char* in,
                 unsigned int inLength, void* argument) {
  auto* server = static_cast<TlsTestServer*>(argument);
  const auto* protocols = reinterpret_cast<const unsigned char*>(server->protocolList_.data());
  if (SSL_select_next_proto(const_cast<unsigned char**>(out), outLength, protocols, static_cast<unsigned>(server->protocolList_.size()), in, inLength) !=
      OPENSSL_NPN_NEGOTIATED) {
    return SSL_TLSEXT_ERR_NOACK;
  }
  std::lock_guard<std::mutex> lock(server->mutex_);
  server->alpn_.assign(reinterpret_cast<const char*>(*out), *outLength);
  (void)ssl;
  return SSL_TLSEXT_ERR_OK;
}

TlsTestServer::TlsTestServer(const Identity& identity, Script script, bool sendCloseNotify, std::vector<std::string> protocols, bool start)
    : script_(std::move(script)), sendCloseNotify_(sendCloseNotify) {
#ifndef _WIN32
  // OpenSSL writes to the socket itself, with no MSG_NOSIGNAL: a client that has gone (a page that was over before what it asked for
  // came) would otherwise end the whole program with SIGPIPE in place of an error on that connection.
  static const bool ignored = [] { std::signal(SIGPIPE, SIG_IGN); return true; }();
  (void)ignored;
#endif
  for (const std::string& protocol : protocols) {
    protocolList_.push_back(static_cast<char>(protocol.size()));
    protocolList_ += protocol;
  }
  context_ = SSL_CTX_new(TLS_server_method());
  BIO* certificate = BIO_new_mem_buf(identity.certificatePem.data(), static_cast<int>(identity.certificatePem.size()));
  X509* x509 = PEM_read_bio_X509(certificate, nullptr, nullptr, nullptr);
  BIO_free(certificate);
  BIO* key = BIO_new_mem_buf(identity.keyPem.data(), static_cast<int>(identity.keyPem.size()));
  EVP_PKEY* pkey = PEM_read_bio_PrivateKey(key, nullptr, nullptr, nullptr);
  BIO_free(key);
  SSL_CTX_use_certificate(context_, x509);
  SSL_CTX_use_PrivateKey(context_, pkey);
  X509_free(x509);
  EVP_PKEY_free(pkey);
  SSL_CTX_set_tlsext_servername_callback(context_, ServerNameCallback);
  SSL_CTX_set_tlsext_servername_arg(context_, this);
  SSL_CTX_set_alpn_select_cb(context_, AlpnCallback, this);

  sock::Init();
  listener_ = static_cast<int>(::socket(AF_INET, SOCK_STREAM, 0));
  if (listener_ < 0) return;
  int one = 1;
  ::setsockopt(listener_, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&one), sizeof(one));
  sockaddr_in address{};
  address.sin_family = AF_INET;
  address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  socklen_t length = sizeof(address);
  if (::bind(listener_, reinterpret_cast<sockaddr*>(&address), length) < 0 || ::listen(listener_, 16) < 0) {
    sock::Close(listener_);
    listener_ = -1;
    return;
  }
  ::getsockname(listener_, reinterpret_cast<sockaddr*>(&address), &length);
  port_ = ntohs(address.sin_port);
  if (start) Start();
}

void TlsTestServer::Start() {
  if (started_ || listener_ < 0) return;
  started_ = true;
  acceptor_ = std::thread([this] { AcceptLoop(); });
}

TlsTestServer::~TlsTestServer() {
  stopping_ = true;
  // (Shutting the listener down wakes the acceptor where the system lets it, rather than at the end of its wait: two of them were most of the time a page of
  // the tests took to end.)
  if (listener_ >= 0 && started_) sock::ShutdownBoth(static_cast<sock::Handle>(listener_));  // (see TestServer's)
  if (acceptor_.joinable()) acceptor_.join();
  {
    std::lock_guard<std::mutex> lock(mutex_);
    for (int client : clients_) sock::ShutdownBoth(static_cast<sock::Handle>(client));
  }
  for (Worker& worker : workers_) worker.thread.join();
  if (listener_ >= 0) sock::Close(static_cast<sock::Handle>(listener_));
  SSL_CTX_free(context_);
}

void TlsTestServer::AcceptLoop() {
  while (!stopping_) {
    if (!sock::WaitReadable(static_cast<sock::Handle>(listener_), 20)) continue;
    const sock::Handle accepted = sock::Accept(static_cast<sock::Handle>(listener_));
    if (accepted == sock::kInvalid) continue;
    const int client = static_cast<int>(accepted);

    std::lock_guard<std::mutex> lock(mutex_);
    clients_.push_back(client);
    for (auto it = workers_.begin(); it != workers_.end();) {
      if (it->done->load()) {
        it->thread.join();
        it = workers_.erase(it);
      } else {
        ++it;
      }
    }
    auto done = std::make_shared<std::atomic<bool>>(false);
    workers_.push_back(Worker{std::thread([this, client, done] {
      SSL* connection = SSL_new(context_);
      SSL_set_fd(connection, client);
      if (SSL_accept(connection) == 1) {
        {
          std::lock_guard<std::mutex> state(mutex_);
          version_ = SSL_get_version(connection);
        }
        script_(connection);
        if (sendCloseNotify_) SSL_shutdown(connection);
      }
      SSL_free(connection);
      sock::Close(static_cast<sock::Handle>(client));
      done->store(true);
    }), done});
  }
}

std::string TlsTestServer::serverName() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return serverName_;
}

std::string TlsTestServer::alpn() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return alpn_;
}

std::string TlsTestServer::version() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return version_;
}

std::string TlsTestServer::ReadHead(ssl_st* connection) {
  std::string head;
  char byte;
  while (head.find("\r\n\r\n") == std::string::npos && SSL_read(connection, &byte, 1) == 1) head.push_back(byte);
  return head;
}

std::string TlsTestServer::ReadBytes(ssl_st* connection, size_t length) {
  std::string out(length, '\0');
  size_t have = 0;
  while (have < length) {
    size_t got = 0;
    if (!SSL_read_ex(connection, out.data() + have, length - have, &got)) break;
    have += got;
  }
  out.resize(have);
  return out;
}

void TlsTestServer::SendAll(ssl_st* connection, std::string_view data) {
  while (!data.empty()) {
    size_t written = 0;
    if (!SSL_write_ex(connection, data.data(), data.size(), &written)) return;
    data.remove_prefix(written);
  }
}

void TlsTestServer::WaitForClose(ssl_st* connection) {
  char byte;
  while (SSL_read(connection, &byte, 1) > 0) {
  }
}

}  // namespace solar::test
