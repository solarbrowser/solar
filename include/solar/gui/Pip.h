/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

#pragma once

#include <memory>
#include <string>

struct SDL_Window;
union SDL_Event;

namespace solar::gui {

// The picture-in-picture window: a window of its own with no frame, over the others, in the shape of the video, with the pictures a page sends and its own controls (back to
// the tab, close, play, sound, the position), shown while the pointer is over it or the video is paused. It is moved by dragging it and sized by its edges. The window's thread's.
class PipWindow {
 public:
  // For a video of this size; null where no window can be made.
  static std::unique_ptr<PipWindow> Open(int videoWidth, int videoHeight);
  ~PipWindow();
  PipWindow(const PipWindow&) = delete;
  PipWindow& operator=(const PipWindow&) = delete;

  SDL_Window* window() const { return window_; }
  int width() const;  // in pixels
  int height() const;
  // A picture to show: B, G, R, A, `width * height * 4` bytes. A video of another shape gives the window its shape.
  void Show(int width, int height, const std::string& pixels);
  void SetState(bool paused, bool muted, double position, double duration);
  // What an event of this window asks of the page: "close", "back" (to the tab), "toggle" (play or pause), "mute", "seek" (to `permille` of the whole), "resize"; empty for
  // nothing.
  std::string Handle(const SDL_Event& event, int& permille);

 private:
  explicit PipWindow(SDL_Window* window) : window_(window) {}
  void Draw();
  void KeepAbove();
  void Shape(int width, int height);

  SDL_Window* window_;
  std::string pixels_;
  int pictureWidth_ = 0, pictureHeight_ = 0;
  double shape_ = 0;  // height to width, of the video
  bool paused_ = false, muted_ = false, hovered_ = false, above_ = false;
  double position_ = 0, duration_ = 0;
};

}  // namespace solar::gui
