/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

#include "solar/gui/Session.h"
#include "solar/net/PageFetch.h"

#include <unistd.h>

#include <algorithm>
#include <cmath>
#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <cstdio>
#include <deque>
#include <future>
#include <fstream>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <sstream>
#include <thread>

#include "solar/gui/Chrome.h"
#include "solar/gui/PdfViewer.h"
#include "solar/gui/Library.h"
#include "solar/gui/Settings.h"
#include "solar/net/HttpClient.h"
#include "solar/net/UserAgent.h"
#include "solar/url/Origin.h"
#include "solar/url/Parser.h"
#include "solar/url/Serializer.h"

namespace solar::gui {

namespace {

constexpr size_t kMostNavigations = 64;
constexpr size_t kMostEntries = 200;  // of a tab's history: a page can make them without end
constexpr size_t kLargestFile = size_t{256} << 20;

// A window's size, as the page is told it for a zoom: the page is laid out for a window `zoom` times smaller and drawn `zoom` times larger.
std::string ZoomedGeometry(const std::string& bytes, double zoom) {
  net::ipc::Reader in(bytes);
  wire::Geometry g;
  if (!wire::Read(in, g) || zoom == 1.0) return bytes;
  g.width = std::max(1, static_cast<int>(g.width / zoom));
  g.height = std::max(1, static_cast<int>(g.height / zoom));
  g.density = static_cast<float>(std::clamp(g.density * zoom, 0.25, 16.0));
  net::ipc::Writer out;
  wire::Write(out, g);
  return out.bytes();
}

// The host of an address (what zoom is kept by).
// The zoom of a site the user has not zoomed: what the settings say for the web's pages, none for the browser's own.
double DefaultZoomFor(const std::string& address) {
  if (address.rfind("http://", 0) != 0 && address.rfind("https://", 0) != 0 && address.rfind("file:", 0) != 0) return 1.0;
  return std::atoi(Settings::Instance().Get("zoom").c_str()) / 100.0;
}

std::string HostOf(const std::string& address) {
  const size_t scheme = address.find("://");
  if (scheme == std::string::npos) return "";
  const size_t start = scheme + 3, end = address.find_first_of("/?#", start);
  return address.substr(start, end == std::string::npos ? std::string::npos : end - start);
}

constexpr double kZoomLevels[] = {0.25, 0.33, 0.5, 0.67, 0.75, 0.8, 0.9, 1.0, 1.1, 1.25, 1.5, 1.75, 2.0, 2.5, 3.0, 4.0, 5.0};

// The site of an address: the web's registrable domain, and for the browser's own pages (solar://newtab/) the page.
std::string SiteFor(const url::Url& address) {
  if (address.scheme == "solar") return "solar:" + url::Serialize(address);
  return url::SiteOf(address);
}

std::string NormalAddress(const std::string& text) {
  std::optional<url::Url> parsed = url::Parse(text);
  return parsed ? url::Serialize(*parsed) : text;
}


// Where files are kept that are downloaded: the user's folder for them.
std::string DownloadDirectory() {
  namespace fs = std::filesystem;
  if (const char* forced = std::getenv("SOLAR_DOWNLOAD_DIR")) return forced;
  if (const std::string chosen = Settings::Instance().DownloadDirectory(); !chosen.empty()) return chosen;
#if defined(_WIN32)
  if (const char* profile = std::getenv("USERPROFILE")) return (fs::path(profile) / "Downloads").string();
#else
  const char* home = std::getenv("HOME");
  if (!home) return "";
#if !defined(__APPLE__)
  // (The folder the user's desktop says: a line XDG_DOWNLOAD_DIR="$HOME/Downloads" in ~/.config/user-dirs.dirs.)
  std::ifstream dirs((std::getenv("XDG_CONFIG_HOME") ? std::string(std::getenv("XDG_CONFIG_HOME")) : std::string(home) + "/.config") + "/user-dirs.dirs");
  std::string line;
  while (std::getline(dirs, line)) {
    if (line.rfind("XDG_DOWNLOAD_DIR=", 0) != 0) continue;
    std::string value = line.substr(17);
    if (value.size() >= 2 && value.front() == '"' && value.back() == '"') value = value.substr(1, value.size() - 2);
    const std::string marker = "$HOME";
    if (value.rfind(marker, 0) == 0) value = std::string(home) + value.substr(marker.size());
    if (!value.empty() && value[0] == '/') return value;
  }
#endif
  return (fs::path(home) / "Downloads").string();
#endif
  return "";
}

// The name a download is kept under: the one the server says, or the last part of the address; with nothing in it that is a path, a control, or a dot to start with.
std::string DownloadName(const std::string& disposition, const url::Url& address) {
  std::string name;
  const auto unescape = [](const std::string& text) {
    std::string out;
    for (size_t i = 0; i < text.size(); ++i) {
      if (text[i] == '%' && i + 2 < text.size() + 0 && std::isxdigit(static_cast<unsigned char>(text[i + 1])) && std::isxdigit(static_cast<unsigned char>(text[i + 2]))) {
        out += static_cast<char>(std::stoi(text.substr(i + 1, 2), nullptr, 16));
        i += 2;
      } else {
        out += text[i];
      }
    }
    return out;
  };
  const size_t star = disposition.find("filename*=");
  if (star != std::string::npos) {
    std::string value = disposition.substr(star + 10);
    value = value.substr(0, value.find(';'));
    const size_t quote = value.find("''");
    name = unescape(quote == std::string::npos ? value : value.substr(quote + 2));
  }
  if (name.empty()) {
    const size_t plain = disposition.find("filename=");
    if (plain != std::string::npos) {
      std::string value = disposition.substr(plain + 9);
      if (!value.empty() && value[0] == '"') {
        const size_t end = value.find('"', 1);
        value = value.substr(1, end == std::string::npos ? std::string::npos : end - 1);
      } else {
        value = value.substr(0, value.find(';'));
      }
      name = value;
    }
  }
  if (name.empty()) {
    const std::string path = address.path.empty() ? "" : url::Serialize(address);
    const size_t query = path.find_first_of("?#");
    const std::string clean = path.substr(0, query);
    const size_t slash = clean.rfind('/');
    name = unescape(slash == std::string::npos ? clean : clean.substr(slash + 1));
  }
  std::string safe;
  for (unsigned char c : name) {
    if (c == '/' || c == '\\' || c == ':' || c == '*' || c == '?' || c == '"' || c == '<' || c == '>' || c == '|' || c < 0x20) safe += '_';
    else safe += static_cast<char>(c);
  }
  while (!safe.empty() && (safe.front() == '.' || safe.front() == ' ')) safe.erase(safe.begin());
  if (safe.size() > 150) safe.resize(150);
  return safe.empty() ? "download" : safe;
}

// A file that is not there yet: name, name (1), name (2) ...
std::string FreePath(const std::string& directory, const std::string& name) {
  namespace fs = std::filesystem;
  std::error_code error;
  const fs::path base = fs::path(directory) / name;
  if (!fs::exists(base, error)) return base.string();
  const std::string stem = base.stem().string(), extension = base.extension().string();
  for (int i = 1; i < 10000; ++i) {
    const fs::path candidate = fs::path(directory) / (stem + " (" + std::to_string(i) + ")" + extension);
    if (!fs::exists(candidate, error)) return candidate.string();
  }
  return base.string();
}

// What is shown as a page and what is a file to keep: an attachment is kept; so is what is not text, a picture, a sound, a film or one of the few kinds of documents that are read as pages.
bool IsDownload(const net::HttpResponseHead& head) {
  if (head.status < 200 || head.status >= 300 || head.status == 204) return false;
  const auto disposition = head.Header("content-disposition");
  if (disposition) {
    std::string lower(*disposition);
    for (char& c : lower) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (lower.rfind("attachment", 0) == 0) return true;
  }
  const auto typeHeader = head.Header("content-type");
  if (!typeHeader) return false;
  std::string type(*typeHeader);
  type = type.substr(0, type.find(';'));
  for (char& c : type) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  while (!type.empty() && type.back() == ' ') type.pop_back();
  if (IsPdfType(type) && !PdfViewerDirectory().empty()) return false;
  if (type.empty() || type.rfind("text/", 0) == 0 || type.rfind("image/", 0) == 0 || type.rfind("audio/", 0) == 0 || type.rfind("video/", 0) == 0) return false;
  for (const char* page : {"application/xhtml+xml", "application/xml", "application/json", "application/javascript", "application/x-javascript", "application/ecmascript", "application/rss+xml", "application/atom+xml", "application/ld+json", "application/manifest+json"}) {
    if (type == page) return false;
  }
  return type.rfind("application/", 0) == 0 || type.rfind("font/", 0) == 0 || type.rfind("model/", 0) == 0 || type.rfind("multipart/", 0) == 0;
}
}  // namespace

struct Navigation;

// A renderer, as the session has it.
struct Host {
  uint32_t id = 0;
  long child = -1;
  std::string site;  // the one it is made for
  std::string saving;  // the pieces that have come of a file the page gives the user (SaveDownload)
  std::unique_ptr<net::ipc::Channel> link;
  std::unique_ptr<BrowserServices::Tab> tab_;  // (what the network service of the renderer is)
  std::thread reader;
  bool chrome = false;       // the browser's interface, not a page
  uint32_t tab = 0;          // the tab it is a renderer of
  bool current = false;      // (the loop's thread)
  bool gone = false;         // (the loop's thread)

  // The first navigation of a renderer made for an address is the one that address is for: what was asked of it, or a response that is already on its way.
  struct Expected {
    std::string url, method = "GET", body, bodyType;
    wire::Navigate::Kind kind = wire::Navigate::Kind::New;
    int entry = -1;
    std::shared_ptr<Navigation> buffered;
    bool fromPage = false;  // a page asked for it (a link, a form, a script), not the address bar or the browser's own buttons
    std::string referrer;   // what that page gave as its referrer
  };
  std::optional<Expected> expected;
  // What a navigation is for the history, until the page says it has committed to it.
  struct Info {
    wire::Navigate::Kind kind;
    int entry;
  };
  std::map<uint32_t, Info> infos;
  std::set<uint32_t> active;  // the ids of the navigations that are going on
};

struct Session::Impl : std::enable_shared_from_this<Session::Impl> {
  BrowserServices& services;
  Launcher launcher;
  Events events;
  const bool allowFiles;

  mutable std::mutex mutex;  // the hosts, the history and what is kept for the ones to come
  std::map<uint32_t, std::shared_ptr<Host>> hosts;
  uint32_t nextHost = 1;
  std::atomic<uint32_t> chromeId{0};
  // A tab: its own history, the renderer that has its page now, and the one that is on its way to it.
  struct TabState {
    uint32_t id = 0;
    uint32_t current = 0, pending = 0;  // renderers
    std::vector<std::string> entries;
    // What each entry has beside its address: which document it is of (one number for those a document made without loading another: going between entries of the one that is
    // shown loads nothing), and its history.state, which a document loaded for it again is given.
    struct Kept {
      uint64_t document = 0;
      std::string state;
      uint32_t mover = 0;  // whose script made the entry: the page's own document (0) or one of its frames'
    };
    std::vector<Kept> kept;
    uint64_t lastDocument = 0;
    int index = -1;
    std::string title;      // what the page is called
    bool pinned = false;    // kept at the start of the tabs, small
    uint32_t group = 0;     // the group it is in, 0: none
    double zoom = 1.0;      // how much larger the page is drawn than it is laid out
    bool loading = false;   // an address is being gone to
  };
  std::map<uint32_t, TabState> tabs;
  struct TabGroup {
    std::string name;
    int color = 0;
    bool collapsed = false;
  };
  std::map<uint32_t, TabGroup> groups;
  uint32_t nextGroup = 1;
  // (Under the lock.) Takes `tab` to the end of the group's tabs; groups with no tab left are gone.
  void MoveToGroupLocked(uint32_t tab, uint32_t group) {
    const auto found = tabs.find(tab);
    const auto where = std::find(order.begin(), order.end(), tab);
    if (found == tabs.end() || where == order.end()) return;
    const uint32_t before = found->second.group;
    found->second.group = group;
    const uint32_t beside = group ? group : before;
    if (beside) {
      const size_t was = static_cast<size_t>(where - order.begin());
      order.erase(where);
      size_t place = std::min(was, order.size());
      for (size_t i = 0; i < order.size(); ++i) {
        if (tabs.at(order[i]).group == beside) place = i + 1;
      }
      order.insert(order.begin() + static_cast<std::ptrdiff_t>(place), tab);
    }
    DropEmptyGroupsLocked();
  }
  void DropEmptyGroupsLocked() {
    std::erase_if(groups, [this](const auto& g) {
      return std::none_of(tabs.begin(), tabs.end(), [&](const auto& t) { return t.second.group == g.first; });
    });
  }
  struct Download {
    uint32_t id = 0;
    std::string url, name, path;
    uint64_t received = 0, total = 0;
    enum class State { Running, Done, Failed, Cancelled } state = State::Running;
    uint64_t serial = 0;  // of the navigation that is bringing it
    bool asking = false;  // the user is being asked where it is to be kept (it is in a file of its own until then)
    std::string chosen;   // where the user said
  };
  // What pages ask of the user that is not answered yet (under the lock; the oldest first), and what was decided before, as "origin\tname" -> "granted" or "denied".
  struct Dialog {
    uint32_t id = 0, host = 0, request = 0, tab = 0;
    wire::DialogKind kind = wire::DialogKind::Alert;
    std::string origin, text, value;
  };
  std::vector<Dialog> dialogs;
  uint32_t nextDialog = 1;
  std::map<std::string, std::string> permissions;
  std::map<uint32_t, std::string> drmNotices;  // tab -> the origin whose page is told of (under the lock)
  std::set<std::string> drmClosed;             // the origins whose notice was closed, for as long as the browser runs
  void WritePermissionsLocked();
  // The print panel that is open: for which page, and whether the user has pressed save (under the lock; the loop's thread writes).
  struct Printing {
    uint32_t host = 0, id = 0;
    bool saving = false;
    std::string origin;
  };
  Printing printing;
  uint32_t nextPrint = 1;
  std::chrono::steady_clock::time_point printClosed{};  // when the user last closed it
  void OpenPrint(const std::shared_ptr<Host>& host);
  void ClosePrint();
  void OnPrinted(const std::shared_ptr<Host>& host, bool preview, const std::string& title, uint32_t total, uint32_t chosen, std::vector<std::string> parts);
  void OnSaveDownload(const std::shared_ptr<Host>& host, bool last, const std::string& name, const std::string& piece);
  void KeepAsDownload(const std::string& name, const std::string& bytes);
  std::deque<std::chrono::steady_clock::time_point> saved;  // when pages gave files, lately (the loop's thread)
  std::atomic<bool> dialogsShown{true};
  Session::Locator locator;
  std::set<std::pair<uint32_t, uint32_t>> picking;  // the (host, request) a file dialog is open for (the loop's thread)
  void FilesPicked(uint32_t hostId, uint32_t request, const std::vector<std::string>& paths, int x = 0, int y = 0);
  std::string permissionsFile;
  std::string settingsSection;  // the section a settings page that is on its way is to show
  void OnDialog(const std::shared_ptr<Host>& host, uint32_t request, wire::DialogKind kind, const std::string& text, const std::string& value);
  void ReplyDialog(uint32_t hostId, uint32_t request, bool ok, const std::string& text);
  void AnswerDialog(uint32_t id, bool ok, const std::string& text);
  void CancelDialogs(uint32_t tab);
  std::vector<Download> downloads;  // (under the lock; the oldest first)
  uint32_t nextDownload = 1;
  std::map<std::string, double> siteZoom;  // what the user chose for a site (its host), for the pages of it
  std::vector<uint32_t> order;  // the tabs, as they are shown from left to right
  uint32_t active = 0;
  uint32_t nextTab = 1;
  std::atomic<uint32_t> shownHost{0};  // the renderer of the active tab's page: what the window shows
  std::set<uint32_t> soundingHosts;     // the renderers that have sound playing (under the lock)
  // What a process used of the processor when the task manager last asked (its clock ticks, and when), for how much it uses now.
  mutable std::map<long, std::pair<unsigned long long, std::chrono::steady_clock::time_point>> cpuSamples;
  bool windowControls = false, maximized = false;  // the interface draws the buttons of the window (the system's bar is not there)
  std::optional<std::string> resize;  // the last size the window said (the ones that come are told it)
  int exitCode = 0;
  bool closing = false;

  // The navigations that are going on (the loop's thread).
  std::map<uint64_t, std::shared_ptr<Navigation>> navigations;
  uint64_t nextNavigation = 1;

  // What ends renderers is done on a thread of its own (the tab of one waits for the loop, which is not to be waited for from it).
  std::thread janitor;
  std::mutex janitorMutex;
  std::condition_variable janitorWake;
  std::deque<std::function<void()>> janitorJobs;
  bool janitorStop = false;

  Impl(BrowserServices& s, Launcher l, Events e, bool files) : services(s), launcher(std::move(l)), events(std::move(e)), allowFiles(files) {
    janitor = std::thread([this] {
      for (;;) {
        std::function<void()> job;
        {
          std::unique_lock<std::mutex> lock(janitorMutex);
          janitorWake.wait(lock, [&] { return janitorStop || !janitorJobs.empty(); });
          if (janitorJobs.empty()) return;
          job = std::move(janitorJobs.front());
          janitorJobs.pop_front();
        }
        job();
      }
    });
  }
  ~Impl() {
    {
      std::lock_guard<std::mutex> lock(janitorMutex);
      janitorStop = true;
    }
    janitorWake.notify_all();
    janitor.join();
  }
  void Janitor(std::function<void()> job) {
    {
      std::lock_guard<std::mutex> lock(janitorMutex);
      janitorJobs.push_back(std::move(job));
    }
    janitorWake.notify_one();
  }

  std::shared_ptr<Host> Find(uint32_t id) {
    std::lock_guard<std::mutex> lock(mutex);
    const auto found = hosts.find(id);
    return found == hosts.end() ? nullptr : found->second;
  }

