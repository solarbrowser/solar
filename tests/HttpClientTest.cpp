#include <atomic>
#include <cstdio>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "solar/net/HttpClient.h"
#include "solar/url/Parser.h"
#include "solar/url/Serializer.h"
#include "support/Compress.h"
#include "support/FakeResolver.h"
#include "support/TestLoop.h"
#include "support/TestServer.h"

namespace {

using namespace std::chrono_literals;
using solar::net::FetchHandle;
using solar::net::FetchOptions;
using solar::net::HttpClient;
using solar::net::CacheMode;
using solar::net::HttpCache;
using solar::net::HttpCacheOptions;
using solar::net::HttpClientOptions;
using solar::net::HttpResponseHead;
using solar::net::Loop;
using solar::net::SocketAddress;
using solar::test::FakeResolver;
using solar::test::TestServer;

struct Result {
  std::optional<int> status;
  std::string finalUrl;
  std::string body;
  int heads = 0;
  bool ended = false;
  std::optional<std::string> error;
  int terminalCalls = 0;
};

class Collector : public solar::net::FetchHandler {
 public:
  void OnResponseHead(const HttpResponseHead& head, const solar::url::Url& url) override {
    result.status = head.status;
    result.finalUrl = solar::url::Serialize(url);
    ++result.heads;
  }
  void OnBody(std::span<const uint8_t> data) override { result.body.append(reinterpret_cast<const char*>(data.data()), data.size()); }
  void OnEnd() override {
    ++result.terminalCalls;
    result.ended = true;
  }
  void OnError(std::string_view message) override {
    ++result.terminalCalls;
    result.error = std::string(message);
  }
  Result result;
};

// Counts the body and keeps none of it, and checks it is the byte it should be.
class Counting : public solar::net::FetchHandler {
 public:
  void OnResponseHead(const HttpResponseHead&, const solar::url::Url&) override {}
  void OnBody(std::span<const uint8_t> data) override {
    ++calls;
    bytes += data.size();
    for (uint8_t byte : data) allZero = allZero && byte == 0;
  }
  void OnEnd() override { ++terminalCalls; ended = true; }
  void OnError(std::string_view message) override { ++terminalCalls; error = std::string(message); }
  size_t bytes = 0;
  size_t calls = 0;
  bool allZero = true;
  bool ended = false;
  int terminalCalls = 0;
  std::optional<std::string> error;
};

// A loop and a client that outlive several fetches, so a connection can be reused between them.
struct Session {
  std::unique_ptr<Loop> loop;
  std::unique_ptr<HttpClient> client;  // declared after the loop, so destroyed before it

  explicit Session(HttpClientOptions options = {}) : loop(solar::test::MakeLoop()), client(std::make_unique<HttpClient>(*loop, options)) {}

  Result Get(const std::string& url, FetchOptions options = {}) {
    Collector collector;
    client->Fetch(*solar::url::Parse(url), collector, std::move(options));
    loop->Run();
    return collector.result;
  }
};

int total = 0;
int failed = 0;

void Check(const std::string& name, bool ok, const std::string& detail = "") {
  ++total;
  if (ok) return;
  ++failed;
  std::printf("FAIL %s %s\n", name.c_str(), detail.c_str());
}

std::string Origin(const TestServer& server) { return "http://127.0.0.1:" + std::to_string(server.port()); }

std::string Path(const std::string& head) {
  const size_t start = head.find(' ');
  const size_t end = head.find(' ', start + 1);
  return head.substr(start + 1, end - start - 1);
}

std::string Response(const std::string& status, const std::string& body, const std::string& extra = "") {
  return "HTTP/1.1 " + status + "\r\n" + extra + "Content-Length: " + std::to_string(body.size()) + "\r\n\r\n" + body;
}

std::string Redirect(const std::string& status, const std::string& location, const std::string& body = "") {
  return Response(status, body, "Location: " + location + "\r\n");
}

struct Log {
  std::mutex mutex;
  std::vector<std::string> heads;
  std::atomic<int> connections{0};
  std::atomic<int> closed{0};

  void Add(const std::string& head) {
    std::lock_guard<std::mutex> lock(mutex);
    heads.push_back(head);
  }
  size_t Count() {
    std::lock_guard<std::mutex> lock(mutex);
    return heads.size();
  }
  std::string Head(size_t i) {
    std::lock_guard<std::mutex> lock(mutex);
    return i < heads.size() ? heads[i] : "";
  }
};

// Answers requests on one connection, as many as arrive, until the client closes it.
TestServer::Script Serves(Log& log, std::function<std::string(const std::string& path)> respond, bool closeAfterEach = false) {
  return [&log, respond = std::move(respond), closeAfterEach](int client) {
    ++log.connections;
    while (true) {
      std::string head = TestServer::ReadHead(client);
      if (head.empty()) break;
      log.Add(head);
      TestServer::SendAll(client, respond(Path(head)));
      if (closeAfterEach) break;
    }
    ++log.closed;
  };
}

// Like Serves, but the function gets the whole request head, to answer a check of a stale response.
TestServer::Script ServesHeads(Log& log, std::function<std::string(const std::string& head)> respond) {
  return [&log, respond = std::move(respond)](int client) {
    ++log.connections;
    while (true) {
      std::string head = TestServer::ReadHead(client);
      if (head.empty()) break;
      log.Add(head);
      TestServer::SendAll(client, respond(head));
    }
    ++log.closed;
  };
}

// Like ServesHeads, with the request's body read as well and given to the function.
TestServer::Script ServesRequests(Log& log, std::function<std::string(const std::string& head, const std::string& body)> respond) {
  return [&log, respond = std::move(respond)](int client) {
    ++log.connections;
    while (true) {
      std::string head = TestServer::ReadHead(client);
      if (head.empty()) break;
      log.Add(head);
      size_t length = 0;
      if (const size_t at = head.find("Content-Length: "); at != std::string::npos) length = std::stoul(head.substr(at + 16));
      const std::string body = TestServer::ReadBytes(client, length);
      TestServer::SendAll(client, respond(head, body));
    }
    ++log.closed;
  };
}

bool Has(const std::string& head, const std::string& text) { return head.find(text) != std::string::npos; }

// Runs the loop until `done()` holds, looking every few milliseconds, or `limit` has passed. A
// fixed wait is too short on a busy machine and too long on an idle one; this is neither.
void RunUntil(Loop& loop, const std::function<bool()>& done, std::chrono::milliseconds limit = 3000ms) {
  const auto deadline = std::chrono::steady_clock::now() + limit;
  std::function<void()> look = [&] {
    if (done() || std::chrono::steady_clock::now() > deadline) return;
    loop.PostDelayed(5ms, look);
  };
  loop.PostDelayed(5ms, look);
  loop.Run();
}

std::string Sample() {
  std::string s;
  for (int i = 0; i < 4000; ++i) s += "sample line " + std::to_string(i * 7919 % 1000) + "\n";
  return s;
}

}  // namespace

// A handler that is told of a redirect and answers it later, as a handler in another thread would.
class Deferring : public solar::net::FetchHandler {
 public:
  bool DefersRedirects() const override { return true; }
  void OnReceiveRedirect(const HttpResponseHead&, const solar::url::Url& next, const std::vector<std::pair<std::string, std::string>>& headers) override {
    ++redirects;
    lastNext = solar::url::Serialize(next);
    lastHeaders = headers;
    if (onRedirect) onRedirect();
  }
  bool OnRedirect(const HttpResponseHead&, const solar::url::Url&, std::vector<std::pair<std::string, std::string>>&) override {
    ++syncCalls;  // (not asked of a handler that defers)
    return true;
  }
  void OnResponseHead(const HttpResponseHead& head, const solar::url::Url& url) override {
    status = head.status;
    finalUrl = solar::url::Serialize(url);
  }
  void OnBody(std::span<const uint8_t> data) override { body.append(reinterpret_cast<const char*>(data.data()), data.size()); }
  void OnEnd() override { ended = true; }
  void OnError(std::string_view message) override { error = std::string(message); }
  int redirects = 0, syncCalls = 0, status = 0;
  std::string lastNext, finalUrl, body;
  std::vector<std::pair<std::string, std::string>> lastHeaders;
  bool ended = false;
  std::optional<std::string> error;
  std::function<void()> onRedirect;
};

// A handler that is asked, when the response stalls, and answers later.
class DeferringRestart : public solar::net::FetchHandler {
 public:
  bool DefersRestarts() const override { return true; }
  void OnRestartRequested() override {
    ++requests;
    if (onRequest) onRequest();
  }
  bool OnRestart() override {
    ++syncCalls;
    return false;
  }
  void OnResponseHead(const HttpResponseHead& head, const solar::url::Url&) override { status = head.status; }
  void OnBody(std::span<const uint8_t> data) override { body.append(reinterpret_cast<const char*>(data.data()), data.size()); }
  void OnEnd() override { ended = true; }
  void OnError(std::string_view message) override { error = std::string(message); }
  int requests = 0, syncCalls = 0, status = 0;
  std::string body;
  bool ended = false;
  std::optional<std::string> error;
  std::function<void()> onRequest;
};

