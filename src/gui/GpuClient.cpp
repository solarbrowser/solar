/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

#include <cstdio>
#include "solar/gui/GpuClient.h"

#include <chrono>

#include "solar/gui/GpuWire.h"

namespace solar::gui {

GpuClient::GpuClient(int fd) : channel_(fd) {
  reader_ = std::thread([this] {
    uint8_t type = 0;
    std::string bytes;
    while (channel_.ReceiveRaw(type, bytes)) {
      net::ipc::Reader in(bytes);
      const uint32_t index = in.U32();
      const uint64_t serial = in.U64();
      if (!in.ok()) continue;
      (void)index;
      std::lock_guard<std::mutex> lock(mutex_);
      answered_ = serial;
      answeredOk_ = static_cast<gpu::FromGpu>(type) == gpu::FromGpu::Drawn;
      changed_.notify_all();
    }
    std::lock_guard<std::mutex> lock(mutex_);
    broken_ = true;
    changed_.notify_all();
  });
}

GpuClient::~GpuClient() {
  channel_.Shutdown();
  reader_.join();
}

bool GpuClient::ok() const { return !broken_; }

void GpuClient::Trim() {
  if (broken_) return;
  channel_.SendRaw(static_cast<uint8_t>(gpu::ToGpu::Trim), std::string());
}

bool GpuClient::Draw(const std::shared_ptr<const paint::DisplayList>& list, const SharedMemory& memory, uint32_t index, uint64_t generation, int width, int height, int stride, float density,
                     double scrollX, double scrollY, const ScrollbarShape& bar) {
  if (!list || broken_) return false;
  if (list != sent_) {
    for (const paint::EncodedMessage& message : encoder_.Encode(*list)) {
      if (!channel_.SendRaw(static_cast<uint8_t>(message.type), message.bytes)) return false;
    }
    sent_ = list;
  }
  for (const paint::EncodedMessage& message : encoder_.Dynamic()) {
    if (!channel_.SendRaw(static_cast<uint8_t>(message.type), message.bytes)) return false;
  }
  const auto known = announced_.find(index);
  if (known == announced_.end() || known->second != generation) {
    net::ipc::Writer out;
    gpu::Write(out, gpu::Buffer{index, width, height, stride});
    if (!channel_.SendRaw(static_cast<uint8_t>(gpu::ToGpu::Buffer), out.bytes(), memory.fd())) return false;
    announced_[index] = generation;
  }
  gpu::Draw draw;
  draw.index = index;
  draw.serial = ++serial_;
  draw.pixelWidth = width;
  draw.pixelHeight = height;
  draw.density = density;
  draw.scrollX = scrollX;
  draw.scrollY = scrollY;
  draw.barVisible = bar.visible;
  draw.barEmphasized = bar.emphasized;
  draw.barDragging = bar.dragging;
  draw.barAlpha = bar.alpha;
  draw.barTop = bar.top;
  draw.barHeight = bar.height;
  draw.windowWidth = bar.windowWidth;
  draw.windowHeight = bar.windowHeight;
  net::ipc::Writer out;
  gpu::Write(out, draw);
  if (!channel_.SendRaw(static_cast<uint8_t>(gpu::ToGpu::Draw), out.bytes())) return false;
  std::unique_lock<std::mutex> lock(mutex_);
  // (A picture is waited for for a few seconds: a GPU's process that does not answer is not waited for again.)
  const auto waitFrom = std::chrono::steady_clock::now();
  const bool arrived = changed_.wait_for(lock, std::chrono::seconds(4), [&] { return broken_ || answered_ >= draw.serial; });
  const bool good = arrived && !broken_ && answered_ == draw.serial && answeredOk_;
  if (!arrived) {
    // (A process that did not answer in four seconds is not waited for on each picture after it: that is a window that stops for four seconds at each frame. The page draws by itself from here on.)
    broken_ = true;
  }
  if (!good) {
    std::fprintf(stderr, "the GPU's process: no picture (%s; waited %.0f ms, answered %llu of %llu, said %s, serial of the list %llu)\n", !arrived ? "no answer in four seconds" : broken_ ? "the connection broke" : answered_ != draw.serial ? "the answer is of another picture" : "it said it could not draw",
                 std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - waitFrom).count(), (unsigned long long)answered_, (unsigned long long)draw.serial, answeredOk_ ? "drawn" : "failed", (unsigned long long)serial_);
  }
  return good;
}

}  // namespace solar::gui
