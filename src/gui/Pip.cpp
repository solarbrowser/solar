/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

#include "solar/gui/Pip.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <thread>

#include <SDL3/SDL.h>

#include "include/core/SkCanvas.h"
#include "include/core/SkImage.h"
#include "include/core/SkPaint.h"
#include "include/core/SkPathBuilder.h"
#include "include/core/SkRRect.h"
#include "include/core/SkSurface.h"

#if defined(__linux__)
#include <unistd.h>

#include "solar/gui/SdBus.h"
#endif

namespace solar::gui {

namespace {

#if defined(__linux__)
// Wayland has no way for a program to keep its window over the others. KDE's window manager can be told to, by a script it is given over D-Bus: it is loaded, run once for the
// window of this process with that title, and unloaded.
void KeepAboveByKWin(const std::string& title) {
  std::thread([title] {
    static SdBus sd;
    static const bool have = sd.Open();
    if (!have) return;
    Bus* bus = nullptr;
    if (sd.openUser(&bus) < 0) return;
    sd.setCallTimeout(bus, 5'000'000);
    std::error_code error;
    const std::string path = (std::filesystem::temp_directory_path(error) / ("solar-pip-" + std::to_string(getpid()) + ".js")).string();
    {
      std::ofstream script(path, std::ios::trunc);
      script << "for (const w of (workspace.windowList ? workspace.windowList() : workspace.clientList())) if (w.pid === " << getpid() << " && w.caption === \"" << title
             << "\") w.keepAbove = true;\n";
    }
    const std::string name = "solar-pip-" + std::to_string(getpid());
    BusError bad;
    // (The window is the compositor's once it has been drawn: a moment is let pass.)
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    Message* reply = nullptr;
    if (sd.callMethod(bus, "org.kde.KWin", "/Scripting", "org.kde.kwin.Scripting", "loadScript", &bad, &reply, "ss", path.c_str(), name.c_str()) >= 0) {
      int id = -1;
      if (sd.read(reply, "i", &id) >= 0 && id >= 0) {
        const std::string object = "/Scripting/Script" + std::to_string(id);
        sd.callMethod(bus, "org.kde.KWin", object.c_str(), "org.kde.kwin.Script", "run", &bad, nullptr, "");
        sd.errorFree(&bad);
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        sd.callMethod(bus, "org.kde.KWin", "/Scripting", "org.kde.kwin.Scripting", "unloadScript", &bad, nullptr, "s", name.c_str());
      }
      sd.messageUnref(reply);
    }
    sd.errorFree(&bad);
    sd.flushCloseUnref(bus);
    std::filesystem::remove(path, error);
  }).detach();
}
#endif

constexpr const char* kTitle = "Picture-in-picture";
constexpr int kLongSide = 480, kShortestSide = 160;
constexpr int kEdge = 8;  // where the window is taken hold of to be sized

// Where the controls are, in the window's points.
struct Layout {
  SDL_FRect back, close, play, mute, track;
};
Layout LayoutOf(int width, int height) {
  const float w = static_cast<float>(width), h = static_cast<float>(height);
  Layout at;
  at.back = {10, 10, 34, 34};
  at.close = {w - 44, 10, 34, 34};
  at.play = {w / 2 - 42, h - 62, 40, 40};
  at.mute = {w / 2 + 2, h - 62, 40, 40};
  at.track = {14, h - 20, w - 28, 14};  // (the line is thin; what is clicked is not)
  return at;
}
bool Inside(const SDL_FRect& r, float x, float y) { return x >= r.x && x < r.x + r.w && y >= r.y && y < r.y + r.h; }

// The window is dragged by anywhere that is not a control, and sized by its edges.
SDL_HitTestResult HitTest(SDL_Window* window, const SDL_Point* at, void*) {
  int w = 0, h = 0;
  SDL_GetWindowSize(window, &w, &h);
  const bool left = at->x < kEdge, right = at->x >= w - kEdge, top = at->y < kEdge, bottom = at->y >= h - kEdge;
  if (top && left) return SDL_HITTEST_RESIZE_TOPLEFT;
  if (top && right) return SDL_HITTEST_RESIZE_TOPRIGHT;
  if (bottom && left) return SDL_HITTEST_RESIZE_BOTTOMLEFT;
  if (bottom && right) return SDL_HITTEST_RESIZE_BOTTOMRIGHT;
  const Layout controls = LayoutOf(w, h);
  const float x = static_cast<float>(at->x), y = static_cast<float>(at->y);
  for (const SDL_FRect* control : {&controls.back, &controls.close, &controls.play, &controls.mute, &controls.track}) {
    if (Inside(*control, x, y)) return SDL_HITTEST_NORMAL;
  }
  if (top) return SDL_HITTEST_RESIZE_TOP;
  if (bottom) return SDL_HITTEST_RESIZE_BOTTOM;
  if (left) return SDL_HITTEST_RESIZE_LEFT;
  if (right) return SDL_HITTEST_RESIZE_RIGHT;
  return SDL_HITTEST_DRAGGABLE;
}

// The window's points for a video of `shape` (height to width): its longer side the usual one.
void SizeFor(double shape, int longSide, int& width, int& height) {
  if (shape > 1) {
    height = longSide;
    width = std::max(kShortestSide, static_cast<int>(longSide / shape + 0.5));
  } else {
    width = longSide;
    height = std::max(90, static_cast<int>(longSide * shape + 0.5));
  }
}

void DrawControls(SkCanvas& canvas, int width, int height, bool paused, bool muted, double position, double duration) {
  const Layout at = LayoutOf(width, height);
  SkPaint shade;
  shade.setColor(SkColorSetARGB(70, 0, 0, 0));
  canvas.drawRect(SkRect::MakeWH(static_cast<float>(width), static_cast<float>(height)), shade);
  SkPaint back;
  back.setAntiAlias(true);
  back.setColor(SkColorSetARGB(170, 20, 20, 24));
  SkPaint white;
  white.setAntiAlias(true);
  white.setColor(SK_ColorWHITE);
  SkPaint stroke = white;
  stroke.setStyle(SkPaint::kStroke_Style);
  stroke.setStrokeWidth(2);
  stroke.setStrokeCap(SkPaint::kRound_Cap);
  stroke.setStrokeJoin(SkPaint::kRound_Join);
  const auto button = [&](const SDL_FRect& r) {
    canvas.drawRRect(SkRRect::MakeRectXY(SkRect::MakeXYWH(r.x, r.y, r.w, r.h), 9, 9), back);
    return SkPoint{r.x + r.w / 2, r.y + r.h / 2};
  };
  {  // back to the tab: a screen with an arrow into it
    const SkPoint c = button(at.back);
    SkPathBuilder screen;
    screen.moveTo(c.x() - 1, c.y() + 7).lineTo(c.x() - 9, c.y() + 7).lineTo(c.x() - 9, c.y() - 8).lineTo(c.x() + 9, c.y() - 8).lineTo(c.x() + 9, c.y() - 1);
    canvas.drawPath(screen.detach(), stroke);
    canvas.drawLine(c.x() + 9, c.y() + 9, c.x() + 2, c.y() + 2, stroke);
    SkPathBuilder head;
    head.moveTo(c.x() + 2, c.y() + 7).lineTo(c.x() + 2, c.y() + 2).lineTo(c.x() + 7, c.y() + 2);
    canvas.drawPath(head.detach(), stroke);
  }
  {  // close
    const SkPoint c = button(at.close);
    canvas.drawLine(c.x() - 6, c.y() - 6, c.x() + 6, c.y() + 6, stroke);
    canvas.drawLine(c.x() + 6, c.y() - 6, c.x() - 6, c.y() + 6, stroke);
  }
  {
    const SkPoint c = button(at.play);
    if (paused) {
      SkPathBuilder triangle;
      triangle.moveTo(c.x() - 5, c.y() - 8).lineTo(c.x() - 5, c.y() + 8).lineTo(c.x() + 9, c.y()).close();
      canvas.drawPath(triangle.detach(), white);
    } else {
      canvas.drawRRect(SkRRect::MakeRectXY(SkRect::MakeXYWH(c.x() - 7, c.y() - 8, 5, 16), 1.5f, 1.5f), white);
      canvas.drawRRect(SkRRect::MakeRectXY(SkRect::MakeXYWH(c.x() + 2, c.y() - 8, 5, 16), 1.5f, 1.5f), white);
    }
  }
  {
    const SkPoint c = button(at.mute);
    const float x = c.x() - 10;
    SkPathBuilder speaker;
    speaker.moveTo(x, c.y() - 3.5f).lineTo(x + 4.5f, c.y() - 3.5f).lineTo(x + 10, c.y() - 8).lineTo(x + 10, c.y() + 8).lineTo(x + 4.5f, c.y() + 3.5f).lineTo(x, c.y() + 3.5f).close();
    canvas.drawPath(speaker.detach(), white);
    if (muted) {
      canvas.drawLine(x + 13, c.y() - 4, x + 20, c.y() + 4, stroke);
      canvas.drawLine(x + 20, c.y() - 4, x + 13, c.y() + 4, stroke);
    } else {
      canvas.drawArc(SkRect::MakeLTRB(x + 7, c.y() - 5, x + 17, c.y() + 5), -55, 110, false, stroke);
      canvas.drawArc(SkRect::MakeLTRB(x + 5, c.y() - 9, x + 21, c.y() + 9), -55, 110, false, stroke);
    }
  }
  if (duration > 0) {
    const float y = at.track.y + at.track.h / 2, to = at.track.x + at.track.w * static_cast<float>(std::clamp(position / duration, 0.0, 1.0));
    SkPaint line;
    line.setAntiAlias(true);
    line.setColor(SkColorSetARGB(100, 255, 255, 255));
    canvas.drawRRect(SkRRect::MakeRectXY(SkRect::MakeXYWH(at.track.x, y - 2, at.track.w, 4), 2, 2), line);
    canvas.drawRRect(SkRRect::MakeRectXY(SkRect::MakeLTRB(at.track.x, y - 2, to, y + 2), 2, 2), white);
    canvas.drawCircle(to, y, 5, white);
  }
}

}  // namespace

std::unique_ptr<PipWindow> PipWindow::Open(int videoWidth, int videoHeight) {
  const double shape = videoWidth > 0 && videoHeight > 0 ? static_cast<double>(videoHeight) / videoWidth : 9.0 / 16;
  int width = 0, height = 0;
  SizeFor(shape, kLongSide, width, height);
  SDL_Window* window = SDL_CreateWindow(kTitle, width, height, SDL_WINDOW_BORDERLESS | SDL_WINDOW_RESIZABLE | SDL_WINDOW_ALWAYS_ON_TOP);
  if (!window) {
    std::fprintf(stderr, "picture-in-picture: %s\n", SDL_GetError());
    return nullptr;
  }
  auto out = std::unique_ptr<PipWindow>(new PipWindow(window));
  out->shape_ = shape;
  SDL_SetWindowAspectRatio(window, static_cast<float>(width) / height, static_cast<float>(width) / height);
  SDL_SetWindowMinimumSize(window, std::min(width, kShortestSide), std::min(height, 90));
  SDL_SetWindowHitTest(window, HitTest, nullptr);
  out->Draw();
  return out;
}

PipWindow::~PipWindow() { SDL_DestroyWindow(window_); }

int PipWindow::width() const {
  int w = 0, h = 0;
  SDL_GetWindowSizeInPixels(window_, &w, &h);
  return w;
}

int PipWindow::height() const {
  int w = 0, h = 0;
  SDL_GetWindowSizeInPixels(window_, &w, &h);
  return h;
}

// Another video in the window (the next of a feed) may be of another shape: the window takes it, its longer side as it was.
void PipWindow::Shape(int width, int height) {
  const double shape = static_cast<double>(height) / width;
  if (shape_ > 0 && std::abs(shape - shape_) / shape_ < 0.02) return;
  shape_ = shape;
  int w = 0, h = 0, wide = 0, tall = 0;
  SDL_GetWindowSize(window_, &w, &h);
  SizeFor(shape, std::max(w, h), wide, tall);
  SDL_SetWindowMinimumSize(window_, std::min(wide, kShortestSide), std::min(tall, 90));
  SDL_SetWindowAspectRatio(window_, static_cast<float>(wide) / tall, static_cast<float>(wide) / tall);
  SDL_SetWindowSize(window_, wide, tall);
}

void PipWindow::Show(int width, int height, const std::string& pixels) {
  pixels_ = pixels;
  pictureWidth_ = width;
  pictureHeight_ = height;
  Shape(width, height);
  Draw();
  KeepAbove();
}

void PipWindow::SetState(bool paused, bool muted, double position, double duration) {
  const bool seen = hovered_ || paused || paused_;
  paused_ = paused;
  muted_ = muted;
  position_ = position;
  duration_ = duration;
  if (seen) Draw();
}

void PipWindow::KeepAbove() {
  if (above_) return;
  above_ = true;
#if defined(__linux__)
  const char* driver = SDL_GetCurrentVideoDriver();
  const char* desktop = std::getenv("XDG_CURRENT_DESKTOP");
  if (driver && std::string(driver) == "wayland" && desktop && std::string(desktop).find("KDE") != std::string::npos) KeepAboveByKWin(kTitle);
#endif
}

void PipWindow::Draw() {
  SDL_Surface* surface = SDL_GetWindowSurface(window_);
  if (!surface) return;
  int points = 0, tall = 0;
  SDL_GetWindowSize(window_, &points, &tall);
  const SkImageInfo info = SkImageInfo::Make(surface->w, surface->h, kBGRA_8888_SkColorType, kPremul_SkAlphaType);
  const bool direct = SDL_BYTESPERPIXEL(surface->format) == 4;
  if (!direct || !SDL_LockSurface(surface)) return;
  if (sk_sp<SkSurface> target = SkSurfaces::WrapPixels(info, surface->pixels, static_cast<size_t>(surface->pitch))) {
    SkCanvas& canvas = *target->getCanvas();
    canvas.clear(SK_ColorBLACK);
    if (pictureWidth_ > 0 && pixels_.size() == static_cast<size_t>(pictureWidth_) * static_cast<size_t>(pictureHeight_) * 4) {
      const SkImageInfo picture = SkImageInfo::Make(pictureWidth_, pictureHeight_, kBGRA_8888_SkColorType, kOpaque_SkAlphaType);
      const SkPixmap map(picture, pixels_.data(), static_cast<size_t>(pictureWidth_) * 4);
      if (sk_sp<SkImage> image = SkImages::RasterFromPixmap(map, nullptr, nullptr)) {
        const float fit = std::min(static_cast<float>(surface->w) / pictureWidth_, static_cast<float>(surface->h) / pictureHeight_);
        const float w = pictureWidth_ * fit, h = pictureHeight_ * fit;
        canvas.drawImageRect(image, SkRect::MakeXYWH((surface->w - w) / 2, (surface->h - h) / 2, w, h), SkSamplingOptions(SkFilterMode::kLinear));
      }
    }
    if ((hovered_ || paused_) && points > 0) {
      canvas.scale(static_cast<float>(surface->w) / points, static_cast<float>(surface->h) / tall);
      DrawControls(canvas, points, tall, paused_, muted_, position_, duration_);
    }
  }
  SDL_UnlockSurface(surface);
  SDL_UpdateWindowSurface(window_);
}

std::string PipWindow::Handle(const SDL_Event& event, int& permille) {
  switch (event.type) {
    case SDL_EVENT_WINDOW_CLOSE_REQUESTED: return "close";
    case SDL_EVENT_WINDOW_RESIZED:
    case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED: Draw(); return "resize";
    case SDL_EVENT_WINDOW_EXPOSED: Draw(); return "";
    case SDL_EVENT_WINDOW_MOUSE_ENTER: hovered_ = true; Draw(); return "";
    case SDL_EVENT_WINDOW_MOUSE_LEAVE: hovered_ = false; Draw(); return "";
    case SDL_EVENT_MOUSE_MOTION:
      if (!hovered_) {
        hovered_ = true;
        Draw();
      }
      return "";
    case SDL_EVENT_MOUSE_BUTTON_UP: {
      if (event.button.button != SDL_BUTTON_LEFT) return "";
      int w = 0, h = 0;
      SDL_GetWindowSize(window_, &w, &h);
      const Layout at = LayoutOf(w, h);
      const float x = event.button.x, y = event.button.y;
      if (Inside(at.back, x, y)) return "back";
      if (Inside(at.close, x, y)) return "close";
      if (Inside(at.play, x, y)) return "toggle";
      if (Inside(at.mute, x, y)) return "mute";
      if (Inside(at.track, x, y) && duration_ > 0) {
        permille = static_cast<int>(std::clamp((x - at.track.x) / at.track.w, 0.f, 1.f) * 1000);
        return "seek";
      }
      return "";
    }
    case SDL_EVENT_KEY_DOWN:
      if (event.key.key == SDLK_SPACE || event.key.key == SDLK_K) return "toggle";
      if (event.key.key == SDLK_M) return "mute";
      return event.key.key == SDLK_ESCAPE ? "back" : "";
    default: return "";
  }
}

}  // namespace solar::gui