  void SendTo(Host& host, wire::ToRenderer type, const std::string& bytes) { host.link->SendRaw(static_cast<uint8_t>(type), bytes); }
  // The renderers are told which of them the window shows: the one that was is told it is not, the one that is that it is (a page in a tab that is not shown
  // gives back, after a while, what it can make again when it is).
  uint32_t toldShown = 0;
  void TellShown(uint32_t now) {
    if (now == toldShown) return;
    if (std::shared_ptr<Host> before = Find(toldShown); before && !before->gone) SendTo(*before, wire::ToRenderer::Visibility, std::string(1, '\0'));
    if (std::shared_ptr<Host> after = Find(now); after && !after->gone) SendTo(*after, wire::ToRenderer::Visibility, std::string(1, '\1'));
    toldShown = now;
  }
  void TellHidden(Host& host) {
    if (!host.gone) SendTo(host, wire::ToRenderer::Visibility, std::string(1, '\0'));
  }
  void NavError(Host& host, uint32_t id, const std::string& message) {
    net::ipc::Writer out;
    out.U32(id);
    out.String(message);
    SendTo(host, wire::ToRenderer::NavError, out.bytes());
  }

  std::shared_ptr<Host> StartHost(uint32_t tab, const std::string& site, const std::string& url, std::optional<Host::Expected> expected, bool chrome = false);
  void StartChrome(const std::string& geometry, const std::string& address);
  void OnChromeNavigate(const std::shared_ptr<Host>& host, const wire::Navigate& request);
  void OnInternalNavigate(const std::shared_ptr<Host>& host, const wire::Navigate& request);
  void Serve(Host& host, uint32_t id, const std::string& address, const std::string& document);
  void SetLoading(uint32_t tab, bool value);
  void ApplySiteZoom(const std::shared_ptr<Host>& host);
  void ChangeZoom(int step);
  // The tab of a renderer that was made for an address that turned out to be a file has no page: it is given the page of a new tab (or, if it has one, let be).
  void AbandonPending(const std::shared_ptr<Host>& host);
  void FinishDownload(uint32_t id, Download::State state);
  void MoveChosen(uint32_t id);
  std::string DownloadsJsonLocked(size_t most);
  void DownloadProgress(uint32_t id, uint64_t received);
  void PushState();
  bool TabSoundsLocked(uint32_t tab) const;
  uint32_t NewTab(const std::string& address, bool activate, const std::string& method = "GET", const std::string& body = "", const std::string& bodyType = "");
  void OnOpenWindow(const std::shared_ptr<Host>& host, const std::string& address, const std::string& method, const std::string& body, const std::string& bodyType, bool activate);
  std::deque<std::chrono::steady_clock::time_point> opened;  // when pages had tabs opened, lately (the loop's thread)
  // Which tab opened which, for those that may talk: the opened one's number to its opener's, and the origin of the frame of the opener that did it (the loop's thread).
  struct Opening {
    uint32_t opener = 0;
    std::string frame;
  };
  std::map<uint32_t, Opening> openings;
  std::map<uint32_t, std::pair<bool, bool>> capturing;  // the hosts with a camera, a microphone running (under the lock)
  std::set<uint64_t> notifications;  // the ones on show, by key: the host and the page's number (the loop's thread)
  void OnNotify(const std::shared_ptr<Host>& host, uint32_t number, bool close, const std::string& title, const std::string& body, const std::string& tag);
  bool MayOpen(const Host& host, const std::string& address);
  void OnWindowOp(const std::shared_ptr<Host>& host, uint32_t tab, wire::WindowOp op, const std::string& a, const std::string& b);
  void WindowEvent(uint32_t tab, uint8_t kind, uint32_t from, const std::string& origin, const std::string& data, const std::string& wanted);
  std::string OriginOfTab(uint32_t tab);
  // The icons of the pages: asked for by the renderer of a tab, fetched here, kept, and given to the interface for the tab.
  void OnFavicon(const std::shared_ptr<Host>& host, const std::string& address);
  void PushIcon(uint32_t tab, const std::string& address, const std::string& data);
  std::map<std::string, std::string> icons;  // the address -> a data: address of the picture (the loop's thread)
  std::map<std::string, std::vector<uint32_t>> iconsWaiting;  // the fetches that are going on, and the tabs that wait for them
  std::vector<std::shared_ptr<struct IconFetch>> iconFetches;
  void CloseTab(uint32_t tab);
  void Activate(uint32_t tab);
  // (the lock is held by the caller)
  TabState* ActiveTab() {
    const auto found = tabs.find(active);
    return found == tabs.end() ? nullptr : &found->second;
  }
  void Retire(const std::shared_ptr<Host>& host, bool takeCode = false);
  void OnNavigate(const std::shared_ptr<Host>& host, wire::Navigate request);
  void AddNavigationHeaders(net::FetchOptions& options, const url::Url& address, uint32_t tab, bool fromPage, const std::string& referrer, wire::Navigate::Kind kind);
  void OnCommitted(const std::shared_ptr<Host>& host, const std::string& address, uint32_t id);
  void OnSameDocument(const std::shared_ptr<Host>& host, uint8_t what, int delta, const std::string& address, const std::string& state, uint32_t mover);
  // The state of the entry a navigation of a step along the history, or of a reload, is for.
  std::string StateFor(uint32_t tab, int entry, const std::string& address);
  void OnHistoryGo(const std::shared_ptr<Host>& host, int delta);
  void GoToEntry(uint32_t tab, int entry);
  void GoNew(uint32_t tab, const std::string& address);
  void OnGone(uint32_t id);
  void StartNavigation(const std::shared_ptr<Host>& host, uint32_t id, const url::Url& address, const std::string& method, const std::string& body, const std::string& bodyType, wire::Navigate::Kind kind, int entry, bool fromPage, const std::string& referrer);
  void Transfer(uint32_t tab, const std::shared_ptr<Host>& from, uint32_t id, Host::Expected expected);
  void Swap(const std::shared_ptr<Host>& host);
};

// A navigation the browser is doing for a renderer: the fetch, and what comes of it said to the renderer. A response that turns out to be of another site (a redirect that left the site)
// is not the renderer's: it is kept (the head, and what follows) for the renderer made for that site, so that it is not asked for twice (an address may be good for once).
struct Navigation : net::FetchHandler {
  Session::Impl* session = nullptr;
  uint64_t serial = 0;
  std::shared_ptr<Host> target;  // null while it waits for the renderer it is to go to
  uint32_t id = 0;
  net::FetchHandle handle;
  wire::Navigate::Kind kind = wire::Navigate::Kind::New;
  int entry = -1;
  bool bodySent = false, ended = false, alive = true;
  // When the response is a file: where it is going, and the download that is it.
  std::ofstream file;
  uint32_t downloadId = 0;
  uint64_t received = 0;
  std::chrono::steady_clock::time_point lastPush{};

  struct Event {
    enum class Type { Head, Body, End, Error } type;
    int status = 0;
    std::string text, address;
  };
  std::vector<Event> buffered;

  void Emit(Event event) {
    if (downloadId) return;  // (a file is not the renderer's)
    if (!target) {
      buffered.push_back(std::move(event));
      return;
    }
    Host& host = *target;
    net::ipc::Writer out;
    switch (event.type) {
      case Event::Type::Head:
      {
        wire::NavHead head{id, event.status, event.text, event.address, {}};
        // (A step along the history, or a reload: the document that comes is given the state its entry has. Not after a redirect, which is another address.)
        const auto info = host.infos.find(id);
        if (info != host.infos.end() && (info->second.kind == wire::Navigate::Kind::Reload || info->second.kind == wire::Navigate::Kind::Traversal)) head.state = session->StateFor(host.tab, info->second.entry, event.address);
        wire::Write(out, head);
      }
        session->SendTo(host, wire::ToRenderer::NavHead, out.bytes());
        break;
      case Event::Type::Body:
        out.U32(id);
        out.String(event.text);
        session->SendTo(host, wire::ToRenderer::NavBody, out.bytes());
        break;
      case Event::Type::End:
        out.U32(id);
        session->SendTo(host, wire::ToRenderer::NavEnd, out.bytes());
        host.active.erase(id);
        break;
      case Event::Type::Error:
        out.U32(id);
        out.String(event.text);
        session->SendTo(host, wire::ToRenderer::NavError, out.bytes());
        host.active.erase(id);
        if (host.current) session->SetLoading(host.tab, false);
        break;
    }
  }
  void Finish() {
    ended = true;
    // (Let go of, but not from inside its own call.)
    session->services.Post([keep = session->shared_from_this(), serial = serial] { keep->navigations.erase(serial); });
  }

  // The renderer made for the site of the response is here: what was kept goes to it.
  void Attach(const std::shared_ptr<Host>& host, uint32_t navigationId) {
    target = host;
    id = navigationId;
    host->active.insert(navigationId);
    host->infos[navigationId] = {kind, entry};
    std::vector<Event> kept = std::move(buffered);
    buffered.clear();
    for (Event& event : kept) {
      if (event.type == Event::Type::Head) host->tab_->AllowOrigin(url::SerializeOrigin(*url::Parse(event.address)));
      Emit(std::move(event));
    }
  }

