#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace solar::test {

// A server on the loopback interface whose behaviour is a function: it is called with the socket
// of each connection that arrives, on a thread of its own, and does whatever the test needs.
class TestServer {
 public:
  using Script = std::function<void(int client)>;

  // `start`: accept connections at once. A server made with false only listens until Start(): a process that is forked from (see WptTest's
  // served mode) makes it ready, and the process forked from it is the one that serves, on a thread of its own (the threads of a process are
  // not in the one forked from it).
  explicit TestServer(Script script, bool ipv6 = false, bool start = true);
  ~TestServer();

  TestServer(const TestServer&) = delete;
  TestServer& operator=(const TestServer&) = delete;

  bool ok() const { return listener_ >= 0; }
  uint16_t port() const { return port_; }
  // For a server made with start false: it starts to accept connections.
  void Start();

  // Reads until the blank line that ends a request head.
  static std::string ReadHead(int client);
  // Reads `length` bytes, or fewer if the peer closes first: a request body after its head.
  static std::string ReadBytes(int client, size_t length);
  static void SendAll(int client, std::string_view data);
  static void SendSlowly(int client, std::string_view data, size_t piece, int delayMs);
  // Returns once the peer has closed its end.
  static void WaitForClose(int client);

 private:
  void AcceptLoop();

  Script script_;
  int listener_ = -1;
  uint16_t port_ = 0;
  std::atomic<bool> stopping_{false};
  bool started_ = false;
  std::thread acceptor_;

  std::mutex mutex_;
  // A thread for each connection; those that have ended are joined as the next one comes (a server that is asked for thousands of connections keeps none of them).
  struct Worker {
    std::thread thread;
    std::shared_ptr<std::atomic<bool>> done;
  };
  std::vector<Worker> workers_;
  std::vector<int> clients_;
};

}  // namespace solar::test
