/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

#include "solar/gui/UiNatives.h"

#include <chrono>
#include <thread>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <vector>

#include "solar/dom/NodeBindingsInternal.h"
#include "solar/gui/Wire.h"
#include "solar/media/AudioGraph.h"
#include "solar/media/Player.h"
#include "solar/media/Recorder.h"
#include "solar/web/FetchBindingsInternal.h"

namespace solar::gui {

namespace qe = Quanta::Embed;
using Quanta::Context;
using Quanta::Value;

namespace {

net::ipc::Channel* g_link = nullptr;

Value Send(Context& ctx, Value, qe::Args args, Value) {
  if (!g_link || args.empty()) return qe::Undefined();
  const std::string text = qe::ToWtf8(ctx, args[0]);
  if (text.size() > (size_t{1} << 16)) return qe::Undefined();
  g_link->SendRaw(static_cast<uint8_t>(wire::ToBrowser::UiCommand), text);
  return qe::Undefined();
}

net::ipc::Channel* g_dialogLink = nullptr;

struct Answer {
  bool arrived = false, ok = false;
  std::string text;
};
std::mutex g_mutex;
std::condition_variable g_answered;
std::map<uint32_t, Answer*> g_waiting;  // (under the lock)
bool g_ended = false;
uint32_t g_nextDialog = 1;

// The permission requests that are not answered (the page's thread).
struct Asked {
  qe::Realm* realm;
  std::unique_ptr<qe::Persistent> callback;
};
std::map<uint32_t, Asked> g_asked;

bool SendDialog(uint32_t id, wire::DialogKind kind, const std::string& text, const std::string& value) {
  net::ipc::Writer out;
  out.U32(id);
  out.U8(static_cast<uint8_t>(kind));
  out.String(text.substr(0, wire::kMaxDialogText));
  out.String(value.substr(0, wire::kMaxDialogText));
  return g_dialogLink && g_dialogLink->SendRaw(static_cast<uint8_t>(wire::ToBrowser::Dialog), out.bytes());
}

// Sends and waits, however long the user takes.
bool AskAndWait(wire::DialogKind kind, const std::string& text, const std::string& value, Answer& answer) {
  uint32_t id;
  {
    std::lock_guard<std::mutex> lock(g_mutex);
    if (g_ended) return false;
    id = g_nextDialog++;
    g_waiting[id] = &answer;
  }
  const bool sent = SendDialog(id, kind, text, value);
  std::unique_lock<std::mutex> lock(g_mutex);
  if (sent) g_answered.wait(lock, [&] { return answer.arrived || g_ended; });
  g_waiting.erase(id);
  return answer.arrived;
}

Value Dialog(Context& ctx, Value, qe::Args args, Value) {
  const int kind = args.size() > 0 ? static_cast<int>(args[0].to_number()) : 0;
  if (kind < 0 || kind > 2) return qe::Null();
  const std::string message = args.size() > 1 ? qe::ToWtf8(ctx, args[1]) : std::string();
  const std::string value = args.size() > 2 ? qe::ToWtf8(ctx, args[2]) : std::string();
  Answer answer;
  if (!AskAndWait(static_cast<wire::DialogKind>(kind), message, value, answer) || !answer.ok) return qe::Null();
  return qe::FromWtf8(ctx, answer.text);
}

// The picks that are not answered, with the files as they come in (the page's thread).
struct PickedFile {
  std::string name, type, bytes;
  uint64_t changed = 0;
};
struct Picking {
  qe::Realm* realm;
  std::unique_ptr<qe::Persistent> callback;
  std::vector<PickedFile> files;
};
std::map<uint32_t, Picking> g_picking;
std::function<void(int, int, const std::function<Value(Context&)>&)> g_drop;

Value FilesOf(Context& ctx, std::vector<PickedFile>& picked) {
  std::vector<Value> files;
  for (PickedFile& file : picked) files.push_back(qe::FromObject(web::NewFile(ctx, std::move(file.bytes), file.name, file.type, static_cast<int64_t>(file.changed))));
  return qe::NewArray(ctx, files);
}

Value PickFiles(Context& ctx, Value, qe::Args args, Value) {
  if (args.size() < 3) return qe::Undefined();
  const std::string accept = qe::ToWtf8(ctx, args[0]);
  uint32_t id;
  {
    std::lock_guard<std::mutex> lock(g_mutex);
    id = g_nextDialog++;
  }
  g_picking[id] = Picking{qe::Realm::FromContext(ctx), std::make_unique<qe::Persistent>(ctx, args[2]), {}};
  SendDialog(id, wire::DialogKind::PickFiles, accept, qe::ToBoolean(args[1]) ? "multiple" : "");
  return qe::Undefined();
}

Value ClipboardWrite(Context& ctx, Value, qe::Args args, Value) {
  if (g_dialogLink && !args.empty()) {
    const std::string text = qe::ToWtf8(ctx, args[0]);
    if (text.size() <= wire::kMaxClipboard) g_dialogLink->SendRaw(static_cast<uint8_t>(wire::ToBrowser::Clipboard), text);
  }
  return qe::Undefined();
}

void SendOpenWindow(net::ipc::Channel& link, const std::string& address, const std::string& method, const std::string& body, const std::string& type, bool activate) {
  if (address.size() > (size_t{1} << 16) || body.size() > wire::kMaxNavigationBody) return;
  net::ipc::Writer out;
  out.String(address);
  out.String(method);
  out.String(body);
  out.String(type);
  out.U8(activate ? 1 : 0);
  link.SendRaw(static_cast<uint8_t>(wire::ToBrowser::OpenWindow), out.bytes());
}

// __solarOpenWindow(address, method, body, type): the body is a text or a Blob.
Value Open(Context& ctx, Value, qe::Args args, Value) {
  if (!g_dialogLink || args.empty()) return qe::Undefined();
  const std::string address = qe::ToWtf8(ctx, args[0]);
  const std::string method = args.size() > 1 ? qe::ToWtf8(ctx, args[1]) : "GET";
  std::string body, type = args.size() > 3 ? qe::ToWtf8(ctx, args[3]) : std::string();
  if (args.size() > 2 && !qe::IsUndefined(args[2])) {
    const web::JsBlob* blob = Quanta::DOMObject::Cast<web::JsBlob>(args[2]);
    body = blob ? std::string(blob->Bytes()) : qe::ToWtf8(ctx, args[2]);
  }
  SendOpenWindow(*g_dialogLink, address, method, body, type, true);
  return qe::Undefined();
}

// The windows' listeners (__solarWindowListen), and the realm each opened window is talked to from (the page's thread).
std::map<qe::Realm*, std::unique_ptr<qe::Persistent>> g_windowListeners;
std::map<uint32_t, qe::Realm*> g_openedFrom;
qe::Realm* g_topWindow = nullptr;

Value WindowOpen(Context& ctx, Value, qe::Args args, Value) {
  Answer answer;
  const std::string address = args.size() > 0 ? qe::ToWtf8(ctx, args[0]) : std::string();
  const std::string origin = args.size() > 1 ? qe::ToWtf8(ctx, args[1]) : std::string();
  if (!AskAndWait(wire::DialogKind::OpenOpener, address, origin, answer) || !answer.ok) return Value(0.0);
  const uint32_t tab = static_cast<uint32_t>(std::strtoul(answer.text.c_str(), nullptr, 10));
  if (tab) g_openedFrom[tab] = qe::Realm::FromContext(ctx);
  return Value(static_cast<double>(tab));
}

Value Opener(Context&, Value, qe::Args, Value) {
  Answer answer;
  if (!AskAndWait(wire::DialogKind::Opener, "", "", answer)) return Value(0.0);
  return Value(static_cast<double>(std::strtoul(answer.text.c_str(), nullptr, 10)));
}

Value WindowAct(Context& ctx, Value, qe::Args args, Value) {
  if (!g_dialogLink || args.size() < 2) return qe::Undefined();
  net::ipc::Writer out;
  out.U32(static_cast<uint32_t>(args[0].to_number()));
  out.U8(static_cast<uint8_t>(args[1].to_number()));
  const std::string a = args.size() > 2 ? qe::ToWtf8(ctx, args[2]) : std::string();
  const std::string b = args.size() > 3 ? qe::ToWtf8(ctx, args[3]) : std::string();
  if (a.size() > wire::kMaxClipboard) return qe::Undefined();
  out.String(a);
  out.String(b);
  g_dialogLink->SendRaw(static_cast<uint8_t>(wire::ToBrowser::WindowOp), out.bytes());
  return qe::Undefined();
}

// __solarWindowListen(listener, top): listener(kind, tab, origin, data, wanted).
Value WindowListen(Context& ctx, Value, qe::Args args, Value) {
  if (args.empty()) return qe::Undefined();
  qe::Realm* realm = qe::Realm::FromContext(ctx);
  g_windowListeners[realm] = std::make_unique<qe::Persistent>(ctx, args[0]);
  if (args.size() > 1 && qe::ToBoolean(args[1])) g_topWindow = realm;
  return qe::Undefined();
}

// A camera's pictures as a video element shows them: the latest one (the link's thread puts it, the drawing takes it).
class LiveCamera final : public media::VideoSource {
 public:
  LiveCamera() { media::AddLivePictures(1); }
  ~LiveCamera() override { End(); }
  void End() {
    if (!ended_.exchange(true)) media::AddLivePictures(-1);
  }
  void Put(std::shared_ptr<const media::VideoFrame> frame) {
    std::lock_guard<std::mutex> lock(mutex_);
    frame_ = std::move(frame);
  }
  std::shared_ptr<const media::VideoFrame> Frame() override {
    std::lock_guard<std::mutex> lock(mutex_);
    return frame_;
  }
  media::PlayerState State() override {
    media::PlayerState state;
    std::lock_guard<std::mutex> lock(mutex_);
    if (frame_) {
      state.readyState = media::kHaveEnoughData;
      state.hasVideo = state.playing = true;
      state.videoWidth = frame_->width;
      state.videoHeight = frame_->height;
    }
    return state;
  }