  void OnResponseHead(const net::HttpResponseHead& head, const url::Url& finalUrl) override {
    std::string type;
    if (auto value = head.Header("content-type")) type = std::string(*value);
    if (!downloadId && IsDownload(head)) {
      BeginDownload(head, finalUrl);
      return;
    }
    Event event{Event::Type::Head, head.status, type, url::Serialize(finalUrl)};
    if (target && SiteFor(finalUrl) != target->site) {
      // The server sent the page to another site: the renderer does not have the document; the one that is made for that site does.
      std::shared_ptr<Host> from = target;
      const uint32_t fromId = id;
      target = nullptr;
      from->active.erase(fromId);
      from->infos.erase(fromId);
      buffered.push_back(std::move(event));
      Host::Expected expected;
      expected.url = url::Serialize(finalUrl);
      expected.kind = kind;
      expected.entry = entry;
      expected.buffered = session->navigations[serial];
      session->Transfer(from->tab, from, fromId, std::move(expected));
      return;
    }
    if (target) target->tab_->AllowOrigin(url::SerializeOrigin(finalUrl));
    Emit(std::move(event));
  }
  void BeginDownload(const net::HttpResponseHead& head, const url::Url& finalUrl);
  void OnBody(std::span<const uint8_t> data) override {
    if (downloadId) {
      file.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
      received += data.size();
      const auto now = std::chrono::steady_clock::now();
      if (!file) {
        handle.Cancel();
        session->FinishDownload(downloadId, Session::Impl::Download::State::Failed);
        downloadId = 0;
        Finish();
        return;
      }
      if (now - lastPush > std::chrono::milliseconds(150)) {
        lastPush = now;
        session->DownloadProgress(downloadId, received);
      }
      return;
    }
    bodySent = true;
    Emit(Event{Event::Type::Body, 0, std::string(reinterpret_cast<const char*>(data.data()), data.size()), ""});
  }
  void OnEnd() override {
    if (downloadId) {
      file.close();
      session->DownloadProgress(downloadId, received);
      session->FinishDownload(downloadId, Session::Impl::Download::State::Done);
      Finish();
      return;
    }
    Emit(Event{Event::Type::End, 0, "", ""});
    Finish();
  }
  void OnError(std::string_view message) override {
    if (downloadId) {
      file.close();
      session->FinishDownload(downloadId, Session::Impl::Download::State::Failed);
      Finish();
      return;
    }
    Emit(Event{Event::Type::Error, 0, std::string(message), ""});
    Finish();
  }
  bool OnRestart() override {
    if (downloadId) return false;  // (what was written is not taken back)
    // (Asked for again from the start, as long as the renderer has none of the body to take back.)
    if (bodySent || !target) return false;
    net::ipc::Writer out;
    out.U32(id);
    session->SendTo(*target, wire::ToRenderer::NavRestart, out.bytes());
    return true;
  }
};

// The fetch of an icon: it is small (at most 128 KiB), and an image.
struct IconFetch : net::FetchHandler {
  Session::Impl* session = nullptr;
  std::string address, type, body;
  int status = 0;
  bool tooLarge = false;
  net::FetchHandle handle;
  void OnResponseHead(const net::HttpResponseHead& head, const url::Url&) override {
    status = head.status;
    if (auto value = head.Header("content-type")) type = std::string(*value);
  }
  void OnBody(std::span<const uint8_t> data) override {
    if (body.size() + data.size() > (size_t{128} << 10)) {
      tooLarge = true;
      return;
    }
    body.append(reinterpret_cast<const char*>(data.data()), data.size());
  }
  void OnEnd() override;
  void OnError(std::string_view) override { Done(""); }
  void Done(const std::string& data);
};

namespace {
std::string Base64(const std::string& in) {
  static const char* table = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  std::string out;
  out.reserve((in.size() + 2) / 3 * 4);
  for (size_t i = 0; i < in.size(); i += 3) {
    const uint32_t n = (static_cast<uint8_t>(in[i]) << 16) | (i + 1 < in.size() ? static_cast<uint8_t>(in[i + 1]) << 8 : 0) | (i + 2 < in.size() ? static_cast<uint8_t>(in[i + 2]) : 0);
    out += table[(n >> 18) & 63];
    out += table[(n >> 12) & 63];
    out += i + 1 < in.size() ? table[(n >> 6) & 63] : '=';
    out += i + 2 < in.size() ? table[n & 63] : '=';
  }
  return out;
}
}  // namespace

// ---- Hosts ----

std::shared_ptr<Host> Session::Impl::StartHost(uint32_t tab, const std::string& site, const std::string& url, std::optional<Host::Expected> expected, bool chrome) {
  auto windowPair = net::ipc::Channel::MakePair();
  auto networkPair = net::ipc::Channel::MakePair();
  if (windowPair.first < 0 || networkPair.first < 0) return nullptr;
  auto host = std::make_shared<Host>();
  host->site = site;
  host->chrome = chrome;
  host->tab = tab;
  host->expected = std::move(expected);
  // (The renderer's ends go to the launcher, which takes them over.)
  host->child = launcher.start(windowPair.second, networkPair.second, url);
  if (host->child < 0) {
    ::close(windowPair.first);
    ::close(networkPair.first);
    return nullptr;
  }
  host->link = std::make_unique<net::ipc::Channel>(windowPair.first);
  host->tab_ = services.OpenTab(networkPair.first, *host->link);
  host->tab_->SetStorageSession(host->tab);
  // The renderer is made for this page: its origin is the one it may ask the network for from the start. (A service worker of the site answers the navigation in the renderer, before
  // any response comes from here, and its own fetch of the page was refused until the head of a response had named the origin: soundcloud was a network error on every visit after
  // the first. The interface's pages have no site to ask for.)
  if (!chrome) {
    const auto made = url::Parse(url);
    if (made && (made->scheme == "http" || made->scheme == "https")) host->tab_->AllowOrigin(url::SerializeOrigin(*made));
  }
  std::optional<std::string> size;
  {
    std::lock_guard<std::mutex> lock(mutex);
    host->id = nextHost++;
    hosts[host->id] = host;
    size = resize;
  }
  if (size && !chrome) {
    double zoom = 1.0;
    {
      std::lock_guard<std::mutex> lock(mutex);
      const auto found = tabs.find(tab);
      if (found != tabs.end()) zoom = found->second.zoom;
    }
    SendTo(*host, wire::ToRenderer::Resize, ZoomedGeometry(*size, zoom));
  }
  if (!chrome) SendTo(*host, wire::ToRenderer::Blocking, Settings::Instance().Get("blockAds") == "on" ? "\x01" : std::string(1, '\0'));
  host->reader = std::thread([this, raw = host.get(), id = host->id] {
    uint8_t type = 0;
    std::string bytes;
    int fd = -1;
    while (raw->link->ReceiveRaw(type, bytes, &fd)) {
      events.message(id, type, std::move(bytes), fd);
      bytes.clear();
      fd = -1;
    }
    services.Post([keep = shared_from_this(), id] { keep->OnGone(id); });
  });
  return host;
}

void Session::Impl::Retire(const std::shared_ptr<Host>& host, bool takeCode) {
  if (host->gone) return;
  host->gone = true;
  host->current = false;
  if (host->expected && host->expected->buffered) {
    // (A response that was on its way to this renderer has nowhere to go.)
    host->expected->buffered->handle.Cancel();
    navigations.erase(host->expected->buffered->serial);
  }
  host->expected.reset();
  for (auto it = navigations.begin(); it != navigations.end();) {
    if (it->second->target == host) {
      it->second->handle.Cancel();
      it = navigations.erase(it);
    } else {
      ++it;
    }
  }
  {
    std::lock_guard<std::mutex> lock(mutex);
    hosts.erase(host->id);
    const auto found = tabs.find(host->tab);
    if (found != tabs.end() && found->second.pending == host->id) found->second.pending = 0;
  }
  SendTo(*host, wire::ToRenderer::Shutdown, "");
  Janitor([this, host, takeCode] {
    host->link->Shutdown();
    if (host->reader.joinable()) host->reader.join();
    host->tab_.reset();
    const int code = launcher.finish(host->child);
    if (takeCode) {
      std::lock_guard<std::mutex> lock(mutex);
      exitCode = code;
    }
  });
}

void Session::Impl::OnGone(uint32_t id) {
  std::shared_ptr<Host> host = Find(id);
  if (!host || host->gone) return;
  const bool wasCurrent = host->current;
  Retire(host, wasCurrent);
  if (host->chrome) {
    // (The interface's process is gone: the window goes on without a bar. A new one may already be there: it is not the one that is gone.)
    uint32_t expected = id;
    chromeId.compare_exchange_strong(expected, 0);
    events.gone(id, false);
    return;
  }
  const uint32_t tab = host->tab;
  bool closeTab = false;
  {
    std::lock_guard<std::mutex> lock(mutex);
    const auto found = tabs.find(tab);
    if (found != tabs.end()) {
      if (found->second.current == id) {
        found->second.current = 0;
        closeTab = true;
      } else if (found->second.pending == id) {
        found->second.pending = 0;
        // (A renderer that goes before there is any page in the tab: there is nothing to show, and nothing to come.)
        closeTab = found->second.current == 0;
      }
    }
  }
  if (!closeTab) {
    SetLoading(tab, false);
    events.gone(id, false);
    return;
  }
  CloseTab(tab);
  bool last;
  {
    std::lock_guard<std::mutex> lock(mutex);
    last = tabs.empty();
  }
  events.gone(id, last);
}

void Session::Impl::Swap(const std::shared_ptr<Host>& host) {
  std::shared_ptr<Host> old;
  bool shown = false;
  {
    std::lock_guard<std::mutex> lock(mutex);
    const auto found = tabs.find(host->tab);
    if (found == tabs.end()) return;
    TabState& t = found->second;
    const auto before = hosts.find(t.current);
    if (before != hosts.end()) old = before->second;
    t.current = host->id;
    if (t.pending == host->id) t.pending = 0;
    t.title.clear();
    shown = active == t.id;
    if (shown) shownHost.store(host->id);
  }
  host->current = true;
  if (shown) events.shown(host->id);
  if (shown) TellShown(host->id);
  else TellHidden(*host);
  if (old && old != host) Retire(old);
}

// A page's own wish for a new tab. The address is the web's (or a file's, from a file), and not many are opened in a short while whatever the page's process says.
bool Session::Impl::MayOpen(const Host& host, const std::string& address) {
  if (host.gone || host.chrome) return false;
  if (!address.empty()) {
    const std::optional<url::Url> parsed = url::Parse(address);
    if (!parsed || (parsed->scheme != "http" && parsed->scheme != "https" && !(parsed->scheme == "file" && allowFiles && host.site.starts_with("file")))) return false;
  }
  const auto now = std::chrono::steady_clock::now();
  while (!opened.empty() && now - opened.front() > std::chrono::seconds(10)) opened.pop_front();
  if (opened.size() >= 8) return false;
  opened.push_back(now);
  return true;
}

void Session::Impl::OnOpenWindow(const std::shared_ptr<Host>& host, const std::string& address, const std::string& method, const std::string& body, const std::string& bodyType, bool activate) {
  if (!address.empty() && MayOpen(*host, address)) NewTab(url::Serialize(*url::Parse(address)), activate, method == "POST" ? "POST" : "GET", body, bodyType);
}

std::string Session::Impl::OriginOfTab(uint32_t tab) {
  std::lock_guard<std::mutex> lock(mutex);
  const auto found = tabs.find(tab);
  if (found == tabs.end() || found->second.index < 0 || found->second.index >= static_cast<int>(found->second.entries.size())) return "null";
  const std::optional<url::Url> at = url::Parse(found->second.entries[static_cast<size_t>(found->second.index)]);
  return at ? url::SerializeOrigin(*at) : std::string("null");
}

void Session::Impl::WindowEvent(uint32_t tab, uint8_t kind, uint32_t from, const std::string& origin, const std::string& data, const std::string& wanted) {
  uint32_t current = 0;
  {
    std::lock_guard<std::mutex> lock(mutex);
    const auto found = tabs.find(tab);
    if (found != tabs.end()) current = found->second.current;
  }
  const std::shared_ptr<Host> host = current ? Find(current) : nullptr;
  if (!host || host->gone) return;
  net::ipc::Writer out;
  out.U8(kind);
  out.U32(from);
  out.String(origin);
  out.String(data);
  out.String(wanted);
  SendTo(*host, wire::ToRenderer::WindowEvent, out.bytes());
}

// Only between a tab and the one that opened it. Who a message is from is the browser's to say, and a message goes only where the origin it is for is what is there.
void Session::Impl::OnWindowOp(const std::shared_ptr<Host>& host, uint32_t tab, wire::WindowOp op, const std::string& a, const std::string& b) {
  if (host->gone || host->chrome) return;
  const uint32_t from = host->tab;
  if (tab == 0) {
    // (window.close(): a page closes only a tab that a page opened.)
    if (op == wire::WindowOp::Close && openings.count(from)) CloseTab(from);
    return;
  }
  const auto mine = openings.find(from), theirs = openings.find(tab);
  const bool toOpener = mine != openings.end() && mine->second.opener == tab;
  const bool toOpened = theirs != openings.end() && theirs->second.opener == from;
  if (!toOpener && !toOpened) return;
  if (op == wire::WindowOp::Close) {
    if (toOpened) CloseTab(tab);
    return;
  }
  if (op == wire::WindowOp::Navigate) {
    const std::optional<url::Url> parsed = url::Parse(a);
    if (toOpened && parsed && (parsed->scheme == "http" || parsed->scheme == "https")) GoNew(tab, url::Serialize(*parsed));
    return;
  }
  // (A frame of the opener that opened the window speaks, and is spoken to, as itself.)
  const std::string sender = toOpened && !theirs->second.frame.empty() ? theirs->second.frame : OriginOfTab(from);
  const std::string wanted = b == "/" ? sender : b;
  if (wanted != "*" && wanted != OriginOfTab(tab) && !(toOpener && wanted == mine->second.frame)) return;
  WindowEvent(tab, wire::kWindowMessage, from, sender, a, wanted);
}

void Session::Impl::OnNotify(const std::shared_ptr<Host>& host, uint32_t number, bool close, const std::string& title, const std::string& body, const std::string& tag) {
  if (host->gone || host->chrome) return;
  const uint64_t key = static_cast<uint64_t>(host->id) << 32 | number;
  if (close) {
    if (notifications.count(key) && events.closeNotification) events.closeNotification(key);
    return;
  }
  // (The browser's own record says whether the origin may, and it names the origin under what the page wrote. A page has no more than twenty on show.)
  const std::string origin = OriginOfTab(host->tab);
  bool allowed = false;
  {
    std::lock_guard<std::mutex> lock(mutex);
    const auto found = permissions.find(origin + "\tnotifications");
    allowed = found != permissions.end() && found->second == "granted";
  }
  const auto first = notifications.lower_bound(static_cast<uint64_t>(host->id) << 32);
  size_t shown = 0;
  for (auto it = first; it != notifications.end() && (*it >> 32) == host->id; ++it) ++shown;
  if (!allowed || !events.notify || shown >= 20) {
    net::ipc::Writer out;
    out.U32(number);
    out.String("error");
    SendTo(*host, wire::ToRenderer::Notification, out.bytes());
    return;
  }
  notifications.insert(key);
  const size_t scheme = origin.find("://");
  const std::string from = scheme == std::string::npos ? origin : origin.substr(scheme + 3);
  events.notify(key, title, body.empty() ? from : body + "\n" + from, tag.empty() ? std::string() : origin + " " + tag);
}

void Session::CloseDrmNotice(bool never) {
  impl_->services.Post([impl = impl_, never] {
    {
      std::lock_guard<std::mutex> lock(impl->mutex);
      const auto found = impl->drmNotices.find(impl->active);
      if (found == impl->drmNotices.end()) return;
      impl->drmClosed.insert(found->second);
      if (never) {
        impl->permissions[found->second + "\tdrm-notice"] = "dismissed";
        impl->WritePermissionsLocked();
      }
      impl->drmNotices.erase(found);
    }
    impl->PushState();
  });
}

void Session::PipEvent(uint32_t host, const std::string& what, uint32_t width, uint32_t height) {
  impl_->services.Post([impl = impl_, host, what, width, height] {
    const std::shared_ptr<Host> found = impl->Find(host);
    if (!found || found->gone) return;
    if (what == "back") impl->Activate(found->tab);
    net::ipc::Writer out;
    out.String(what);
    out.U32(width);
    out.U32(height);
    impl->SendTo(*found, wire::ToRenderer::PipEvent, out.bytes());
  });
}

void Session::NotificationEvent(uint64_t key, const std::string& what) {
  impl_->services.Post([impl = impl_, key, what] {
    const std::shared_ptr<Host> host = impl->Find(static_cast<uint32_t>(key >> 32));
    if (what == "close" || what == "error") impl->notifications.erase(key);
    if (!host || host->gone) return;
    if (what == "click") impl->Activate(host->tab);
    net::ipc::Writer out;
    out.U32(static_cast<uint32_t>(key));
    out.String(what);
    impl->SendTo(*host, wire::ToRenderer::Notification, out.bytes());
  });
}

// The panel is the interface's: the page of the tab in front, if there is someone to show it to.
void Session::Impl::OpenPrint(const std::shared_ptr<Host>& host) {
  const std::shared_ptr<Host> bar = Find(chromeId.load());
  if (!host || host->gone || host->chrome || host->id != shownHost.load() || !bar || bar->gone || !dialogsShown.load()) return;
  const std::string origin = OriginOfTab(host->tab);
  {
    std::lock_guard<std::mutex> lock(mutex);
    if (printing.host) return;
    printing = Printing{host->id, nextPrint++, false, origin};
  }
  PushState();
}

void Session::Impl::ClosePrint() {
  {
    std::lock_guard<std::mutex> lock(mutex);
    if (!printing.host) return;
    printing = Printing{};
  }
  PushState();
}

// Writes a file into the downloads under a name made safe of the one asked for, and lists it.
void Session::Impl::KeepAsDownload(const std::string& wanted, const std::string& bytes) {
  std::string name;
  for (const char c : wanted) name += static_cast<unsigned char>(c) < 0x20 || std::string_view("/\\:*?\"<>|").find(c) != std::string_view::npos ? '_' : c;
  while (!name.empty() && (name.front() == '.' || name.front() == ' ')) name.erase(0, 1);
  if (name.size() > 120) {
    // (The ending is what says what the file is.)
    const size_t dot = name.rfind('.');
    const std::string ending = dot != std::string::npos && name.size() - dot <= 16 ? name.substr(dot) : std::string();
    size_t end = 120 - ending.size();
    while (end > 0 && (static_cast<unsigned char>(name[end]) & 0xC0) == 0x80) --end;
    name = name.substr(0, end) + ending;
  }
  const std::string directory = DownloadDirectory();
  std::error_code error;
  std::filesystem::create_directories(directory, error);
  const std::string path = FreePath(directory, name.empty() ? std::string("download") : name);
  std::ofstream file(path, std::ios::binary | std::ios::trunc);
  file.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
  file.close();
  Download record;
  record.url = path;
  record.name = std::filesystem::path(path).filename().string();
  record.path = path;
  record.received = record.total = bytes.size();
  record.state = file ? Download::State::Done : Download::State::Failed;
  {
    std::lock_guard<std::mutex> lock(mutex);
    record.id = nextDownload++;
    downloads.push_back(record);
    if (downloads.size() > 30) downloads.erase(downloads.begin());
  }
}

void Session::Impl::OnSaveDownload(const std::shared_ptr<Host>& host, bool last, const std::string& name, const std::string& piece) {
  if (host->gone || host->chrome) return;
  if (host->saving.size() + piece.size() > (size_t{1} << 30)) {
    host->saving.clear();
    return;
  }
  host->saving += piece;
  if (!last) return;
  const std::string bytes = std::exchange(host->saving, std::string());
  // (Not many files in a short while whatever the page's process says.)
  const auto now = std::chrono::steady_clock::now();
  while (!saved.empty() && now - saved.front() > std::chrono::seconds(10)) saved.pop_front();
  if (saved.size() >= 8) return;
  saved.push_back(now);
  KeepAsDownload(name, bytes);
  PushState();
}

// What the page answers: pictures for the panel, or (only where save was pressed) the file for the downloads.
void Session::Impl::OnPrinted(const std::shared_ptr<Host>& host, bool preview, const std::string& title, uint32_t total, uint32_t chosen, std::vector<std::string> parts) {
  Printing panel;
  {
    std::lock_guard<std::mutex> lock(mutex);
    panel = printing;
  }
  if (!panel.host || panel.host != host->id || host->gone) return;
  if (preview) {
    const std::shared_ptr<Host> bar = Find(chromeId.load());
    if (!bar || bar->gone) return;
    std::string json = "{\"printPreview\":{\"id\":" + std::to_string(panel.id) + ",\"total\":" + std::to_string(total) + ",\"chosen\":" + std::to_string(chosen) + ",\"images\":[";
    for (size_t i = 0; i < parts.size(); ++i) {
      if (!parts[i].starts_with("\x89PNG")) return;
      json += (i ? ",\"" : "\"") + std::string("data:image/png;base64,") + Base64(parts[i]) + "\"";
    }
    SendTo(*bar, wire::ToRenderer::UiState, json + "]}}");
    return;
  }
  if (!panel.saving || parts.size() != 1 || !parts[0].starts_with("%PDF-")) return;
  const std::string& pdf = parts[0];
  KeepAsDownload((title.empty() ? std::string("page") : title) + ".pdf", pdf);
  ClosePrint();
}

uint32_t Session::Impl::NewTab(const std::string& address, bool activate, const std::string& method, const std::string& body, const std::string& bodyType) {
  std::string text = address.empty() ? kNewTabAddress : address;
  std::optional<url::Url> parsed = url::Parse(text);
  if (!parsed) {
    text = kNewTabAddress;
    parsed = url::Parse(text);
  }
  uint32_t id;
  {
    std::lock_guard<std::mutex> lock(mutex);
    id = nextTab++;
    tabs[id].id = id;
    order.push_back(id);
  }
  if (activate) Activate(id);
  else PushState();
  Host::Expected expected;
  expected.url = url::Serialize(*parsed);
  expected.method = method;
  expected.body = body;
  expected.bodyType = bodyType;
  Transfer(id, nullptr, 0, std::move(expected));
  return id;
}

void Session::Impl::Activate(uint32_t tab) {
  uint32_t shown;
  {
    std::lock_guard<std::mutex> lock(mutex);
    const auto found = tabs.find(tab);
    if (found == tabs.end()) return;
    active = tab;
    shown = found->second.current;
    shownHost.store(shown);
  }
  events.shown(shown);
  TellShown(shown);
  PushState();
}

void Session::Impl::CloseTab(uint32_t tab) {
  CancelDialogs(tab);
  // (Those that could talk to it are told it is gone.)
  std::vector<uint32_t> told;
  for (auto it = openings.begin(); it != openings.end();) {
    if (it->first == tab) told.push_back(it->second.opener);
    else if (it->second.opener == tab) told.push_back(it->first);
    else { ++it; continue; }
    it = openings.erase(it);
  }
  for (uint32_t other : told) WindowEvent(other, wire::kWindowClosed, tab, "", "", "");
  std::vector<std::shared_ptr<Host>> mine;
  uint32_t next = 0;
  bool wasActive = false, last = false;
  {
    std::lock_guard<std::mutex> lock(mutex);
    const auto where = std::find(order.begin(), order.end(), tab);
    if (where == order.end()) return;
    for (auto& [id, host] : hosts) {
      if (host->tab == tab && !host->chrome) mine.push_back(host);
    }
    const size_t position = static_cast<size_t>(where - order.begin());
    order.erase(where);
    tabs.erase(tab);
    DropEmptyGroupsLocked();
    services.ForgetStorageSession(tab);
    wasActive = active == tab;
    last = order.empty();
    if (wasActive && !order.empty()) next = order[std::min(position, order.size() - 1)];
  }
  for (auto& host : mine) Retire(host, host->current && last);
  if (wasActive) {
    if (next) {
      Activate(next);
    } else {
      {
        std::lock_guard<std::mutex> lock(mutex);
        active = 0;
        shownHost.store(0);
      }
      events.shown(0);
      TellShown(0);
    }
  }
  PushState();
}

// ---- Navigation ----

void Session::Impl::Transfer(uint32_t tab, const std::shared_ptr<Host>& from, uint32_t id, Host::Expected expected) {
  // The page that asked stays as it is; the one made for the site gets the navigation as its first.
  if (from && !from->gone) {
    net::ipc::Writer out;
    out.U32(id);
    SendTo(*from, wire::ToRenderer::NavTransferred, out.bytes());
  }
  std::optional<url::Url> parsed = url::Parse(expected.url);
  if (!parsed) return;
  // (A renderer on its way to a document that has not come yet is let go: the user asked for another.)
  std::shared_ptr<Host> before;
  {
    std::lock_guard<std::mutex> lock(mutex);
    const auto found = tabs.find(tab);
    if (found == tabs.end()) return;
    if (found->second.pending) {
      const auto pending = hosts.find(found->second.pending);
      if (pending != hosts.end()) before = pending->second;
    }
  }
  if (before && before != from) Retire(before);
  const std::string address = expected.url;
  std::shared_ptr<Host> host = StartHost(tab, SiteFor(*parsed), address, std::move(expected));
  if (!host) return;
  bool kept = false;
  {
    std::lock_guard<std::mutex> lock(mutex);
    const auto found = tabs.find(tab);
    if (found != tabs.end()) {
      found->second.pending = host->id;
      kept = true;
    }
  }
  if (!kept) Retire(host);  // (the tab was closed meanwhile)
}

void Session::Impl::StartNavigation(const std::shared_ptr<Host>& host, uint32_t id, const url::Url& address, const std::string& method, const std::string& body, const std::string& bodyType,
                                    wire::Navigate::Kind kind, int entry, bool fromPage, const std::string& referrer) {
  auto navigation = std::make_shared<Navigation>();
  navigation->session = this;
  navigation->serial = nextNavigation++;
  navigation->target = host;
  navigation->id = id;
  navigation->kind = kind;
  navigation->entry = entry;
  host->active.insert(id);
  host->infos[id] = {kind, entry};
  navigations[navigation->serial] = navigation;
  const std::string text = url::Serialize(address);
  // The renderer is on its way to this address, and what answers for it may be in the renderer (a service worker of the site is asked for the navigation before any response comes
  // from here, and asks the network for the page): its origin is the one the renderer is made for. It was allowed only when the response's head arrived, which with a worker
  // answering never does, and the worker's own fetch was refused ("the page is not the one this was made for"): soundcloud's navigation was a network error on every visit after its first.
  if ((address.scheme == "http" || address.scheme == "https") && host->tab_) host->tab_->AllowOrigin(url::SerializeOrigin(address));
  if (address.scheme == "file") {
    std::ifstream file(FileOfAddress(text), std::ios::binary);
    std::stringstream contents;
    if (!file) return navigation->OnError("cannot read the file");
    contents << file.rdbuf();
    const std::string data = contents.str();
    if (data.size() > kLargestFile) return navigation->OnError("the file is too large");
    host->tab_->AllowOrigin(url::SerializeOrigin(address));
    std::string path = FileOfAddress(text);
    for (char& c : path) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    navigation->Emit({Navigation::Event::Type::Head, 200, path.ends_with(".pdf") ? "application/pdf" : "text/html", text});
    if (!data.empty()) navigation->OnBody(std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(data.data()), data.size()));
    navigation->OnEnd();
    return;
  }
  net::FetchOptions options;
  if (method == "POST") {
    options.method = "POST";
    options.body = std::make_shared<const std::string>(body);
    if (!bodyType.empty()) options.headers.emplace_back("Content-Type", bodyType);
  }
  AddNavigationHeaders(options, address, host->tab, fromPage, referrer, kind);
  navigation->handle = services.Fetch(address, *navigation, std::move(options));
}