int main() {
  // ---- A restart answered later ----
  for (const bool allow : {true, false}) {
    std::atomic<int> connections{0};
    TestServer server([&](int client) {
      const int n = ++connections;
      const std::string head = TestServer::ReadHead(client);
      if (head.empty()) return;
      if (n == 1) {
        TestServer::WaitForClose(client);  // (the first connection never answers)
        return;
      }
      TestServer::SendAll(client, Response("200 OK", "second"));
    });
    Session s;
    DeferringRestart handler;
    solar::net::FetchHandle handle;
    FetchOptions options;
    options.stall = std::chrono::milliseconds(150);
    options.timeout = std::chrono::milliseconds(1500);
    handler.onRequest = [&] { s.loop->Post([&, allow] { s.client->AnswerRestart(handle.id(), allow); }); };
    handle = s.client->Fetch(*solar::url::Parse(Origin(server) + "/slow"), handler, options);
    s.loop->Run();
    const std::string which = allow ? "allowed" : "refused";
    Check("a stall is asked of a handler that defers, not told to it (" + which + ")", handler.requests >= 1 && handler.syncCalls == 0, std::to_string(handler.requests));
    if (allow) Check("the response is asked for again when it is allowed", handler.ended && handler.body == "second" && connections.load() == 2, handler.error.value_or(handler.body));
    else Check("the fetch goes on as it was when it is refused (and ends by its time)", !handler.ended && handler.error.has_value() && connections.load() == 1, handler.error.value_or("ended"));
  }
  // ---- A redirect answered later ----
  {
    Log log;
    TestServer server(Serves(log, [](const std::string& path) {
      if (path == "/a") return Redirect("302 Found", "/b");
      return Response("200 OK", path == "/b" ? "arrived" : "other");
    }));
    {
      Session s;
      Deferring handler;
      solar::net::FetchHandle handle;
      FetchOptions options;
      options.headers = {{"X-Keep", "1"}};
      handler.onRedirect = [&] {
        // (Answered from a task of the loop, after the call that told of it has returned.)
        s.loop->Post([&] { s.client->FollowRedirect(1, true, {{"X-Keep", "1"}, {"X-Added", "by the page"}}); });
      };
      handle = s.client->Fetch(*solar::url::Parse(Origin(server) + "/a"), handler, options);
      s.loop->Run();
      Check("a redirect is told to a handler that defers, and not asked of it", handler.redirects == 1 && handler.syncCalls == 0, std::to_string(handler.redirects));
      Check("it is told where it goes and with which headers", handler.lastNext == Origin(server) + "/b" && Has(handler.lastHeaders.empty() ? std::string() : handler.lastHeaders[0].first + ": " + handler.lastHeaders[0].second, "X-Keep: 1"));
      Check("the fetch goes on when it is answered", handler.ended && handler.body == "arrived" && handler.finalUrl == Origin(server) + "/b", handler.error.value_or(handler.finalUrl));
      Check("the headers it gave are the next hop's", Has(log.Head(1), "X-Added: by the page") && Has(log.Head(1), "X-Keep: 1"), log.Head(1));
    }
    {
      Session s;
      Deferring handler;
      handler.onRedirect = [&] { s.loop->Post([&] { s.client->FollowRedirect(1, false); }); };
      s.client->Fetch(*solar::url::Parse(Origin(server) + "/a"), handler);
      s.loop->Run();
      Check("a redirect that is refused ends the fetch", !handler.ended && handler.error == std::optional<std::string>("the redirect was refused"), handler.error.value_or("followed"));
    }
    {
      Session s;
      Deferring handler;
      solar::net::FetchHandle handle;
      handler.onRedirect = [&] { s.loop->Post([&] { handle.Cancel(); }); };
      handle = s.client->Fetch(*solar::url::Parse(Origin(server) + "/a"), handler);
      s.loop->Run();
      Check("a fetch that is waiting for the answer can be cancelled", !handler.ended && handler.error == std::optional<std::string>("aborted"), handler.error.value_or(""));
    }
  }
  // ---- Redirects ----
  {
    Log log;
    TestServer server(Serves(log, [](const std::string& path) {
      if (path == "/a") return Redirect("301 Moved Permanently", "/b", "THE REDIRECT BODY");
      if (path == "/b") return Redirect("302 Found", "/c");
      return Response("200 OK", "done");
    }));
    Session s;
    Result r = s.Get(Origin(server) + "/a");
    Check("redirect chain is followed", r.ended && r.body == "done" && r.status == 200 && r.finalUrl == Origin(server) + "/c", r.error.value_or(r.finalUrl));
    Check("only the final response is shown", r.heads == 1 && r.terminalCalls == 1);
    Check("a redirect's body is not shown", r.body.find("REDIRECT") == std::string::npos);
    Check("one connection serves every hop", log.connections == 1 && log.Count() == 3, std::to_string(log.connections));
  }
  for (const char* status : {"303 See Other", "307 Temporary Redirect", "308 Permanent Redirect"}) {
    Log log;
    TestServer server(Serves(log, [&](const std::string& path) {
      return path == "/ok" ? Response("200 OK", "ok") : Redirect(status, "/ok");
    }));
    Session s;
    Result r = s.Get(Origin(server) + "/start");
    Check(std::string("follows ") + status, r.ended && r.body == "ok" && r.status == 200, r.error.value_or(""));
  }
  {
    Log log;
    TestServer* self = nullptr;
    TestServer server(Serves(log, [&](const std::string& path) {
      const std::string origin = Origin(*self);
      if (path == "/dir/start") return Redirect("302", "../up");
      if (path == "/up") return Redirect("302", "//127.0.0.1:" + std::to_string(self->port()) + "/schemeless");
      if (path == "/schemeless") return Redirect("302", origin + "/absolute");
      if (path == "/absolute") return Redirect("302", "?q=1");
      return Response("200 OK", path);
    }));
    self = &server;
    Session s;
    Result r = s.Get(Origin(server) + "/dir/start");
    Check("relative, scheme-relative, absolute and query-only targets", r.ended && r.body == "/absolute?q=1", r.error.value_or(r.body));
  }
  {
    Log log;
    TestServer server(Serves(log, [](const std::string& path) {
      if (path == "/a") return Redirect("302", "/b");
      if (path == "/b") return Redirect("302", "/c#new");
      return Response("200 OK", "x");
    }));
    Session s;
    Result carried = s.Get(Origin(server) + "/a#frag");
    Check("a redirect with a fragment replaces it", carried.finalUrl == Origin(server) + "/c#new", carried.finalUrl);
    Result kept = s.Get(Origin(server) + "/b#orig");
    Check("a redirect without one keeps the original", kept.finalUrl == Origin(server) + "/c#new", kept.finalUrl);
    Check("the fragment is never sent", !Has(log.Head(0), "#") && !Has(log.Head(0), "frag"), log.Head(0));
    Log plain;
    TestServer plainServer(Serves(plain, [](const std::string& path) { return path == "/a" ? Redirect("302", "/b") : Response("200 OK", "x"); }));
    Result inherited = s.Get(Origin(plainServer) + "/a#keep");
    Check("the original fragment survives a redirect that has none", inherited.finalUrl == Origin(plainServer) + "/b#keep", inherited.finalUrl);
  }
  {
    Log log;
    TestServer server(Serves(log, [](const std::string&) { return Redirect("302", "/loop"); }));
    Session s;
    FetchOptions options;
    options.maxRedirects = 3;
    Result r = s.Get(Origin(server) + "/loop", options);
    Check("a redirect loop is cut off", r.error == std::optional<std::string>("too many redirects") && !r.ended, r.error.value_or(""));
    Check("the limit is the number of redirects followed", log.Count() == 4, std::to_string(log.Count()));
  }
  for (const char* target : {"javascript:alert(1)", "ftp://127.0.0.1/x", "http://", "file:///etc/passwd", "data:text/plain,x"}) {
    Log log;
    TestServer server(Serves(log, [&](const std::string&) { return Redirect("302", target); }));
    Session s;
    Result r = s.Get(Origin(server) + "/");
    Check(std::string("redirect to ") + target + " is refused", r.error.has_value() && !r.ended, r.error.value_or("followed"));
  }
  {
    Log log;
    TestServer server(Serves(log, [](const std::string& path) {
      if (path == "/none") return Response("301 Moved Permanently", "none");
      return Response("300 Multiple Choices", "choices", "Location: /elsewhere\r\n");
    }));
    Session s;
    Result noLocation = s.Get(Origin(server) + "/none");
    Check("a redirect status without Location is a response", noLocation.ended && noLocation.status == 301 && noLocation.body == "none");
    Result multiple = s.Get(Origin(server) + "/many");
    Check("300 is not followed", multiple.ended && multiple.status == 300 && multiple.body == "choices");
  }
  {
    // Authorization must not follow a redirect to another origin.
    Log destination;
    TestServer other(Serves(destination, [](const std::string&) { return Response("200 OK", "arrived"); }));
    Log origin;
    TestServer server(Serves(origin, [&](const std::string& path) {
      if (path == "/away") return Redirect("302", Origin(other) + "/target");
      if (path == "/here") return Redirect("302", "/target");
      return Response("200 OK", "local");
    }));
    Session s;
    FetchOptions options;
    options.headers = {{"Authorization", "Bearer secret"}, {"X-Custom", "kept"}};
    Result away = s.Get(Origin(server) + "/away", options);
    Check("the redirect to another origin is followed", away.ended && away.body == "arrived", away.error.value_or(""));
    Check("Authorization is dropped there", !Has(destination.Head(0), "Authorization") && !Has(destination.Head(0), "secret"), destination.Head(0));
    Check("other headers are kept there", Has(destination.Head(0), "X-Custom: kept"), destination.Head(0));
    Check("Authorization was sent to the first origin", Has(origin.Head(0), "Authorization: Bearer secret"), origin.Head(0));

    Result here = s.Get(Origin(server) + "/here", options);
    Check("the same origin keeps Authorization", here.ended && Has(origin.Head(origin.Count() - 1), "Authorization: Bearer secret"), origin.Head(origin.Count() - 1));
  }

  // ---- Headers ----
  {
    Log log;
    TestServer server(Serves(log, [](const std::string&) { return Response("200 OK", "x"); }));
    Session s;
    FetchOptions options;
    options.headers = {{"User-Agent", "Custom/1"}, {"Accept", "text/html"}, {"X-Two", "2"}};
    Result r = s.Get(Origin(server) + "/", options);
    const std::string head = log.Head(0);
    Check("custom headers are sent", r.ended && Has(head, "X-Two: 2\r\n") && Has(head, "User-Agent: Custom/1\r\n") && Has(head, "Accept: text/html\r\n"), head);
    Check("a given header replaces the default", !Has(head, "Solar/1.0") && !Has(head, "Accept: */*"), head);

    const std::vector<std::pair<std::string, std::string>> refused = {
        {"X", "a\r\nInjected: yes"}, {"X", "a\nb"}, {"X", std::string("a\0b", 3)}, {"Bad Name", "v"}, {"", "v"}, {"X:Y", "v"},
        {"Host", "evil.example"}, {"Connection", "upgrade"}, {"Content-Length", "5"}, {"Transfer-Encoding", "chunked"}, {"Accept-Encoding", "gzip"}};
    const size_t before = log.Count();
    for (const auto& [name, value] : refused) {
      FetchOptions bad;
      bad.headers = {{name, value}};
      Result refusedResult = s.Get(Origin(server) + "/", bad);
      Check("refuses the header '" + name + "'", refusedResult.error.has_value() && !refusedResult.ended, refusedResult.error.value_or("sent"));
    }
    Check("a refused header sends nothing", log.Count() == before, std::to_string(log.Count() - before));
  }

  // ---- User-Agent ----
  {
    const std::string fallback = solar::net::DefaultUserAgent();
    Check("the default is shaped as Chrome's, with Solar's name at its end", fallback.starts_with("Mozilla/5.0 (") && fallback.find(") AppleWebKit/537.36 (KHTML, like Gecko) Chrome/") != std::string::npos &&
              fallback.ends_with(" Safari/537.36 Solar/1.0") && fallback.find_first_of("\r\n") == std::string::npos, fallback);
    const bool knownSystem = fallback.find("Linux") != std::string::npos || fallback.find("Windows") != std::string::npos ||
                             fallback.find("Macintosh") != std::string::npos;
    Check("with the system in the parentheses", knownSystem, fallback);

    Log log;
    TestServer server(Serves(log, [](const std::string&) { return Response("200 OK", "x"); }));
    Session defaults;
    defaults.Get(Origin(server) + "/");
    Check("a request carries the default", Has(log.Head(0), "User-Agent: " + fallback + "\r\n"), log.Head(0));

    HttpClientOptions configured;
    configured.userAgent = "Custom/9.9 (from settings)";
    Session custom(configured);
    custom.Get(Origin(server) + "/");
    Check("the client's setting replaces it", Has(log.Head(1), "User-Agent: Custom/9.9 (from settings)\r\n") && !Has(log.Head(1), "Solar/1.0"), log.Head(1));

    FetchOptions own;
    own.headers = {{"User-Agent", "PerFetch/1"}};
    custom.Get(Origin(server) + "/", own);
    Check("a fetch's own header wins over the setting", Has(log.Head(2), "User-Agent: PerFetch/1\r\n") && !Has(log.Head(2), "Custom/9.9"), log.Head(2));

    HttpClientOptions injected;
    injected.userAgent = "Bad\r\nInjected: yes";
    Session refused(injected);
    const size_t before = log.Count();
    Result bad = refused.Get(Origin(server) + "/");
    Check("a User-Agent that would break the request is refused", bad.error == std::optional<std::string>("invalid User-Agent") && log.Count() == before,
          bad.error.value_or("sent"));
  }

  // ---- Connections ----
  {
    Log log;
    TestServer server(Serves(log, [](const std::string& path) { return Response("200 OK", path); }));
    Session s;
    Result first = s.Get(Origin(server) + "/one");
    Result second = s.Get(Origin(server) + "/two");
    Check("keep-alive: both succeed", first.body == "/one" && second.body == "/two");
    Check("keep-alive: one connection", log.connections == 1, std::to_string(log.connections));
  }
  {
    Log log;
    TestServer server(Serves(log, [](const std::string&) { return Response("200 OK", "x", "Connection: close\r\n"); }, true));
    Session s;
    s.Get(Origin(server) + "/");
    Result second = s.Get(Origin(server) + "/");
    Check("Connection: close is not reused", second.ended && log.connections == 2, std::to_string(log.connections));
  }
  {
    Log log;
    TestServer server([&](int client) {
      ++log.connections;
      TestServer::ReadHead(client);
      TestServer::SendAll(client, "HTTP/1.0 200 OK\r\nContent-Length: 2\r\n\r\nhi");
    });
    Session s;
    s.Get(Origin(server) + "/");
    Result second = s.Get(Origin(server) + "/");
    Check("HTTP/1.0 is not reused", second.ended && log.connections == 2, std::to_string(log.connections));
  }
  {
    Log log;
    TestServer server([&](int client) {
      ++log.connections;
      TestServer::ReadHead(client);
      TestServer::SendAll(client, "HTTP/1.1 200 OK\r\nConnection: close\r\n\r\nuntil close");
    });
    Session s;
    Result first = s.Get(Origin(server) + "/");
    s.Get(Origin(server) + "/");
    Check("a body that runs until close is not reused", first.body == "until close" && log.connections == 2, std::to_string(log.connections));
  }
  {
    // The server closes each connection after answering without saying so, so the client's idle
    // connection is dead by the time it is used again.
    Log log;
    TestServer server(Serves(log, [](const std::string& path) { return Response("200 OK", path); }, true));
    Session s;
    Result first = s.Get(Origin(server) + "/one");
    Result second = s.Get(Origin(server) + "/two");
    Check("a connection the server closed is replaced", first.body == "/one" && second.body == "/two" && second.ended, second.error.value_or(""));
    Check("replaced with a fresh one", log.connections == 2, std::to_string(log.connections));
  }
  {
    Log a, b;
    TestServer serverA(Serves(a, [](const std::string&) { return Response("200 OK", "a"); }));
    TestServer serverB(Serves(b, [](const std::string&) { return Response("200 OK", "b"); }));
    Session s;
    s.Get(Origin(serverA) + "/");
    s.Get(Origin(serverB) + "/");
    Result again = s.Get(Origin(serverA) + "/");
    Check("connections are kept per origin", again.body == "a" && a.connections == 1 && b.connections == 1, std::to_string(a.connections) + "/" + std::to_string(b.connections));
  }
  {
    Log log;
    TestServer server(Serves(log, [](const std::string&) { return Response("200 OK", "x"); }));
    HttpClientOptions options;
    options.idleTimeout = 100ms;
    Session s(options);
    s.Get(Origin(server) + "/");
    RunUntil(*s.loop, [&] { return log.closed == 1; });
    Check("an idle connection is closed after its timeout", log.closed == 1, std::to_string(log.closed));
    Result again = s.Get(Origin(server) + "/");
    Check("and the next request opens another", again.ended && log.connections == 2, std::to_string(log.connections));
  }
  {
    Log log;
    TestServer server(Serves(log, [](const std::string&) { return Response("200 OK", "x"); }));
    Session s;
    s.Get(Origin(server) + "/");
    s.client->CloseIdleConnections();
    RunUntil(*s.loop, [&] { return log.closed == 1; });
    Check("CloseIdleConnections closes them", log.closed == 1, std::to_string(log.closed));
  }
  {
    // A server that sends something nobody asked for on an idle connection.
    Log log;
    std::atomic<int> evilSent{0};
    TestServer server([&](int client) {
      const int index = log.connections++;
      TestServer::ReadHead(client);
      TestServer::SendAll(client, Response("200 OK", "x"));
      if (index == 0) {
        std::this_thread::sleep_for(50ms);
        TestServer::SendAll(client, "HTTP/1.1 200 OK\r\nContent-Length: 4\r\n\r\nevil");
        ++evilSent;
        TestServer::WaitForClose(client);
        ++log.closed;
      }
    });
    Session s;
    Result first = s.Get(Origin(server) + "/");
    RunUntil(*s.loop, [&] { return log.closed == 1; });
    // What the test saw, so that a failure on a machine nobody can reach says why.
    const std::string seen = "first fetch: " + (first.ended ? std::string("ok") : first.error.value_or("not ended")) +
                             ", unsolicited data sent: " + std::to_string(evilSent.load()) + ", server saw the close: " + std::to_string(log.closed.load());
    Check("unsolicited data closes an idle connection", log.closed == 1, seen);
    Result next = s.Get(Origin(server) + "/");
    Check("and it is not used for the next request", next.ended && log.connections == 2,
          seen + ", next fetch: " + (next.ended ? std::string("ok") : next.error.value_or("not ended")) + ", connections: " + std::to_string(log.connections.load()));
  }

  {
    // A second response smuggled in behind the first leaves the connection out of step with the
    // server, so it must not be used again.
    Log log;
    TestServer server([&](int client) {
      const int index = log.connections++;
      TestServer::ReadHead(client);
      if (index == 0) {
        TestServer::SendAll(client, "HTTP/1.1 200 OK\r\nContent-Length: 2\r\n\r\nokHTTP/1.1 200 OK\r\nContent-Length: 4\r\n\r\nevil");
        TestServer::WaitForClose(client);
        return;
      }
      TestServer::SendAll(client, Response("200 OK", "real"));
    });
    Session s;
    Result first = s.Get(Origin(server) + "/");
    FetchOptions options;
    options.timeout = 1000ms;
    Result second = s.Get(Origin(server) + "/", options);
    Check("a smuggled response is not delivered", first.body == "ok", first.body);
    Check("and the connection is not reused", second.ended && second.body == "real" && log.connections == 2, second.error.value_or(second.body));
  }

  // ---- Content-Encoding ----
  {
    std::string original;
    for (int i = 0; i < 3000; ++i) original += "line " + std::to_string(i) + " of a body that compresses well\n";
    struct Case {
      const char* coding;
      std::string (*encode)(std::string_view);
    };
    for (const Case& c : {Case{"gzip", solar::test::Gzip}, Case{"deflate", solar::test::ZlibDeflate}, Case{"br", solar::test::Brotli},
                          Case{"zstd", solar::test::Zstd}}) {
      Log log;
      const std::string packed = c.encode(original);
      TestServer server(Serves(log, [&](const std::string&) {
        return Response("200 OK", packed, std::string("Content-Encoding: ") + c.coding + "\r\n");
      }));
      Session s;
      Collector collector;
      s.client->Fetch(*solar::url::Parse(Origin(server) + "/"), collector);
      s.loop->Run();
      Check(std::string("decodes ") + c.coding, collector.result.ended && collector.result.body == original, collector.result.error.value_or("wrong body"));
      Check(std::string("Accept-Encoding offers ") + c.coding, Has(log.Head(0), "Accept-Encoding: gzip, deflate, br, zstd\r\n"), log.Head(0));
    }
  }
  {
    // Content-Length is the compressed length, and the head says so; the body is the decoded one.
    const std::string original(10000, 'x');
    const std::string packed = solar::test::Gzip(original);
    Log log;
    TestServer server(Serves(log, [&](const std::string&) { return Response("200 OK", packed, "Content-Encoding: gzip\r\n"); }));
    Session s;
    Collector collector;
    std::optional<HttpResponseHead> seen;
    struct Head : Collector {
      std::optional<HttpResponseHead>* out;
      void OnResponseHead(const HttpResponseHead& h, const solar::url::Url& u) override {
        *out = h;
        Collector::OnResponseHead(h, u);
      }
    } withHead;
    withHead.out = &seen;
    s.client->Fetch(*solar::url::Parse(Origin(server) + "/"), withHead);
    s.loop->Run();
    Check("the head keeps Content-Encoding and Content-Length", seen && seen->Header("content-encoding") == "gzip" &&
              seen->Header("content-length") == std::to_string(packed.size()));
    Check("and the body is decoded", withHead.result.body == original && original.size() != packed.size());
  }
  {
    const std::string original = std::string(50000, 'q') + "tail";
    const std::string packed = solar::test::Brotli(solar::test::Gzip(original));
    Log log;
    TestServer server(Serves(log, [&](const std::string&) { return Response("200 OK", packed, "Content-Encoding: gzip, br\r\n"); }));
    Session s;
    Result r = s.Get(Origin(server) + "/");
    Check("two codings are undone in reverse", r.ended && r.body == original, r.error.value_or("wrong body"));
  }
  {
    // Chunked on the outside, gzip inside: the chunk edges are nowhere near the gzip's.
    const std::string original(200000, 'z');
    const std::string packed = solar::test::Gzip(original);
    TestServer server([&](int client) {
      TestServer::ReadHead(client);
      std::string out = "HTTP/1.1 200 OK\r\nContent-Encoding: gzip\r\nTransfer-Encoding: chunked\r\n\r\n";
      for (size_t at = 0; at < packed.size(); at += 13) {
        const std::string piece = packed.substr(at, 13);
        char size[16];
        std::snprintf(size, sizeof(size), "%zx", piece.size());
        out += std::string(size) + "\r\n" + piece + "\r\n";
      }
      out += "0\r\n\r\n";
      TestServer::SendAll(client, out);
    });
    Session s;
    Result r = s.Get(Origin(server) + "/");
    Check("gzip inside chunked", r.ended && r.body == original, r.error.value_or("wrong body"));
  }
  {
    const std::string original = "slow and compressed";
    const std::string packed = solar::test::Gzip(original);
    TestServer server([&](int client) {
      TestServer::ReadHead(client);
      TestServer::SendSlowly(client, Response("200 OK", packed, "Content-Encoding: gzip\r\n"), 1, 1);
    });
    Session s;
    Result r = s.Get(Origin(server) + "/");
    Check("a compressed response sent a byte at a time", r.ended && r.body == original, r.error.value_or(""));
  }
  {
    // 128 MiB that never exists in one piece: it passes through in the decoder's chunks.
    const std::string packed = solar::test::Gzip(std::string(128u << 20, '\0'));
    Log log;
    TestServer server(Serves(log, [&](const std::string&) { return Response("200 OK", packed, "Content-Encoding: gzip\r\n"); }));
    Session s;
    Counting counting;
    s.client->Fetch(*solar::url::Parse(Origin(server) + "/"), counting);
    s.loop->Run();
    Check("a large body streams through", counting.ended && counting.bytes == (128u << 20) && counting.allZero, counting.error.value_or(std::to_string(counting.bytes)));
    Check("in many pieces", counting.calls > 1000, std::to_string(counting.calls));
  }
  {
    // A decompression bomb: kilobytes in, gigabytes out, stopped at the limit.
    const std::string packed = solar::test::Gzip(std::string(256u << 20, '\0'));
    Log log;
    TestServer server(Serves(log, [&](const std::string&) { return Response("200 OK", packed, "Content-Encoding: gzip\r\n"); }));
    Session s;
    Counting counting;
    FetchOptions options;
    options.maxDecodedBodyBytes = 1 << 20;
    s.client->Fetch(*solar::url::Parse(Origin(server) + "/"), counting, options);
    s.loop->Run();
    Check("a bomb is stopped at the limit", counting.error && counting.error->find("size limit") != std::string::npos && !counting.ended, counting.error.value_or("not stopped"));
    Check("having delivered no more than the limit", counting.bytes <= (1u << 20), std::to_string(counting.bytes));
    Check("with one terminal call", counting.terminalCalls == 1);

    // The connection that carried a bomb is not trusted again.
    Result next = s.Get(Origin(server) + "/");
    Check("and its connection is not reused", log.connections == 2, std::to_string(log.connections));
  }
  {
    // The server says what it likes about the length; the compressed stream still has to be whole.
    const std::string packed = solar::test::Gzip(std::string(100000, 'k'));
    const std::string cut = packed.substr(0, packed.size() - 6);
    Log log;
    TestServer server(Serves(log, [&](const std::string&) { return Response("200 OK", cut, "Content-Encoding: gzip\r\n"); }));
    Session s;
    Result r = s.Get(Origin(server) + "/");
    Check("a truncated compressed body is an error", r.error && r.error->find("truncated") != std::string::npos && !r.ended, r.error.value_or("accepted"));
  }
  {
    std::string corrupt = solar::test::Gzip(Sample());
    for (size_t i = corrupt.size() / 2; i < corrupt.size() / 2 + 6; ++i) corrupt[i] = static_cast<char>(corrupt[i] ^ 0xFF);
    Log log;
    TestServer server(Serves(log, [&](const std::string&) { return Response("200 OK", corrupt, "Content-Encoding: gzip\r\n"); }));
    Session s;
    Result r = s.Get(Origin(server) + "/");
    Check("corrupt compressed data is an error", r.error.has_value() && !r.ended && r.terminalCalls == 1, r.error.value_or("accepted"));
  }
  {
    Log log;
    TestServer server(Serves(log, [](const std::string&) { return Response("200 OK", "raw bytes", "Content-Encoding: snappy\r\n"); }));
    Session s;
    Result r = s.Get(Origin(server) + "/");
    Check("a coding that is not understood leaves the body alone", r.ended && r.body == "raw bytes", r.error.value_or(""));
  }
  {
    Log log;
    TestServer server(Serves(log, [](const std::string&) { return Response("200 OK", "", "Content-Encoding: gzip\r\n"); }));
    Session s;
    Result r = s.Get(Origin(server) + "/");
    Check("an empty body with a Content-Encoding is fine", r.ended && r.body.empty(), r.error.value_or(""));
  }
  {
    // A redirect's own body is never decoded, so a bad one does not matter.
    Log log;
    TestServer server(Serves(log, [](const std::string& path) {
      if (path == "/a") return Response("302 Found", "this is not gzip", "Location: /b\r\nContent-Encoding: gzip\r\n");
      return Response("200 OK", "arrived");
    }));
    Session s;
    Result r = s.Get(Origin(server) + "/a");
    Check("a redirect with a Content-Encoding body is followed", r.ended && r.body == "arrived", r.error.value_or(""));
  }
  {
    Log log;
    const std::string packed = solar::test::Zstd(std::string(5000, 'r'));
    TestServer server(Serves(log, [&](const std::string&) { return Response("200 OK", packed, "Content-Encoding: zstd\r\n"); }));
    Session s;
    s.Get(Origin(server) + "/");
    Result again = s.Get(Origin(server) + "/");
    Check("a decoded response leaves its connection reusable", again.ended && log.connections == 1, std::to_string(log.connections));
  }

  // ---- Cancellation ----
  {
    Log log;
    TestServer server([&](int client) {
      ++log.connections;
      TestServer::ReadHead(client);
      TestServer::WaitForClose(client);  // never answers
      ++log.closed;
    });
    Session s;
    Collector collector;
    FetchHandle handle = s.client->Fetch(*solar::url::Parse(Origin(server) + "/"), collector);
    s.loop->PostDelayed(60ms, [&] { handle.Cancel(); });
    s.loop->Run();
    Check("cancel ends the fetch with 'aborted'", collector.result.error == std::optional<std::string>("aborted") && collector.result.terminalCalls == 1,
          collector.result.error.value_or("no error"));
    RunUntil(*s.loop, [&] { return log.closed == 1; });
    Check("cancel closes the connection", log.closed == 1, std::to_string(log.closed));
    handle.Cancel();
    Check("cancelling again does nothing", collector.result.terminalCalls == 1);
  }
  {
    Log log;
    TestServer server(Serves(log, [](const std::string&) { return Response("200 OK", "x"); }));
    Session s;
    Collector collector;
    FetchHandle handle = s.client->Fetch(*solar::url::Parse(Origin(server) + "/"), collector);
    handle.Cancel();  // before anything has started
    s.loop->Run();
    Check("cancel before the fetch starts", collector.result.error == std::optional<std::string>("aborted") && log.connections == 0,
          std::to_string(log.connections));
  }
  {
    Log log;
    TestServer server(Serves(log, [](const std::string&) { return Response("200 OK", "x"); }));
    Session s;
    Collector collector;
    FetchHandle handle = s.client->Fetch(*solar::url::Parse(Origin(server) + "/"), collector);
    s.loop->Run();
    handle.Cancel();
    Check("cancelling a finished fetch changes nothing", collector.result.ended && collector.result.terminalCalls == 1);
  }

  // ---- Many at once ----
  {
    Log log;
    TestServer server(Serves(log, [](const std::string& path) { return Response("200 OK", "echo " + path); }));
    Session s;
    std::vector<Collector> collectors(30);
    for (size_t i = 0; i < collectors.size(); ++i) {
      s.client->Fetch(*solar::url::Parse(Origin(server) + "/item" + std::to_string(i)), collectors[i]);
    }
    s.loop->Run();
    bool all = true;
    for (size_t i = 0; i < collectors.size(); ++i) {
      all = all && collectors[i].result.ended && collectors[i].result.body == "echo /item" + std::to_string(i);
    }
    Check("30 fetches at once each get their own response", all);
    // (At most six connections to one origin at a time, as in the other browsers: the rest wait for one of them.)
    Check("they share six connections", log.connections == 6, std::to_string(log.connections));
    Result reuse = s.Get(Origin(server) + "/after");
    Check("one of them is reused afterwards", reuse.ended && log.connections == 6, std::to_string(log.connections));
  }


  // ---- Names, and which address to try ----
  {
    using Family = SocketAddress::Family;
    const auto v4 = [](uint8_t last) {
      SocketAddress a;
      a.family = Family::IPv4;
      a.bytes = {127, 0, 0, last};
      return a;
    };
    const auto v6 = [] {
      SocketAddress a;
      a.family = Family::IPv6;
      a.bytes = {};
      a.bytes[15] = 1;
      return a;
    };
    const auto elapsed = [](std::chrono::steady_clock::time_point since) {
      return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - since).count();
    };

    {
      Log log;
      TestServer server(Serves(log, [](const std::string&) { return Response("200 OK", "named"); }));
      auto loop = solar::test::MakeLoop();
      auto fake = std::make_shared<FakeResolver>(*loop);
      fake->Set("fake.test", Family::IPv4, {{{v4(1)}, ""}, 0ms});
      HttpClientOptions options;
      options.resolver = fake;
      HttpClient client(*loop, options);
      Collector c;
      client.Fetch(*solar::url::Parse("http://fake.test:" + std::to_string(server.port()) + "/"), c);
      loop->Run();
      Check("a name is looked up and connected to", c.result.ended && c.result.body == "named", c.result.error.value_or(""));
      Check("both families were asked for", fake->lookups == 2, std::to_string(fake->lookups));
    }
    {
      Log log;
      TestServer server(Serves(log, [](const std::string&) { return Response("200 OK", "fell back"); }));
      auto loop = solar::test::MakeLoop();
      auto fake = std::make_shared<FakeResolver>(*loop);
      // Nothing listens on the IPv6 address of this port, so that attempt is refused (or has no
      // route) at once, and the IPv4 one must not wait out the attempt delay for it.
      fake->Set("fake.test", Family::IPv6, {{{v6()}, ""}, 0ms});
      fake->Set("fake.test", Family::IPv4, {{{v4(1)}, ""}, 0ms});
      HttpClientOptions options;
      options.resolver = fake;
      HttpClient client(*loop, options);
      Collector c;
      const auto start = std::chrono::steady_clock::now();
      client.Fetch(*solar::url::Parse("http://fake.test:" + std::to_string(server.port()) + "/"), c);
      loop->Run();
      Check("a refused address does not stop the next from connecting", c.result.ended && c.result.body == "fell back", c.result.error.value_or(""));
#ifdef _WIN32
      // Windows retries a refused connection for a couple of seconds before reporting it, so the
      // attempt delay is what starts IPv4 there; what matters is that it is not left waiting longer.
      Check("without waiting for the refusal", elapsed(start) < 1000, std::to_string(elapsed(start)) + " ms");
#else
      Check("without waiting for the attempt delay", elapsed(start) < 200, std::to_string(elapsed(start)) + " ms");
#endif
    }
    {
      Log log;
      TestServer server(Serves(log, [](const std::string&) { return Response("200 OK", "v6"); }), true);
      if (server.ok()) {
        auto loop = solar::test::MakeLoop();
        auto fake = std::make_shared<FakeResolver>(*loop);
        fake->Set("fake.test", Family::IPv6, {{{v6()}, ""}, 20ms});  // inside the resolution delay
        fake->Set("fake.test", Family::IPv4, {{{v4(1)}, ""}, 0ms});
        HttpClientOptions options;
        options.resolver = fake;
        HttpClient client(*loop, options);
        Collector c;
        client.Fetch(*solar::url::Parse("http://fake.test:" + std::to_string(server.port()) + "/"), c);
        loop->Run();
        Check("an IPv6 answer that comes soon enough is preferred", c.result.ended && c.result.body == "v6" && log.connections == 1,
              c.result.error.value_or(std::to_string(log.connections)));
      }
    }
    {
      Log log;
      TestServer server(Serves(log, [](const std::string&) { return Response("200 OK", "v4"); }));
      auto loop = solar::test::MakeLoop();
      auto fake = std::make_shared<FakeResolver>(*loop);
      fake->Set("fake.test", Family::IPv6, {{{v6()}, ""}, 5000ms});  // an AAAA answer that never comes in time
      fake->Set("fake.test", Family::IPv4, {{{v4(1)}, ""}, 0ms});
      HttpClientOptions options;
      options.resolver = fake;
      HttpClient client(*loop, options);
      Collector c;
      const auto start = std::chrono::steady_clock::now();
      client.Fetch(*solar::url::Parse("http://fake.test:" + std::to_string(server.port()) + "/"), c);
      loop->Run();
      Check("a slow IPv6 answer does not hold IPv4 back for long", c.result.ended && c.result.body == "v4" && elapsed(start) < 1000,
            c.result.error.value_or(std::to_string(elapsed(start)) + " ms"));
      Check("and the lookup it gave up on is cancelled", fake->cancelled == 1, std::to_string(fake->cancelled));
    }
    {
      auto loop = solar::test::MakeLoop();
      auto fake = std::make_shared<FakeResolver>(*loop);
      fake->Set("fake.test", Family::IPv6, {{{}, "no such host"}, 0ms});
      fake->Set("fake.test", Family::IPv4, {{{}, "no such host"}, 10ms});
      HttpClientOptions options;
      options.resolver = fake;
      HttpClient client(*loop, options);
      Collector c;
      client.Fetch(*solar::url::Parse("http://fake.test:9/"), c);
      loop->Run();
      Check("a name that does not resolve is an error that says why",
            !c.result.ended && c.result.error && c.result.error->find("no such host") != std::string::npos, c.result.error.value_or("no error"));
    }
    {
      auto loop = solar::test::MakeLoop();
      auto fake = std::make_shared<FakeResolver>(*loop);
      fake->Set("fake.test", Family::IPv6, {{{v6()}, ""}, 5000ms});
      fake->Set("fake.test", Family::IPv4, {{{v4(1)}, ""}, 5000ms});
      HttpClientOptions options;
      options.resolver = fake;
      HttpClient client(*loop, options);
      Collector c;
      FetchHandle handle = client.Fetch(*solar::url::Parse("http://fake.test:9/"), c);
      const auto start = std::chrono::steady_clock::now();
      loop->PostDelayed(20ms, [&] { handle.Cancel(); });
      loop->Run();
      Check("cancelling while the name is being looked up ends the fetch", c.result.error == std::string("aborted") && c.result.terminalCalls == 1,
            c.result.error.value_or("no error"));
      Check("and stops both lookups instead of waiting for them", fake->cancelled == 2 && elapsed(start) < 1000,
            std::to_string(fake->cancelled) + ", " + std::to_string(elapsed(start)) + " ms");
    }
    {
      Log log;
      TestServer server(Serves(log, [](const std::string&) { return Response("200 OK", "quick"); }));
      auto loop = solar::test::MakeLoop();
      solar::net::SystemResolverOptions resolverOptions;
      resolverOptions.lookup = [&](const std::string&, uint16_t port, Family family) {
        solar::net::ResolveResult result;
        std::this_thread::sleep_for(400ms);
        if (family == Family::IPv4) {
          SocketAddress a;
          a.family = Family::IPv4;
          a.bytes = {127, 0, 0, 1};
          a.port = port;
          result.addresses.push_back(a);
        }
        return result;
      };
      HttpClientOptions options;
      options.resolver = std::shared_ptr<solar::net::Resolver>(solar::net::MakeSystemResolver(*loop, resolverOptions));
      HttpClient client(*loop, options);
      Collector slow;
      Collector quick;
      const std::string port = std::to_string(server.port());
      client.Fetch(*solar::url::Parse("http://slow.test:" + port + "/"), slow);
      const auto start = std::chrono::steady_clock::now();
      std::optional<long long> quickAt;
      client.Fetch(*solar::url::Parse("http://127.0.0.1:" + port + "/"), quick);
      RunUntil(*loop, [&] {
        if (quick.result.ended && !quickAt) quickAt = elapsed(start);
        return slow.result.ended && quick.result.ended;
      });
      loop->Run();
      Check("a slow name does not hold up another fetch", quick.result.ended && quickAt && *quickAt < 300, std::to_string(quickAt.value_or(-1)) + " ms");
      Check("and is connected to when it is answered", slow.result.ended && slow.result.body == "quick", slow.result.error.value_or(""));
    }
  }


  // ---- Cookies ----
  {
    Log log;
    TestServer server(Serves(log, [](const std::string& path) {
      if (path == "/set") return Response("200 OK", "set", "Set-Cookie: a=1\r\nSet-Cookie: b=2; Path=/; HttpOnly\r\n");
      if (path == "/start") return Response("302 Found", "", "Set-Cookie: r=1\r\nLocation: /landed\r\n");
      return Response("200 OK", "ok");
    }));
    Session s;
    s.Get(Origin(server) + "/set");
    s.Get(Origin(server) + "/other");
    Check("cookies a response sets come back on the next request", Has(log.Head(1), "\r\nCookie: a=1; b=2\r\n"), log.Head(1));
    Check("none went out before", !Has(log.Head(0), "Cookie"));

    s.Get(Origin(server) + "/start");
    Check("one set by a redirect goes with the redirected request", Has(log.Head(3), "Cookie: ") && Has(log.Head(3), "r=1"), log.Head(3));

    FetchOptions without;
    without.useCookies = false;
    s.Get(Origin(server) + "/other", without);
    Check("a fetch can leave cookies out", !Has(log.Head(4), "Cookie"), log.Head(4));

    FetchOptions forged;
    forged.headers = {{"Cookie", "forged=1"}};
    Result refused = s.Get(Origin(server) + "/other", forged);
    Check("the Cookie header is not the caller's to set", refused.error && Has(*refused.error, "not the caller's"), refused.error.value_or("accepted"));
  }
  {
    Log log;
    TestServer server(Serves(log, [](const std::string& path) {
      if (path == "/set") return Response("200 OK", "set", "Set-Cookie: strict=1; SameSite=Strict\r\nSet-Cookie: lax=1; SameSite=Lax\r\nSet-Cookie: plain=1\r\n");
      return Response("200 OK", "ok");
    }));
    Session s;
    s.Get(Origin(server) + "/set");

    FetchOptions crossSite;
    crossSite.initiator = *solar::url::Parse("https://elsewhere.example/page");
    s.Get(Origin(server) + "/a", crossSite);
    Check("a request made for another site carries no SameSite cookies", !Has(log.Head(1), "Cookie"), log.Head(1));

    crossSite.topLevelNavigation = true;
    s.Get(Origin(server) + "/b", crossSite);
    Check("unless it is a navigation, which carries Lax ones", Has(log.Head(2), "Cookie: lax=1; plain=1") && !Has(log.Head(2), "strict"), log.Head(2));

    FetchOptions sameSite;
    sameSite.initiator = *solar::url::Parse(Origin(server) + "/page");
    s.Get(Origin(server) + "/c", sameSite);
    Check("a request made for the same site carries all", Has(log.Head(3), "strict=1") && Has(log.Head(3), "lax=1") && Has(log.Head(3), "plain=1"), log.Head(3));
  }
  {
    // A request that is redirected through another site stays cross-site, even when it comes back.
    Log log;
    std::atomic<uint16_t> portA{0};
    TestServer b(Serves(log, [&](const std::string&) { return Redirect("302 Found", "http://127.0.0.1:" + std::to_string(portA) + "/final"); }));
    TestServer a(Serves(log, [&](const std::string& path) {
      if (path == "/set") return Response("200 OK", "set", "Set-Cookie: plain=1\r\n");
      if (path == "/hop") return Redirect("302 Found", "http://localhost:" + std::to_string(b.port()) + "/away");
      return Response("200 OK", "ok");
    }));
    portA = a.port();
    Session s;
    s.Get(Origin(a) + "/set");

    FetchOptions options;
    options.initiator = *solar::url::Parse(Origin(a) + "/page");
    s.Get(Origin(a) + "/final", options);
    Check("the same request made directly carries the cookie", Has(log.Head(1), "Cookie: plain=1"), log.Head(1));

    Result r = s.Get(Origin(a) + "/hop", options);
    // The heads go to one log in the order they arrive: /hop, then (at b) /away, then /final.
    Check("a chain through another site completes", r.ended && r.body == "ok", r.error.value_or(""));
    Check("the first request of it, still same-site, carries the cookie", Has(log.Head(2), "GET /hop") && Has(log.Head(2), "Cookie: plain=1"), log.Head(2));
    Check("the last, back on the first site, does not", Has(log.Head(4), "GET /final") && !Has(log.Head(4), "Cookie"), log.Head(4));
  }


  // ---- The cache ----
  {
    Log log;
    TestServer server(ServesHeads(log, [](const std::string& head) {
      const std::string path = Path(head);
      if (path == "/fresh") return Response("200 OK", "fresh body", "Cache-Control: max-age=3600\r\n");
      if (path == "/nostore") return Response("200 OK", "nostore", "Cache-Control: no-store, max-age=3600\r\n");
      return Response("200 OK", "uncacheable");
    }));
    Session s;
    Result a = s.Get(Origin(server) + "/fresh");
    Result b = s.Get(Origin(server) + "/fresh");
    Check("a fresh response is served without the network", a.body == "fresh body" && b.ended && b.body == "fresh body" && b.status == 200 && b.heads == 1 && log.Count() == 1,
          std::to_string(log.Count()));
    Check("with its final URL", b.finalUrl == Origin(server) + "/fresh", b.finalUrl);
    s.Get(Origin(server) + "/nostore");
    s.Get(Origin(server) + "/nostore");
    s.Get(Origin(server) + "/plain");
    s.Get(Origin(server) + "/plain");
    Check("no-store and a response with no lifetime are fetched each time", log.Count() == 5, std::to_string(log.Count()));
  }
  {
    // A stale response is checked, and kept when the server says it is still good.
    Log log;
    std::atomic<int> version{1};
    TestServer server(ServesHeads(log, [&](const std::string& head) {
      const std::string tag = "\"v" + std::to_string(version) + "\"";
      if (Has(head, "If-None-Match: " + tag)) return std::string("HTTP/1.1 304 Not Modified\r\nETag: " + tag + "\r\nCache-Control: max-age=0\r\n\r\n");
      return Response("200 OK", "body of v" + std::to_string(version), "ETag: " + tag + "\r\nCache-Control: max-age=0\r\nContent-Type: text/plain\r\n");
    }));
    Session s;
    Result first = s.Get(Origin(server) + "/etag");
    Result second = s.Get(Origin(server) + "/etag");
    Check("a stale response is checked with If-None-Match", Has(log.Head(1), "If-None-Match: \"v1\""), log.Head(1));
    Check("and a 304 means the kept one is shown, as a 200", second.ended && second.status == 200 && second.body == "body of v1" && second.heads == 1 && second.terminalCalls == 1,
          second.error.value_or(second.body));
    Check("the first request carried no check", !Has(log.Head(0), "If-None-Match"));
    version = 2;
    Result third = s.Get(Origin(server) + "/etag");
    Check("a changed resource comes back whole", third.ended && third.body == "body of v2", third.body);
    Result fourth = s.Get(Origin(server) + "/etag");
    Check("and is what is checked next", Has(log.Head(3), "If-None-Match: \"v2\"") && fourth.body == "body of v2", log.Head(3));
    Check("over one connection throughout", log.connections == 1, std::to_string(log.connections));
  }
  {
    Log log;
    TestServer server(ServesHeads(log, [](const std::string& head) {
      if (Has(head, "If-Modified-Since: Mon, 01 Jan 2024 00:00:00 GMT")) return std::string("HTTP/1.1 304 Not Modified\r\nCache-Control: max-age=3600\r\n\r\n");
      return Response("200 OK", "dated", "Last-Modified: Mon, 01 Jan 2024 00:00:00 GMT\r\nCache-Control: max-age=0\r\n");
    }));
    Session s;
    s.Get(Origin(server) + "/");
    Result r = s.Get(Origin(server) + "/");
    Check("Last-Modified is checked with If-Modified-Since", r.body == "dated" && Has(log.Head(1), "If-Modified-Since: Mon, 01 Jan 2024 00:00:00 GMT"), log.Head(1));
    Result again = s.Get(Origin(server) + "/");
    Check("and a 304's new lifetime applies", again.body == "dated" && log.Count() == 2, std::to_string(log.Count()));
  }
  {
    Log log;
    TestServer server(ServesHeads(log, [](const std::string& head) {
      std::string probe;
      const size_t at = head.find("X-Probe: ");
      if (at != std::string::npos) probe = head.substr(at + 9, head.find("\r\n", at) - at - 9);
      return Response("200 OK", "for " + probe, "Cache-Control: max-age=3600\r\nVary: X-Probe\r\n");
    }));
    Session s;
    const auto get = [&](const std::string& probe) {
      FetchOptions options;
      options.headers = {{"X-Probe", probe}};
      return s.Get(Origin(server) + "/vary", options);
    };
    Result a1 = get("a");
    Result b1 = get("b");
    Result a2 = get("a");
    Result b2 = get("b");
    Check("each variant of a response is kept", a1.body == "for a" && b1.body == "for b" && a2.body == "for a" && b2.body == "for b" && log.Count() == 2, std::to_string(log.Count()));
  }
  {
    Log log;
    TestServer server(ServesHeads(log, [](const std::string& head) {
      if (Path(head) == "/moved") return Response("301 Moved Permanently", "", "Location: /target\r\nCache-Control: max-age=3600\r\n");
      return Response("200 OK", "target", "Cache-Control: no-store\r\n");
    }));
    Session s;
    s.Get(Origin(server) + "/moved");
    Result r = s.Get(Origin(server) + "/moved");
    int moved = 0;
    for (size_t i = 0; i < log.Count(); ++i) moved += Has(log.Head(i), "GET /moved ");
    Check("a cached redirect is followed without asking again", r.ended && r.body == "target" && r.finalUrl == Origin(server) + "/target" && moved == 1, std::to_string(moved));
  }

  // The modes.
  {
    Log log;
    TestServer server(ServesHeads(log, [](const std::string& head) {
      if (Has(head, "If-None-Match: \"t\"")) return std::string("HTTP/1.1 304 Not Modified\r\nETag: \"t\"\r\nCache-Control: max-age=3600\r\n\r\n");
      return Response("200 OK", "tagged", "ETag: \"t\"\r\nCache-Control: max-age=3600\r\n");
    }));
    Session s;
    const auto get = [&](CacheMode mode) {
      FetchOptions options;
      options.cache = mode;
      return s.Get(Origin(server) + "/m", options);
    };
    get(CacheMode::Default);
    get(CacheMode::Default);
    Check("Default: the second is served from the cache", log.Count() == 1);
    Result noCache = get(CacheMode::NoCache);
    Check("NoCache checks a fresh one", noCache.body == "tagged" && log.Count() == 2 && Has(log.Head(1), "If-None-Match: \"t\"") && Has(log.Head(1), "Cache-Control: max-age=0"), log.Head(1));
    get(CacheMode::Reload);
    Check("Reload goes to the network without a check", log.Count() == 3 && !Has(log.Head(2), "If-None-Match") && Has(log.Head(2), "Cache-Control: no-cache") && Has(log.Head(2), "Pragma: no-cache"), log.Head(2));
    get(CacheMode::Default);
    Check("but keeps what it got", log.Count() == 3);
    get(CacheMode::NoStore);
    get(CacheMode::NoStore);
    Check("NoStore neither reads nor keeps", log.Count() == 5 && !Has(log.Head(3), "If-None-Match") && Has(log.Head(3), "Cache-Control: no-cache"), log.Head(3));
    Result forced = get(CacheMode::ForceCache);
    Check("ForceCache uses what is there", forced.body == "tagged" && log.Count() == 5);
    Result only = get(CacheMode::OnlyIfCached);
    Check("OnlyIfCached too", only.body == "tagged" && log.Count() == 5);
    Result missing = s.Get(Origin(server) + "/never", [] { FetchOptions o; o.cache = CacheMode::OnlyIfCached; return o; }());
    Check("and an error where there is nothing", !missing.ended && missing.error && Has(*missing.error, "no cached response") && log.Count() == 5, missing.error.value_or(""));
  }
  {
    Log log;
    TestServer server(ServesHeads(log, [](const std::string& head) {
      const std::string path = Path(head);
      if (path == "/stale") return Response("200 OK", "old", "Cache-Control: max-age=0\r\nETag: \"s\"\r\n");
      return Response("200 OK", "x", "Cache-Control: max-age=3600\r\n");
    }));
    Session s;
    s.Get(Origin(server) + "/stale");
    FetchOptions force;
    force.cache = CacheMode::ForceCache;
    Result r = s.Get(Origin(server) + "/stale", force);
    Check("ForceCache serves a stale response without checking it", r.body == "old" && log.Count() == 1);
  }
  {
    // Conditions of the caller's own turn the cache off, as the Fetch Standard says.
    Log log;
    TestServer server(ServesHeads(log, [](const std::string&) { return Response("200 OK", "x", "Cache-Control: max-age=3600\r\n"); }));
    Session s;
    FetchOptions conditional;
    conditional.headers = {{"If-None-Match", "\"mine\""}};
    s.Get(Origin(server) + "/c", conditional);
    s.Get(Origin(server) + "/c", conditional);
    Check("a caller's conditional header means no cache", log.Count() == 2 && Has(log.Head(1), "If-None-Match: \"mine\""), std::to_string(log.Count()));
    s.Get(Origin(server) + "/d");
    FetchOptions noCache;
    noCache.headers = {{"Cache-Control", "no-cache"}};
    s.Get(Origin(server) + "/d", noCache);
    Check("a Cache-Control: no-cache of the caller's means a check", log.Count() == 4, std::to_string(log.Count()));
    FetchOptions authorized;
    authorized.headers = {{"Authorization", "Bearer t"}};
    s.Get(Origin(server) + "/e", authorized);
    s.Get(Origin(server) + "/e", authorized);
    Check("a response to an authorized request is not kept", log.Count() == 6, std::to_string(log.Count()));
  }

  // What a cache must not do to the rest.
  {
    Log log;
    TestServer server(ServesHeads(log, [](const std::string& head) {
      const std::string path = Path(head);
      if (path == "/cached") return Response("200 OK", "c", "Cache-Control: max-age=3600\r\nSet-Cookie: t=1\r\n");
      if (path == "/other") return Response("200 OK", "o", "Set-Cookie: t=2\r\n");
      return Response("200 OK", "p");
    }));
    Session s;
    s.Get(Origin(server) + "/cached");
    s.Get(Origin(server) + "/other");
    s.Get(Origin(server) + "/cached");  // from the cache: its Set-Cookie is old news
    s.Get(Origin(server) + "/probe");
    Check("a cache hit does not set its cookies again", Has(log.Head(2), "Cookie: t=2") && !Has(log.Head(2), "t=1"), log.Head(2));
  }
  {
    Log log;
    TestServer server(ServesHeads(log, [](const std::string&) { return Response("200 OK", "x", "Cache-Control: max-age=3600\r\n"); }));
    Session s;
    const auto get = [&](const char* site) {
      FetchOptions options;
      options.initiator = *solar::url::Parse(site);
      return s.Get(Origin(server) + "/shared", options);
    };
    get("https://a.example/");
    get("https://a.example/other-page");
    Check("one site's page shares a cache entry", log.Count() == 1);
    get("https://b.example/");
    Check("another site's does not see it", log.Count() == 2, std::to_string(log.Count()));
  }
  {
    // A response that stopped short is not one to keep.
    Log log;
    TestServer server([&](int client) {
      ++log.connections;
      TestServer::ReadHead(client);
      log.Add("request");
      TestServer::SendAll(client, "HTTP/1.1 200 OK\r\nCache-Control: max-age=3600\r\nContent-Length: 100\r\n\r\nshort");
    });
    Session s;
    Result a = s.Get(Origin(server) + "/");
    Result b = s.Get(Origin(server) + "/");
    Check("a body cut short is an error and is not cached", !a.ended && !b.ended && log.Count() == 2, std::to_string(log.Count()));
  }
  {
    // A response too big for the cache is delivered all the same.
    Log log;
    const std::string big(300000, 'z');
    TestServer server(ServesHeads(log, [&](const std::string&) { return Response("200 OK", big, "Cache-Control: max-age=3600\r\n"); }));
    HttpClientOptions options;
    HttpCacheOptions limits;
    limits.maxEntryBytes = 100000;
    options.cache = std::make_shared<HttpCache>(limits);
    Session s(options);
    Result a = s.Get(Origin(server) + "/");
    Result b = s.Get(Origin(server) + "/");
    Check("one too large for the cache is delivered and fetched again", a.body == big && b.body == big && log.Count() == 2 && options.cache->entries() == 0, std::to_string(log.Count()));
  }


  // ---- Methods and request bodies ----
  {
    Log log;
    TestServer server(ServesRequests(log, [](const std::string& head, const std::string& body) {
      return Response("200 OK", Path(head) + "|" + head.substr(0, head.find(' ')) + "|" + body, "Echo: yes\r\n");
    }));
    Session s;
    const auto send = [&](const std::string& method, std::shared_ptr<const std::string> body = nullptr, std::vector<std::pair<std::string, std::string>> headers = {}) {
      FetchOptions options;
      options.method = method;
      options.body = std::move(body);
      options.headers = std::move(headers);
      return s.Get(Origin(server) + "/m", options);
    };
    Result post = send("POST", std::make_shared<const std::string>("hello=world"), {{"Content-Type", "application/x-www-form-urlencoded"}});
    Check("a POST with a body", post.ended && post.body == "/m|POST|hello=world", post.error.value_or(post.body));
    Check("which says its length and type", Has(log.Head(0), "Content-Length: 11\r\n") && Has(log.Head(0), "Content-Type: application/x-www-form-urlencoded\r\n"), log.Head(0));

    send("POST");
    Check("a POST without a body says Content-Length: 0", Has(log.Head(1), "Content-Length: 0\r\n"), log.Head(1));
    send("PUT");
    Check("so does a PUT", Has(log.Head(2), "PUT /m") && Has(log.Head(2), "Content-Length: 0\r\n"), log.Head(2));
    send("DELETE");
    send("GET");
    send("OPTIONS");
    Check("others without a body say nothing of length", !Has(log.Head(3), "Content-Length") && !Has(log.Head(4), "Content-Length") && !Has(log.Head(5), "Content-Length"));

    Result put = send("put", std::make_shared<const std::string>("replacement"));
    Check("put is written in capitals, and has its body", put.body == "/m|PUT|replacement", put.body);
    Result patch = send("PATCH", std::make_shared<const std::string>("{\"a\":1}"));
    Check("PATCH is sent as given", patch.body == "/m|PATCH|{\"a\":1}", patch.body);
    Result lowerPatch = send("patch", std::make_shared<const std::string>("x"));
    Check("and patch in lower case is a different method", lowerPatch.body == "/m|patch|x", lowerPatch.body);
    Result empty = send("POST", std::make_shared<const std::string>());
    Check("an empty body is a body of nothing", empty.ended && Has(log.Head(9), "Content-Length: 0\r\n"), log.Head(9));

    for (const char* method : {"CONNECT", "connect", "TRACE", "track"}) {
      Result r = send(method);
      Check(std::string("the ") + method + " method is refused", !r.ended && r.error && Has(*r.error, "not allowed"), r.error.value_or("accepted"));
    }
    Check("a method that is not a token is refused", !send("GE T").ended && !send("").ended && !send("G\r\nET").ended);
    Result getBody = send("GET", std::make_shared<const std::string>("x"));
    Result headBody = send("HEAD", std::make_shared<const std::string>("x"));
    Check("GET and HEAD cannot have a body", !getBody.ended && Has(getBody.error.value_or(""), "cannot have a body") && !headBody.ended, getBody.error.value_or(""));
    Check("and none of those reached the server", log.Count() == 10, std::to_string(log.Count()));
  }
  {
    // A body is delivered whole, whatever its size, and byte for byte.
    Log log;
    TestServer server(ServesRequests(log, [](const std::string&, const std::string& body) {
      size_t sum = 0;
      for (unsigned char c : body) sum = sum * 31 + c;
      return Response("200 OK", std::to_string(body.size()) + ":" + std::to_string(sum));
    }));
    std::string big(5 << 20, '\0');
    for (size_t i = 0; i < big.size(); ++i) big[i] = static_cast<char>((i * 7 + i / 251) % 251);
    size_t sum = 0;
    for (unsigned char c : big) sum = sum * 31 + c;
    Session s;
    FetchOptions options;
    options.method = "POST";
    options.body = std::make_shared<const std::string>(big);
    Result r = s.Get(Origin(server) + "/upload", options);
    Check("a 5 MiB body arrives whole", r.ended && r.body == std::to_string(big.size()) + ":" + std::to_string(sum), r.error.value_or(r.body));
  }
  {
    // What a redirect does to the method and the body.
    struct Case {
      const char* status;
      const char* method;
      const char* expectedMethod;
      bool keepsBody;
    };
    for (const Case& c : {Case{"301 Moved Permanently", "POST", "GET", false}, Case{"302 Found", "POST", "GET", false}, Case{"303 See Other", "POST", "GET", false},
                          Case{"303 See Other", "PUT", "GET", false}, Case{"301 Moved Permanently", "PUT", "PUT", true}, Case{"302 Found", "DELETE", "DELETE", false},
                          Case{"307 Temporary Redirect", "POST", "POST", true}, Case{"308 Permanent Redirect", "PUT", "PUT", true},
                          Case{"303 See Other", "HEAD", "HEAD", false}}) {
      Log log;
      TestServer server(ServesRequests(log, [&](const std::string& head, const std::string& body) {
        if (Path(head) == "/start") return Redirect(c.status, "/next");
        return Response("200 OK", "got " + head.substr(0, head.find(' ')) + " " + body);
      }));
      Session s;
      FetchOptions options;
      options.method = c.method;
      const bool hasBody = std::string(c.method) != "DELETE" && std::string(c.method) != "HEAD";
      if (hasBody) options.body = std::make_shared<const std::string>("payload");
      options.headers = {{"Content-Type", "text/plain"}};
      Result r = s.Get(Origin(server) + "/start", options);
      const std::string name = std::string(c.status).substr(0, 3) + " on " + c.method;
      if (std::string(c.method) == "HEAD") {
        Check(name + " keeps HEAD", r.ended && Has(log.Head(1), "HEAD /next"), r.error.value_or(log.Head(1)));
        continue;
      }
      const std::string expected = std::string("got ") + c.expectedMethod + " " + (c.keepsBody ? "payload" : "");
      Check(name + " is asked again with " + c.expectedMethod + (c.keepsBody ? " and the body" : " and no body"), r.ended && r.body == expected, r.error.value_or(r.body));
      if (std::string(c.method) != c.expectedMethod) {
        Check(name + " leaves out the headers that described the body", !Has(log.Head(1), "Content-Type") && !Has(log.Head(1), "Content-Length: 7"), log.Head(1));
      } else {
        Check(name + " keeps the caller's headers", Has(log.Head(1), "Content-Type: text/plain") && (Has(log.Head(1), "Content-Length: 7") == c.keepsBody), log.Head(1));
      }
    }
  }
  {
    // HEAD: the headers of a GET, and no body whatever they say.
    Log log;
    TestServer server(ServesRequests(log, [](const std::string& head, const std::string&) {
      if (head.starts_with("HEAD")) return std::string("HTTP/1.1 200 OK\r\nContent-Length: 1000\r\nX-Kind: head\r\n\r\n");
      return Response("200 OK", std::string(1000, 'g'));
    }));
    Session s;
    FetchOptions options;
    options.method = "HEAD";
    Result head = s.Get(Origin(server) + "/h", options);
    Check("a HEAD response ends at its head", head.ended && head.body.empty() && head.status == 200 && head.terminalCalls == 1, head.error.value_or(""));
    Result get = s.Get(Origin(server) + "/h");
    Check("on a connection that goes on to serve a GET", get.ended && get.body.size() == 1000 && log.connections == 1, std::to_string(log.connections));
  }
  {
    // Requests that change things leave the cache, and are not kept by it.
    Log log;
    TestServer server(ServesRequests(log, [](const std::string& head, const std::string&) {
      return Response("200 OK", head.substr(0, head.find(' ')), "Cache-Control: max-age=3600\r\n");
    }));
    Session s;
    s.Get(Origin(server) + "/r");
    s.Get(Origin(server) + "/r");
    Check("a GET is cached", log.Count() == 1);
    FetchOptions post;
    post.method = "POST";
    post.body = std::make_shared<const std::string>("x");
    Result posted = s.Get(Origin(server) + "/r", post);
    Check("a POST is always sent, and its answer is not served in place of a GET", posted.body == "POST" && log.Count() == 2);
    Result after = s.Get(Origin(server) + "/r");
    Check("and a successful one makes what was kept for the URL out of date", after.body == "GET" && log.Count() == 3, after.body + " " + std::to_string(log.Count()));
    s.Get(Origin(server) + "/r");
    Check("a GET after it is kept again, not the POST", log.Count() == 3);
    FetchOptions options;
    options.method = "OPTIONS";
    s.Get(Origin(server) + "/r", options);
    s.Get(Origin(server) + "/r");
    Check("a safe method does not disturb it", log.Count() == 4);
  }
  {
    // A form sent across sites is not a link followed: Lax cookies stay home.
    Log log;
    TestServer server(ServesRequests(log, [](const std::string& head, const std::string&) {
      if (Path(head) == "/set") return Response("200 OK", "set", "Set-Cookie: lax=1; SameSite=Lax\r\n");
      return Response("200 OK", "ok");
    }));
    Session s;
    s.Get(Origin(server) + "/set");
    FetchOptions nav;
    nav.initiator = *solar::url::Parse("https://elsewhere.example/");
    nav.topLevelNavigation = true;
    s.Get(Origin(server) + "/get", nav);
    nav.method = "POST";
    nav.body = std::make_shared<const std::string>("x");
    s.Get(Origin(server) + "/post", nav);
    Check("a cross-site navigation by GET carries the Lax cookie", Has(log.Head(1), "Cookie: lax=1"), log.Head(1));
    Check("by POST it does not", !Has(log.Head(2), "Cookie"), log.Head(2));
  }
  {
    // A connection the server had closed while it sat in the pool: the request goes again, body and all.
    Log log;
    std::atomic<int> served{0};
    TestServer server([&](int client) {
      ++log.connections;
      const std::string head = TestServer::ReadHead(client);
      size_t length = 0;
      if (const size_t at = head.find("Content-Length: "); at != std::string::npos) length = std::stoul(head.substr(at + 16));
      const std::string body = TestServer::ReadBytes(client, length);
      log.Add(head + "BODY:" + body);
      ++served;
      TestServer::SendAll(client, Response("200 OK", "ok " + body));
      // ...and the connection is dropped without a Connection: close, as a busy server may.
    });
    Session s;
    FetchOptions options;
    options.method = "POST";
    options.body = std::make_shared<const std::string>("again");
    s.Get(Origin(server) + "/a", options);
    RunUntil(*s.loop, [&] { return log.closed >= 0; }, 100ms);  // let the close reach the pool
    Result second = s.Get(Origin(server) + "/b", options);
    Check("a POST is sent again on a new connection with its body", second.ended && second.body == "ok again" && log.Count() == 2 && Has(log.Head(1), "BODY:again"), second.error.value_or(second.body));
  }


  // ---- Redirect modes and the hook ----
  {
    Log log;
    TestServer server(ServesHeads(log, [](const std::string& head) {
      if (Path(head) == "/a") return Redirect("302 Found", "/b", "moved");
      return Response("200 OK", "arrived");
    }));
    Session s;
    FetchOptions manual;
    manual.redirect = solar::net::RedirectMode::Manual;
    Result m = s.Get(Origin(server) + "/a", manual);
    Check("Manual: the redirect response is the response", m.ended && m.status == 302 && m.body == "moved" && m.finalUrl == Origin(server) + "/a" && log.Count() == 1, m.error.value_or(m.body));
    FetchOptions error;
    error.redirect = solar::net::RedirectMode::Error;
    Result e = s.Get(Origin(server) + "/a", error);
    Check("Error: the fetch fails, and the target is never asked", !e.ended && e.error && Has(*e.error, "redirect") && log.Count() == 2, e.error.value_or(""));
    Result f = s.Get(Origin(server) + "/b", error);
    Check("Error: a response that is no redirect is fine", f.ended && f.body == "arrived");
  }
  {
    // The embedder sees each redirect and may change what goes to the next hop, or stop it.
    struct Hooked : Collector {
      std::function<bool(const HttpResponseHead&, const solar::url::Url&, std::vector<std::pair<std::string, std::string>>&)> hook;
      bool OnRedirect(const HttpResponseHead& head, const solar::url::Url& next, std::vector<std::pair<std::string, std::string>>& headers) override {
        return hook(head, next, headers);
      }
    };
    Log log;
    TestServer server(ServesHeads(log, [](const std::string& head) {
      if (Path(head) == "/a") return Redirect("307 Temporary Redirect", "/b");
      return Response("200 OK", "arrived");
    }));
    Session s;
    {
      Hooked h;
      std::string seenTarget;
      int seenStatus = 0;
      h.hook = [&](const HttpResponseHead& head, const solar::url::Url& next, std::vector<std::pair<std::string, std::string>>& headers) {
        seenStatus = head.status;
        seenTarget = solar::url::Serialize(next);
        headers.emplace_back("Origin", "null");
        return true;
      };
      s.client->Fetch(*solar::url::Parse(Origin(server) + "/a"), h);
      s.loop->Run();
      Check("the hook is told of the redirect", seenStatus == 307 && seenTarget == Origin(server) + "/b", seenTarget);
      Check("and what it adds goes with the next request", h.result.ended && Has(log.Head(1), "Origin: null") && !Has(log.Head(0), "Origin"), log.Head(1));
    }
    {
      Hooked h;
      h.hook = [](const HttpResponseHead&, const solar::url::Url&, std::vector<std::pair<std::string, std::string>>&) { return false; };
      s.client->Fetch(*solar::url::Parse(Origin(server) + "/a"), h);
      s.loop->Run();
      Check("a hook that says no ends the fetch with an error", !h.result.ended && h.result.error && h.result.terminalCalls == 1 && log.Count() == 3, h.result.error.value_or(""));
    }
  }

  std::printf("http client: %d/%d passed\n", total - failed, total);
  return failed == 0 ? 0 : 1;
}