 private:
  std::mutex mutex_;
  std::shared_ptr<const media::VideoFrame> frame_;
  std::atomic<bool> ended_{false};
};
std::mutex g_camerasMutex;
std::map<uint32_t, std::shared_ptr<LiveCamera>> g_cameras;  // by the stream's number (under g_camerasMutex)
uint64_t g_nextPicture = 1;
std::set<uint32_t> g_microphones;  // the streams of the page that are sound (under g_camerasMutex)

std::shared_ptr<LiveCamera> CameraOf(uint32_t stream) {
  std::lock_guard<std::mutex> lock(g_camerasMutex);
  const auto found = g_cameras.find(stream);
  return found == g_cameras.end() ? nullptr : found->second;
}

// The same, made where it is not yet: its first picture may still be on the way.
std::shared_ptr<LiveCamera> CameraSlot(uint32_t stream) {
  std::lock_guard<std::mutex> lock(g_camerasMutex);
  auto& slot = g_cameras[stream];
  if (!slot) slot = std::make_shared<LiveCamera>();
  return slot;
}

// __solarCameraShow(element or null, stream): the element shows the camera, or no longer does.
Value CameraShow(Context& ctx, Value, qe::Args args, Value) {
  if (args.size() < 2) return qe::Undefined();
  dom::Element* element = dom::ThisElement(ctx, args[0]);
  if (!element) {
    ctx.clear_exception();
    return qe::Undefined();
  }
  const uint32_t stream = static_cast<uint32_t>(args[1].to_number());
  media::AttachLive(element, stream ? CameraSlot(stream) : nullptr);
  return qe::Undefined();
}

// [width, height] of the pictures that come, [0, 0] before the first.
Value CameraSize(Context& ctx, Value, qe::Args args, Value) {
  const std::shared_ptr<LiveCamera> camera = args.empty() ? nullptr : CameraOf(static_cast<uint32_t>(args[0].to_number()));
  const media::PlayerState state = camera ? camera->State() : media::PlayerState{};
  const Value size[] = {Value(static_cast<double>(state.videoWidth)), Value(static_cast<double>(state.videoHeight))};
  return qe::NewArray(ctx, size);
}

void CloseStream(uint32_t stream) {
  if (!g_dialogLink) return;
  {
    std::lock_guard<std::mutex> lock(g_camerasMutex);
    const auto found = g_cameras.find(stream);
    if (found != g_cameras.end()) {
      found->second->End();
      g_cameras.erase(found);
    }
    if (g_microphones.erase(stream)) media::audio::EndLiveSound(stream);
  }
  net::ipc::Writer out;
  out.U32(stream);
  g_dialogLink->SendRaw(static_cast<uint8_t>(wire::ToBrowser::CameraClose), out.bytes());
}

Value CameraClose(Context&, Value, qe::Args args, Value) {
  if (!args.empty()) CloseStream(static_cast<uint32_t>(args[0].to_number()));
  return qe::Undefined();
}

Value PermissionState(Context& ctx, Value, qe::Args args, Value) {
  Answer answer;
  if (args.empty() || !AskAndWait(wire::DialogKind::PermissionState, qe::ToWtf8(ctx, args[0]), "", answer)) return qe::FromWtf8(ctx, "prompt");
  return qe::FromWtf8(ctx, answer.text);
}

// Asks something that is answered later: callback(text, ok).
void AskLater(Context& ctx, wire::DialogKind kind, const std::string& text, const Value& callback) {
  uint32_t id;
  {
    std::lock_guard<std::mutex> lock(g_mutex);
    id = g_nextDialog++;
  }
  g_asked[id] = Asked{qe::Realm::FromContext(ctx), std::make_unique<qe::Persistent>(ctx, callback)};
  SendDialog(id, kind, text, "");
}

Value PermissionRequest(Context& ctx, Value, qe::Args args, Value) {
  if (args.size() >= 2) AskLater(ctx, wire::DialogKind::Permission, qe::ToWtf8(ctx, args[0]), args[1]);
  return qe::Undefined();
}

Value ClipboardRead(Context& ctx, Value, qe::Args args, Value) {
  if (!args.empty()) AskLater(ctx, wire::DialogKind::ClipboardRead, "", args[0]);
  return qe::Undefined();
}

Value CameraOpen(Context& ctx, Value, qe::Args args, Value) {
  if (args.size() >= 2) AskLater(ctx, wire::DialogKind::OpenCamera, qe::ToWtf8(ctx, args[0]), args[1]);
  return qe::Undefined();
}

Value MicrophoneOpen(Context& ctx, Value, qe::Args args, Value) {
  if (args.size() >= 2) AskLater(ctx, wire::DialogKind::OpenMicrophone, qe::ToWtf8(ctx, args[0]), args[1]);
  return qe::Undefined();
}

// __solarMicEnable(stream, enabled): also how the page's side says it has a stream.
Value MicrophoneEnable(Context&, Value, qe::Args args, Value) {
  if (args.size() < 2) return qe::Undefined();
  const uint32_t stream = static_cast<uint32_t>(args[0].to_number());
  {
    std::lock_guard<std::mutex> lock(g_camerasMutex);
    g_microphones.insert(stream);
  }
  media::audio::EnableLiveSound(stream, args[1].to_boolean());
  return qe::Undefined();
}

// The recordings the page has going, by number (the page's thread).
struct Recording {
  qe::Realm* realm;
  std::unique_ptr<media::Recorder> recorder;
};
std::map<uint32_t, Recording> g_recordings;
uint32_t g_nextRecording = 1;

Value Bytes(Context& ctx, const std::string& bytes) {
  Value buffer = qe::NewArrayBuffer(ctx, bytes.size());
  if (auto out = qe::MutableBytesOf(buffer)) std::memcpy(out->data(), bytes.data(), bytes.size());
  return buffer;
}

// __solarRecordCan(picture)
Value RecordCan(Context&, Value, qe::Args args, Value) { return Value(media::Recorder::CanRecord(!args.empty() && args[0].to_boolean())); }

// __solarRecordStart(sound stream, picture stream, ogg, audio bits a second, video bits a second): the recording's number, 0 where it cannot be.
Value RecordStart(Context& ctx, Value, qe::Args args, Value) {
  if (args.size() < 5 || g_recordings.size() >= 4) return Value(0.0);
  media::Recorder::Setup setup;
  setup.sound = static_cast<uint32_t>(args[0].to_number());
  if (const uint32_t picture = static_cast<uint32_t>(args[1].to_number())) setup.picture = CameraSlot(picture);
  setup.ogg = args[2].to_boolean();
  setup.audioBitsPerSecond = static_cast<int>(std::clamp(args[3].to_number(), 0.0, 1e9));
  setup.videoBitsPerSecond = static_cast<int>(std::clamp(args[4].to_number(), 0.0, 1e9));
  std::unique_ptr<media::Recorder> recorder = media::Recorder::Start(setup);
  if (!recorder) return Value(0.0);
  const uint32_t number = g_nextRecording++;
  g_recordings[number] = Recording{qe::Realm::FromContext(ctx), std::move(recorder)};
  return Value(static_cast<double>(number));
}

// __solarRecord(number, op): 0 takes what was written, 1 pauses, 2 resumes, 3 ends it and takes the rest.
Value Record(Context& ctx, Value, qe::Args args, Value) {
  if (args.size() < 2) return qe::Undefined();
  const auto found = g_recordings.find(static_cast<uint32_t>(args[0].to_number()));
  const int op = static_cast<int>(args[1].to_number());
  if (found == g_recordings.end()) return Bytes(ctx, "");
  media::Recorder& recorder = *found->second.recorder;
  if (op == 1 || op == 2) {
    recorder.Pause(op == 1);
    return qe::Undefined();
  }
  if (op != 3) return Bytes(ctx, recorder.Take());
  const std::string rest = recorder.Finish();
  g_recordings.erase(found);
  return Bytes(ctx, rest);
}

// The notifications the page has shown, by number: who hears what becomes of each (the page's thread).
struct Shown {
  qe::Realm* realm;
  std::unique_ptr<qe::Persistent> listener;
};
std::map<uint32_t, Shown> g_notified;
uint32_t g_nextNotification = 1;

// __solarNotify(listener or null, 0 to show or 1 to close, number to close, title, body, tag): the number of the one shown.
Value Notify(Context& ctx, Value, qe::Args args, Value) {
  if (args.size() < 6 || !g_dialogLink) return Value(0.0);
  const bool close = args[1].to_number() != 0;
  const uint32_t number = close ? static_cast<uint32_t>(args[2].to_number()) : g_nextNotification++;
  if (!close) g_notified[number] = Shown{qe::Realm::FromContext(ctx), std::make_unique<qe::Persistent>(ctx, args[0])};
  net::ipc::Writer out;
  out.U32(number);
  out.U8(close ? 1 : 0);
  for (int i = 3; i < 6; ++i) out.String(qe::ToWtf8(ctx, args[static_cast<size_t>(i)]).substr(0, 1 << 11));
  g_dialogLink->SendRaw(static_cast<uint8_t>(wire::ToBrowser::Notify), out.bytes());
  return Value(static_cast<double>(number));
}

bool g_awake = false;  // the browser was last told that a wake lock is held
void SetAwake(bool held) {
  if (!g_dialogLink || held == g_awake) return;
  g_awake = held;
  net::ipc::Writer out;
  out.U8(held ? 1 : 0);
  g_dialogLink->SendRaw(static_cast<uint8_t>(wire::ToBrowser::WakeLock), out.bytes());
}

Value WakeLock(Context&, Value, qe::Args args, Value) {
  if (!args.empty()) SetAwake(args[0].to_boolean());
  return qe::Undefined();
}

// The video in the picture-in-picture window: a thread takes its pictures, makes them the window's size and sends them while there is one.
class PipPump {
 public:
  PipPump(std::shared_ptr<media::VideoSource> source, net::ipc::Channel& link) : source_(std::move(source)), link_(link), thread_([this] { Run(); }) {}
  ~PipPump() {
    stop_ = true;
    thread_.join();
  }
  void Source(std::shared_ptr<media::VideoSource> source) {
    std::lock_guard<std::mutex> lock(mutex_);
    source_ = std::move(source);
  }
  void Fit(int width, int height) {
    std::lock_guard<std::mutex> lock(mutex_);
    width_ = std::clamp(width, 64, 1920);
    height_ = std::clamp(height, 36, 1080);
    serial_ = 0;  // (the picture there is, made the new size)
  }

