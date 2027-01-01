/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

#include "solar/gui/Pip.h"
#include "solar/gui/Notifier.h"
#include "solar/gui/Capture.h"
#include "solar/gui/Location.h"
#include "solar/gui/Window.h"

#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <cctype>
#include <cmath>
#include <filesystem>
#include <sstream>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <thread>
#include <deque>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <vector>

#include "solar/gui/Chrome.h"
#include "solar/gui/MemoryReport.h"
#include "solar/gui/FrameBuffer.h"
#include "solar/gui/Library.h"
#include "solar/gui/Settings.h"
#include "solar/gui/SdlAudio.h"
#include "solar/gui/Wire.h"

namespace solar::gui {

using net::ipc::Writer;

namespace {

// What is in the window's inbox: what a page's process said, or (with a type that is none of the wire's) that one is gone or is shown now.
struct Message {
  uint32_t host = 0;
  uint8_t type = 0;
  std::string bytes;
  int fd = -1;
};
constexpr uint8_t kGone = 0xFE, kShown = 0xFD, kAskSave = 0xFC, kPickFiles = 0xFB, kReadClipboard = 0xFA, kOpenCamera = 0xF9, kListDevices = 0xF8, kOpenMicrophone = 0xF7, kNotified = 0xF6, kPip = 0xF5;

// What the window knows of one page's process: the pictures it can make, mapped to be read.
struct View {
  std::map<uint32_t, SharedMemory> buffers;
  std::map<uint32_t, wire::NewBuffer> shapes;
  int64_t lastFrame = -1;  // the picture the page made last (shown again when its tab is)
};

// Where the window may be taken hold of to be moved, and its edges to be resized, when the system's bar is not there: the interface says which part of the strip of the tabs is empty.
struct HitState {
  std::mutex mutex;
  int dragLeft = 0, dragRight = 0, dragTop = 0, dragBottom = kTabStripHeight;
  bool borderless = false, maximized = false, fullscreen = false;
};
HitState g_hit;

SDL_HitTestResult HitTest(SDL_Window* window, const SDL_Point* point, void*) {
  std::lock_guard<std::mutex> lock(g_hit.mutex);
  if (!g_hit.borderless) return SDL_HITTEST_NORMAL;
  int w = 0, h = 0;
  SDL_GetWindowSize(window, &w, &h);
  if (!g_hit.maximized && !g_hit.fullscreen) {
    constexpr int kEdge = 6;
    const bool left = point->x < kEdge, right = point->x >= w - kEdge, top = point->y < kEdge, bottom = point->y >= h - kEdge;
    if (top && left) return SDL_HITTEST_RESIZE_TOPLEFT;
    if (top && right) return SDL_HITTEST_RESIZE_TOPRIGHT;
    if (bottom && left) return SDL_HITTEST_RESIZE_BOTTOMLEFT;
    if (bottom && right) return SDL_HITTEST_RESIZE_BOTTOMRIGHT;
    if (top) return SDL_HITTEST_RESIZE_TOP;
    if (bottom) return SDL_HITTEST_RESIZE_BOTTOM;
    if (left) return SDL_HITTEST_RESIZE_LEFT;
    if (right) return SDL_HITTEST_RESIZE_RIGHT;
  }
  if (!g_hit.fullscreen && point->y >= g_hit.dragTop && point->y < g_hit.dragBottom && point->x >= g_hit.dragLeft && point->x < g_hit.dragRight) return SDL_HITTEST_DRAGGABLE;
  return SDL_HITTEST_NORMAL;
}

// The system's dialog for opening files: its answer comes on any thread and is handed to the window's own as an event.
constexpr int kPickedEvent = 4;
constexpr int kPictureEvent = 5;  // (data1: the path chosen for the new tab's picture, data2: the host that asked)
struct Picked {
  uint32_t host = 0, request = 0;
  std::vector<std::string> paths;
  std::string pattern;  // (the filter's, kept as long as the dialog)
  SDL_DialogFileFilter filters[2];
};

void ShowFileDialog(SDL_Window* window, uint32_t host, uint32_t request, const std::string& accept, bool multiple) {
  auto* picked = new Picked{host, request};
  // The endings the input accepts, as "png;jpg" (a type of a whole kind, image/*, as the endings of it); where one cannot be told, all files are shown.
  bool all = accept.empty();
  std::stringstream list(accept);
  for (std::string item; std::getline(list, item, ',');) {
    item.erase(0, item.find_first_not_of(" \t"));
    item.erase(item.find_last_not_of(" \t") + 1);
    for (char& c : item) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    std::string endings;
    if (item.starts_with(".")) endings = item.substr(1);
    else if (item == "image/*") endings = "png;jpg;jpeg;gif;webp;avif;svg;bmp;heic";
    else if (item == "video/*") endings = "mp4;webm;mov;mkv;avi";
    else if (item == "audio/*") endings = "mp3;wav;ogg;m4a;flac";
    else if (item == "image/jpeg") endings = "jpg;jpeg";
    else if (item == "image/png" || item == "image/gif" || item == "image/webp" || item == "application/pdf" || item == "video/mp4" || item == "text/csv") endings = item.substr(item.find('/') + 1);
    else if (item == "text/plain") endings = "txt";
    if (endings.empty() || endings.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789;-_.") != std::string::npos) all = true;
    else picked->pattern += (picked->pattern.empty() ? "" : ";") + endings;
  }
  const bool filtered = !all && !picked->pattern.empty();
  picked->filters[0] = {"Accepted files", picked->pattern.c_str()};
  picked->filters[1] = {"All files", "*"};
  SDL_ShowOpenFileDialog([](void* data, const char* const* files, int) {
    auto* answer = static_cast<Picked*>(data);
    for (size_t i = 0; files && files[i]; ++i) answer->paths.push_back(files[i]);
    SDL_Event event{};
    event.type = SDL_EVENT_USER;
    event.user.code = kPickedEvent;
    event.user.data1 = answer;
    SDL_PushEvent(&event);
  }, picked, window, filtered ? picked->filters : nullptr, filtered ? 2 : 0, nullptr, multiple);
}

}  // namespace

int RunWindow(SDL_Window* window, SDL_Renderer* renderer, BrowserServices& services, Launcher launcher, bool allowFiles, const std::string& address, const std::vector<std::string>& before, size_t front) {
  std::mutex mutex;
  std::deque<Message> inbox;
  const auto push = [&](Message message) {
    {
      std::lock_guard<std::mutex> lock(mutex);
      inbox.push_back(std::move(message));
    }
    SDL_Event wake{};
    wake.type = SDL_EVENT_USER;
    SDL_PushEvent(&wake);
  };
  Session::Events events;
  events.message = [&](uint32_t host, uint8_t type, std::string bytes, int fd) { push(Message{host, type, std::move(bytes), fd}); };
  events.gone = [&](uint32_t host, bool fatal) { push(Message{host, kGone, std::string(1, fatal ? 1 : 0), -1}); };
  events.shown = [&](uint32_t host) { push(Message{host, kShown, "", -1}); };
  // A download is asked about: the window asks the user where it is to be kept (the number is in `host`, the suggested path in the bytes).
  events.askSave = [&](uint32_t id, const std::string& suggested) { push(Message{id, kAskSave, suggested, -1}); };
  events.openCamera = [&](uint32_t host, uint32_t request, const std::string& device) { push(Message{host, kOpenCamera, std::to_string(request) + "\t" + device, -1}); };
  events.pip = [&](uint32_t host, uint8_t op, const std::string& bytes) { push(Message{host, kPip, std::string(1, static_cast<char>(op)) + bytes, -1}); };
  events.notify = [](uint64_t key, const std::string& title, const std::string& body, const std::string& replaces) { ShowNotification(key, title, body, replaces); };
  events.closeNotification = [](uint64_t key) { CloseNotification(key); };
  SetNotificationListener([&](uint64_t key, const std::string& what, const std::string& activation) { push(Message{0, kNotified, std::to_string(key) + "\t" + what + "\t" + activation, -1}); });
  events.openMicrophone = [&](uint32_t host, uint32_t request, const std::string& device) { push(Message{host, kOpenMicrophone, std::to_string(request) + "\t" + device, -1}); };
  events.listDevices = [&](uint32_t host, uint32_t request, bool cameras, bool microphones) { push(Message{host, kListDevices, std::to_string(request) + "\t" + (cameras ? "1" : "0") + (microphones ? "1" : "0"), -1}); };
  events.readClipboard = [&](uint32_t host, uint32_t request) { push(Message{host, kReadClipboard, std::to_string(request), -1}); };
  events.pickFiles = [&](uint32_t host, uint32_t request, const std::string& accept, bool multiple) {
    push(Message{host, kPickFiles, std::to_string(request) + "\t" + (multiple ? "1" : "0") + "\t" + accept, -1});
  };
  Session session(services, std::move(launcher), std::move(events), allowFiles);

  std::map<uint32_t, View> views;
  // The sound of the pages: a stream of the sound device for each a page opened (a few at most), played as the page sends it; how much is not yet played is told to the page now and then.
  // (A page that is not shown goes on with its sound: a tab in the background is one that plays music. Which tabs sound is told to the interface.)
  struct Stream {
    std::unique_ptr<media::AudioOutput> output;
    int rate = 48000, channels = 2;
    bool paused = false;
  };
  std::map<uint32_t, Uint64> heardAt;  // the page, and when a stream of it last had something to play (SDL_GetTicks)
  std::map<uint32_t, bool> soundTold;  // what the interface was last told of the page
  std::map<uint64_t, Stream> audio;
  // The cameras and microphones that run for pages, by the host and the stream's number.
  std::map<std::pair<uint32_t, uint32_t>, std::unique_ptr<CameraCapture>> cameras;
  std::map<std::pair<uint32_t, uint32_t>, std::unique_ptr<MicrophoneCapture>> microphones;
  // The picture-in-picture window, of one page at a time.
  std::unique_ptr<PipWindow> pip;
  uint32_t pipHost = 0;
  const auto tellPip = [&](const char* what, int permille = 0) {
    if (!pip || !pipHost) return;
    const bool seek = std::string_view(what) == "seek";
    session.PipEvent(pipHost, what, static_cast<uint32_t>(seek ? permille : pip->width()), static_cast<uint32_t>(pip->height()));
  };
  // The screen may be blanked, as it is for any program, but not while a page that is shown holds a wake lock or a page is heard. (SDL keeps it from it unless told.)
  std::set<uint32_t> awake;  // the hosts that hold a wake lock
  bool screenKept = false;
  SDL_EnableScreenSaver();
  uint32_t nextStream = 1;
  SDL_TimerID audioTimer = 0;
  constexpr size_t kMostStreams = 16;
  const auto streamKey = [](uint32_t host, uint32_t id) { return (static_cast<uint64_t>(host) << 32) | id; };
  SDL_Texture* texture = nullptr;
  int textureW = 0, textureH = 0;
  // The interface (the bar) is a page of its own: its picture is above the page's. It is not shown while a page is full screen.
  SDL_Texture* barTexture = nullptr;
  int barTextureW = 0, barTextureH = 0;
  const bool frameLog = std::getenv("SOLAR_FRAME_LOG") != nullptr;  // (the time between the pictures of the page, for looking at how smooth it is)
  auto lastFrame = std::chrono::steady_clock::now();
  bool fullscreen = false, barFocused = false;
  // The interface may be taller than its bar for a while (a menu that comes down over the page): how many points more.
  int overlay = 0;
  std::vector<std::string> droppedFiles;  // of the drop that is coming in, and where
  float dropX = 0, dropY = 0;
  int overlayLeft = 0, overlayRight = 0;  // where it is, across the window (none: all of it, as a menu is)
  bool overlayFull = false;  // all the way down, however tall the window is
  // Where the page goes is what the interface's own style says (--page-top and the three others): the tabs may be along any side. These are what it is taken
  // to be until it has said so. With only a bar at the top the interface's picture is that strip; with anything else it is the whole window, clear where the page is.
  const auto layoutOf = [](const std::string& name) { return name == "sidebar" ? 2 : name == "side" ? 1 : name == "bottom" ? 3 : 0; };
  int layout = layoutOf(Settings::Instance().Get("tabs"));  // 0: the tabs along the top, 1: in a column with the bar at the top, 2: everything in the column, 3: along the bottom
  struct Insets {
    int top = 0, right = 0, bottom = 0, left = 0;
  };
  const auto usualInsets = [](int which) {
    const bool atRight = Settings::Instance().Get("tabSide") == "right";
    if (which == 0) return Insets{kChromeHeight, 0, 0, 0};
    if (which == 3) return Insets{kChromeHeight - kTabStripHeight, 0, kTabStripHeight, 0};
    const int column = which == 1 ? kSideWidth : kSidebarWidth;
    return Insets{which == 1 ? kToolbarHeight : 0, atRight ? column : 0, 0, atRight ? 0 : column};
  };
  Insets insets = usualInsets(layout);
  bool wholeWindow = layout != 0;
  const bool noBar = std::getenv("SOLAR_NO_CHROME") != nullptr;
  // (The window has no bar of the system's by default; the interface draws the buttons of the window then. SOLAR_SYSTEM_TITLE=1 gives it the system's.)
  const bool borderless = (SDL_GetWindowFlags(window) & SDL_WINDOW_BORDERLESS) != 0;
  std::map<uint32_t, std::string> titles;
  {
    std::lock_guard<std::mutex> lock(g_hit.mutex);
    g_hit.borderless = borderless;
  }
  if (borderless) SDL_SetWindowHitTest(window, HitTest, nullptr);
  // The mouse button that is down belongs to the one it went down on (the bar or the page) until it is up.
  int capture = 0;  // 0: none, 1: the bar, 2: the page
  float lockedAtX = 0, lockedAtY = 0;
  bool pointerLocked = false;  // a page has the pointer locked (hidden, and its movements are the page's, wherever the pointer would be)
  uint32_t lockedHost = 0;     // the page (its process) that has it
  uint32_t lockedShown = 0;    // the page that was in front when it was locked (the lock ends when another is)
  bool running = true;

  // The height of the bar in pixels (what it is in points, at the density of the window).
  const auto chromeVisible = [&] { return !fullscreen && !noBar; };
  const auto barPoints = [&] { return chromeVisible() ? insets.top : 0; };
  const auto leftPoints = [&] { return chromeVisible() ? insets.left : 0; };
  const auto rightPoints = [&] { return chromeVisible() ? insets.right : 0; };
  const auto bottomPoints = [&] { return chromeVisible() ? insets.bottom : 0; };
  const auto inPixels = [&](int points) { return static_cast<int>(std::lround(points * SDL_GetWindowPixelDensity(window))); };
  const auto barPixels = [&] { return inPixels(barPoints()); };
  const auto leftPixels = [&] { return inPixels(leftPoints()); };
  // The colours: the user's choice, and for "system" the system's own (SDL asks the desktop: the portal on Linux, the settings of Windows and of macOS).
  const auto dark = [] {
    const std::string theme = Settings::Instance().Get("theme");
    return theme == "dark" || (theme == "system" && SDL_GetSystemTheme() == SDL_SYSTEM_THEME_DARK);
  };
  const auto reducedMotion = [] { return Settings::Instance().Get("reduceMotion") == "on"; };
  // What the interface is told its size is: the bar (and what comes down from it), or the whole window with the tabs at the side.
  const auto chromeGeometry = [&] {
    int w = 0, h = 0, pw = 0, ph = 0;
    SDL_GetWindowSize(window, &w, &h);
    SDL_GetWindowSizeInPixels(window, &pw, &ph);
    const float density = SDL_GetWindowPixelDensity(window);
    if (overlayFull) overlay = std::max(0, h - insets.top);
    Writer out;
    if (wholeWindow) {
      wire::Write(out, wire::Geometry{w, std::max(1, h), pw, std::max(1, ph), density, dark(), reducedMotion()});
    } else {
      const int extra = barPoints() > 0 ? overlay : 0;
      const int tall = std::max(1, insets.top + extra);
      wire::Write(out, wire::Geometry{w, tall, pw, static_cast<int>(std::lround(tall * density)), density, dark(), reducedMotion()});
    }
    return out.bytes();
  };
  const auto chromeAddress = [&] { return std::string(layout == 2 ? kSidebarAddress : layout == 1 ? kSideTabsAddress : kChromeAddress); };
  const auto compose = [&] {
    if (dark()) SDL_SetRenderDrawColor(renderer, 21, 23, 28, 255);
    else SDL_SetRenderDrawColor(renderer, 255, 255, 255, 255);
    SDL_RenderClear(renderer);
    int outW = 0, outH = 0;
    SDL_GetRenderOutputSize(renderer, &outW, &outH);
    const int bar = std::min(barPixels(), outH), left = std::min(leftPixels(), outW);
    const bool showChrome = chromeVisible();
    if (texture) {
      const int right = inPixels(rightPoints()), bottom = inPixels(bottomPoints());
      const SDL_FRect page{static_cast<float>(left), static_cast<float>(bar), static_cast<float>(std::max(1, outW - left - right)), static_cast<float>(std::max(1, outH - bar - bottom))};
      SDL_RenderTexture(renderer, texture, nullptr, &page);
    }
    if (barTexture && showChrome) {
      // (The interface's picture is as large as the interface was told it is: laid over the window from its corner.)
      const float height = wholeWindow ? static_cast<float>(outH) : barTextureW > 0 ? static_cast<float>(barTextureH) * static_cast<float>(outW) / static_cast<float>(barTextureW) : static_cast<float>(bar);
      const SDL_FRect top{0, 0, static_cast<float>(outW), height};
      SDL_RenderTexture(renderer, barTexture, nullptr, &top);
    }
  };
  const auto present = [&] {
    compose();
    SDL_RenderPresent(renderer);
  };
  const auto sendGeometry = [&] {
    int w = 0, h = 0, pw = 0, ph = 0;
    SDL_GetWindowSize(window, &w, &h);
    SDL_GetWindowSizeInPixels(window, &pw, &ph);
    const float density = SDL_GetWindowPixelDensity(window);
    const int bar = barPixels(), barPts = barPoints(), left = leftPixels(), leftPts = leftPoints();
    Writer out;
    wire::Write(out, wire::Geometry{std::max(1, w - leftPts - rightPoints()), std::max(1, h - barPts - bottomPoints()), std::max(1, pw - left - inPixels(rightPoints())), std::max(1, ph - bar - inPixels(bottomPoints())),
                                    density, dark(), reducedMotion()});
    session.Broadcast(wire::ToRenderer::Resize, out.bytes());
    session.SendChrome(wire::ToRenderer::Resize, chromeGeometry());
  };
  const auto tellCapturing = [&](uint32_t host) {
    const auto has = [host](const auto& running) {
      const auto first = running.lower_bound({host, 0});
      return first != running.end() && first->first.first == host;
    };
    session.SetCapturing(host, has(cameras), has(microphones));
  };
  // (Stream 0: all of the host's.)
  const auto closeCaptures = [&](uint32_t host, uint32_t stream) {
    const auto of = [host, stream](const auto& entry) { return entry.first.first == host && (!stream || entry.first.second == stream); };
    const size_t closed = std::erase_if(cameras, of) + std::erase_if(microphones, of);
    if (closed) tellCapturing(host);
  };
  const auto stopAudioOf = [&](uint32_t host) {
    for (auto it = audio.begin(); it != audio.end();) it = (it->first >> 32) == host ? audio.erase(it) : std::next(it);
    heardAt.erase(host);
    if (soundTold.erase(host)) session.SetSounding(host, false);
    if (audio.empty() && audioTimer) {
      SDL_RemoveTimer(audioTimer);
      audioTimer = 0;
    }
  };

  // The pointer is taken back from the page that has it locked (the window lost the focus, or another page is in front): it is told, and gives up the lock.
  const auto releasePointer = [&] {
    if (!pointerLocked) return;
    pointerLocked = false;
    const uint32_t host = lockedHost;
    lockedHost = 0;
    SDL_SetWindowRelativeMouseMode(window, false);
    SDL_WarpMouseInWindow(window, lockedAtX, lockedAtY);
    if (host != 0) {
      wire::Input input;
      input.kind = wire::Input::Kind::PointerUnlock;
      Writer out;
      wire::Write(out, input);
      session.Send(host, wire::ToRenderer::Input, out.bytes());
    }
  };
  const auto handle = [&](Message& message) {
    if (message.type == kGone) {
      views.erase(message.host);
      titles.erase(message.host);
      stopAudioOf(message.host);
      closeCaptures(message.host, 0);
      awake.erase(message.host);
      if (message.host == pipHost) {
        pip.reset();
        pipHost = 0;
      }
      if (!message.bytes.empty() && message.bytes[0] != 0) running = false;
      return;
    }
    if (message.type == kOpenCamera) {
      const size_t tab = message.bytes.find('\t');
      const uint32_t host = message.host, request = static_cast<uint32_t>(std::strtoul(message.bytes.c_str(), nullptr, 10));
      const uint32_t stream = nextStream++;
      std::unique_ptr<CameraCapture> camera;
      if (cameras.size() < 4) {
        // (The device, and the size wanted: "id width height".)
        std::string device;
        int wide = 640, tall = 480;
        std::stringstream wanted(message.bytes.substr(tab + 1));
        std::getline(wanted, device, ' ');
        wanted >> wide >> tall;
        camera = CameraCapture::Start(device, std::clamp(wide, 16, 1920), std::clamp(tall, 16, 1080),
            [&session, host, stream](int width, int height, const std::string& pixels) {
              Writer out;
              out.U32(stream);
              out.I32(width);
              out.I32(height);
              out.String(pixels);
              session.Send(host, wire::ToRenderer::Camera, out.bytes());
            },
            nullptr);
      }
      if (!camera) return session.DialogAnswered(host, request, false, "NotFoundError");
      cameras[{host, stream}] = std::move(camera);
      tellCapturing(host);
      session.DialogAnswered(host, request, true, std::to_string(stream));
      return;
    }
    if (message.type == kPip) {
      const std::string body = message.bytes.substr(1);
      net::ipc::Reader in(body);
      const uint8_t op = static_cast<uint8_t>(message.bytes[0]);
      if (op == 0) {
        const uint32_t wide = in.U32(), tall = in.U32();
        if (!in.ok()) return;
        if (pipHost && pipHost != message.host) tellPip("close");
        pip = PipWindow::Open(static_cast<int>(std::min(wide, 8192u)), static_cast<int>(std::min(tall, 8192u)));
        pipHost = pip ? message.host : 0;
        if (pip) tellPip("resize");
        else session.PipEvent(message.host, "close", 0, 0);
      } else if (op == 1 && pip && message.host == pipHost) {
        const int wide = in.I32(), tall = in.I32();
        const std::string pixels = in.String(size_t{64} << 20);
        if (in.ok() && wide > 0 && tall > 0 && wide <= 8192 && tall <= 8192) pip->Show(wide, tall, pixels);
      } else if (op == 3 && pip && message.host == pipHost) {
        const bool paused = in.U8() != 0, muted = in.U8() != 0;
        const uint64_t position = in.U64(), duration = in.U64();
        if (in.ok()) pip->SetState(paused, muted, static_cast<double>(position) / 1000, static_cast<double>(duration) / 1000);
      } else if (op == 2 && message.host == pipHost) {
        pip.reset();
        pipHost = 0;
      }
      return;
    }
    if (message.type == kNotified) {
      const size_t first = message.bytes.find('\t'), second = message.bytes.find('\t', first + 1);
      const std::string what = message.bytes.substr(first + 1, second - first - 1), activation = message.bytes.substr(second + 1);
      if (what == "click") {
        // (Wayland lets a window come forward only with the token of the click: SDL takes it from the environment.)
        if (!activation.empty()) SDL_setenv_unsafe("XDG_ACTIVATION_TOKEN", activation.c_str(), 1);
        SDL_RestoreWindow(window);
        SDL_RaiseWindow(window);
      }
      session.NotificationEvent(std::strtoull(message.bytes.c_str(), nullptr, 10), what);
      return;
    }
    if (message.type == kOpenMicrophone) {
      const size_t tab = message.bytes.find('\t');
      const uint32_t host = message.host, request = static_cast<uint32_t>(std::strtoul(message.bytes.c_str(), nullptr, 10));
      const uint32_t stream = nextStream++;
      std::unique_ptr<MicrophoneCapture> microphone;
      if (microphones.size() < 4) {
        microphone = MicrophoneCapture::Start(message.bytes.substr(tab + 1),
            [&session, host, stream](const std::string& sound) {
              Writer out;
              out.U32(stream);
              out.String(sound);
              session.Send(host, wire::ToRenderer::Microphone, out.bytes());
            },
            nullptr);
      }
      if (!microphone) return session.DialogAnswered(host, request, false, "NotFoundError");
      microphones[{host, stream}] = std::move(microphone);
      tellCapturing(host);
      session.DialogAnswered(host, request, true, std::to_string(stream));
      return;
    }
    if (message.type == kListDevices) {
      const size_t tab = message.bytes.find('\t');
      const std::string named = message.bytes.substr(tab + 1);
      std::string list;
      for (const CaptureDevice& device : Cameras()) list += "videoinput\t" + device.id + "\t" + (named[0] == '1' ? device.label : std::string()) + "\n";
      for (const CaptureDevice& device : Microphones()) list += "audioinput\t" + device.id + "\t" + (named[1] == '1' ? device.label : std::string()) + "\n";
      session.DialogAnswered(message.host, static_cast<uint32_t>(std::strtoul(message.bytes.c_str(), nullptr, 10)), true, list);
      return;
    }
    if (message.type == kReadClipboard) {
      char* held = SDL_GetClipboardText();  // (the clipboard is the window's thread's)
      session.ClipboardText(message.host, static_cast<uint32_t>(std::strtoul(message.bytes.c_str(), nullptr, 10)), held ? held : "");
      SDL_free(held);
      return;
    }
    if (message.type == kPickFiles) {
      const size_t first = message.bytes.find('\t'), second = message.bytes.find('\t', first + 1);
      const uint32_t request = static_cast<uint32_t>(std::strtoul(message.bytes.c_str(), nullptr, 10));
      const bool multiple = message.bytes[first + 1] == '1';
      // (SOLAR_PICK_FILES=path:path, or "cancel": for trying it without a dialog to press.)
      if (const char* pick = std::getenv("SOLAR_PICK_FILES")) {
        std::vector<std::string> paths;
        std::stringstream list(std::strcmp(pick, "cancel") == 0 ? "" : pick);
        for (std::string path; std::getline(list, path, ':');) paths.push_back(path);
        if (!multiple && paths.size() > 1) paths.resize(1);
        session.FilesPicked(message.host, request, paths);
        return;
      }
      ShowFileDialog(window, message.host, request, message.bytes.substr(second + 1), multiple);
      return;
    }
    if (message.type == kAskSave) {
      // (SOLAR_DOWNLOAD_PICK=folder: for trying it without a dialog to press: the answer is that folder, or "cancel".)
      if (const char* pick = std::getenv("SOLAR_DOWNLOAD_PICK")) {
        const std::string chosen = std::strcmp(pick, "cancel") == 0 ? "" : (std::filesystem::path(pick) / std::filesystem::path(message.bytes).filename()).string();
        session.ChooseDownloadPath(message.host, chosen);
        return;
      }
      struct Question { uint32_t id; };
      auto* question = new Question{message.host};
      const std::string suggested = message.bytes;
      SDL_ShowSaveFileDialog([](void* data, const char* const* files, int) {
        // (From any thread: the answer is handed to the window's own.)
        std::unique_ptr<Question> asked(static_cast<Question*>(data));
        SDL_Event answer{};
        answer.type = SDL_EVENT_USER;
        answer.user.code = 3;
        answer.user.data1 = new std::string(files && files[0] ? files[0] : "");
        answer.user.data2 = reinterpret_cast<void*>(static_cast<uintptr_t>(asked->id));
        SDL_PushEvent(&answer);
      }, question, window, nullptr, 0, suggested.c_str());
      return;
    }
    if (message.type == kShown) {
      // The tab that is shown has its page's last picture put up at once (a tab that has no page yet shows nothing), and its title.
      const auto view = views.find(message.host);
      if (message.host == 0 || view == views.end() || view->second.lastFrame < 0) {
        if (texture) SDL_DestroyTexture(texture);
        texture = nullptr;
      } else {
        const auto buffer = view->second.buffers.find(static_cast<uint32_t>(view->second.lastFrame));
        const auto shape = view->second.shapes.find(static_cast<uint32_t>(view->second.lastFrame));
        if (buffer != view->second.buffers.end() && shape != view->second.shapes.end()) {
          if (!texture || textureW != shape->second.width || textureH != shape->second.height) {
            if (texture) SDL_DestroyTexture(texture);
            texture = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STREAMING, shape->second.width, shape->second.height);
            textureW = shape->second.width;
            textureH = shape->second.height;
          }
          if (texture) SDL_UpdateTexture(texture, nullptr, buffer->second.data(), shape->second.stride);
        }
      }
      const auto title = titles.find(message.host);
      SDL_SetWindowTitle(window, title == titles.end() || title->second.empty() ? "Solar" : title->second.c_str());
      present();
      return;
    }
    // (A descriptor comes only with a buffer: the one that came with another message is closed.)
    int fd = message.fd;
    message.fd = -1;
    const auto type = static_cast<wire::ToBrowser>(message.type);
    if (type != wire::ToBrowser::NewBuffer && fd >= 0) {
      ::close(fd);
      fd = -1;
    }
    // What is the session's to answer: navigations, commits, the history, the page's storage.
    if (session.Handle(message.host, message.type, message.bytes)) return;
    const bool shown = session.current() == message.host;
    net::ipc::Reader in(message.bytes);
    switch (type) {
      case wire::ToBrowser::NewBuffer: {
        wire::NewBuffer shape;
        if (!wire::Read(in, shape)) {
          if (fd >= 0) ::close(fd);
          break;
        }
        SharedMemory memory;
        if (!memory.Adopt(fd, static_cast<size_t>(shape.stride) * static_cast<size_t>(shape.height), false)) break;
        View& view = views[message.host];
        view.buffers[shape.index] = std::move(memory);
        view.shapes[shape.index] = shape;
        break;
      }
      case wire::ToBrowser::Frame: {
        wire::Frame frame;
        if (!wire::Read(in, frame)) break;
        View& view = views[message.host];
        const auto buffer = view.buffers.find(frame.index);
        if (buffer == view.buffers.end()) break;
        view.lastFrame = frame.index;
        if (message.host == session.chrome()) {
          const wire::NewBuffer& shape = view.shapes[frame.index];
          if (!barTexture || barTextureW != shape.width || barTextureH != shape.height) {
            if (barTexture) SDL_DestroyTexture(barTexture);
            barTexture = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STREAMING, shape.width, shape.height);
            barTextureW = shape.width;
            barTextureH = shape.height;
            if (barTexture) SDL_SetTextureBlendMode(barTexture, SDL_BLENDMODE_BLEND_PREMULTIPLIED);
          }
          if (barTexture) {
            SDL_UpdateTexture(barTexture, nullptr, buffer->second.data(), shape.stride);
            present();
          }
        } else if (shown) {
          if (frameLog) {
            const auto now = std::chrono::steady_clock::now();
            std::fprintf(stderr, "frame +%.1f ms at %.0f\n", std::chrono::duration<double, std::milli>(now - lastFrame).count(), std::chrono::duration<double, std::milli>(now.time_since_epoch()).count());
            lastFrame = now;
          }
          const wire::NewBuffer& shape = view.shapes[frame.index];
          if (!texture || textureW != shape.width || textureH != shape.height) {
            if (texture) SDL_DestroyTexture(texture);
            texture = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STREAMING, shape.width, shape.height);
            textureW = shape.width;
            textureH = shape.height;
          }
          if (texture) {
            SDL_UpdateTexture(texture, nullptr, buffer->second.data(), shape.stride);
            present();
          }
        }
        // (It is copied, or not wanted: the page may draw into it again.)
        Writer out;
        out.U32(frame.index);
        session.Send(message.host, wire::ToRenderer::BufferReleased, out.bytes());
        break;
      }
      // (What the page that is not shown asks of the window is not done: it is not the user's page yet.)
      case wire::ToBrowser::Title:
        titles[message.host] = message.bytes.substr(0, 4096);
        session.SetTitle(message.host, titles[message.host]);
        if (shown) SDL_SetWindowTitle(window, titles[message.host].c_str());
        break;
      case wire::ToBrowser::WakeLock:
        if (in.U8()) awake.insert(message.host);
        else awake.erase(message.host);
        break;
      case wire::ToBrowser::CameraClose: {
        const uint32_t stream = in.U32();
        if (in.ok() && stream) closeCaptures(message.host, stream);
        break;
      }
      case wire::ToBrowser::Clipboard:
        // (The page in front, or the interface: the address bar's own copy and cut.)
        if (shown || message.host == session.chrome()) SDL_SetClipboardText(message.bytes.c_str());
        break;
      case wire::ToBrowser::Fullscreen:
        if (shown) {
          fullscreen = !message.bytes.empty() && message.bytes[0] != 0;
          session.SetDialogsShown(!fullscreen && !noBar);
          {
            std::lock_guard<std::mutex> lock(g_hit.mutex);
            g_hit.fullscreen = fullscreen;
          }
          SDL_SetWindowFullscreen(window, fullscreen);
          sendGeometry();
        }
        break;
      case wire::ToBrowser::PointerLock:
        if (!shown) break;
        if (!message.bytes.empty() && message.bytes[0] != 0) {
          if (!pointerLocked) SDL_GetMouseState(&lockedAtX, &lockedAtY);
          SDL_SetWindowRelativeMouseMode(window, true);
          pointerLocked = true;
          lockedHost = message.host;
          lockedShown = session.current();
        } else if (pointerLocked && (message.host == lockedHost || lockedHost == 0)) {
          SDL_SetWindowRelativeMouseMode(window, false);
          SDL_WarpMouseInWindow(window, lockedAtX, lockedAtY);
          pointerLocked = false;
          lockedHost = 0;
        }
        break;
      case wire::ToBrowser::AudioOpen: {
        const uint32_t id = in.U32();
        const int rate = in.I32(), channels = in.I32();
        if (!in.ok() || audio.size() >= kMostStreams || audio.count(streamKey(message.host, id)) || rate < 8000 || rate > 192000 || channels < 1 || channels > 8) break;
        Stream stream;
        stream.output = MakeSdlAudioOutput();
        if (!stream.output->Start(rate, channels)) break;
        stream.rate = rate;
        stream.channels = channels;
        audio[streamKey(message.host, id)] = std::move(stream);
        if (!audioTimer) {
          // (Every so often the window tells the page how much sound it holds: a timer on another thread asks for it.)
          audioTimer = SDL_AddTimer(15, [](void*, SDL_TimerID, Uint32 interval) -> Uint32 {
            SDL_Event tick{};
            tick.type = SDL_EVENT_USER;
            tick.user.code = 1;
            SDL_PushEvent(&tick);
            return interval;
          }, nullptr);
        }
        break;
      }
      case wire::ToBrowser::AudioData: {
        const uint32_t id = in.U32();
        const std::string samples = in.String(size_t{4} << 20);
        const auto stream = audio.find(streamKey(message.host, id));
        if (!in.ok() || stream == audio.end()) break;
        const size_t frameBytes = sizeof(float) * static_cast<size_t>(stream->second.channels);
        const size_t frames = samples.size() / frameBytes;
        // (A page that sends sound faster than it is played is not let fill the memory: what is more than a few seconds ahead is dropped.)
        if (frames == 0 || stream->second.output->QueuedFrames() > static_cast<size_t>(stream->second.rate) * 5) break;
        std::vector<float> aligned(frames * static_cast<size_t>(stream->second.channels));
        std::memcpy(aligned.data(), samples.data(), aligned.size() * sizeof(float));
        stream->second.output->Queue(aligned.data(), frames);
        break;
      }
      case wire::ToBrowser::AudioPause: {
        const uint32_t id = in.U32();
        const bool paused = in.Bool();
        const auto stream = audio.find(streamKey(message.host, id));
        if (in.ok() && stream != audio.end()) {
          stream->second.output->Pause(paused);
          stream->second.paused = paused;
        }
        break;
      }
      case wire::ToBrowser::AudioClear: {
        const uint32_t id = in.U32();
        const auto stream = audio.find(streamKey(message.host, id));
        if (in.ok() && stream != audio.end()) stream->second.output->Clear();
        break;
      }
      case wire::ToBrowser::AudioClose: {
        const uint32_t id = in.U32();
        if (!in.ok()) break;
        audio.erase(streamKey(message.host, id));
        if (audio.empty() && audioTimer) {
          SDL_RemoveTimer(audioTimer);
          audioTimer = 0;
        }
        break;
      }
      case wire::ToBrowser::UiCommand: {
        // What the interface asks (only its own process is heard).
        const bool fromBar = message.host == session.chrome(), fromSettings = !fromBar && session.IsSettings(message.host), fromDownloads = !fromBar && !fromSettings && session.IsDownloadsPage(message.host), fromTasks = !fromBar && !fromSettings && !fromDownloads && session.IsTaskManagerPage(message.host);
        const bool fromNewTab = !fromBar && !fromSettings && !fromDownloads && !fromTasks && session.IsNewTabPage(message.host);
        if (!fromBar && !fromSettings && !fromDownloads && !fromTasks && !fromNewTab) break;
        const std::string& text = message.bytes;
        const size_t tab = text.find('\t');
        const std::string verb = text.substr(0, tab), rest = tab == std::string::npos ? "" : text.substr(tab + 1);
        if (fromTasks) {
          // (The task manager asks what the processes use, and for a tab to be ended: nothing else.)
          if (verb == "tasks" || verb == "ready") session.Send(message.host, wire::ToRenderer::UiState, session.TasksJson());
          else if (verb == "tm-close") session.CloseTab(static_cast<uint32_t>(std::max(0, std::atoi(rest.c_str()))));
          break;
        }
        if (fromDownloads && verb != "ready" && verb.rfind("dl-", 0) != 0) break;  // (the page of the downloads asks of the downloads and of nothing else)
        if (fromDownloads && verb == "ready") {
          session.PushState();
          break;
        }
        if (fromNewTab) {
          // The page of a new tab may read and change how it looks, and go where the user asks.
          if (verb == "ready") {
            session.Send(message.host, wire::ToRenderer::UiState, Settings::Instance().UserStyleJson());
            session.Send(message.host, wire::ToRenderer::UiState, Library::Instance().ShortcutsJson());
            session.Send(message.host, wire::ToRenderer::UiState, Settings::Instance().Json());
            if (const std::string picture = Library::PictureAddress(Settings::Instance().Get("ntPicture")); !picture.empty()) session.Send(message.host, wire::ToRenderer::UiState, "{\"picture\":\"" + picture + "\"}");
          } else if (verb == "themes") {
            session.ShowSettings("appearance");
          } else if (verb == "go") {
            const std::string where = AddressFromInput(rest, Settings::Instance().SearchAddress());
            if (!where.empty()) session.Go(where);
          } else if (verb == "set") {
            const size_t second = rest.find('\t');
            const std::string key = rest.substr(0, second);
            const bool own = key == "ntBackground" || key == "ntClock" || key == "ntShortcuts" || key == "ntName";
            if (own && second != std::string::npos && Settings::Instance().Set(key, rest.substr(second + 1))) {
              session.Send(message.host, wire::ToRenderer::UiState, Settings::Instance().Json());
            }
          } else if (verb == "pick") {
            static const SDL_DialogFileFilter kPictures[] = {{"Pictures", "png;jpg;jpeg;webp;gif"}};
            SDL_ShowOpenFileDialog([](void* data, const char* const* files, int) {
              if (!files || !files[0]) return;
              SDL_Event event{};
              event.type = SDL_EVENT_USER;
              event.user.code = kPictureEvent;
              event.user.data1 = new std::string(files[0]);
              event.user.data2 = data;
              SDL_PushEvent(&event);
            }, reinterpret_cast<void*>(static_cast<uintptr_t>(message.host)), window, kPictures, 1, nullptr, false);
          }
          break;
        }
        if (fromSettings) {
          // The settings page may read and change the settings, and do nothing else.
          if (verb == "ready") {
            session.Send(message.host, wire::ToRenderer::UiState, Settings::Instance().Json());
            if (const std::string section = session.TakeSettingsSection(); !section.empty()) session.Send(message.host, wire::ToRenderer::UiState, "{\"page\":\"" + section + "\"}");
          } else if (verb == "history") {
            session.Send(message.host, wire::ToRenderer::UiState, Library::Instance().HistoryJson());
          } else if (verb == "bookmarks") {
            session.Send(message.host, wire::ToRenderer::UiState, Library::Instance().BookmarksJson());
          } else if (verb == "save-theme") {
            if (Settings::Instance().AddTheme(rest)) {
              session.Send(message.host, wire::ToRenderer::UiState, Settings::Instance().Json());
              session.SendChrome(wire::ToRenderer::UiState, Settings::Instance().Json());
            }
          } else if (verb == "customize") {
            session.Send(message.host, wire::ToRenderer::UiState, Settings::Instance().CustomizeJson());
          } else if (verb == "css") {
            Settings::SetUserStyle(rest);
            session.SendChrome(wire::ToRenderer::UiState, Settings::Instance().UserStyleJson());
          } else if (verb == "export-ui") {
            ExportInterface();
          } else if (verb == "reload-ui") {
            if (!noBar) {
              if (barTexture) SDL_DestroyTexture(barTexture);
              barTexture = nullptr;
              session.OpenChrome(chromeGeometry(), chromeAddress());
            }
          } else if (verb == "permissions") {
            session.Send(message.host, wire::ToRenderer::UiState, session.PermissionsJson());
          } else if (verb == "unpermit") {
            if (const size_t tab = rest.find('\t'); tab != std::string::npos) session.RemovePermission(rest.substr(0, tab), rest.substr(tab + 1));
            session.Send(message.host, wire::ToRenderer::UiState, session.PermissionsJson());
          } else if (verb == "forget") {
            Library::Instance().Forget(rest);
            session.Send(message.host, wire::ToRenderer::UiState, Library::Instance().HistoryJson());
          } else if (verb == "unbookmark") {
            Library::Instance().RemoveBookmark(rest);
            session.Send(message.host, wire::ToRenderer::UiState, Library::Instance().BookmarksJson());
            session.PushState();
          } else if (verb == "open") {
            // (From the lists of the history and the bookmarks: web and file addresses only.)
            if (rest.rfind("http://", 0) == 0 || rest.rfind("https://", 0) == 0 || rest.rfind("file:", 0) == 0) session.NewTab(rest);
          } else if (verb == "clear") {
            if (rest == "history" || rest == "cookies" || rest == "sitedata" || rest == "reset") {
              session.ClearData(rest);
              if (rest == "reset") {
                session.Send(message.host, wire::ToRenderer::UiState, Settings::Instance().Json());
                session.DefaultZoomChanged();
                sendGeometry();
                present();
              }
              session.Send(message.host, wire::ToRenderer::UiState, "{\"cleared\":\"" + rest + "\"}");
            }
          } else if (verb == "set") {
            const size_t second = rest.find('\t');
            // (The picture's file is only ever one the user chose in the file window.)
            if (second != std::string::npos && rest.substr(0, second) != "ntPicture" && Settings::Instance().Set(rest.substr(0, second), rest.substr(second + 1))) {
              session.Send(message.host, wire::ToRenderer::UiState, Settings::Instance().Json());
              if (rest.rfind("blockAds\t", 0) == 0) session.Broadcast(wire::ToRenderer::Blocking, Settings::Instance().Get("blockAds") == "on" ? "\x01" : std::string(1, '\0'));
              // The tabs are moved to the other layout at once: another interface is started for it, and the pages are told how large they are now.
              // The colours too: the pages and the interface are told (they are given the size again, with the colours the user wants).
              if (rest.rfind("tabSide\t", 0) == 0) session.PushState();
              if (rest.rfind("zoom\t", 0) == 0) session.DefaultZoomChanged();
              if (rest.rfind("restore\t", 0) == 0) session.PushState();
              if (rest.rfind("theme\t", 0) == 0 || rest.rfind("reduceMotion\t", 0) == 0) {
                sendGeometry();
                present();
              }
              const int wantLayout = layoutOf(Settings::Instance().Get("tabs"));
              if (wantLayout != layout || rest.rfind("customUi\t", 0) == 0) {
                layout = wantLayout;
                insets = usualInsets(layout);
                wholeWindow = layout != 0;
                overlay = 0;
                overlayFull = false;
                barFocused = false;
                capture = 0;
                if (barTexture) SDL_DestroyTexture(barTexture);
                barTexture = nullptr;
                if (!noBar) session.OpenChrome(chromeGeometry(), chromeAddress());
                sendGeometry();
                present();
              } else {
                session.SendChrome(wire::ToRenderer::UiState, Settings::Instance().Json());
              }
            }
          }
          break;
        }
        if (verb == "go") {
          const std::string where = AddressFromInput(rest, Settings::Instance().SearchAddress());
          barFocused = false;
          if (!where.empty()) session.Go(where);
        } else if (verb == "back") session.Back();
        else if (verb == "forward") session.Forward();
        else if (verb == "reload") session.Reload();
        else if (verb == "focus") barFocused = rest == "1";
        else if (verb == "zoom") session.Zoom(std::atoi(rest.c_str()));
        else if (verb == "downloads-page") session.ShowPage(kDownloadsAddress);
        else if (verb == "taskmanager-page") session.ShowPage(kTaskManagerAddress);
        else if (verb == "dl-open" || verb == "dl-folder") {
          // A file that was downloaded is opened by the system's program for it, or the folder it is in is shown.
          const int number = std::atoi(rest.c_str());
          const std::string path = number > 0 ? session.DownloadPath(static_cast<uint32_t>(number)) : "";
          if (!path.empty()) {
            std::string target = verb == "dl-open" ? path : std::filesystem::path(path).parent_path().string();
            std::string encoded = "file://";
            for (unsigned char c : target) {
              if (std::isalnum(c) || c == '/' || c == '-' || c == '_' || c == '.' || c == '~') encoded += static_cast<char>(c);
              else {
                char hex[4];
                std::snprintf(hex, sizeof hex, "%%%02X", c);
                encoded += hex;
              }
            }
            SDL_OpenURL(encoded.c_str());
          }
        } else if (verb == "dl-cancel") session.CancelDownload(static_cast<uint32_t>(std::max(0, std::atoi(rest.c_str()))));
        else if (verb == "dl-clear") session.ClearDownloads();
        else if (verb == "find") {
          // find\t<words>\t<what>: the shown page is asked to find them (what: 0 from the start, 1 the next, 2 the one before, 3 stop).
          const size_t second = rest.rfind('\t');
          if (second != std::string::npos) {
            Writer out;
            out.String(rest.substr(0, second));
            out.U8(static_cast<uint8_t>(std::clamp(std::atoi(rest.c_str() + second + 1), 0, 3)));
            session.Send(session.current(), wire::ToRenderer::Find, out.bytes());
          }
        }
        else if (verb == "ready") {
          session.SendChrome(wire::ToRenderer::UiState, Settings::Instance().UserStyleJson());
          session.PushState();
          session.SendChrome(wire::ToRenderer::UiState, Settings::Instance().Json());
        } else if (verb == "settings") session.ShowPage(kSettingsAddress);
        else if (verb == "about") session.ShowSettings("about");
        else if (verb == "history-page") session.ShowSettings("history");
        else if (verb == "bookmarks-page") session.ShowSettings("bookmarks");
        else if (verb == "bookmark") session.ToggleBookmark();
        else if (verb == "printpage") session.Print();
        else if (verb == "overlay") {
          // The interface asks to be taller (a menu) or to be as it was: it takes the keys while it is, and the window tells the pages and it how large they are.
          overlayFull = rest.starts_with("full");
          int w = 0, h = 0;
          SDL_GetWindowSize(window, &w, &h);
          const int wanted = overlayFull ? std::max(0, h - insets.top) : std::clamp(std::atoi(rest.c_str()), 0, 600);
          int left = 0, right = 0;
          const size_t first = rest.find('\t');
          if (first != std::string::npos) std::sscanf(rest.c_str() + first + 1, "%d\t%d", &left, &right);
          overlayLeft = wanted > 0 ? left : 0;
          overlayRight = wanted > 0 ? right : 0;
          if (wanted != overlay) {
            overlay = wanted;
            barFocused = wanted > 0;
            if (!wholeWindow) sendGeometry();
          }
        }
        else if (verb == "drm") session.CloseDrmNotice(rest == "never");
        else if (verb == "print") {
          // (What the panel says: "preview", "save" or "cancel", then the options.)
          const size_t tab = rest.find('\t');
          session.PrintPanel(rest.substr(0, tab), tab == std::string::npos ? std::string() : rest.substr(tab + 1));
        }
        else if (verb == "dialog") {
          // (id, 1 or 0, and what was typed.)
          const size_t first = rest.find('\t'), second = first == std::string::npos ? first : rest.find('\t', first + 1);
          if (second != std::string::npos) session.AnswerDialog(static_cast<uint32_t>(std::max(0, std::atoi(rest.c_str()))), rest[first + 1] == '1', rest.substr(second + 1));
        }
        else if (verb == "newtab") {
          session.NewTab("");
          if (!noBar) {
            barFocused = true;
            session.SendChrome(wire::ToRenderer::UiState, "{\"focusAddress\":true}");
          }
        } else if (verb == "activate" || verb == "close") {
          const int number = std::atoi(rest.c_str());
          if (number > 0) {
            if (verb == "activate") session.Activate(static_cast<uint32_t>(number));
            else session.CloseTab(static_cast<uint32_t>(number));
            barFocused = false;
          }
        } else if (verb == "move") {
          // A tab is put at another place (by the interface, which has it dragged).
          const size_t second = rest.find('\t');
          const int number = std::atoi(rest.c_str()), place = second == std::string::npos ? -1 : std::atoi(rest.c_str() + second + 1);
          if (number > 0 && place >= 0) session.MoveTab(static_cast<uint32_t>(number), static_cast<size_t>(place));
        } else if (verb == "pin") {
          const size_t second = rest.find('\t');
          const int number = std::atoi(rest.c_str());
          if (number > 0 && second != std::string::npos) session.PinTab(static_cast<uint32_t>(number), rest[second + 1] == '1');
        } else if (verb == "min") SDL_MinimizeWindow(window);
        else if (verb == "max") {
          if (SDL_GetWindowFlags(window) & SDL_WINDOW_MAXIMIZED) SDL_RestoreWindow(window);
          else SDL_MaximizeWindow(window);
        } else if (verb == "quit") running = false;
        else if (verb == "insets") {
          Insets asked;
          if (std::sscanf(rest.c_str(), "%d,%d,%d,%d", &asked.top, &asked.right, &asked.bottom, &asked.left) == 4) {
            // (Bounded, so that a style of the user's cannot leave no page.)
            asked = {std::clamp(asked.top, 0, 240), std::clamp(asked.right, 0, 600), std::clamp(asked.bottom, 0, 240), std::clamp(asked.left, 0, 600)};
            if (asked.top != insets.top || asked.right != insets.right || asked.bottom != insets.bottom || asked.left != insets.left) {
              insets = asked;
              const bool whole = insets.left || insets.right || insets.bottom;
              if (whole != wholeWindow) {
                wholeWindow = whole;
                if (barTexture) SDL_DestroyTexture(barTexture);
                barTexture = nullptr;
              }
              sendGeometry();
              present();
            }
          }
        } else if (verb == "group") {
          // group \t what \t number [\t ..]
          std::vector<std::string> part(1);
          for (const char c : rest) {
            if (c == '\t') part.emplace_back();
            else part.back() += c;
          }
          const int number = part.size() > 1 ? std::atoi(part[1].c_str()) : 0;
          if (number > 0) {
            const uint32_t id = static_cast<uint32_t>(number);
            if (part[0] == "tab" && part.size() > 2) session.GroupTab(id, std::atoi(part[2].c_str()));
            else if (part[0] == "edit" && part.size() > 3) session.EditGroup(id, part[3], std::atoi(part[2].c_str()));
            else if (part[0] == "toggle") session.ToggleGroup(id);
            else if (part[0] == "ungroup") session.Ungroup(id);
            else if (part[0] == "close") session.CloseGroup(id);
          }
        } else if (verb == "duplicate") {
          if (const int number = std::atoi(rest.c_str()); number > 0) session.DuplicateTab(static_cast<uint32_t>(number));
        } else if (verb == "drag") {
          int left = 0, right = 0, bottom = kTabStripHeight, top = 0;
          if (std::sscanf(rest.c_str(), "%d,%d,%d,%d", &left, &right, &bottom, &top) >= 2) {
            std::lock_guard<std::mutex> lock(g_hit.mutex);
            g_hit.dragLeft = left;
            g_hit.dragRight = right;
            g_hit.dragTop = std::max(0, top);
            g_hit.dragBottom = std::max(0, bottom);
          }
        }
        break;
      }
      case wire::ToBrowser::FindResult: {
        // How many matches the shown page has: the interface says it in the find box.
        const uint32_t count = in.U32(), index = in.U32();
        if (shown && in.ok()) session.SendChrome(wire::ToRenderer::UiState, "{\"find\":{\"count\":" + std::to_string(count) + ",\"index\":" + std::to_string(index) + "}}");
        break;
      }
      case wire::ToBrowser::Quit:
        if (shown) running = false;
        break;
      default: break;
    }
  };

  if (!noBar) session.OpenChrome(chromeGeometry(), chromeAddress());
  session.SetWindowFlags(borderless, false);
  {
    const char* given = std::getenv("SOLAR_PERMISSIONS_FILE");
    session.SetPermissionsFile(given ? std::string(given) : (std::filesystem::path(Settings::Path()).parent_path() / "permissions").string());
  }
  // (A run that only takes a picture has no one to answer.)
  session.SetLocator(LocatePosition);
  session.SetDialogsShown(!noBar && (!std::getenv("SOLAR_GUI_SHOT") || std::getenv("SOLAR_BROWSER_SCRIPT")));
  if (before.empty()) session.Open(address);
  else session.Restore(before, front);
  sendGeometry();
  // (SOLAR_BROWSER_SCRIPT="wait:ms;go:address;back;forward": what the user would do with the history and the address bar, for trying the browser's side without a window to click in.)
  std::thread script;
  if (const char* steps = std::getenv("SOLAR_BROWSER_SCRIPT")) {
    script = std::thread([&session, window, steps = std::string(steps)] {
      size_t at = 0;
      while (at < steps.size()) {
        size_t end = steps.find(';', at);
        if (end == std::string::npos) end = steps.size();
        const std::string step = steps.substr(at, end - at);
        at = end + 1;
        if (step.rfind("wait:", 0) == 0) std::this_thread::sleep_for(std::chrono::milliseconds(std::atoi(step.c_str() + 5)));
        else if (step.rfind("go:", 0) == 0) session.Go(step.substr(3));
        else if (step.rfind("size:", 0) == 0) {
          // (A window that is made another size, as the user does: the pages are told as they are.)
          int w = 0, h = 0;
          std::sscanf(step.c_str() + 5, "%dx%d", &w, &h);
          if (w > 0 && h > 0) SDL_SetWindowSize(window, w, h);
        }
        else if (step.rfind("shot:", 0) == 0) {
          SDL_Event ask{};
          ask.type = SDL_EVENT_USER;
          ask.user.code = 2;
          ask.user.data1 = SDL_strdup(step.c_str() + 5);
          SDL_PushEvent(&ask);
        }
        else if (step.rfind("rclick:", 0) == 0 || step.rfind("mclick:", 0) == 0) {
          // The right button (or the middle one), at x,y.
          float x = 0, y = 0;
          std::sscanf(step.c_str() + 7, "%f,%f", &x, &y);
          SDL_Event motion{};
          motion.type = SDL_EVENT_MOUSE_MOTION;
          motion.motion.x = x;
          motion.motion.y = y;
          SDL_PushEvent(&motion);
          for (const bool down : {true, false}) {
            SDL_Event press{};
            press.type = down ? SDL_EVENT_MOUSE_BUTTON_DOWN : SDL_EVENT_MOUSE_BUTTON_UP;
            press.button.button = step[0] == 'm' ? SDL_BUTTON_MIDDLE : SDL_BUTTON_RIGHT;
            press.button.down = down;
            press.button.x = x;
            press.button.y = y;
            SDL_PushEvent(&press);
            std::this_thread::sleep_for(std::chrono::milliseconds(40));
          }
        }
        else if (step.rfind("click:", 0) == 0 || step.rfind("move:", 0) == 0) {
          // (A click or a move of the pointer, as the user's: x,y in points.)
          float x = 0, y = 0;
          std::sscanf(step.c_str() + (step[0] == 'c' ? 6 : 5), "%f,%f", &x, &y);
          SDL_Event motion{};
          motion.type = SDL_EVENT_MOUSE_MOTION;
          motion.motion.x = x;
          motion.motion.y = y;
          SDL_PushEvent(&motion);
          if (step[0] == 'c') {
            for (const Uint32 type : {static_cast<Uint32>(SDL_EVENT_MOUSE_BUTTON_DOWN), static_cast<Uint32>(SDL_EVENT_MOUSE_BUTTON_UP)}) {
              SDL_Event press{};
              press.type = type;
              press.button.button = SDL_BUTTON_LEFT;
              press.button.down = type == SDL_EVENT_MOUSE_BUTTON_DOWN;
              press.button.x = x;
              press.button.y = y;
              SDL_PushEvent(&press);
              std::this_thread::sleep_for(std::chrono::milliseconds(40));
            }
          }
        } else if (step.rfind("wheel:", 0) == 0) {
          // wheel:count,every_ms,dy: that many notches of the wheel (dy of the wheel's), at the pointer.
          int count = 0, every = 16;
          float dy = -1;
          std::sscanf(step.c_str() + 6, "%d,%d,%f", &count, &every, &dy);
          std::fprintf(stderr, "wheel begins at %.0f\n", std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count());
          for (int i = 0; i < count; ++i) {
            SDL_Event wheel{};
            wheel.type = SDL_EVENT_MOUSE_WHEEL;
            wheel.wheel.y = dy;
            wheel.wheel.mouse_x = 600;
            wheel.wheel.mouse_y = 400;
            SDL_PushEvent(&wheel);
            std::this_thread::sleep_for(std::chrono::milliseconds(every));
          }
        } else if (step.rfind("dropfile:", 0) == 0) {
          // dropfile:x,y,path: a file dragged in from outside and dropped there.
          float x = 0, y = 0;
          int used = 0;
          std::sscanf(step.c_str() + 9, "%f,%f,%n", &x, &y, &used);
          static std::string path;
          path = step.substr(9 + static_cast<size_t>(used));
          for (const Uint32 type : {SDL_EVENT_DROP_BEGIN, SDL_EVENT_DROP_POSITION, SDL_EVENT_DROP_FILE, SDL_EVENT_DROP_COMPLETE}) {
            SDL_Event drop{};
            drop.type = type;
            drop.drop.x = x;
            drop.drop.y = y;
            if (type == SDL_EVENT_DROP_FILE) drop.drop.data = path.c_str();
            SDL_PushEvent(&drop);
            std::this_thread::sleep_for(std::chrono::milliseconds(150));
          }
        } else if (step.rfind("down:", 0) == 0 || step.rfind("up:", 0) == 0) {
          // down:x,y and up:x,y: the left button alone, for a picture in the middle of a drag.
          const bool down = step[0] == 'd';
          float x = 0, y = 0;
          std::sscanf(step.c_str() + (down ? 5 : 3), "%f,%f", &x, &y);
          SDL_Event motion{};
          motion.type = SDL_EVENT_MOUSE_MOTION;
          motion.motion.x = x;
          motion.motion.y = y;
          SDL_PushEvent(&motion);
          SDL_Event press{};
          press.type = down ? SDL_EVENT_MOUSE_BUTTON_DOWN : SDL_EVENT_MOUSE_BUTTON_UP;
          press.button.button = SDL_BUTTON_LEFT;
          press.button.down = down;
          press.button.x = x;
          press.button.y = y;
          SDL_PushEvent(&press);
        } else if (step.rfind("drag:", 0) == 0) {
          // drag:x1,y1,x2,y2: the button goes down at the first place, the pointer goes to the second in steps, and the button is let go.
          float x1 = 0, y1 = 0, x2 = 0, y2 = 0;
          std::sscanf(step.c_str() + 5, "%f,%f,%f,%f", &x1, &y1, &x2, &y2);
          const auto motion = [](float x, float y) {
            SDL_Event move{};
            move.type = SDL_EVENT_MOUSE_MOTION;
            move.motion.x = x;
            move.motion.y = y;
            SDL_PushEvent(&move);
          };
          const auto button = [](bool down, float x, float y) {
            SDL_Event press{};
            press.type = down ? SDL_EVENT_MOUSE_BUTTON_DOWN : SDL_EVENT_MOUSE_BUTTON_UP;
            press.button.button = SDL_BUTTON_LEFT;
            press.button.down = down;
            press.button.x = x;
            press.button.y = y;
            SDL_PushEvent(&press);
          };
          motion(x1, y1);
          std::this_thread::sleep_for(std::chrono::milliseconds(60));
          button(true, x1, y1);
          for (int i = 1; i <= 12; ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(40));
            motion(x1 + (x2 - x1) * i / 12, y1 + (y2 - y1) * i / 12);
          }
          std::this_thread::sleep_for(std::chrono::milliseconds(60));
          button(false, x2, y2);
        } else if (step.rfind("text:", 0) == 0) {
          SDL_Event typed{};
          typed.type = SDL_EVENT_TEXT_INPUT;
          typed.text.text = SDL_strdup(step.c_str() + 5);
          SDL_PushEvent(&typed);
        } else if (step.rfind("key:", 0) == 0) {
          // key:enter, key:escape, key:ctrl+l, key:alt+left ...
          std::string name = step.substr(4);
          SDL_Keymod mods = 0;
          for (const auto& [prefix, mod] : {std::pair<const char*, SDL_Keymod>{"ctrl+", SDL_KMOD_CTRL}, {"alt+", SDL_KMOD_ALT}, {"shift+", SDL_KMOD_SHIFT}}) {
            if (name.rfind(prefix, 0) == 0) {
              mods |= mod;
              name = name.substr(std::strlen(prefix));
            }
          }
          SDL_Keycode code = name == "enter" ? SDLK_RETURN : name == "escape" ? SDLK_ESCAPE : name == "left" ? SDLK_LEFT : name == "right" ? SDLK_RIGHT : name == "backspace" ? SDLK_BACKSPACE : name == "tab" ? SDLK_TAB : name.size() == 1 ? static_cast<SDL_Keycode>(name[0]) : SDLK_UNKNOWN;
          for (const bool down : {true, false}) {
            SDL_Event key{};
            key.type = down ? SDL_EVENT_KEY_DOWN : SDL_EVENT_KEY_UP;
            key.key.key = code;
            key.key.mod = mods;
            key.key.down = down;
            SDL_PushEvent(&key);
          }
        }
        else if (step == "back") session.Back();
        else if (step == "forward") session.Forward();
        else if (step == "entries") {
          const std::vector<std::string> entries = session.Entries();
          std::fprintf(stderr, "history (at %d):", session.Index());
          for (const std::string& entry : entries) std::fprintf(stderr, " %s", entry.c_str());
          std::fprintf(stderr, "\n");
        }
      }
    });
  }
  while (running) {
    const bool keep = awake.count(session.current()) || std::any_of(soundTold.begin(), soundTold.end(), [](const auto& told) { return told.second; });
    if (keep != screenKept) {
      screenKept = keep;
      if (keep) SDL_DisableScreenSaver();
      else SDL_EnableScreenSaver();
    }
    SDL_Event event;
    if (!SDL_WaitEvent(&event)) break;
    // (SOLAR_MEMORY: what of the allocator is in use, walked here, where this process allocates most.)
    if (static std::chrono::steady_clock::time_point counted; memory::Due(counted)) memory::FillAllocator();
    do {
      wire::Input input;
      input.mod = static_cast<uint16_t>(SDL_GetModState());
      bool forward = true;
      // (The picture-in-picture window's events are its own; with it open, closing the browser's window is not yet the last window closed.)
      if (pip && SDL_GetWindowFromEvent(&event) == pip->window()) {
        int permille = 0;
        const std::string asked = pip->Handle(event, permille);
        if (!asked.empty()) tellPip(asked.c_str(), permille);
        if (asked == "back") {
          SDL_RestoreWindow(window);
          SDL_RaiseWindow(window);
        }
        if (asked == "close" || asked == "back") {
          pip.reset();
          pipHost = 0;
        }
        continue;
      }
      if (event.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED && event.window.windowID == SDL_GetWindowID(window)) running = false;
      switch (event.type) {
        case SDL_EVENT_QUIT:
          running = false;
          forward = false;
          break;
        case SDL_EVENT_WINDOW_RESIZED:
        case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED: sendGeometry(); forward = false; break;
        case SDL_EVENT_WINDOW_EXPOSED: present(); forward = false; break;
        case SDL_EVENT_SYSTEM_THEME_CHANGED:
          // (The user changed the colours of the system: with "system" chosen, the pages and the interface follow.)
          if (Settings::Instance().Get("theme") == "system") {
            sendGeometry();
            present();
          }
          forward = false;
          break;
        case SDL_EVENT_WINDOW_MAXIMIZED:
        case SDL_EVENT_WINDOW_RESTORED: {
          const bool maximized = (SDL_GetWindowFlags(window) & SDL_WINDOW_MAXIMIZED) != 0;
          {
            std::lock_guard<std::mutex> lock(g_hit.mutex);
            g_hit.maximized = maximized;
          }
          session.SetWindowFlags(borderless, maximized);
          forward = false;
          break;
        }
        case SDL_EVENT_USER: {
          if (event.user.code == kPictureEvent) {
            const std::unique_ptr<std::string> path(static_cast<std::string*>(event.user.data1));
            const uint32_t host = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(event.user.data2));
            const std::string picture = Library::PictureAddress(*path);
            if (!picture.empty() && Settings::Instance().Set("ntPicture", *path)) {
              Settings::Instance().Set("ntBackground", "picture");
              session.Send(host, wire::ToRenderer::UiState, "{\"picture\":\"" + picture + "\"}");
              session.Send(host, wire::ToRenderer::UiState, Settings::Instance().Json());
            }
            forward = false;
            break;
          }
          if (event.user.code == kPickedEvent) {
            const std::unique_ptr<Picked> picked(static_cast<Picked*>(event.user.data1));
            session.FilesPicked(picked->host, picked->request, picked->paths);
            forward = false;
            break;
          }
          if (event.user.code == 3) {
            // The user answered where a download is to be kept (or did not).
            auto* answer = static_cast<std::string*>(event.user.data1);
            const uint32_t id = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(event.user.data2));
            session.ChooseDownloadPath(id, answer ? *answer : "");
            delete answer;
            forward = false;
            break;
          }
          if (event.user.code == 2) {
            // (A picture of the window, for looking at: the script asked for it.)
            char* path = static_cast<char*>(event.user.data1);
            if (path) {
              compose();
              if (SDL_Surface* surface = SDL_RenderReadPixels(renderer, nullptr)) {
                SDL_SaveBMP(surface, path);
                SDL_DestroySurface(surface);
              }
              SDL_RenderPresent(renderer);
              std::fprintf(stderr, "window picture: %s\n", path);
              SDL_free(path);
            }
            forward = false;
            break;
          }
          if (event.user.code == 1) {
            // (The timer of the sound: the page is told how much each stream has not played.)
            const Uint64 now = SDL_GetTicks();
            for (const auto& [key, stream] : audio) {
              const size_t queued = stream.output->QueuedFrames();
              Writer out;
              out.U32(static_cast<uint32_t>(key & 0xFFFFFFFFu));
              out.U64(queued);
              session.Send(static_cast<uint32_t>(key >> 32), wire::ToRenderer::AudioQueued, out.bytes());
              if (queued > 0 && !stream.paused) heardAt[static_cast<uint32_t>(key >> 32)] = now;
            }
            // (A page sounds while a stream of it has something to play, and for a moment after: the gaps between two pieces are not silence.)
            for (const auto& [host, at] : heardAt) {
              const bool sounding = now - at < 1000;
              const auto told = soundTold.find(host);
              if (told == soundTold.end() ? sounding : told->second != sounding) {
                soundTold[host] = sounding;
                session.SetSounding(host, sounding);
              }
            }
            forward = false;
            break;
          }
          std::deque<Message> mine;
          {
            std::lock_guard<std::mutex> lock(mutex);
            mine.swap(inbox);
          }
          for (Message& message : mine) handle(message);
          forward = false;
          break;
        }
        case SDL_EVENT_MOUSE_WHEEL:
          // (The wheel with the control key held is the zoom, not the scroll.)
          if ((SDL_GetModState() & SDL_KMOD_CTRL) != 0 && event.wheel.y != 0) {
            session.Zoom(event.wheel.y > 0 ? 1 : -1);
            forward = false;
            break;
          }
          input.kind = wire::Input::Kind::Wheel;
          input.x = event.wheel.x;
          input.y = event.wheel.y;
          input.xrel = event.wheel.mouse_x;
          input.yrel = event.wheel.mouse_y;
          break;
        case SDL_EVENT_TEXT_INPUT:
          input.kind = wire::Input::Kind::Text;
          input.text = event.text.text ? event.text.text : "";
          break;
        case SDL_EVENT_KEY_DOWN:
        case SDL_EVENT_KEY_UP:
          input.kind = event.type == SDL_EVENT_KEY_DOWN ? wire::Input::Kind::KeyDown : wire::Input::Kind::KeyUp;
          input.key = event.key.key;
          input.mod = event.key.mod;
          input.repeat = event.key.repeat;
          if (event.type == SDL_EVENT_KEY_DOWN && (((event.key.mod & SDL_KMOD_CTRL) && event.key.key == SDLK_V) || ((event.key.mod & SDL_KMOD_SHIFT) && event.key.key == SDLK_INSERT))) {
            char* held = SDL_GetClipboardText();
            input.clipboard = held ? held : "";
            SDL_free(held);
          }
          break;
        case SDL_EVENT_MOUSE_MOTION:
          input.kind = wire::Input::Kind::Motion;
          input.x = event.motion.x;
          input.y = event.motion.y;
          input.xrel = event.motion.xrel;
          input.yrel = event.motion.yrel;
          break;
        case SDL_EVENT_MOUSE_BUTTON_DOWN:
        case SDL_EVENT_MOUSE_BUTTON_UP:
          input.kind = event.type == SDL_EVENT_MOUSE_BUTTON_DOWN ? wire::Input::Kind::ButtonDown : wire::Input::Kind::ButtonUp;
          input.button = event.button.button;
          input.x = event.button.x;
          input.y = event.button.y;
          break;
        // Files dragged in from outside: the page hears where they are, and what is dropped on it is read and given to it.
        case SDL_EVENT_DROP_BEGIN:
          droppedFiles.clear();
          forward = false;
          break;
        case SDL_EVENT_DROP_POSITION:
          input.kind = wire::Input::Kind::FileOver;
          input.x = dropX = event.drop.x;
          input.y = dropY = event.drop.y;
          break;
        case SDL_EVENT_DROP_FILE:
          if (event.drop.data) droppedFiles.push_back(event.drop.data);
          dropX = event.drop.x;
          dropY = event.drop.y;
          forward = false;
          break;
        case SDL_EVENT_DROP_COMPLETE: {
          const float x = dropX - static_cast<float>(leftPoints()), y = dropY - static_cast<float>(barPoints());
          if (!droppedFiles.empty() && x >= 0 && y >= 0) {
            const float zoom = static_cast<float>(session.ActiveZoom());
            session.FilesDropped(session.current(), static_cast<int>(x / zoom), static_cast<int>(y / zoom), droppedFiles);
            forward = false;
          } else {
            input.kind = wire::Input::Kind::FileLeave;
          }
          droppedFiles.clear();
          break;
        }
        case SDL_EVENT_WINDOW_FOCUS_LOST:
          releasePointer();
          forward = false;
          break;
        default: forward = false; break;
      }
      // (Another page in front: the pointer is not the one that had it locked's any more.)
      if (pointerLocked && session.current() != lockedShown) releasePointer();
      if (forward) {
        uint32_t target = session.current();
        const float barPts = static_cast<float>(barPoints()), leftPts = static_cast<float>(leftPoints());
        const float barExtent = barPts > 0 ? barPts + (wholeWindow ? 0.0f : static_cast<float>(overlay)) : 0;
        const bool mouse = input.kind == wire::Input::Kind::FileOver || input.kind == wire::Input::Kind::Motion || input.kind == wire::Input::Kind::ButtonDown || input.kind == wire::Input::Kind::ButtonUp || input.kind == wire::Input::Kind::Wheel;
        if (mouse) {
          // The bar is the top of the window and the page the rest (its y starts under the bar); a button that went down in one keeps what follows until it is up.
          const float y = input.kind == wire::Input::Kind::Wheel ? input.yrel : input.y;
          const float x = input.kind == wire::Input::Kind::Wheel ? input.xrel : input.x;
          // (With the tabs at the side the interface also has the column at the left, and the whole window while a menu is open.)
          int windowW = 0, windowH = 0;
          SDL_GetWindowSize(window, &windowW, &windowH);
          bool inBar = y < barExtent || x < leftPts || (rightPoints() > 0 && x >= windowW - rightPoints()) || (bottomPoints() > 0 && y >= windowH - bottomPoints());
          if (overlay > 0) {
            // What comes down over the page (a menu) has all the window with the tabs at the side, or the band under the bar along the top; what has a place of its own (the find box) has that place.
            const float bottom = barPts + static_cast<float>(overlay);
            if (overlayRight > overlayLeft) inBar = inBar || (y < bottom && x >= overlayLeft && x < overlayRight);
            else inBar = inBar || wholeWindow || y < bottom;
          }
          // (A pointer that is locked is the page's wherever it is: it moves without a place, and what it would be over, the interface or a page of another tab, is not asked.)
          const int side = pointerLocked ? 2 : capture ? capture : (inBar ? 1 : 2);
          if (pointerLocked) target = lockedHost ? lockedHost : target;
          if (pointerLocked) {
            // (No press of it is the interface's to keep.)
          } else if (input.kind == wire::Input::Kind::ButtonDown) {
            capture = side;
            if (side == 2 && barFocused) {
              barFocused = false;
              session.SendChrome(wire::ToRenderer::UiState, "{\"blur\":true}");
            }
          } else if (input.kind == wire::Input::Kind::ButtonUp) {
            capture = 0;
          }
          if (side == 1) {
            if (input.kind == wire::Input::Kind::FileOver) input.kind = wire::Input::Kind::FileLeave;  // (the page's: the interface takes no files)
            else target = session.chrome();
          } else if (input.kind == wire::Input::Kind::Wheel) {
            input.yrel -= barPts;
            input.xrel -= leftPts;
          } else {
            input.y -= barPts;
            input.x -= leftPts;
          }
          if (side == 2) {
            // (The page is laid out for a window that is smaller by the zoom: what it is pointed at is in its own measure.)
            const float zoom = static_cast<float>(session.ActiveZoom());
            if (input.kind == wire::Input::Kind::Wheel) {
              input.xrel /= zoom;
              input.yrel /= zoom;
            } else {
              input.x /= zoom;
              input.y /= zoom;
            }
          }
        } else if (input.kind == wire::Input::Kind::KeyDown && !input.repeat) {
          // What the browser does with the keys before the page sees them.
          const bool ctrl = (input.mod & SDL_KMOD_CTRL) != 0, alt = (input.mod & SDL_KMOD_ALT) != 0;
          if ((ctrl && input.key == SDLK_L) || input.key == SDLK_F6) {
            if (!noBar && !fullscreen) {
              barFocused = true;
              session.SendChrome(wire::ToRenderer::UiState, "{\"focusAddress\":true}");
            }
            forward = false;
          } else if (ctrl && (input.mod & SDL_KMOD_SHIFT) && input.key == SDLK_U) {
            // The way back when the user's own styles or files have left the interface unusable.
            Settings::Instance().Set("customUi", Settings::Instance().Get("customUi") == "on" ? "off" : "on");
            if (!noBar) {
              insets = usualInsets(layout);
              wholeWindow = layout != 0;
              if (barTexture) SDL_DestroyTexture(barTexture);
              barTexture = nullptr;
              session.OpenChrome(chromeGeometry(), chromeAddress());
              sendGeometry();
            }
            forward = false;
          } else if (ctrl && input.key == SDLK_H) {
            session.ShowSettings("history");
            forward = false;
          } else if (ctrl && input.key == SDLK_D) {
            session.ToggleBookmark();
            forward = false;
          } else if (ctrl && input.key == SDLK_J) {
            session.ShowPage(kDownloadsAddress);
            forward = false;
          } else if (ctrl && input.key == SDLK_F) {
            if (!noBar && !fullscreen) {
              barFocused = true;
              session.SendChrome(wire::ToRenderer::UiState, "{\"openFind\":true}");
            }
            forward = false;
          } else if (ctrl && (input.key == SDLK_EQUALS || input.key == SDLK_PLUS || input.key == SDLK_KP_PLUS)) {
            session.Zoom(1);
            forward = false;
          } else if (ctrl && (input.key == SDLK_MINUS || input.key == SDLK_KP_MINUS)) {
            session.Zoom(-1);
            forward = false;
          } else if (ctrl && (input.key == SDLK_0 || input.key == SDLK_KP_0)) {
            session.Zoom(0);
            forward = false;
          } else if (ctrl && input.key == SDLK_T) {
            session.NewTab("");
            if (!noBar && !fullscreen) {
              barFocused = true;
              session.SendChrome(wire::ToRenderer::UiState, "{\"focusAddress\":true}");
            }
            forward = false;
          } else if (ctrl && input.key == SDLK_W) {
            session.CloseTab(session.activeTab());
            forward = false;
          } else if (ctrl && input.key == SDLK_TAB) {
            session.CycleTab((input.mod & SDL_KMOD_SHIFT) ? -1 : 1);
            barFocused = false;
            forward = false;
          } else if (alt && input.key == SDLK_LEFT) {
            session.Back();
            forward = false;
          } else if (alt && input.key == SDLK_RIGHT) {
            session.Forward();
            forward = false;
          } else if (ctrl && input.key == SDLK_P) {
            session.Print();
            forward = false;
          } else if ((ctrl && input.key == SDLK_R) || input.key == SDLK_F5) {
            session.Reload();
            forward = false;
          }
        }
        if (!mouse && barFocused) target = session.chrome();
        if (forward) {
          Writer out;
          wire::Write(out, input);
          session.Send(target, wire::ToRenderer::Input, out.bytes());
        }
      }
    } while (running && SDL_PollEvent(&event));
  }
  if (audioTimer) SDL_RemoveTimer(audioTimer);
  audio.clear();
  if (script.joinable()) script.join();
  // The pages are told that the window ends (one that is gone does not mind), and their end is waited for.
  const int code = session.Close();
  if (texture) SDL_DestroyTexture(texture);
  if (barTexture) SDL_DestroyTexture(barTexture);
  return code;
}

}  // namespace solar::gui