// What a browser says when it goes to a page; servers refuse requests without it (Facebook and WhatsApp answer 400). Where it comes from is the page the tab shows,
// which the browser knows: a renderer is not asked.
void Session::Impl::AddNavigationHeaders(net::FetchOptions& options, const url::Url& address, uint32_t tab, bool fromPage, const std::string& referrer, wire::Navigate::Kind kind) {
  std::optional<url::Url> from;
  {
    std::lock_guard<std::mutex> lock(mutex);
    const auto found = tabs.find(tab);
    if (found != tabs.end() && found->second.index >= 0 && found->second.index < static_cast<int>(found->second.entries.size())) from = url::Parse(found->second.entries[static_cast<size_t>(found->second.index)]);
  }
  if (from && from->scheme != "http" && from->scheme != "https") from.reset();
  // (Typed in the address bar or pressed on the browser's own buttons: no page is where it comes from.)
  if (!fromPage) from.reset();
  options.headers.emplace_back("Accept", net::kDocumentAccept);
  options.headers.emplace_back("Upgrade-Insecure-Requests", "1");
  if (from && options.method == "POST") options.headers.emplace_back("Origin", url::SerializeOrigin(*from));
  // (A reload asks the servers and the caches for the page again.)
  if (kind == wire::Navigate::Kind::Reload) options.headers.emplace_back("Cache-Control", "max-age=0");
  if (!referrer.empty() && fromPage) options.headers.emplace_back("Referer", referrer);
  // (To the addresses a browser trusts: https, and the loopback.)
  const bool trusted = address.scheme == "https" || (address.scheme == "http" && address.host && (*address.host == "localhost" || *address.host == "[::1]" || address.host->starts_with("127.")));
  if (!trusted) return;
  const char* site = !from ? "none" : url::SerializeOrigin(*from) == url::SerializeOrigin(address) ? "same-origin" : from->scheme == address.scheme && url::SiteOf(*from) == url::SiteOf(address) ? "same-site" : "cross-site";
  options.headers.emplace_back("Sec-Fetch-Dest", "document");
  options.headers.emplace_back("Sec-Fetch-Mode", "navigate");
  options.headers.emplace_back("Sec-Fetch-Site", site);
  if (!from) options.headers.emplace_back("Sec-Fetch-User", "?1");
  options.headers.emplace_back("Priority", "u=0, i");
}

void Session::Impl::OnNavigate(const std::shared_ptr<Host>& host, wire::Navigate request) {
  if (host->gone) return;
  if (host->chrome) return OnChromeNavigate(host, request);
  if (host->current) SetLoading(host->tab, true);
  if (host->active.size() >= kMostNavigations || host->active.count(request.id)) return NavError(*host, request.id, "too many navigations");
  std::optional<url::Url> parsed = url::Parse(request.url);
  if (!parsed) return NavError(*host, request.id, "invalid address");
  std::string method = request.method, body = request.body, bodyType = request.bodyType;
  wire::Navigate::Kind kind = request.kind;
  int entry = request.entry;
  bool fromPage = true;  // the page of the tab asked for it, unless the browser's own address bar or buttons did
  std::string referrer = request.referrer;
  // The first navigation of a renderer that was made for an address is that address's, as the browser kept it.
  if (host->expected) {
    Host::Expected expected = std::move(*host->expected);
    host->expected.reset();
    if (NormalAddress(expected.url) == url::Serialize(*parsed)) {
      if (expected.buffered) {
        expected.buffered->Attach(host, request.id);
        return;
      }
      method = expected.method;
      body = expected.body;
      bodyType = expected.bodyType;
      kind = expected.kind;
      entry = expected.entry;
      fromPage = expected.fromPage;
      referrer = expected.referrer;
    }
  }
  if (parsed->scheme == "solar") {
    // The browser's own pages are served from its memory, to the renderer that was made for them and to no other.
    const std::string where = url::Serialize(*parsed);
    if ((where != kNewTabAddress && where != kSettingsAddress && where != kDownloadsAddress && where != kTaskManagerAddress) || SiteFor(*parsed) != host->site) return NavError(*host, request.id, "unsupported scheme");
    host->infos[request.id] = {kind, entry};
    request.kind = kind;
    request.entry = entry;
    return OnInternalNavigate(host, request);
  }
  if (parsed->scheme == "file") {
    if (!allowFiles) return NavError(*host, request.id, "this page may not open files");
  } else if (parsed->scheme != "http" && parsed->scheme != "https") {
    return NavError(*host, request.id, "unsupported scheme");
  }
  if (kind == wire::Navigate::Kind::Reload || kind == wire::Navigate::Kind::Replace) {
    std::lock_guard<std::mutex> lock(mutex);
    const auto found = tabs.find(host->tab);
    entry = found == tabs.end() ? -1 : found->second.index;
  }
  if (kind == wire::Navigate::Kind::Traversal) {
    // (A step along the history is to an entry there is, for the address the entry has.)
    std::lock_guard<std::mutex> lock(mutex);
    const auto found = tabs.find(host->tab);
    if (found == tabs.end() || entry < 0 || entry >= static_cast<int>(found->second.entries.size()) || found->second.entries[static_cast<size_t>(entry)] != url::Serialize(*parsed)) {
      kind = wire::Navigate::Kind::New;
      entry = -1;
    }
  }
  const std::string site = SiteFor(*parsed);
  if (site.empty() || site != host->site) {
    Host::Expected expected;
    expected.url = url::Serialize(*parsed);
    expected.method = method;
    expected.body = body;
    expected.bodyType = bodyType;
    expected.kind = kind;
    expected.entry = entry;
    expected.fromPage = fromPage;
    expected.referrer = referrer;
    Transfer(host->tab, host, request.id, std::move(expected));
    return;
  }
  StartNavigation(host, request.id, *parsed, method, body, bodyType, kind, entry, fromPage, referrer);
}

void Session::Impl::OnCommitted(const std::shared_ptr<Host>& host, const std::string& address, uint32_t id) {
  if (host->gone) return;
  std::optional<url::Url> parsed = url::Parse(address);
  // (A renderer commits to documents of its own site: what it says it is on is checked.)
  if (!parsed || SiteFor(*parsed) != host->site) return;
  {
    std::lock_guard<std::mutex> lock(mutex);
    drmNotices.erase(host->tab);
  }
  const auto found = host->infos.find(id);
  Host::Info info{wire::Navigate::Kind::New, -1};  // (a page that did it itself, as a service worker's answer: a new entry)
  if (found != host->infos.end()) {
    info = found->second;
    host->infos.erase(host->infos.begin(), std::next(found));
  } else if (id != 0) {
    return;
  }
  if (host->tab_) host->tab_->KeepOnlyOrigin(url::SerializeOrigin(*parsed));
  const std::string text = url::Serialize(*parsed);
  {
    std::lock_guard<std::mutex> lock(mutex);
    const auto tabFound = tabs.find(host->tab);
    if (tabFound == tabs.end()) return;
    TabState& t = tabFound->second;
    switch (info.kind) {
      case wire::Navigate::Kind::New:
        if (t.index < 0 || t.entries[static_cast<size_t>(t.index)] != text) {
          t.entries.resize(static_cast<size_t>(t.index + 1));
          t.kept.resize(static_cast<size_t>(t.index + 1));
          t.entries.push_back(text);
          t.kept.push_back({});
          t.index = static_cast<int>(t.entries.size()) - 1;
        }
        break;
      case wire::Navigate::Kind::Reload:
        if (t.index >= 0) t.entries[static_cast<size_t>(t.index)] = text;
        break;
      case wire::Navigate::Kind::Replace:
        if (t.index >= 0) {
          t.entries[static_cast<size_t>(t.index)] = text;
          t.kept.resize(t.entries.size());
          t.kept[static_cast<size_t>(t.index)] = {};
          break;
        }
        t.entries.push_back(text);
        t.kept.push_back({});
        t.index = static_cast<int>(t.entries.size()) - 1;
        break;
      case wire::Navigate::Kind::Traversal:
        if (info.entry >= 0 && info.entry < static_cast<int>(t.entries.size())) {
          t.index = info.entry;
          t.entries[static_cast<size_t>(t.index)] = text;
        }
        break;
    }
    t.kept.resize(t.entries.size());
    if (t.index >= 0) t.kept[static_cast<size_t>(t.index)].document = ++t.lastDocument;
  }
  if ((info.kind == wire::Navigate::Kind::New || info.kind == wire::Navigate::Kind::Replace) && Settings::Instance().Get("keepHistory") == "on") Library::Instance().Visit(text);
  if (!host->current) Swap(host);
  ApplySiteZoom(host);
  SetLoading(host->tab, false);
}

std::string Session::Impl::StateFor(uint32_t tab, int entry, const std::string& address) {
  std::lock_guard<std::mutex> lock(mutex);
  const auto found = tabs.find(tab);
  if (found == tabs.end() || entry < 0 || entry >= static_cast<int>(found->second.kept.size()) || found->second.entries[static_cast<size_t>(entry)] != address) return std::string();
  return found->second.kept[static_cast<size_t>(entry)].state;
}

// The page, or a frame of it, moved in its history without another document.
void Session::Impl::OnSameDocument(const std::shared_ptr<Host>& host, uint8_t what, int delta, const std::string& address, const std::string& state, uint32_t mover) {
  if (host->gone || host->chrome) return;
  const std::optional<url::Url> parsed = url::Parse(address);
  {
    std::lock_guard<std::mutex> lock(mutex);
    const auto found = tabs.find(host->tab);
    if (found == tabs.end() || found->second.current != host->id) return;
    TabState& t = found->second;
    if (t.index < 0 || t.index >= static_cast<int>(t.entries.size())) return;
    const TabState::Kept here = t.kept[static_cast<size_t>(t.index)];
    std::string text;
    if (mover == 0) {
      // (A document gives itself addresses of its own origin only: the browser does not take a page's word for another.)
      const std::optional<url::Url> now = url::Parse(t.entries[static_cast<size_t>(t.index)]);
      if (!parsed || SiteFor(*parsed) != host->site || !now || url::SerializeOrigin(*now) != url::SerializeOrigin(*parsed)) return;
      text = url::Serialize(*parsed);
    }
    if (what == 0) {
      // (An entry a frame makes is of the same page: its address and state are the ones that were there.)
      TabState::Kept made = mover == 0 ? TabState::Kept{here.document, state, 0} : TabState::Kept{here.document, here.state, mover};
      if (mover != 0) text = t.entries[static_cast<size_t>(t.index)];
      t.entries.resize(static_cast<size_t>(t.index + 1));
      t.kept.resize(static_cast<size_t>(t.index + 1));
      t.entries.push_back(text);
      t.kept.push_back(std::move(made));
      if (t.entries.size() > kMostEntries) {
        t.entries.erase(t.entries.begin());
        t.kept.erase(t.kept.begin());
      }
      t.index = static_cast<int>(t.entries.size()) - 1;
    } else if (what == 1) {
      if (mover != 0) return;
      t.kept[static_cast<size_t>(t.index)].state = state;
      if (t.entries[static_cast<size_t>(t.index)] == text) return;
      t.entries[static_cast<size_t>(t.index)] = text;
    } else {
      // Back by n: before the nth entry of the mover's counted from here. Forward by n: on the nth entry of the mover's after here.
      int to = t.index, left = delta < 0 ? -delta : delta;
      while (left > 0) {
        if (delta < 0) {
          if (to <= 0) return;
          if (t.kept[static_cast<size_t>(to)].mover == mover) --left;
          --to;
        } else {
          if (to + 1 >= static_cast<int>(t.entries.size())) return;
          ++to;
          if (t.kept[static_cast<size_t>(to)].mover == mover) --left;
        }
        if (t.kept[static_cast<size_t>(to)].document != here.document) return;
      }
      t.index = to;
      if (mover == 0) t.entries[static_cast<size_t>(to)] = text;
    }
  }
  if (mover == 0 && parsed && (what == 0 || what == 1) && Settings::Instance().Get("keepHistory") == "on") Library::Instance().Visit(url::Serialize(*parsed));
  PushState();
}

// The tab has the zoom that was chosen for the site it is on (100% where none was), and its page is told when that is not what it was.
void Session::Impl::ApplySiteZoom(const std::shared_ptr<Host>& host) {
  std::string base;
  double zoom = 1.0;
  bool changed = false;
  {
    std::lock_guard<std::mutex> lock(mutex);
    const auto found = tabs.find(host->tab);
    if (found == tabs.end()) return;
    TabState& t = found->second;
    const std::string address = t.index >= 0 && t.index < static_cast<int>(t.entries.size()) ? t.entries[static_cast<size_t>(t.index)] : "";
    const auto chosen = siteZoom.find(HostOf(address));
    zoom = chosen != siteZoom.end() ? chosen->second : DefaultZoomFor(address);
    if (zoom != t.zoom) {
      t.zoom = zoom;
      changed = true;
    }
    if (resize) base = *resize;
  }
  if (changed && !base.empty()) SendTo(*host, wire::ToRenderer::Resize, ZoomedGeometry(base, zoom));
  if (changed) PushState();
}

void Session::Impl::ChangeZoom(int step) {
  std::shared_ptr<Host> host;
  std::string base;
  double zoom = 1.0;
  {
    std::lock_guard<std::mutex> lock(mutex);
    TabState* t = ActiveTab();
    if (!t) return;
    size_t at = 0;
    for (size_t i = 0; i < std::size(kZoomLevels); ++i) {
      if (std::abs(kZoomLevels[i] - t->zoom) < std::abs(kZoomLevels[at] - t->zoom)) at = i;
    }
    if (step > 0 && at + 1 < std::size(kZoomLevels)) ++at;
    else if (step < 0 && at > 0) --at;
    const std::string address = t->index >= 0 && t->index < static_cast<int>(t->entries.size()) ? t->entries[static_cast<size_t>(t->index)] : "";
    const double usual = DefaultZoomFor(address);
    zoom = step == 0 ? usual : kZoomLevels[at];
    t->zoom = zoom;
    if (!HostOf(address).empty()) {
      if (zoom == usual) siteZoom.erase(HostOf(address));
      else siteZoom[HostOf(address)] = zoom;
    }
    const auto current = hosts.find(t->current);
    if (current != hosts.end()) host = current->second;
    if (resize) base = *resize;
  }
  if (host && !base.empty()) SendTo(*host, wire::ToRenderer::Resize, ZoomedGeometry(base, zoom));
  PushState();
}

void Session::Impl::GoToEntry(uint32_t tab, int entry) {
  std::string address;
  std::shared_ptr<Host> now;
  std::vector<std::pair<uint32_t, int>> steps;  // how the entry is reached from the current one, where both are of the document that is shown
  {
    std::lock_guard<std::mutex> lock(mutex);
    const auto found = tabs.find(tab);
    if (found == tabs.end() || entry < 0 || entry >= static_cast<int>(found->second.entries.size())) return;
    const TabState& t = found->second;
    address = t.entries[static_cast<size_t>(entry)];
    const auto host = hosts.find(t.current);
    if (host != hosts.end()) now = host->second;
    if (t.index >= 0 && t.index < static_cast<int>(t.kept.size()) && entry != t.index && !t.pending && t.kept[static_cast<size_t>(entry)].document == t.kept[static_cast<size_t>(t.index)].document) {
      // (Each step is undone, or done again, by whoever made it; steps of one that follow each other are one.)
      const auto step = [&](uint32_t mover, int by) {
        if (!steps.empty() && steps.back().first == mover) steps.back().second += by;
        else steps.emplace_back(mover, by);
      };
      for (int i = t.index; i > entry; --i) step(t.kept[static_cast<size_t>(i)].mover, -1);
      for (int i = t.index + 1; i <= entry; ++i) step(t.kept[static_cast<size_t>(i)].mover, 1);
    }
  }
  if (!steps.empty() && now && !now->gone) {
    net::ipc::Writer out;
    out.U32(static_cast<uint32_t>(steps.size()));
    for (const auto& [mover, by] : steps) {
      out.U32(mover);
      out.I32(by);
    }
    SendTo(*now, wire::ToRenderer::Traverse, out.bytes());
    return;
  }
  std::optional<url::Url> parsed = url::Parse(address);
  if (!parsed) return;
  SetLoading(tab, true);
  if (now && SiteFor(*parsed) == now->site) {
    net::ipc::Writer out;
    out.String(address);
    out.I32(entry);
    if ((parsed->scheme == "http" || parsed->scheme == "https") && now->tab_) now->tab_->AllowOrigin(url::SerializeOrigin(*parsed));  // (the renderer asks the network for it, through a service worker of the site or not)
    SendTo(*now, wire::ToRenderer::GoTo, out.bytes());
    return;
  }
  Host::Expected expected;
  expected.url = address;
  expected.kind = wire::Navigate::Kind::Traversal;
  expected.entry = entry;
  Transfer(tab, nullptr, 0, std::move(expected));
}