 private:
  void Run() {
    std::string pixels;
    while (!stop_) {
      std::this_thread::sleep_for(std::chrono::milliseconds(15));
      std::shared_ptr<media::VideoSource> source;
      int width = 0, height = 0;
      {
        std::lock_guard<std::mutex> lock(mutex_);
        source = source_;
        width = width_;
        height = height_;
      }
      if (source) Tell(source->State());
      const std::shared_ptr<const media::VideoFrame> frame = source ? source->Frame() : nullptr;
      if (!frame || frame->width <= 0 || frame->height <= 0 || frame->bgra.size() < static_cast<size_t>(frame->width) * static_cast<size_t>(frame->height) * 4) continue;
      {
        std::lock_guard<std::mutex> lock(mutex_);
        if (frame->serial == serial_) continue;
        serial_ = frame->serial;
      }
      // (No larger than the window, or than the video: the window scales what is smaller.)
      const double fit = std::min({1.0, static_cast<double>(width) / frame->width, static_cast<double>(height) / frame->height});
      const int w = std::max(1, static_cast<int>(frame->width * fit)), h = std::max(1, static_cast<int>(frame->height * fit));
      pixels.resize(static_cast<size_t>(w) * static_cast<size_t>(h) * 4);
      const int step = (frame->width << 16) / w, rise = (frame->height << 16) / h;
      for (int y = 0; y < h; ++y) {
        const uint8_t* from = frame->bgra.data() + static_cast<size_t>((y * rise) >> 16) * static_cast<size_t>(frame->width) * 4;
        char* to = pixels.data() + static_cast<size_t>(y) * static_cast<size_t>(w) * 4;
        for (int x = 0, at = 0; x < w; ++x, at += step) std::memcpy(to + x * 4, from + (at >> 16) * 4, 4);
      }
      net::ipc::Writer out;
      out.U8(1);
      out.I32(w);
      out.I32(h);
      out.String(pixels);
      link_.SendRaw(static_cast<uint8_t>(wire::ToBrowser::Pip), out.bytes());
      std::this_thread::sleep_for(std::chrono::milliseconds(15));  // (30 pictures a second are enough)
    }
  }

