/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

#pragma once

#include <memory>
#include <string>

#include "solar/net/Loop.h"

struct ssl_ctx_st;

namespace solar::net {

struct TlsOptions {
  // PEM certificates to trust in addition to the system's roots, for a private CA.
  std::string extraRootsPem;
  // Whether the system's roots are trusted: reading them is most of the time of making a context (the bundle of certificates is parsed whole).
  bool systemRoots = true;
};

// The settings shared by the connections made with it. TLS 1.2 is the oldest version spoken and
// the server's certificate and name are always verified; there is no switch to turn that off.
class TlsContext {
 public:
  static std::shared_ptr<TlsContext> Create(const TlsOptions& options = {});
  ~TlsContext();

  TlsContext(const TlsContext&) = delete;
  TlsContext& operator=(const TlsContext&) = delete;

  ssl_ctx_st* native() const { return context_; }

 private:
  explicit TlsContext(ssl_ctx_st* context) : context_(context) {}
  ssl_ctx_st* context_;
};

// The process's shared context, which trusts the system's roots only.
std::shared_ptr<TlsContext> DefaultTlsContext();

struct TlsState;

// TLS over a connection. It is the handler of the connection below it and the transport of the
// handler above it, which sees the plaintext: OnConnected comes when the handshake has finished
// and the certificate has been checked. Ciphertext is read straight out of the buffer the
// connection delivered, not copied into one of OpenSSL's first. Its owner may destroy it once the
// handler above has returned from OnClosed, but not from inside that call.
class TlsLayer : public ConnectionHandler, public Transport {
 public:
  // `serverName` is what the certificate must name: a DNS name, or an IP address literal.
  TlsLayer(std::shared_ptr<TlsContext> context, std::string serverName, ConnectionHandler& upper);
  ~TlsLayer() override;

  // Must be called with the connection this layer was given to, before the loop runs.
  void Attach(Connection* connection) { lower_ = connection; }

  // Offers "h2" ahead of "http/1.1" in the handshake. Before OnConnected.
  void OfferHttp2() { offerHttp2_ = true; }
  // The protocol the handshake settled on, "h2" or "http/1.1"; empty when the server named none.
  // Valid once the handler above has had OnConnected.
  std::string negotiatedProtocol() const;

  void Send(std::string data) override;
  void Close() override;

  // Why the connection failed, if the failure was TLS's; empty otherwise. Valid until the
  // handler above has returned from OnClosed.
  const std::string& failure() const { return failure_; }

  void OnConnected() override;
  void OnData(std::span<const uint8_t> data) override;
  void OnClosed(int error) override;

 private:
  void Pump();
  void Flush();
  void Fail(std::string message);

  std::shared_ptr<TlsContext> context_;
  std::string serverName_;
  ConnectionHandler& upper_;
  Connection* lower_ = nullptr;
  std::unique_ptr<TlsState> state_;
  bool offerHttp2_ = false;
  bool handshaken_ = false;
  bool closing_ = false;
  bool peerClosedCleanly_ = false;
  std::string failure_;
};

}  // namespace solar::net