void Session::Impl::GoNew(uint32_t tab, const std::string& address) {
  std::optional<url::Url> parsed = url::Parse(address);
  if (!parsed) return;
  std::shared_ptr<Host> now;
  {
    std::lock_guard<std::mutex> lock(mutex);
    const auto found = tabs.find(tab);
    if (found == tabs.end()) return;
    const auto host = hosts.find(found->second.current);
    if (host != hosts.end()) now = host->second;
  }
  SetLoading(tab, true);
  if (now && SiteFor(*parsed) == now->site) {
    net::ipc::Writer out;
    out.String(url::Serialize(*parsed));
    out.I32(-1);
    if ((parsed->scheme == "http" || parsed->scheme == "https") && now->tab_) now->tab_->AllowOrigin(url::SerializeOrigin(*parsed));  // (the renderer asks the network for it, through a service worker of the site or not)
    SendTo(*now, wire::ToRenderer::GoTo, out.bytes());
    return;
  }
  Host::Expected expected;
  expected.url = url::Serialize(*parsed);
  Transfer(tab, nullptr, 0, std::move(expected));
}

void Session::Impl::OnHistoryGo(const std::shared_ptr<Host>& host, int delta) {
  if (host->gone || !host->current || (delta != -1 && delta != 1)) return;
  int target;
  {
    std::lock_guard<std::mutex> lock(mutex);
    const auto found = tabs.find(host->tab);
    if (found == tabs.end()) return;
    target = found->second.index + delta;
  }
  GoToEntry(host->tab, target);
}

// ---- Downloads ----

void Navigation::BeginDownload(const net::HttpResponseHead& head, const url::Url& finalUrl) {
  const std::string directory = DownloadDirectory();
  std::error_code error;
  std::filesystem::create_directories(directory, error);
  const std::string disposition = head.Header("content-disposition") ? std::string(*head.Header("content-disposition")) : "";
  const std::string suggested = FreePath(directory, DownloadName(disposition, finalUrl));
  // When the user is asked where it is to be kept, it comes into a file of its own in the meantime.
  const bool ask = Settings::Instance().AskWhereToSave() && session->events.askSave;
  const std::string path = ask ? FreePath(directory, std::filesystem::path(suggested).filename().string() + ".part") : suggested;
  file.open(path, std::ios::binary | std::ios::trunc);
  Session::Impl::Download record;
  record.url = url::Serialize(finalUrl);
  record.name = std::filesystem::path(suggested).filename().string();
  record.path = path;
  record.asking = ask;
  record.serial = serial;
  if (const auto length = head.Header("content-length")) record.total = static_cast<uint64_t>(std::strtoull(std::string(*length).c_str(), nullptr, 10));
  if (!file) {
    record.state = Session::Impl::Download::State::Failed;
  }
  {
    std::lock_guard<std::mutex> lock(session->mutex);
    record.id = session->nextDownload++;
    downloadId = record.id;
    session->downloads.push_back(record);
    if (session->downloads.size() > 30) session->downloads.erase(session->downloads.begin());
  }
  // The page that asked stays as it is; a renderer that was made for the address, and has no page, is let go of.
  if (target) {
    std::shared_ptr<Host> from = target;
    target = nullptr;
    net::ipc::Writer out;
    out.U32(id);
    session->SendTo(*from, wire::ToRenderer::NavTransferred, out.bytes());
    from->active.erase(id);
    from->infos.erase(id);
    session->AbandonPending(from);
  }
  session->PushState();
  if (ask && file) session->events.askSave(downloadId, suggested);
  if (!file) {
    handle.Cancel();
    Finish();
  }
}

void Session::Impl::AbandonPending(const std::shared_ptr<Host>& host) {
  if (host->gone) return;
  if (host->current) {
    // (The page stays: the address was a file.)
    SetLoading(host->tab, false);
    return;
  }
  const uint32_t tab = host->tab;
  Retire(host);
  bool empty = false;
  {
    std::lock_guard<std::mutex> lock(mutex);
    const auto found = tabs.find(tab);
    empty = found != tabs.end() && found->second.current == 0 && found->second.pending == 0;
  }
  if (!empty) {
    SetLoading(tab, false);
    return;
  }
  // (A tab that was made for a file has no page: it has the page of a new tab.)
  Host::Expected expected;
  expected.url = kNewTabAddress;
  Transfer(tab, nullptr, 0, std::move(expected));
}

void Session::Impl::DownloadProgress(uint32_t id, uint64_t received) {
  {
    std::lock_guard<std::mutex> lock(mutex);
    for (Download& d : downloads) {
      if (d.id == id) d.received = received;
    }
  }
  PushState();
}

void Session::Impl::FinishDownload(uint32_t id, Download::State state) {
  bool move = false;
  {
    std::lock_guard<std::mutex> lock(mutex);
    for (Download& d : downloads) {
      if (d.id == id) {
        d.state = state;
        if (state == Download::State::Done && d.total == 0) d.total = d.received;
        move = state == Download::State::Done && d.asking && !d.chosen.empty();
        if (state != Download::State::Done && d.asking) {
          std::error_code error;
          std::filesystem::remove(d.path, error);
        }
      }
    }
  }
  if (move) MoveChosen(id);
  PushState();
}

// The file that was kept aside while the user was asked goes to the place that was chosen.
void Session::Impl::MoveChosen(uint32_t id) {
  std::string from, to;
  {
    std::lock_guard<std::mutex> lock(mutex);
    for (Download& d : downloads) {
      if (d.id == id && d.asking && !d.chosen.empty()) {
        from = d.path;
        to = d.chosen;
      }
    }
  }
  if (from.empty()) return;
  std::error_code error;
  std::filesystem::create_directories(std::filesystem::path(to).parent_path(), error);
  std::filesystem::rename(from, to, error);
  if (error) {
    // (Another disk: copied, and the one that was aside taken away.)
    std::filesystem::copy_file(from, to, std::filesystem::copy_options::overwrite_existing, error);
    if (!error) std::filesystem::remove(from);
  }
  std::lock_guard<std::mutex> lock(mutex);
  for (Download& d : downloads) {
    if (d.id == id) {
      if (error) {
        d.state = Download::State::Failed;
      } else {
        d.path = to;
        d.name = std::filesystem::path(to).filename().string();
        d.asking = false;
      }
    }
  }
}

// ---- The interface ----

namespace {
std::string JsonString(const std::string& text) {
  std::string out = "\"";
  for (unsigned char c : text) {
    if (c == '"' || c == '\\') { out += '\\'; out += static_cast<char>(c); }
    else if (c < 0x20) { char b[8]; std::snprintf(b, sizeof b, "\\u%04x", c); out += b; }
    else out += static_cast<char>(c);
  }
  return out + "\"";
}
}  // namespace

void IconFetch::OnEnd() {
  std::string lower;
  for (char c : type.substr(0, type.find(';'))) lower += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  while (!lower.empty() && lower.back() == ' ') lower.pop_back();
  const bool image = lower.rfind("image/", 0) == 0 || lower == "application/octet-stream" || lower.empty();
  if (status != 200 || tooLarge || body.empty() || !image) return Done("");
  Done("data:" + (lower.rfind("image/", 0) == 0 ? lower : std::string("image/x-icon")) + ";base64," + Base64(body));
}

void IconFetch::Done(const std::string& data) {
  const std::string key = address;
  const std::string text = data;
  session->services.Post([impl = session->shared_from_this(), key, text, self = this] {
    // (What is kept is for the next tab that has the same icon; a miss is kept too, so that a site with none is not asked again and again.)
    if (impl->icons.size() > 96) impl->icons.clear();
    impl->icons[key] = text;
    const auto waiting = impl->iconsWaiting.find(key);
    if (waiting != impl->iconsWaiting.end()) {
      if (!text.empty()) {
        for (uint32_t tab : waiting->second) impl->PushIcon(tab, key, text);
      }
      impl->iconsWaiting.erase(waiting);
    }
    impl->iconFetches.erase(std::remove_if(impl->iconFetches.begin(), impl->iconFetches.end(), [self](const std::shared_ptr<IconFetch>& f) { return f.get() == self; }), impl->iconFetches.end());
  });
}

void Session::Impl::OnFavicon(const std::shared_ptr<Host>& host, const std::string& address) {
  if (host->gone || !host->current || host->chrome) return;
  std::optional<url::Url> parsed = url::Parse(address);
  if (!parsed || (parsed->scheme != "http" && parsed->scheme != "https")) return;
  const std::string key = url::Serialize(*parsed);
  const auto kept = icons.find(key);
  if (kept != icons.end()) {
    if (!kept->second.empty()) PushIcon(host->tab, key, kept->second);
    return;
  }
  auto& waiting = iconsWaiting[key];
  const bool started = !waiting.empty();
  if (std::find(waiting.begin(), waiting.end(), host->tab) == waiting.end()) waiting.push_back(host->tab);
  if (started) return;
  auto fetch = std::make_shared<IconFetch>();
  fetch->session = this;
  fetch->address = key;
  iconFetches.push_back(fetch);
  // Asked as a page asks for a picture: what a server may see of who asks, and from where.
  net::FetchOptions options;
  std::optional<url::Url> page;
  {
    std::lock_guard<std::mutex> lock(mutex);
    const auto found = tabs.find(host->tab);
    if (found != tabs.end() && found->second.index >= 0 && found->second.index < static_cast<int>(found->second.entries.size())) page = url::Parse(found->second.entries[static_cast<size_t>(found->second.index)]);
  }
  options.headers.emplace_back("Accept", "image/webp,image/png,image/svg+xml,image/*,*/*;q=0.8");
  if (page && (page->scheme == "http" || page->scheme == "https")) {
    if (const auto referer = net::RefererFor("", *page, *parsed)) options.headers.emplace_back("Referer", *referer);
    if (parsed->scheme == "https" || (parsed->host && (*parsed->host == "localhost" || *parsed->host == "[::1]" || parsed->host->starts_with("127.")))) {
      const char* site = url::SerializeOrigin(*page) == url::SerializeOrigin(*parsed) ? "same-origin" : page->scheme == parsed->scheme && url::SiteOf(*page) == url::SiteOf(*parsed) ? "same-site" : "cross-site";
      options.headers.emplace_back("Sec-Fetch-Dest", "image");
      options.headers.emplace_back("Sec-Fetch-Mode", "no-cors");
      options.headers.emplace_back("Sec-Fetch-Site", site);
      options.headers.emplace_back("Priority", "u=3, i");
    }
  }
  fetch->handle = services.Fetch(*parsed, *fetch, std::move(options));
}

void Session::Impl::PushIcon(uint32_t tab, const std::string& address, const std::string& data) {
  std::string page;
  {
    std::lock_guard<std::mutex> lock(mutex);
    const auto found = tabs.find(tab);
    if (found == tabs.end()) return;
    const TabState& t = found->second;
    if (t.index >= 0 && t.index < static_cast<int>(t.entries.size())) page = t.entries[static_cast<size_t>(t.index)];
  }
  Library::Instance().Icon(page, data);
  std::shared_ptr<Host> bar = Find(chromeId.load());
  if (!bar || bar->gone) return;
  SendTo(*bar, wire::ToRenderer::UiState, "{\"icon\":{\"tab\":" + std::to_string(tab) + ",\"url\":" + JsonString(address) + ",\"data\":" + JsonString(data) + "}}");
}

void Session::Impl::StartChrome(const std::string& geometry, const std::string& address) {
  // (An interface that is there is let go: the window has another layout of it.)
  if (std::shared_ptr<Host> before = Find(chromeId.load())) {
    chromeId.store(0);
    Retire(before);
  }
  std::shared_ptr<Host> host = StartHost(0, address, address, std::nullopt, true);
  if (!host) return;
  SendTo(*host, wire::ToRenderer::Resize, geometry);
  chromeId.store(host->id);
}

void Session::Impl::OnChromeNavigate(const std::shared_ptr<Host>& host, const wire::Navigate& request) {
  // The interface's process is given its one document, from the browser's own memory, and nothing else: it has no network to ask for more.
  if (request.url != host->site || !IsInterfaceAddress(request.url)) return NavError(*host, request.id, "the interface may not go anywhere");
  Serve(*host, request.id, request.url, request.url == kSideTabsAddress ? SideTabsDocument() : request.url == kSidebarAddress ? SidebarDocument() : ChromeDocument());
}

void Session::Impl::OnInternalNavigate(const std::shared_ptr<Host>& host, const wire::Navigate& request) {
  host->active.insert(request.id);
  const std::optional<url::Url> parsed = url::Parse(request.url);
  const std::string where = parsed ? url::Serialize(*parsed) : "";
  if (where == kSettingsAddress) Serve(*host, request.id, kSettingsAddress, SettingsDocument());
  else if (where == kDownloadsAddress) Serve(*host, request.id, kDownloadsAddress, DownloadsDocument());
  else if (where == kTaskManagerAddress) Serve(*host, request.id, kTaskManagerAddress, TaskManagerDocument());
  else Serve(*host, request.id, kNewTabAddress, NewTabDocument());
  host->active.erase(request.id);
}

void Session::Impl::Serve(Host& host, uint32_t id, const std::string& address, const std::string& document) {
  net::ipc::Writer head;
  wire::Write(head, wire::NavHead{id, 200, "text/html; charset=utf-8", address});
  SendTo(host, wire::ToRenderer::NavHead, head.bytes());
  net::ipc::Writer body;
  body.U32(id);
  body.String(document);
  SendTo(host, wire::ToRenderer::NavBody, body.bytes());
  net::ipc::Writer end;
  end.U32(id);
  SendTo(host, wire::ToRenderer::NavEnd, end.bytes());
}

void Session::Impl::SetLoading(uint32_t tab, bool value) {
  {
    std::lock_guard<std::mutex> lock(mutex);
    const auto found = tabs.find(tab);
    if (found != tabs.end()) found->second.loading = value;
  }
  PushState();
}

// The downloads as a list in JSON, the newest first, `most` of them (the lock is held).
std::string Session::Impl::DownloadsJsonLocked(size_t most) {
  std::string json = "[";
  bool first = true;
  size_t count = 0;
  for (auto it = downloads.rbegin(); it != downloads.rend() && count < most; ++it, ++count) {
    if (!first) json += ",";
    first = false;
    const char* state = it->state == Download::State::Running ? "running" : it->state == Download::State::Done ? "done" : it->state == Download::State::Failed ? "failed" : "cancelled";
    json += "{\"id\":" + std::to_string(it->id) + ",\"name\":" + JsonString(it->name) + ",\"url\":" + JsonString(it->url) + ",\"received\":" + std::to_string(it->received) + ",\"total\":" + std::to_string(it->total) +
            ",\"state\":\"" + state + "\",\"asking\":" + (it->asking && it->chosen.empty() ? "true" : "false") + "}";
  }
  return json + "]";
}

// Whether a renderer of the tab has sound playing (under the lock).
bool Session::Impl::TabSoundsLocked(uint32_t tab) const {
  for (uint32_t host : soundingHosts) {
    const auto found = hosts.find(host);
    if (found != hosts.end() && !found->second->gone && found->second->tab == tab) return true;
  }
  return false;
}

// The MIME type a file is given by its name's ending ("" where it is not one of the common ones, as browsers say).
static std::string TypeOfFileName(std::string ending) {
  for (char& c : ending) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  static const std::map<std::string, std::string> kTypes = {
      {".jpg", "image/jpeg"}, {".jpeg", "image/jpeg"}, {".png", "image/png"}, {".gif", "image/gif"}, {".webp", "image/webp"}, {".avif", "image/avif"}, {".svg", "image/svg+xml"},
      {".bmp", "image/bmp"}, {".ico", "image/vnd.microsoft.icon"}, {".heic", "image/heic"}, {".pdf", "application/pdf"}, {".txt", "text/plain"}, {".csv", "text/csv"}, {".md", "text/markdown"},
      {".html", "text/html"}, {".css", "text/css"}, {".js", "text/javascript"}, {".json", "application/json"}, {".xml", "text/xml"}, {".zip", "application/zip"}, {".gz", "application/gzip"},
      {".mp4", "video/mp4"}, {".webm", "video/webm"}, {".mov", "video/quicktime"}, {".mkv", "video/x-matroska"}, {".mp3", "audio/mpeg"}, {".wav", "audio/wav"}, {".ogg", "audio/ogg"},
      {".m4a", "audio/mp4"}, {".flac", "audio/flac"}, {".doc", "application/msword"}, {".docx", "application/vnd.openxmlformats-officedocument.wordprocessingml.document"},
      {".xls", "application/vnd.ms-excel"}, {".xlsx", "application/vnd.openxmlformats-officedocument.spreadsheetml.sheet"}, {".ppt", "application/vnd.ms-powerpoint"},
      {".pptx", "application/vnd.openxmlformats-officedocument.presentationml.presentation"}, {".wasm", "application/wasm"}};
  const auto found = kTypes.find(ending);
  return found == kTypes.end() ? std::string() : found->second;
}

void Session::Impl::ReplyDialog(uint32_t hostId, uint32_t request, bool ok, const std::string& text) {
  const std::shared_ptr<Host> host = Find(hostId);
  if (!host || host->gone) return;
  net::ipc::Writer out;
  out.U32(request);
  out.Bool(ok);
  out.String(text);
  SendTo(*host, wire::ToRenderer::DialogReply, out.bytes());
}