  // What the window's controls show, when it has changed.
  void Tell(const media::PlayerState& state) {
    const bool paused = !state.playing || state.ended;
    const double duration = std::isfinite(state.duration) ? state.duration : 0;
    const std::string now = std::to_string(paused) + std::to_string(state.muted) + " " + std::to_string(static_cast<long long>(state.currentTime * 4)) + " " + std::to_string(static_cast<long long>(duration));
    if (now == told_) return;
    told_ = now;
    net::ipc::Writer out;
    out.U8(3);
    out.U8(paused ? 1 : 0);
    out.U8(state.muted ? 1 : 0);
    out.U64(static_cast<uint64_t>(std::max(0.0, state.currentTime) * 1000));
    out.U64(static_cast<uint64_t>(std::max(0.0, duration) * 1000));
    link_.SendRaw(static_cast<uint8_t>(wire::ToBrowser::Pip), out.bytes());
  }

  std::mutex mutex_;
  std::shared_ptr<media::VideoSource> source_;
  std::string told_;  // (the pump's thread's)
  uint64_t serial_ = 0;
  int width_ = 480, height_ = 270;
  net::ipc::Channel& link_;
  std::atomic<bool> stop_{false};
  std::thread thread_;
};
struct Pip {
  qe::Realm* realm = nullptr;
  std::unique_ptr<qe::Persistent> listener;
  std::unique_ptr<PipPump> pump;
  const void* element = nullptr;  // (the video: only compared)
};
Pip g_pip;

void SendPip(uint8_t op, uint32_t width = 0, uint32_t height = 0) {
  if (!g_dialogLink) return;
  net::ipc::Writer out;
  out.U8(op);
  if (op == 0) {
    out.U32(width);
    out.U32(height);
  }
  g_dialogLink->SendRaw(static_cast<uint8_t>(wire::ToBrowser::Pip), out.bytes());
}

void EndPip() {
  if (g_pip.element) {
    media::SetElsewhere(g_pip.element, false);
    dom::NoteTreeChange();  // (the page is painted again, with the video where it was)
    g_pip.element = nullptr;
  }
  g_pip.pump.reset();
  g_pip.listener.reset();
  g_pip.realm = nullptr;
}

// __solarPip(video or null, listener, width, height): the window shows the video (true), or is closed. With the video already in it, its source is looked at again.
Value ShowPip(Context& ctx, Value, qe::Args args, Value) {
  if (args.empty() || args[0].is_null() || !g_dialogLink) {
    if (g_pip.pump) {
      EndPip();
      SendPip(2);
    }
    return Value(false);
  }
  dom::Element* element = dom::ThisElement(ctx, args[0]);
  if (!element) {
    ctx.clear_exception();
    return Value(false);
  }
  std::shared_ptr<media::VideoSource> source = media::SourceOf(element);
  if (!source) return Value(false);
  if (args.size() < 4) {
    if (g_pip.pump) g_pip.pump->Source(std::move(source));
    return Value(true);
  }
  EndPip();
  SendPip(0, static_cast<uint32_t>(args[2].to_number()), static_cast<uint32_t>(args[3].to_number()));
  g_pip.realm = qe::Realm::FromContext(ctx);
  g_pip.listener = std::make_unique<qe::Persistent>(ctx, args[1]);
  g_pip.pump = std::make_unique<PipPump>(std::move(source), *g_dialogLink);
  g_pip.element = element;
  media::SetElsewhere(element, true);
  dom::NoteTreeChange();
  return Value(true);
}

// The page's side of the button over a video (pictureinpicture.js): helper(0, x, y) looks, helper(1) takes the video it last found. By realm.
std::map<qe::Realm*, std::unique_ptr<qe::Persistent>> g_pipHelpers;

Value PipRegister(Context& ctx, Value, qe::Args args, Value) {
  if (!args.empty()) g_pipHelpers[qe::Realm::FromContext(ctx)] = std::make_unique<qe::Persistent>(ctx, args[0]);
  return qe::Undefined();
}

// __solarDrm(): the page asked for a decryption module there is none of.
Value Drm(Context&, Value, qe::Args, Value) {
  if (g_dialogLink) g_dialogLink->SendRaw(static_cast<uint8_t>(wire::ToBrowser::Drm), "");
  return qe::Undefined();
}

// __solarSaveDownload(name, bytes): a file for the downloads, sent in pieces a message can carry.
Value SaveDownload(Context& ctx, Value, qe::Args args, Value) {
  if (!g_dialogLink || args.size() < 2) return qe::Undefined();
  const std::string name = qe::ToWtf8(ctx, args[0]);
  const auto bytes = qe::BytesOf(args[1]);
  if (!bytes || name.size() > 4096) return qe::Undefined();
  constexpr size_t kPiece = size_t{8} << 20;
  size_t at = 0;
  do {
    const size_t take = std::min(kPiece, bytes->size() - at);
    net::ipc::Writer out;
    out.U8(at + take == bytes->size() ? 1 : 0);
    out.String(name);
    out.String(std::string(reinterpret_cast<const char*>(bytes->data()) + at, take));
    if (!g_dialogLink->SendRaw(static_cast<uint8_t>(wire::ToBrowser::SaveDownload), out.bytes())) break;
    at += take;
  } while (at < bytes->size());
  return qe::Undefined();
}

// __solarPrint(): the browser may show its print panel; the script goes on.
Value PrintAsked(Context&, Value, qe::Args, Value) {
  if (g_dialogLink) g_dialogLink->SendRaw(static_cast<uint8_t>(wire::ToBrowser::PrintWanted), "");
  return qe::Undefined();
}

// What the panel asks for (the page's thread): the latest is the one answered.
struct PrintAsk {
  std::string options;
  bool preview = false;
};
std::optional<PrintAsk> g_printAsk;

Value CameraList(Context& ctx, Value, qe::Args args, Value) {
  if (!args.empty()) AskLater(ctx, wire::DialogKind::Devices, "", args[0]);
  return qe::Undefined();
}

Value Position(Context& ctx, Value, qe::Args args, Value) {
  if (!args.empty()) AskLater(ctx, wire::DialogKind::Position, "", args[0]);
  return qe::Undefined();
}

}  // namespace

void InstallDialogNatives(qe::Realm& realm, net::ipc::Channel& link) {
  g_dialogLink = &link;
  Context& ctx = realm.GetContext();
  qe::DefineGlobalFunction(ctx, "__solarDialog", Dialog, 3);
  qe::DefineGlobalFunction(ctx, "__solarPermission", PermissionState, 1);
  qe::DefineGlobalFunction(ctx, "__solarPermissionRequest", PermissionRequest, 2);
  qe::DefineGlobalFunction(ctx, "__solarPosition", Position, 1);
  qe::DefineGlobalFunction(ctx, "__solarPickFiles", PickFiles, 3);
  qe::DefineGlobalFunction(ctx, "__solarClipboardWrite", ClipboardWrite, 1);
  qe::DefineGlobalFunction(ctx, "__solarClipboardRead", ClipboardRead, 1);
  qe::DefineGlobalFunction(ctx, "__solarOpenWindow", Open, 4);
  qe::DefineGlobalFunction(ctx, "__solarWindowOpen", WindowOpen, 2);
  qe::DefineGlobalFunction(ctx, "__solarWindowOpener", Opener, 0);
  qe::DefineGlobalFunction(ctx, "__solarWindowAct", WindowAct, 4);
  qe::DefineGlobalFunction(ctx, "__solarWindowListen", WindowListen, 2);
  qe::DefineGlobalFunction(ctx, "__solarCameraOpen", CameraOpen, 2);
  qe::DefineGlobalFunction(ctx, "__solarCameraList", CameraList, 1);
  qe::DefineGlobalFunction(ctx, "__solarCameraShow", CameraShow, 2);
  qe::DefineGlobalFunction(ctx, "__solarCameraSize", CameraSize, 1);
  qe::DefineGlobalFunction(ctx, "__solarCameraClose", CameraClose, 1);
  qe::DefineGlobalFunction(ctx, "__solarMicOpen", MicrophoneOpen, 2);
  qe::DefineGlobalFunction(ctx, "__solarMicEnable", MicrophoneEnable, 2);
  qe::DefineGlobalFunction(ctx, "__solarNotify", Notify, 6);
  qe::DefineGlobalFunction(ctx, "__solarWakeLock", WakeLock, 1);
  qe::DefineGlobalFunction(ctx, "__solarPrint", PrintAsked, 0);
  qe::DefineGlobalFunction(ctx, "__solarDrm", Drm, 0);
  qe::DefineGlobalFunction(ctx, "__solarSaveDownload", SaveDownload, 2);
  qe::DefineGlobalFunction(ctx, "__solarPip", ShowPip, 5);
  qe::DefineGlobalFunction(ctx, "__solarPipRegister", PipRegister, 1);
  qe::DefineGlobalFunction(ctx, "__solarRecordCan", RecordCan, 1);
  qe::DefineGlobalFunction(ctx, "__solarRecordStart", RecordStart, 5);
  qe::DefineGlobalFunction(ctx, "__solarRecord", Record, 2);
}

void OpenWindow(net::ipc::Channel& link, const std::string& address, bool activate) { SendOpenWindow(link, address, "GET", "", "", activate); }

bool DeliverDialogReply(const std::string& bytes) {
  net::ipc::Reader in(bytes);
  const uint32_t id = in.U32();
  const bool ok = in.Bool();
  std::string text = in.String(wire::kMaxClipboard);
  std::lock_guard<std::mutex> lock(g_mutex);
  const auto found = g_waiting.find(id);
  if (!in.ok() || found == g_waiting.end()) return false;
  found->second->arrived = true;
  found->second->ok = ok;
  found->second->text = std::move(text);
  g_answered.notify_all();
  return true;
}

void DeliverPermissionReply(const std::string& bytes) {
  net::ipc::Reader in(bytes);
  const uint32_t id = in.U32();
  const bool ok = in.Bool();
  const std::string text = in.String(wire::kMaxClipboard);
  const auto found = g_asked.find(id);
  if (!in.ok() || found == g_asked.end()) return;
  Asked asked = std::move(found->second);
  g_asked.erase(found);
  asked.realm->Run([&] {
    Context& ctx = asked.realm->GetContext();
    const Value argument = qe::FromWtf8(ctx, text);
    const Value arguments[] = {argument, Value(ok)};
    qe::Call(ctx, asked.callback->Get(), qe::Undefined(), arguments);
  });
}

void DeliverPicked(const std::string& bytes) {
  net::ipc::Reader in(bytes);
  const uint32_t id = in.U32();
  const uint8_t part = in.U8();
  // (The id 0 is what was dropped on the page: nothing asked for it.)
  if (in.ok() && id == 0 && part == static_cast<uint8_t>(wire::PickedPart::File)) g_picking.try_emplace(0, Picking{nullptr, nullptr, {}});
  const auto found = g_picking.find(id);
  if (!in.ok() || found == g_picking.end()) return;
  if (part == static_cast<uint8_t>(wire::PickedPart::File)) {
    PickedFile file;
    file.name = in.String(size_t{1} << 16);
    file.type = in.String(size_t{1} << 10);
    file.changed = in.U64();
    if (in.ok()) found->second.files.push_back(std::move(file));
    return;
  }
  if (part == static_cast<uint8_t>(wire::PickedPart::Bytes)) {
    const std::string piece = in.String(wire::kPickedPiece);
    if (in.ok() && !found->second.files.empty()) found->second.files.back().bytes += piece;
    return;
  }
  const bool any = in.Bool();
  const int x = in.I32(), y = in.I32();
  Picking picking = std::move(found->second);
  g_picking.erase(found);
  if (id == 0) {
    if (in.ok() && any && g_drop) g_drop(x, y, [&](Context& ctx) { return FilesOf(ctx, picking.files); });
    return;
  }
  picking.realm->Run([&] {
    Context& ctx = picking.realm->GetContext();
    const Value answer = in.ok() && any ? FilesOf(ctx, picking.files) : qe::Null();
    const Value arguments[] = {answer};
    qe::Call(ctx, picking.callback->Get(), qe::Undefined(), arguments);
  });
}

void DeliverWindowEvent(const std::string& bytes) {
  net::ipc::Reader in(bytes);
  const uint8_t kind = in.U8();
  const uint32_t tab = in.U32();
  const std::string origin = in.String(1 << 16);
  const std::string data = in.String(wire::kMaxClipboard);
  const std::string wanted = in.String(1 << 16);
  if (!in.ok()) return;
  const auto from = g_openedFrom.find(tab);
  const auto listener = g_windowListeners.find(from != g_openedFrom.end() ? from->second : g_topWindow);
  if (listener == g_windowListeners.end()) return;
  qe::Realm* realm = listener->first;
  realm->Run([&] {
    Context& ctx = realm->GetContext();
    const Value arguments[] = {Value(static_cast<double>(kind)), Value(static_cast<double>(tab)), qe::FromWtf8(ctx, origin), qe::FromWtf8(ctx, data), qe::FromWtf8(ctx, wanted)};
    qe::Call(ctx, listener->second->Get(), qe::Undefined(), arguments);
  });
}

void SetDropHandler(std::function<void(int, int, const std::function<Value(Context&)>&)> handler) { g_drop = std::move(handler); }

void DeliverCamera(const std::string& bytes) {
  net::ipc::Reader in(bytes);
  const uint32_t stream = in.U32();
  const int width = in.I32(), height = in.I32();
  const std::string pixels = in.String(size_t{64} << 20);
  if (!in.ok() || width <= 0 || height <= 0 || width > 8192 || height > 8192 || pixels.size() != static_cast<size_t>(width) * static_cast<size_t>(height) * 4) return;
  const std::shared_ptr<LiveCamera> camera = CameraSlot(stream);
  auto frame = std::make_shared<media::VideoFrame>();
  frame->width = width;
  frame->height = height;
  frame->bgra.assign(pixels.begin(), pixels.end());
  {
    std::lock_guard<std::mutex> lock(g_camerasMutex);
    frame->serial = g_nextPicture++;
  }
  camera->Put(std::move(frame));
}

bool PipVideoAt(qe::Realm& realm, double x, double y, double box[4]) {
  const auto found = g_pipHelpers.find(&realm);
  if (found == g_pipHelpers.end()) return false;
  bool any = false;
  realm.Run([&] {
    Context& ctx = realm.GetContext();
    const Value arguments[] = {Value(0.0), Value(x), Value(y)};
    const Value answer = qe::Call(ctx, found->second->Get(), qe::Undefined(), arguments);
    if (ctx.has_exception()) {
      ctx.clear_exception();
      return;
    }
    if (!qe::IsObject(answer)) return;
    for (uint32_t i = 0; i < 4; ++i) box[i] = qe::ToNumber(ctx, qe::GetIndex(ctx, answer, i));
    any = true;
  });
  return any;
}

void PipPressed(qe::Realm& realm) {
  const auto found = g_pipHelpers.find(&realm);
  if (found == g_pipHelpers.end()) return;
  realm.Run([&] {
    Context& ctx = realm.GetContext();
    const Value arguments[] = {Value(1.0)};
    qe::Call(ctx, found->second->Get(), qe::Undefined(), arguments);
    if (ctx.has_exception()) ctx.clear_exception();
  });
}

void DeliverPip(const std::string& bytes) {
  net::ipc::Reader in(bytes);
  const std::string what = in.String(16);
  const uint32_t width = in.U32(), height = in.U32();
  if (!in.ok() || !g_pip.listener) return;
  if (what == "resize" && g_pip.pump) g_pip.pump->Fit(static_cast<int>(width), static_cast<int>(height));
  qe::Realm* realm = g_pip.realm;
  qe::Persistent* listener = g_pip.listener.get();
  realm->Run([&] {
    Context& ctx = realm->GetContext();
    const Value arguments[] = {qe::FromWtf8(ctx, what), Value(static_cast<double>(width)), Value(static_cast<double>(height))};
    qe::Call(ctx, listener->Get(), qe::Undefined(), arguments);
  });
}

void DeliverPrint(const std::string& bytes) {
  net::ipc::Reader in(bytes);
  const std::string options = in.String(1 << 10);
  const bool preview = in.U8() != 0;
  if (in.ok()) g_printAsk = PrintAsk{options, preview};
}

bool TakePrint(std::string& options, bool& preview) {
  if (!g_printAsk) return false;
  options = g_printAsk->options;
  preview = g_printAsk->preview;
  g_printAsk.reset();
  return true;
}

void DeliverNotification(const std::string& bytes) {
  net::ipc::Reader in(bytes);
  const uint32_t number = in.U32();
  const std::string what = in.String(16);
  if (!in.ok()) return;
  const auto found = g_notified.find(number);
  if (found == g_notified.end()) return;
  qe::Realm* realm = found->second.realm;
  std::unique_ptr<qe::Persistent> done;
  const bool last = what == "close" || what == "error";
  if (last) done = std::move(found->second.listener);
  qe::Persistent* listener = last ? done.get() : found->second.listener.get();
  if (last) g_notified.erase(found);
  if (!listener) return;
  realm->Run([&] {
    Context& ctx = realm->GetContext();
    const Value arguments[] = {qe::FromWtf8(ctx, what)};
    qe::Call(ctx, listener->Get(), qe::Undefined(), arguments);
  });
}

void DeliverMicrophone(const std::string& bytes) {
  net::ipc::Reader in(bytes);
  const uint32_t stream = in.U32();
  const std::string sound = in.String(size_t{1} << 20);
  if (!in.ok() || sound.size() % sizeof(float) != 0) return;
  std::vector<float> samples(sound.size() / sizeof(float));
  std::memcpy(samples.data(), sound.data(), sound.size());
  media::audio::PutLiveSound(stream, samples.data(), samples.size());
}

void EndDialogs() {
  std::lock_guard<std::mutex> lock(g_mutex);
  g_ended = true;
  g_answered.notify_all();
}

void ForgetDialogRealm(qe::Realm* realm) {
  std::erase_if(g_asked, [realm](const auto& entry) { return entry.second.realm == realm; });
  std::erase_if(g_picking, [realm](const auto& entry) { return entry.second.realm == realm; });
  g_windowListeners.erase(realm);
  g_pipHelpers.erase(realm);
  if (g_pip.realm == realm) {
    EndPip();
    SendPip(2);
  }
  std::erase_if(g_notified, [realm](const auto& entry) { return entry.second.realm == realm; });
  std::erase_if(g_recordings, [realm](const auto& entry) { return entry.second.realm == realm; });
  std::erase_if(g_openedFrom, [realm](const auto& entry) { return entry.second == realm; });
  if (g_topWindow == realm) {
    // (The page is left, in a process that may go on: its cameras and microphones are not.)
    std::vector<uint32_t> running;
    {
      std::lock_guard<std::mutex> lock(g_camerasMutex);
      for (const auto& [stream, camera] : g_cameras) running.push_back(stream);
      running.insert(running.end(), g_microphones.begin(), g_microphones.end());
    }
    for (uint32_t stream : running) CloseStream(stream);
    g_topWindow = nullptr;
    SetAwake(false);
  }
}

void InstallUiNatives(qe::Realm& realm, net::ipc::Channel& link) {
  g_link = &link;
  qe::DefineGlobalFunction(realm.GetContext(), "__solarUiSend", Send, 1);
}

}  // namespace solar::gui