void Session::Impl::OnDialog(const std::shared_ptr<Host>& host, uint32_t request, wire::DialogKind kind, const std::string& text, const std::string& value) {
  if (host->gone || host->chrome) return;
  if (kind == wire::DialogKind::OpenOpener) {
    if (!MayOpen(*host, text)) return ReplyDialog(host->id, request, false, "0");
    const uint32_t tab = NewTab(text, true);
    openings[tab] = Opening{host->tab, value};
    services.CopyStorageSession(host->tab, tab);  // (before its page can ask: the storage does one thing at a time)
    return ReplyDialog(host->id, request, true, std::to_string(tab));
  }
  if (kind == wire::DialogKind::Opener) {
    const auto found = openings.find(host->tab);
    return ReplyDialog(host->id, request, true, std::to_string(found == openings.end() ? 0 : found->second.opener));
  }
  const bool permission = kind == wire::DialogKind::Permission || kind == wire::DialogKind::PermissionState;
  const std::shared_ptr<Host> bar = Find(chromeId.load());
  Dialog dialog;
  dialog.host = host->id;
  dialog.request = request;
  dialog.tab = host->tab;
  dialog.kind = kind;
  dialog.text = text;
  dialog.value = value;
  std::string decided;
  bool microphoneAllowed = false;
  size_t waiting = 0;
  {
    std::lock_guard<std::mutex> lock(mutex);
    // (The address is the one the browser has for the tab: the page is not asked who it is.)
    const auto tab = tabs.find(host->tab);
    if (tab != tabs.end() && tab->second.index >= 0 && tab->second.index < static_cast<int>(tab->second.entries.size())) {
      if (const std::optional<url::Url> at = url::Parse(tab->second.entries[static_cast<size_t>(tab->second.index)])) dialog.origin = url::SerializeOrigin(*at);
    }
    const std::string asked = kind == wire::DialogKind::Position ? std::string("geolocation") : kind == wire::DialogKind::ClipboardRead ? std::string("clipboard-read")
                              : kind == wire::DialogKind::OpenCamera || kind == wire::DialogKind::Devices ? std::string("camera")
                              : kind == wire::DialogKind::OpenMicrophone ? std::string("microphone") : text;
    if (permission || kind == wire::DialogKind::Position || kind == wire::DialogKind::ClipboardRead || kind == wire::DialogKind::OpenCamera || kind == wire::DialogKind::Devices || kind == wire::DialogKind::OpenMicrophone) {
      const auto found = permissions.find(dialog.origin + "\t" + asked);
      if (found != permissions.end()) decided = found->second;
    }
    for (const Dialog& d : dialogs) waiting += d.host == host->id;
    if (kind == wire::DialogKind::Devices) {
      const auto found = permissions.find(dialog.origin + "\tmicrophone");
      microphoneAllowed = found != permissions.end() && found->second == "granted";
    }
  }
  if (kind == wire::DialogKind::OpenCamera) {
    // (The browser's own record says whether it may be used.)
    if (decided != "granted" || !events.openCamera) return ReplyDialog(host->id, request, false, "NotAllowedError");
    return events.openCamera(host->id, request, text);
  }
  if (kind == wire::DialogKind::OpenMicrophone) {
    if (decided != "granted" || !events.openMicrophone) return ReplyDialog(host->id, request, false, "NotAllowedError");
    return events.openMicrophone(host->id, request, text);
  }
  if (kind == wire::DialogKind::Devices) {
    if (!events.listDevices) return ReplyDialog(host->id, request, true, "");
    return events.listDevices(host->id, request, decided == "granted", microphoneAllowed);
  }
  if (kind == wire::DialogKind::ClipboardRead) {
    // (Allowed for the origin by the browser's own record, and of the page in front: not of one in the background.)
    if (decided != "granted" || host->id != shownHost.load() || !events.readClipboard) return ReplyDialog(host->id, request, false, "");
    return events.readClipboard(host->id, request);
  }
  if (kind == wire::DialogKind::PickFiles) {
    // (One dialog for a page at a time; none where there is no one to pick.)
    const bool open = std::any_of(picking.begin(), picking.end(), [&](const auto& p) { return p.first == host->id; });
    if (open || !events.pickFiles) return FilesPicked(host->id, request, {});
    picking.emplace(host->id, request);
    return events.pickFiles(host->id, request, text, value == "multiple");
  }
  if (kind == wire::DialogKind::Position) {
    // (The browser's own record says whether it may be told: not the page's process.)
    if (decided != "granted") return ReplyDialog(host->id, request, false, "1 User denied Geolocation");
    if (!locator) return ReplyDialog(host->id, request, false, "2 There is no location service.");
    return locator([self = weak_from_this(), id = host->id, request](bool ok, std::string answer) {
      const std::shared_ptr<Impl> impl = self.lock();
      if (!impl) return;
      std::lock_guard<std::mutex> lock(impl->mutex);
      if (!impl->closing) impl->services.Post([impl, id, request, ok, answer = std::move(answer)] { impl->ReplyDialog(id, request, ok, answer); });
    });
  }
  if (kind == wire::DialogKind::PermissionState || (kind == wire::DialogKind::Permission && !decided.empty())) return ReplyDialog(host->id, request, true, decided.empty() ? "prompt" : decided);
  // Nothing to show it in (or a page that does nothing but ask): an alert is taken as read, anything else as no.
  if (!bar || bar->gone || !dialogsShown.load() || waiting >= 16 || (permission && (dialog.origin.empty() || dialog.origin == "null"))) {
    return ReplyDialog(host->id, request, kind == wire::DialogKind::Alert, permission ? "prompt" : "");
  }
  {
    std::lock_guard<std::mutex> lock(mutex);
    dialog.id = nextDialog++;
    dialogs.push_back(std::move(dialog));
  }
  PushState();
}

void Session::Impl::FilesPicked(uint32_t hostId, uint32_t request, const std::vector<std::string>& paths, int x, int y) {
  picking.erase({hostId, request});
  const std::shared_ptr<Host> host = Find(hostId);
  if (!host || host->gone) return;
  const auto send = [&](wire::PickedPart part, const std::function<void(net::ipc::Writer&)>& fill) {
    net::ipc::Writer out;
    out.U32(request);
    out.U8(static_cast<uint8_t>(part));
    fill(out);
    SendTo(*host, wire::ToRenderer::Picked, out.bytes());
  };
  uint64_t total = 0;
  bool any = false;
  std::string piece(wire::kPickedPiece, '\0');
  for (const std::string& path : paths) {
    std::error_code error;
    const std::filesystem::path file(path);
    const uint64_t size = std::filesystem::file_size(file, error);
    std::ifstream in(file, std::ios::binary);
    if (error || !in || size > wire::kMaxPicked - total) {
      std::fprintf(stderr, "not given to the page (cannot be read, or too large): %s\n", path.c_str());
      continue;
    }
    total += size;
    any = true;
    const auto changed = std::filesystem::last_write_time(file, error);
    const auto since = std::chrono::duration_cast<std::chrono::milliseconds>(
        (changed - std::filesystem::file_time_type::clock::now()) + std::chrono::system_clock::now().time_since_epoch()).count();
    const std::u8string name = file.filename().u8string();
    send(wire::PickedPart::File, [&](net::ipc::Writer& out) {
      out.String(std::string(name.begin(), name.end()));
      out.String(TypeOfFileName(file.extension().string()));
      out.U64(static_cast<uint64_t>(std::max<int64_t>(0, since)));
    });
    while (in) {
      in.read(piece.data(), static_cast<std::streamsize>(piece.size()));
      const size_t got = static_cast<size_t>(in.gcount());
      if (got > 0) send(wire::PickedPart::Bytes, [&](net::ipc::Writer& out) { out.String(piece.substr(0, got)); });
    }
  }
  send(wire::PickedPart::End, [&](net::ipc::Writer& out) {
    out.Bool(any);
    out.I32(x);
    out.I32(y);
  });
}

void Session::Impl::AnswerDialog(uint32_t id, bool ok, const std::string& text) {
  std::vector<Dialog> answered;
  std::string state;
  {
    std::lock_guard<std::mutex> lock(mutex);
    const auto found = std::find_if(dialogs.begin(), dialogs.end(), [id](const Dialog& d) { return d.id == id; });
    if (found == dialogs.end()) return;
    const Dialog first = *found;
    if (first.kind == wire::DialogKind::Permission) {
      state = ok ? "granted" : "denied";
      permissions[first.origin + "\t" + first.text] = state;
      WritePermissionsLocked();
      // (The same question asked again meanwhile has the same answer.)
      for (const Dialog& d : dialogs) if (d.kind == first.kind && d.origin == first.origin && d.text == first.text) answered.push_back(d);
    } else {
      answered.push_back(first);
    }
    std::erase_if(dialogs, [&](const Dialog& d) { return std::any_of(answered.begin(), answered.end(), [&](const Dialog& a) { return a.id == d.id; }); });
  }
  for (const Dialog& d : answered) ReplyDialog(d.host, d.request, ok, d.kind == wire::DialogKind::Permission ? state : text.substr(0, wire::kMaxDialogText));
  PushState();
}

void Session::Impl::WritePermissionsLocked() {
  if (permissionsFile.empty()) return;
  std::ofstream out(permissionsFile, std::ios::trunc);
  for (const auto& [key, decided] : permissions) out << key << '\t' << decided << '\n';
}

// The user goes elsewhere: what a page of the tab waits on is told no, and nothing is remembered.
void Session::Impl::CancelDialogs(uint32_t tab) {
  std::vector<Dialog> cancelled;
  {
    std::lock_guard<std::mutex> lock(mutex);
    for (const Dialog& d : dialogs) if (d.tab == tab) cancelled.push_back(d);
    std::erase_if(dialogs, [tab](const Dialog& d) { return d.tab == tab; });
  }
  if (cancelled.empty()) return;
  for (const Dialog& d : cancelled) ReplyDialog(d.host, d.request, false, d.kind == wire::DialogKind::Permission ? "prompt" : "");
  PushState();
}

void Session::Impl::PushState() {
  // The page of the downloads is told them all, whether there is an interface or not.
  std::vector<std::shared_ptr<Host>> pages;
  std::string everything;
  {
    std::lock_guard<std::mutex> lock(mutex);
    for (auto& [id, host] : hosts) {
      if (!host->gone && host->site == std::string("solar:") + kDownloadsAddress) pages.push_back(host);
    }
    if (!pages.empty()) everything = "{\"downloads\":" + DownloadsJsonLocked(200) + "}";
  }
  for (auto& page : pages) SendTo(*page, wire::ToRenderer::UiState, everything);
  if (Settings::Instance().Get("restore") == "on") {
    std::vector<std::string> open;
    size_t front = 0;
    {
      std::lock_guard<std::mutex> lock(mutex);
      for (uint32_t id : order) {
        const TabState& t = tabs.at(id);
        if (t.index < 0 || t.index >= static_cast<int>(t.entries.size())) continue;
        const std::string& address = t.entries[static_cast<size_t>(t.index)];
        // (A file of the disk is not opened again by itself: a start for a file is what lets pages go to files.)
        if (address.rfind("http://", 0) != 0 && address.rfind("https://", 0) != 0 && address.rfind("solar://", 0) != 0) continue;
        if (id == active) front = open.size();
        const auto g = groups.find(t.group);
        std::string line = address + "\t" + (t.pinned ? "1" : "0") + "\t" + std::to_string(t.group);
        if (g != groups.end()) line += "\t" + g->second.name + "\t" + std::to_string(g->second.color) + "\t" + (g->second.collapsed ? "1" : "0");
        open.push_back(line);
      }
    }
    if (!open.empty()) Library::Instance().SaveTabs(open, front);
  } else {
    Library::Instance().ForgetTabs();
  }
  std::shared_ptr<Host> bar = Find(chromeId.load());
  if (!bar || bar->gone) return;
  std::string json;
  {
    std::lock_guard<std::mutex> lock(mutex);
    const auto addressOf = [](const TabState& t) { return t.index >= 0 && t.index < static_cast<int>(t.entries.size()) ? t.entries[static_cast<size_t>(t.index)] : std::string(); };
    json = "{\"tabs\":[";
    bool first = true;
    for (uint32_t id : order) {
      const TabState& t = tabs.at(id);
      if (!first) json += ",";
      first = false;
      json += "{\"id\":" + std::to_string(id) + ",\"group\":" + std::to_string(t.group) + ",\"title\":" + JsonString(t.title) + ",\"url\":" + JsonString(addressOf(t)) + ",\"loading\":" + (t.loading ? "true" : "false") + ",\"pinned\":" + (t.pinned ? "true" : "false") + ",\"audible\":" + (TabSoundsLocked(id) ? "true" : "false") + ",\"camera\":" + (capturing.count(t.current) && capturing.at(t.current).first ? "true" : "false") + ",\"microphone\":" + (capturing.count(t.current) && capturing.at(t.current).second ? "true" : "false") + "}";
    }
    json += "],\"groups\":[";
    first = true;
    for (const auto& [id, g] : groups) {
      if (!first) json += ",";
      first = false;
      json += "{\"id\":" + std::to_string(id) + ",\"name\":" + JsonString(g.name) + ",\"color\":" + std::to_string(g.color) + ",\"collapsed\":" + (g.collapsed ? "true" : "false") + "}";
    }
    json += "],\"active\":" + std::to_string(active);
    json += ",\"tabsAt\":" + JsonString(Settings::Instance().Get("tabs")) + ",\"side\":" + JsonString(Settings::Instance().Get("tabSide"));
    // (null where there is nothing to mark: the browser's own pages.)
    if (const TabState* marked = ActiveTab()) {
      const std::string here = addressOf(*marked);
      const bool markable = here.rfind("http://", 0) == 0 || here.rfind("https://", 0) == 0 || here.rfind("file:", 0) == 0;
      json += std::string(",\"bookmarked\":") + (!markable ? "null" : Library::Instance().Bookmarked(here) ? "true" : "false");
    }
    if (const TabState* t = ActiveTab()) {
      json += ",\"url\":" + JsonString(addressOf(*t)) + ",\"title\":" + JsonString(t->title) + ",\"back\":" + (t->index > 0 ? "true" : "false") + ",\"forward\":" + (t->index + 1 < static_cast<int>(t->entries.size()) ? "true" : "false") +
              ",\"loading\":" + (t->loading ? "true" : "false");
    }
    json += ",\"downloads\":" + DownloadsJsonLocked(8);
    // (The first of what the page in front asks, and that of the host which is still there.)
    const auto asks = std::find_if(dialogs.begin(), dialogs.end(), [this](const Dialog& d) { return d.tab == active && hosts.count(d.host); });
    if (asks == dialogs.end()) {
      json += ",\"dialog\":null";
    } else {
      json += ",\"dialog\":{\"id\":" + std::to_string(asks->id) + ",\"kind\":" + std::to_string(static_cast<int>(asks->kind)) + ",\"origin\":" + JsonString(asks->origin) +
              ",\"text\":" + JsonString(asks->text) + ",\"value\":" + JsonString(asks->value) + "}";
    }
    // (The print panel is of the page in front: another one in front closes it.)
    if (printing.host && printing.host != shownHost.load()) printing = Printing{};
    const auto drm = drmNotices.find(active);
    json += drm != drmNotices.end() ? ",\"drm\":" + JsonString(drm->second) : std::string(",\"drm\":null");
    json += printing.host ? ",\"print\":{\"id\":" + std::to_string(printing.id) + ",\"origin\":" + JsonString(printing.origin) + "}" : std::string(",\"print\":null");
    if (const TabState* t = ActiveTab()) json += ",\"zoom\":" + std::to_string(static_cast<int>(std::lround(t->zoom * 100)));
    json += std::string(",\"controls\":") + (windowControls ? "true" : "false") + ",\"maximized\":" + (maximized ? "true" : "false") + "}";
  }
  SendTo(*bar, wire::ToRenderer::UiState, json);
}

// ---- Session ----

Session::Session(BrowserServices& services, Launcher launcher, Events events, bool allowFiles) : impl_(std::make_shared<Impl>(services, std::move(launcher), std::move(events), allowFiles)) {}

Session::~Session() { Close(); }

uint32_t Session::current() const { return impl_->shownHost.load(); }

void Session::Open(const std::string& address) {
  impl_->services.Post([impl = impl_, address] {
    if (!url::Parse(address)) return;
    impl->NewTab(address, true);
  });
}

void Session::NewTab(const std::string& address) {
  impl_->services.Post([impl = impl_, address] { impl->NewTab(address, true); });
}

void Session::ShowPage(const std::string& address) {
  impl_->services.Post([impl = impl_, address] {
    uint32_t found = 0;
    {
      std::lock_guard<std::mutex> lock(impl->mutex);
      for (uint32_t id : impl->order) {
        const Impl::TabState& t = impl->tabs.at(id);
        if (t.index >= 0 && t.index < static_cast<int>(t.entries.size()) && t.entries[static_cast<size_t>(t.index)] == address) found = id;
      }
    }
    if (found) impl->Activate(found);
    else impl->NewTab(address, true);
  });
}

void Session::ShowSettings(const std::string& section) {
  impl_->services.Post([impl = impl_, section] {
    uint32_t found = 0, host = 0;
    {
      std::lock_guard<std::mutex> lock(impl->mutex);
      for (uint32_t id : impl->order) {
        const Impl::TabState& t = impl->tabs.at(id);
        if (t.index >= 0 && t.index < static_cast<int>(t.entries.size()) && t.entries[static_cast<size_t>(t.index)] == kSettingsAddress) {
          found = id;
          host = t.current;
        }
      }
      if (!found) impl->settingsSection = section;  // (asked for by the page when it has come)
    }
    if (!found) {
      impl->NewTab(kSettingsAddress, true);
      return;
    }
    impl->Activate(found);
    const auto there = impl->hosts.find(host);
    if (there != impl->hosts.end()) impl->SendTo(*there->second, wire::ToRenderer::UiState, "{\"page\":\"" + section + "\"}");
  });
}

std::string Session::TakeSettingsSection() {
  std::lock_guard<std::mutex> lock(impl_->mutex);
  std::string section;
  section.swap(impl_->settingsSection);
  return section;
}

void Session::ToggleBookmark() {
  impl_->services.Post([impl = impl_] {
    {
      std::lock_guard<std::mutex> lock(impl->mutex);
      const Impl::TabState* t = impl->ActiveTab();
      if (!t || t->index < 0 || t->index >= static_cast<int>(t->entries.size())) return;
      Library::Instance().ToggleBookmark(t->entries[static_cast<size_t>(t->index)], t->title);
    }
    impl->PushState();
  });
}

void Session::Restore(const std::vector<std::string>& addresses, size_t front) {
  impl_->services.Post([impl = impl_, addresses, front] {
    std::map<std::string, uint32_t> made;  // the groups as they were named in the file
    for (size_t i = 0; i < addresses.size(); ++i) {
      std::vector<std::string> field(1);
      for (const char c : addresses[i]) {
        if (c == '\t') field.emplace_back();
        else field.back() += c;
      }
      if (!url::Parse(field[0])) continue;
      const uint32_t tab = impl->NewTab(field[0], i == front);
      std::lock_guard<std::mutex> lock(impl->mutex);
      const auto found = impl->tabs.find(tab);
      if (found == impl->tabs.end()) continue;
      found->second.pinned = field.size() > 1 && field[1] == "1";
      if (field.size() > 5 && field[2] != "0") {
        uint32_t& group = made[field[2]];
        if (!group) {
          group = impl->nextGroup++;
          impl->groups[group] = {field[3], std::clamp(std::atoi(field[4].c_str()), 0, 5), field[5] == "1"};
        }
        found->second.group = group;
      }
    }
    impl->PushState();
  });
}

std::string Session::PermissionsJson() const {
  std::lock_guard<std::mutex> lock(impl_->mutex);
  std::string json = "{\"permissions\":[";
  bool first = true;
  for (const auto& [key, state] : impl_->permissions) {
    const size_t tab = key.find('\t');
    if (tab == std::string::npos || (state != "granted" && state != "denied")) continue;
    const std::string origin = key.substr(0, tab);
    if (!first) json += ",";
    first = false;
    json += "{\"origin\":" + JsonString(origin) + ",\"host\":" + JsonString(HostOf(origin)) + ",\"what\":" + JsonString(key.substr(tab + 1)) + ",\"state\":" + JsonString(state) + "}";
  }
  return json + "]}";
}

void Session::RemovePermission(const std::string& origin, const std::string& what) {
  std::lock_guard<std::mutex> lock(impl_->mutex);
  if (impl_->permissions.erase(origin + "\t" + what)) impl_->WritePermissionsLocked();
}

void Session::DefaultZoomChanged() {
  impl_->services.Post([impl = impl_] {
    std::vector<std::shared_ptr<Host>> shown;
    {
      std::lock_guard<std::mutex> lock(impl->mutex);
      for (uint32_t id : impl->order) {
        const auto host = impl->hosts.find(impl->tabs.at(id).current);
        if (host != impl->hosts.end()) shown.push_back(host->second);
      }
    }
    for (const auto& host : shown) impl->ApplySiteZoom(host);
  });
}

void Session::ClearData(const std::string& what) {
  impl_->services.Post([impl = impl_, what] {
    const bool all = what == "reset";
    if (all || what == "history") {
      Library::Instance().ClearHistory();
      Library::Instance().ForgetTabs();
    }
    if (all || what == "bookmarks") Library::Instance().ClearBookmarks();
    if (all || what == "cookies") impl->services.ClearCookies();
    if (all || what == "sitedata") impl->services.ClearSiteData();
    if (all) {
      {
        std::lock_guard<std::mutex> lock(impl->mutex);
        impl->permissions.clear();
        impl->siteZoom.clear();
        if (!impl->permissionsFile.empty()) std::remove(impl->permissionsFile.c_str());
      }
      Settings::Instance().Reset();
    }
    impl->PushState();
  });
}

void Session::CloseTab(uint32_t tab) {
  impl_->services.Post([impl = impl_, tab] {
    {
      std::lock_guard<std::mutex> lock(impl->mutex);
      if (!impl->tabs.count(tab)) return;
    }
    impl->CloseTab(tab);
    bool none;
    {
      std::lock_guard<std::mutex> lock(impl->mutex);
      none = impl->tabs.empty();
    }
    // (The last tab closed is the window: nothing is left to show.)
    if (none) impl->events.gone(0, true);
  });
}

void Session::Activate(uint32_t tab) {
  impl_->services.Post([impl = impl_, tab] { impl->Activate(tab); });
}

uint32_t Session::activeTab() const {
  std::lock_guard<std::mutex> lock(impl_->mutex);
  return impl_->active;
}

void Session::MoveTab(uint32_t tab, size_t index) {
  impl_->services.Post([impl = impl_, tab, index] {
    {
      std::lock_guard<std::mutex> lock(impl->mutex);
      const auto where = std::find(impl->order.begin(), impl->order.end(), tab);
      if (where == impl->order.end()) return;
      const auto found = impl->tabs.find(tab);
      const bool pinned = found != impl->tabs.end() && found->second.pinned;
      size_t pins = 0;
      for (uint32_t other : impl->order) {
        const auto o = impl->tabs.find(other);
        if (other != tab && o != impl->tabs.end() && o->second.pinned) ++pins;
      }
      impl->order.erase(where);
      // (The pinned tabs are the first ones: a tab stays on its own side of them.)
      const size_t place = pinned ? std::min(index, pins) : std::clamp(index, pins, impl->order.size());
      const size_t at = std::min(place, impl->order.size());
      impl->order.insert(impl->order.begin() + static_cast<std::ptrdiff_t>(at), tab);
      // A tab dragged between two of a group is in it; one dragged away from its group's tabs has left it.
      Impl::TabState& moved = found->second;
      const uint32_t left = at > 0 ? impl->tabs.at(impl->order[at - 1]).group : 0, right = at + 1 < impl->order.size() ? impl->tabs.at(impl->order[at + 1]).group : 0;
      const bool alone = std::none_of(impl->tabs.begin(), impl->tabs.end(), [&](const auto& t) { return t.first != tab && t.second.group == moved.group; });
      if (left && left == right) moved.group = left;
      else if (moved.group != left && moved.group != right && !alone) moved.group = 0;
      impl->DropEmptyGroupsLocked();
    }
    impl->PushState();
  });
}

void Session::PinTab(uint32_t tab, bool pinned) {
  impl_->services.Post([impl = impl_, tab, pinned] {
    {
      std::lock_guard<std::mutex> lock(impl->mutex);
      const auto found = impl->tabs.find(tab);
      const auto where = std::find(impl->order.begin(), impl->order.end(), tab);
      if (found == impl->tabs.end() || where == impl->order.end() || found->second.pinned == pinned) return;
      found->second.pinned = pinned;
      found->second.group = 0;
      impl->DropEmptyGroupsLocked();
      impl->order.erase(where);
      size_t pins = 0;
      for (uint32_t other : impl->order) {
        const auto o = impl->tabs.find(other);
        if (o != impl->tabs.end() && o->second.pinned) ++pins;
      }
      // (A tab that is pinned goes after the pinned ones; one that is not goes first among the others.)
      impl->order.insert(impl->order.begin() + static_cast<std::ptrdiff_t>(pins), tab);
    }
    impl->PushState();
  });
}

void Session::GroupTab(uint32_t tab, int group) {
  impl_->services.Post([impl = impl_, tab, group] {
    {
      std::lock_guard<std::mutex> lock(impl->mutex);
      const auto found = impl->tabs.find(tab);
      if (found == impl->tabs.end() || found->second.pinned) return;
      uint32_t into = group > 0 ? static_cast<uint32_t>(group) : 0;
      if (group > 0 && !impl->groups.count(into)) return;
      if (group == 0) {
        into = impl->nextGroup++;
        impl->groups[into].color = static_cast<int>((into - 1) % 6);
      }
      impl->MoveToGroupLocked(tab, into);
    }
    impl->PushState();
  });
}

void Session::EditGroup(uint32_t group, const std::string& name, int color) {
  impl_->services.Post([impl = impl_, group, name, color] {
    {
      std::lock_guard<std::mutex> lock(impl->mutex);
      const auto found = impl->groups.find(group);
      if (found == impl->groups.end()) return;
      found->second.name = name.substr(0, 60);
      for (char& c : found->second.name) {
        if (static_cast<unsigned char>(c) < 0x20) c = ' ';
      }
      found->second.color = std::clamp(color, 0, 5);
    }
    impl->PushState();
  });
}

void Session::ToggleGroup(uint32_t group) {
  impl_->services.Post([impl = impl_, group] {
    {
      std::lock_guard<std::mutex> lock(impl->mutex);
      const auto found = impl->groups.find(group);
      if (found == impl->groups.end()) return;
      found->second.collapsed = !found->second.collapsed;
    }
    impl->PushState();
  });
}

void Session::Ungroup(uint32_t group) {
  impl_->services.Post([impl = impl_, group] {
    {
      std::lock_guard<std::mutex> lock(impl->mutex);
      for (auto& [id, t] : impl->tabs) {
        if (t.group == group) t.group = 0;
      }
      impl->DropEmptyGroupsLocked();
    }
    impl->PushState();
  });
}

void Session::CloseGroup(uint32_t group) {
  std::vector<uint32_t> members;
  {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    for (const auto& [id, t] : impl_->tabs) {
      if (group && t.group == group) members.push_back(id);
    }
  }
  for (uint32_t tab : members) CloseTab(tab);
}

void Session::DuplicateTab(uint32_t tab) {
  impl_->services.Post([impl = impl_, tab] {
    std::string address;
    uint32_t group = 0;
    {
      std::lock_guard<std::mutex> lock(impl->mutex);
      const auto found = impl->tabs.find(tab);
      if (found == impl->tabs.end() || found->second.index < 0) return;
      address = found->second.entries[static_cast<size_t>(found->second.index)];
      group = found->second.group;
    }
    const uint32_t copy = impl->NewTab(address, true);
    {
      std::lock_guard<std::mutex> lock(impl->mutex);
      const auto where = std::find(impl->order.begin(), impl->order.end(), copy);
      if (where == impl->order.end()) return;
      impl->order.erase(where);
      const auto source = std::find(impl->order.begin(), impl->order.end(), tab);
      // (Beside the one it is a copy of; a copy of a pinned tab goes after the pinned ones.)
      size_t at = source == impl->order.end() ? impl->order.size() : static_cast<size_t>(source - impl->order.begin()) + 1;
      while (at < impl->order.size() && impl->tabs.at(impl->order[at]).pinned) ++at;
      impl->order.insert(impl->order.begin() + static_cast<std::ptrdiff_t>(at), copy);
      impl->tabs.at(copy).group = group;
    }
    impl->PushState();
  });
}

void Session::CycleTab(int delta) {
  impl_->services.Post([impl = impl_, delta] {
    uint32_t next = 0;
    {
      std::lock_guard<std::mutex> lock(impl->mutex);
      if (impl->order.size() < 2) return;
      const auto where = std::find(impl->order.begin(), impl->order.end(), impl->active);
      const int count = static_cast<int>(impl->order.size());
      const int at = where == impl->order.end() ? 0 : static_cast<int>(where - impl->order.begin());
      next = impl->order[static_cast<size_t>(((at + delta) % count + count) % count)];
    }
    impl->Activate(next);
  });
}

void Session::AnswerDialog(uint32_t id, bool ok, const std::string& text) {
  impl_->services.Post([impl = impl_, id, ok, text] { impl->AnswerDialog(id, ok, text); });
}

void Session::SetDialogsShown(bool shown) { impl_->dialogsShown = shown; }

void Session::Print() {
  impl_->services.Post([impl = impl_, front = current()] {
    if (const std::shared_ptr<Host> host = impl->Find(front)) impl->OpenPrint(host);
  });
}

void Session::PrintPanel(const std::string& what, const std::string& options) {
  impl_->services.Post([impl = impl_, what, options] {
    if (what == "cancel") {
      impl->printClosed = std::chrono::steady_clock::now();
      return impl->ClosePrint();
    }
    uint32_t id = 0;
    {
      std::lock_guard<std::mutex> lock(impl->mutex);
      if (what == "save") impl->printing.saving = true;
      id = impl->printing.host;
    }
    const std::shared_ptr<Host> host = id ? impl->Find(id) : nullptr;
    if (!host || host->gone) return impl->ClosePrint();
    net::ipc::Writer out;
    out.String(options);
    out.U8(what == "save" ? 0 : 1);
    impl->SendTo(*host, wire::ToRenderer::Print, out.bytes());
  });
}

void Session::DialogAnswered(uint32_t host, uint32_t request, bool ok, const std::string& text) {
  impl_->services.Post([impl = impl_, host, request, ok, text] { impl->ReplyDialog(host, request, ok, text); });
}

void Session::SetCapturing(uint32_t host, bool camera, bool microphone) {
  impl_->services.Post([impl = impl_, host, camera, microphone] {
    {
      std::lock_guard<std::mutex> lock(impl->mutex);
      if (camera || microphone) impl->capturing[host] = {camera, microphone};
      else impl->capturing.erase(host);
    }
    impl->PushState();
  });
}

void Session::ClipboardText(uint32_t host, uint32_t request, const std::string& text) {
  impl_->services.Post([impl = impl_, host, request, text] { impl->ReplyDialog(host, request, text.size() <= wire::kMaxClipboard, text.size() <= wire::kMaxClipboard ? text : std::string()); });
}

void Session::FilesDropped(uint32_t host, int x, int y, const std::vector<std::string>& paths) {
  impl_->services.Post([impl = impl_, host, x, y, paths] { impl->FilesPicked(host, 0, paths, x, y); });
}

void Session::FilesPicked(uint32_t host, uint32_t request, const std::vector<std::string>& paths) {
  impl_->services.Post([impl = impl_, host, request, paths] { impl->FilesPicked(host, request, paths); });
}

void Session::SetLocator(Locator locator) {
  impl_->services.Post([impl = impl_, locator = std::move(locator)] { impl->locator = locator; });
}

void Session::SetPermissionsFile(const std::string& path) {
  std::lock_guard<std::mutex> lock(impl_->mutex);
  impl_->permissionsFile = path;
  std::ifstream in(path);
  for (std::string line; std::getline(in, line);) {
    const size_t last = line.rfind('\t');
    if (last == std::string::npos) continue;
    const std::string state = line.substr(last + 1);
    if (state == "granted" || state == "denied") impl_->permissions[line.substr(0, last)] = state;
  }
}

void Session::Go(const std::string& address) {
  if (address == "solar://settings") return ShowPage(kSettingsAddress);
  // (The addresses of what is a section of the settings page.)
  for (const char* section : {"about", "history", "bookmarks"}) {
    const std::string own = std::string("solar://") + section;
    if (address == own || address == own + "/") return ShowSettings(section);
  }
  impl_->services.Post([impl = impl_, address] {
    uint32_t tab;
    {
      std::lock_guard<std::mutex> lock(impl->mutex);
      tab = impl->active;
    }
    impl->CancelDialogs(tab);
    impl->GoNew(tab, address);
  });
}

void Session::Back() {
  impl_->services.Post([impl = impl_] {
    uint32_t front;
    {
      std::lock_guard<std::mutex> lock(impl->mutex);
      front = impl->active;
    }
    impl->CancelDialogs(front);
    uint32_t tab;
    int target;
    {
      std::lock_guard<std::mutex> lock(impl->mutex);
      const Impl::TabState* t = impl->ActiveTab();
      if (!t) return;
      tab = t->id;
      target = t->index - 1;
    }
    impl->GoToEntry(tab, target);
  });
}

void Session::Forward() {
  impl_->services.Post([impl = impl_] {
    uint32_t front;
    {
      std::lock_guard<std::mutex> lock(impl->mutex);
      front = impl->active;
    }
    impl->CancelDialogs(front);
    uint32_t tab;
    int target;
    {
      std::lock_guard<std::mutex> lock(impl->mutex);
      const Impl::TabState* t = impl->ActiveTab();
      if (!t) return;
      tab = t->id;
      target = t->index + 1;
    }
    impl->GoToEntry(tab, target);
  });
}

void Session::Reload() {
  impl_->services.Post([impl = impl_] {
    uint32_t front;
    {
      std::lock_guard<std::mutex> lock(impl->mutex);
      front = impl->active;
    }
    impl->CancelDialogs(front);
    uint32_t tab;
    int target;
    {
      std::lock_guard<std::mutex> lock(impl->mutex);
      const Impl::TabState* t = impl->ActiveTab();
      if (!t) return;
      tab = t->id;
      target = t->index;
    }
    impl->GoToEntry(tab, target);
  });
}

void Session::OpenChrome(const std::string& geometry, const std::string& address) {
  if (!IsInterfaceAddress(address)) return;
  impl_->services.Post([impl = impl_, geometry, address] { impl->StartChrome(geometry, address); });
}

uint32_t Session::chrome() const { return impl_->chromeId.load(); }

bool Session::IsSettings(uint32_t host) const {
  std::shared_ptr<Host> found = impl_->Find(host);
  return found && !found->gone && found->site == std::string("solar:") + kSettingsAddress;
}

bool Session::IsNewTabPage(uint32_t host) const {
  std::shared_ptr<Host> found = impl_->Find(host);
  return found && !found->gone && found->site == std::string("solar:") + kNewTabAddress;
}

void Session::SendChrome(wire::ToRenderer type, const std::string& bytes) { Send(impl_->chromeId.load(), type, bytes); }

void Session::SetTitle(uint32_t host, const std::string& text) {
  impl_->services.Post([impl = impl_, host, text] {
    {
      std::lock_guard<std::mutex> lock(impl->mutex);
      for (auto& [id, t] : impl->tabs) {
        if (t.current != host) continue;
        t.title = text;
        if (t.index >= 0 && t.index < static_cast<int>(t.entries.size())) Library::Instance().Title(t.entries[static_cast<size_t>(t.index)], text);
      }
    }
    impl->PushState();
  });
}

void Session::SetWindowFlags(bool controls, bool maximized) {
  impl_->services.Post([impl = impl_, controls, maximized] {
    {
      std::lock_guard<std::mutex> lock(impl->mutex);
      impl->windowControls = controls;
      impl->maximized = maximized;
    }
    impl->PushState();
  });
}

void Session::SetSounding(uint32_t host, bool sounding) {
  impl_->services.Post([impl = impl_, host, sounding] {
    {
      std::lock_guard<std::mutex> lock(impl->mutex);
      if (sounding ? !impl->soundingHosts.insert(host).second : impl->soundingHosts.erase(host) == 0) return;
    }
    impl->PushState();
  });
}

void Session::PushState() { impl_->services.Post([impl = impl_] { impl->PushState(); }); }

void Session::ChooseDownloadPath(uint32_t id, const std::string& path) {
  impl_->services.Post([impl = impl_, id, path] {
    bool cancel = path.empty();
    uint64_t serial = 0;
    bool finished = false;
    {
      std::lock_guard<std::mutex> lock(impl->mutex);
      for (Impl::Download& d : impl->downloads) {
        if (d.id != id || !d.asking) continue;
        if (cancel) {
          d.state = Impl::Download::State::Cancelled;
          serial = d.serial;
          std::error_code error;
          std::filesystem::remove(d.path, error);
          d.asking = false;
        } else {
          d.chosen = path;
          d.name = std::filesystem::path(path).filename().string();
          finished = d.state == Impl::Download::State::Done;
        }
      }
    }
    if (cancel && serial) {
      const auto found = impl->navigations.find(serial);
      if (found != impl->navigations.end()) {
        found->second->handle.Cancel();
        found->second->file.close();
        found->second->downloadId = 0;
        impl->navigations.erase(found);
      }
    }
    if (finished) impl->MoveChosen(id);
    impl->PushState();
  });
}

bool Session::IsDownloadsPage(uint32_t host) const {
  std::shared_ptr<Host> found = impl_->Find(host);
  return found && !found->gone && found->site == std::string("solar:") + kDownloadsAddress;
}

bool Session::IsTaskManagerPage(uint32_t host) const {
  std::shared_ptr<Host> found = impl_->Find(host);
  return found && !found->gone && found->site == std::string("solar:") + kTaskManagerAddress;
}

namespace {
// How much memory a process has in its resident pages, in kilobytes (-1: not known on this system).
long ResidentKilobytes(long pid) {
#if defined(__linux__)
  if (pid <= 0) return -1;
  std::ifstream in("/proc/" + std::to_string(pid) + "/statm");
  long size = 0, resident = 0;
  if (!(in >> size >> resident)) return -1;
  return resident * (sysconf(_SC_PAGESIZE) / 1024);
#else
  (void)pid;
  return -1;
#endif
}
}  // namespace

namespace {
// The processor time a process has used, in clock ticks (user and system): false where it is not known.
bool CpuTicks(long pid, unsigned long long& ticks) {
#if defined(__linux__)
  if (pid <= 0) return false;
  std::ifstream in("/proc/" + std::to_string(pid) + "/stat");
  std::string line;
  if (!std::getline(in, line)) return false;
  // (The name of the program is in parentheses and may have spaces: the numbers are after the last one.)
  const size_t close = line.rfind(')');
  if (close == std::string::npos) return false;
  std::istringstream rest(line.substr(close + 1));
  std::string field;
  unsigned long long user = 0, system = 0;
  for (int i = 3; i <= 15 && (rest >> field); ++i) {
    if (i == 14) user = std::strtoull(field.c_str(), nullptr, 10);
    if (i == 15) system = std::strtoull(field.c_str(), nullptr, 10);
  }
  ticks = user + system;
  return true;
#else
  (void)pid;
  (void)ticks;
  return false;
#endif
}
}  // namespace

std::string Session::TasksJson() const {
  struct Row {
    std::string kind, title, url;
    uint32_t id = 0;
    long pid = -1;
    bool active = false, audible = false;
  };
  std::vector<Row> rows;
  {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    for (uint32_t id : impl_->order) {
      const Impl::TabState& t = impl_->tabs.at(id);
      Row row;
      row.kind = "tab";
      row.id = id;
      row.title = t.title;
      row.url = t.index >= 0 && t.index < static_cast<int>(t.entries.size()) ? t.entries[static_cast<size_t>(t.index)] : std::string();
      row.active = id == impl_->active;
      row.audible = impl_->TabSoundsLocked(id);
      const auto host = impl_->hosts.find(t.current);
      if (host != impl_->hosts.end() && !host->second->gone) row.pid = host->second->child;
      rows.push_back(std::move(row));
    }
    const auto bar = impl_->hosts.find(impl_->chromeId.load());
    if (bar != impl_->hosts.end() && !bar->second->gone) {
      Row row;
      row.kind = "interface";
      row.title = "Interface";
      row.pid = bar->second->child;
      rows.push_back(std::move(row));
    }
  }
  if (const long pid = impl_->launcher.gpuProcess ? impl_->launcher.gpuProcess() : -1; pid > 0) {
    Row row;
    row.kind = "gpu";
    row.title = "GPU process";
    row.pid = pid;
    rows.push_back(std::move(row));
  }
  Row self;
  self.kind = "browser";
  self.title = "Browser";
#if defined(__linux__)
  self.pid = static_cast<long>(getpid());
#endif
  rows.push_back(std::move(self));
  std::string json = "{\"tasks\":[";
  for (size_t i = 0; i < rows.size(); ++i) {
    const Row& r = rows[i];
    if (i) json += ",";
    // (How much of the processor it used since the last time: what it used, over the time between, as a part of one processor's.)
    double cpu = -1;
    unsigned long long ticks = 0;
    if (CpuTicks(r.pid, ticks)) {
      const auto now = std::chrono::steady_clock::now();
      std::lock_guard<std::mutex> lock(impl_->mutex);
      const auto before = impl_->cpuSamples.find(r.pid);
      if (before != impl_->cpuSamples.end()) {
        const double seconds = std::chrono::duration<double>(now - before->second.second).count();
        if (seconds > 0.2) {
          cpu = 100.0 * static_cast<double>(ticks - before->second.first) / (static_cast<double>(sysconf(_SC_CLK_TCK)) * seconds);
          impl_->cpuSamples[r.pid] = {ticks, now};
        } else {
          cpu = -2;  // (asked again too soon: the page keeps what it showed)
        }
      } else {
        impl_->cpuSamples[r.pid] = {ticks, now};
      }
    }
    char cpuText[32];
    std::snprintf(cpuText, sizeof cpuText, "%.1f", cpu);
    json += "{\"kind\":" + JsonString(r.kind) + ",\"id\":" + std::to_string(r.id) + ",\"title\":" + JsonString(r.title) + ",\"url\":" + JsonString(r.url) + ",\"pid\":" + std::to_string(r.pid) +
            ",\"kb\":" + std::to_string(ResidentKilobytes(r.pid)) + ",\"cpu\":" + cpuText + ",\"active\":" + (r.active ? "true" : "false") + ",\"audible\":" + (r.audible ? "true" : "false") + "}";
  }
  return json + "]}";
}

std::string Session::DownloadPath(uint32_t id) const {
  std::lock_guard<std::mutex> lock(impl_->mutex);
  for (const Impl::Download& d : impl_->downloads) {
    if (d.id == id && d.state == Impl::Download::State::Done && !d.asking) return d.path;
  }
  return "";
}

void Session::CancelDownload(uint32_t id) {
  impl_->services.Post([impl = impl_, id] {
    uint64_t serial = 0;
    {
      std::lock_guard<std::mutex> lock(impl->mutex);
      for (Impl::Download& d : impl->downloads) {
        if (d.id == id && d.state == Impl::Download::State::Running) {
          d.state = Impl::Download::State::Cancelled;
          serial = d.serial;
        }
      }
    }
    const auto found = impl->navigations.find(serial);
    if (serial && found != impl->navigations.end()) {
      found->second->handle.Cancel();
      found->second->file.close();
      found->second->downloadId = 0;
      impl->navigations.erase(found);
    }
    {
      std::lock_guard<std::mutex> lock(impl->mutex);
      for (Impl::Download& d : impl->downloads) {
        if (d.id == id && d.asking && d.state == Impl::Download::State::Cancelled) {
          std::error_code error;
          std::filesystem::remove(d.path, error);
          d.asking = false;
        }
      }
    }
    impl->PushState();
  });
}

void Session::ClearDownloads() {
  impl_->services.Post([impl = impl_] {
    {
      std::lock_guard<std::mutex> lock(impl->mutex);
      impl->downloads.erase(std::remove_if(impl->downloads.begin(), impl->downloads.end(), [](const Impl::Download& d) { return d.state != Impl::Download::State::Running; }), impl->downloads.end());
    }
    impl->PushState();
  });
}

bool Session::Send(uint32_t host, wire::ToRenderer type, const std::string& bytes) {
  std::shared_ptr<Host> found = impl_->Find(host);
  if (!found) return false;
  impl_->SendTo(*found, type, bytes);
  return true;
}

void Session::Broadcast(wire::ToRenderer type, const std::string& bytes) {
  std::vector<std::shared_ptr<Host>> all;
  {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    if (type == wire::ToRenderer::Resize) impl_->resize = bytes;
    for (auto& [id, host] : impl_->hosts) if (!host->chrome) all.push_back(host);
  }
  for (auto& host : all) {
    if (type != wire::ToRenderer::Resize) {
      impl_->SendTo(*host, type, bytes);
      continue;
    }
    double zoom = 1.0;
    {
      std::lock_guard<std::mutex> lock(impl_->mutex);
      const auto found = impl_->tabs.find(host->tab);
      if (found != impl_->tabs.end()) zoom = found->second.zoom;
    }
    impl_->SendTo(*host, type, ZoomedGeometry(bytes, zoom));
  }
}

void Session::Zoom(int step) {
  impl_->services.Post([impl = impl_, step] { impl->ChangeZoom(step); });
}

double Session::ActiveZoom() const {
  std::lock_guard<std::mutex> lock(impl_->mutex);
  const auto found = impl_->tabs.find(impl_->active);
  return found == impl_->tabs.end() ? 1.0 : found->second.zoom;
}

bool Session::Handle(uint32_t hostId, uint8_t type, const std::string& bytes) {
  std::shared_ptr<Host> host = impl_->Find(hostId);
  if (!host) return type == static_cast<uint8_t>(wire::ToBrowser::Navigate) || type == static_cast<uint8_t>(wire::ToBrowser::NavCommitted) || type == static_cast<uint8_t>(wire::ToBrowser::HistoryGo) ||
                    type == static_cast<uint8_t>(wire::ToBrowser::Storage);
  net::ipc::Reader in(bytes);
  if (host->chrome) {
    // The interface's process may navigate to its document, and commits to it; the rest is for the window (a command) or nothing.
    switch (static_cast<wire::ToBrowser>(type)) {
      case wire::ToBrowser::Navigate: {
        wire::Navigate request;
        if (wire::Read(in, request)) impl_->services.Post([impl = impl_, host, request = std::move(request)] { impl->OnChromeNavigate(host, request); });
        return true;
      }
      case wire::ToBrowser::NavCommitted:
      case wire::ToBrowser::SameDocument:
      case wire::ToBrowser::HistoryGo:
      case wire::ToBrowser::Storage: return true;
      default: return false;
    }
  }
  switch (static_cast<wire::ToBrowser>(type)) {
    case wire::ToBrowser::Navigate: {
      wire::Navigate request;
      if (wire::Read(in, request)) impl_->services.Post([impl = impl_, host, request = std::move(request)]() mutable { impl->OnNavigate(host, std::move(request)); });
      return true;
    }
    case wire::ToBrowser::NavCommitted: {
      const std::string address = in.String(size_t{1} << 21);
      const uint32_t id = in.U32();
      if (in.ok()) impl_->services.Post([impl = impl_, host, address, id] { impl->OnCommitted(host, address, id); });
      return true;
    }
    case wire::ToBrowser::SameDocument: {
      const uint8_t what = in.U8();
      const int delta = in.I32();
      const std::string address = in.String(size_t{1} << 21);
      std::string state = in.String(size_t{16} << 20);
      const uint32_t mover = in.U32();
      if (!in.ok() || what > 2) return false;
      impl_->services.Post([impl = impl_, host, what, delta, address, state = std::move(state), mover] { impl->OnSameDocument(host, what, delta, address, state, mover); });
      return true;
    }
    case wire::ToBrowser::HistoryGo: {
      const int delta = in.I32();
      if (in.ok()) impl_->services.Post([impl = impl_, host, delta] { impl->OnHistoryGo(host, delta); });
      return true;
    }
    case wire::ToBrowser::Storage: {
      wire::StorageRequest request;
      if (wire::Read(in, request)) host->tab_->Storage(std::move(request));
      return true;
    }
    case wire::ToBrowser::Printed: {
      const bool preview = in.U8() != 0;
      const std::string title = in.String(1 << 12);
      const uint32_t total = in.U32(), chosen = in.U32();
      const uint32_t count = preview ? in.U32() : 1;
      if (!in.ok() || count > 64) return false;
      std::vector<std::string> parts;
      for (uint32_t i = 0; i < count; ++i) parts.push_back(in.String(preview ? size_t{8} << 20 : size_t{256} << 20));
      if (!in.ok()) return false;
      impl_->services.Post([impl = impl_, host, preview, title, total, chosen, parts = std::move(parts)] { impl->OnPrinted(host, preview, title, total, chosen, parts); });
      return true;
    }
    case wire::ToBrowser::Drm: {
      impl_->services.Post([impl = impl_, host] {
        if (host->gone || host->chrome) return;
        const std::string origin = impl->OriginOfTab(host->tab);
        {
          std::lock_guard<std::mutex> lock(impl->mutex);
          if (origin == "null" || impl->drmClosed.count(origin) || impl->permissions.count(origin + "\tdrm-notice")) return;
          impl->drmNotices[host->tab] = origin;
        }
        impl->PushState();
      });
      return true;
    }
    case wire::ToBrowser::Pip: {
      const uint8_t op = in.U8();
      std::string rest = bytes.substr(1);
      if (!in.ok() || op > 3 || host->chrome) return false;
      impl_->services.Post([impl = impl_, id = host->id, op, rest = std::move(rest)] { if (impl->events.pip) impl->events.pip(id, op, rest); });
      return true;
    }
    case wire::ToBrowser::SaveDownload: {
      const bool last = in.U8() != 0;
      const std::string name = in.String(1 << 13);
      std::string piece = in.String(size_t{9} << 20);
      if (!in.ok()) return false;
      impl_->services.Post([impl = impl_, host, last, name, piece = std::move(piece)] { impl->OnSaveDownload(host, last, name, piece); });
      return true;
    }
    case wire::ToBrowser::PrintWanted: {
      impl_->services.Post([impl = impl_, host] {
        // (A page that asks again as soon as the user has said no is not heard for a moment.)
        if (std::chrono::steady_clock::now() - impl->printClosed > std::chrono::seconds(3)) impl->OpenPrint(host);
      });
      return true;
    }
    case wire::ToBrowser::Notify: {
      const uint32_t number = in.U32();
      const bool close = in.U8() != 0;
      const std::string title = in.String(wire::kMaxDialogText);
      const std::string body = in.String(wire::kMaxDialogText);
      const std::string tag = in.String(1 << 12);
      if (!in.ok()) return false;
      impl_->services.Post([impl = impl_, host, number, close, title, body, tag] { impl->OnNotify(host, number, close, title, body, tag); });
      return true;
    }
    case wire::ToBrowser::WindowOp: {
      const uint32_t tab = in.U32();
      const uint8_t op = in.U8();
      const std::string a = in.String(wire::kMaxClipboard);
      const std::string b = in.String(1 << 16);
      if (!in.ok() || op > static_cast<uint8_t>(wire::WindowOp::Navigate)) return false;
      impl_->services.Post([impl = impl_, host, tab, op, a, b] { impl->OnWindowOp(host, tab, static_cast<wire::WindowOp>(op), a, b); });
      return true;
    }
    case wire::ToBrowser::OpenWindow: {
      const std::string address = in.String(size_t{1} << 16);
      const std::string method = in.String(16);
      const std::string body = in.String(wire::kMaxNavigationBody);
      const std::string bodyType = in.String(1 << 10);
      const bool activate = in.U8() != 0;
      if (!in.ok()) return false;
      impl_->services.Post([impl = impl_, host, address, method, body, bodyType, activate] { impl->OnOpenWindow(host, address, method, body, bodyType, activate); });
      return true;
    }
    case wire::ToBrowser::Dialog: {
      const uint32_t request = in.U32();
      const uint8_t kind = in.U8();
      const std::string text = in.String(wire::kMaxDialogText);
      const std::string value = in.String(wire::kMaxDialogText);
      if (!in.ok() || kind > static_cast<uint8_t>(wire::DialogKind::OpenMicrophone)) return false;
      impl_->services.Post([impl = impl_, host, request, kind, text, value] { impl->OnDialog(host, request, static_cast<wire::DialogKind>(kind), text, value); });
      return true;
    }
    case wire::ToBrowser::Favicon: {
      const std::string address = bytes.substr(0, 4096);
      impl_->services.Post([impl = impl_, host, address] { impl->OnFavicon(host, address); });
      return true;
    }
    default: return false;
  }
}

int Session::Close() {
  std::promise<void> done;
  {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    if (impl_->closing) return impl_->exitCode;
    impl_->closing = true;
  }
  impl_->services.Post([impl = impl_, &done] {
    std::vector<std::shared_ptr<Host>> all;
    {
      std::lock_guard<std::mutex> lock(impl->mutex);
      for (auto& [id, host] : impl->hosts) all.push_back(host);
    }
    for (auto& host : all) impl->Retire(host, host->current);
    done.set_value();
  });
  done.get_future().wait();
  // (What the janitor was given is done before it is let go.)
  std::promise<void> flushed;
  impl_->Janitor([&flushed] { flushed.set_value(); });
  flushed.get_future().wait();
  std::lock_guard<std::mutex> lock(impl_->mutex);
  return impl_->exitCode;
}

std::vector<std::string> Session::Entries() const {
  std::lock_guard<std::mutex> lock(impl_->mutex);
  const auto found = impl_->tabs.find(impl_->active);
  return found == impl_->tabs.end() ? std::vector<std::string>() : found->second.entries;
}

int Session::Index() const {
  std::lock_guard<std::mutex> lock(impl_->mutex);
  const auto found = impl_->tabs.find(impl_->active);
  return found == impl_->tabs.end() ? -1 : found->second.index;
}

}  // namespace solar::gui
