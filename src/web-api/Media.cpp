/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

#include "solar/web-api/Media.h"

#include <cinttypes>
#include <cmath>
#include <cstdio>
#include <map>
#include <memory>

#include "solar/dom/Damage.h"
#include "solar/dom/NodeBindingsInternal.h"
#include "solar/media/Controls.h"
#include "solar/media/Mse.h"
#include "solar/media/Player.h"
#include "solar/net/HttpClient.h"
#include "solar/net/PageFetch.h"
#include "solar/url/Parser.h"
#include "solar/web/BlobUrls.h"
#include "solar/web/FetchHost.h"

namespace solar::webapi {

namespace qe = Quanta::Embed;
using Quanta::Context;
using Quanta::Value;

namespace {

char g_key;

std::string Escape(const std::string& s) {
  std::string out = "\"";
  for (unsigned char c : s) {
    if (c == '"' || c == '\\') { out += '\\'; out += static_cast<char>(c); }
    else if (c < 0x20) { char b[8]; std::snprintf(b, sizeof b, "\\u%04x", c); out += b; }
    else out += static_cast<char>(c);
  }
  return out + "\"";
}

struct State;

// The fetches of one resource: ranges of it, one at a time, as the stream asks for them (src/media/Player.h, ByteStream). A fetch is of the loop; the stream asks from
// the thread of the player, so the request is posted.
struct Fetcher : std::enable_shared_from_this<Fetcher> {
  web::FetchHost* host = nullptr;
  net::Loop* loop = nullptr;  // (the program's: the player's thread asks for pieces through it while the host may be going)
  std::shared_ptr<media::ByteStream> stream;
  url::Url url;
  bool dead = false;

  struct Transfer final : net::PageFetchHandler {
    Fetcher* owner = nullptr;
    uint64_t generation = 0, from = 0, pos = 0;
    bool failed = false, settled = false, ended = false;
    static std::optional<std::string> HeaderOf(const net::PageResponse& response, const char* name) {
      for (const auto& [key, value] : response.headers) {
        std::string lower = key;
        for (char& c : lower) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        if (lower == name) return value;
      }
      return std::nullopt;
    }
    void OnResponse(const net::PageResponse& head) override {
      if (head.status == 206) {
        // Content-Range: bytes first-last/total
        uint64_t first = 0, last = 0, total = 0;
        const auto range = HeaderOf(head, "content-range");
        if (!range || std::sscanf(range->c_str(), "bytes %" SCNu64 "-%" SCNu64 "/%" SCNu64, &first, &last, &total) < 2 || first != from) {
          failed = true;
          return;
        }
        pos = first;
        if (total) owner->stream->SetTotal(total);
      } else if (head.status == 200 && from == 0) {
        // The server does not do ranges: the whole of it comes now.
        owner->stream->SetSequential();
        if (auto length = HeaderOf(head, "content-length")) owner->stream->SetTotal(static_cast<uint64_t>(std::strtoull(length->c_str(), nullptr, 10)));
        pos = 0;
      } else if (head.status == 416) {
        settled = true;
        owner->stream->FetchDone(generation, true, true);
      } else {
        failed = true;
      }
    }
    void OnBody(std::span<const uint8_t> data) override {
      if (failed || settled) return;
      owner->stream->Put(generation, pos, data.data(), data.size());
      pos += data.size();
    }
    void OnEnd() override {
      ended = true;
      if (!settled) owner->stream->FetchDone(generation, !failed);
    }
    void OnError(std::string_view) override {
      ended = true;
      if (!settled) owner->stream->FetchDone(generation, false);
    }
  };
  std::vector<std::unique_ptr<Transfer>> transfers;
  net::FetchHandle handle;

  // On the loop: [from, to) is fetched, and what was being fetched is let go of.
  void Start(uint64_t from, uint64_t to, uint64_t generation) {
    if (dead) return;
    handle.Cancel();
    std::erase_if(transfers, [](const std::unique_ptr<Transfer>& t) { return t->ended; });
    auto transfer = std::make_unique<Transfer>();
    transfer->owner = this;
    transfer->generation = generation;
    transfer->from = from;
    transfer->pos = from;
    // A media file the page plays: a no-cors request with the cookies of the page's, for the range the player wants.
    net::PageRequest request;
    request.url = url;
    request.destination = net::RequestDestination::Media;
    request.mode = net::RequestMode::NoCors;
    request.credentials = net::RequestCredentials::Include;
    request.timeout = std::chrono::minutes(2);
    request.sendsReferrer = true;
    request.pageUrl = host->config().pageUrl;
    request.topUrl = host->config().topUrl;
    request.tls = host->config().tls;
    request.headers.emplace_back("Accept", "*/*");
    request.headers.emplace_back("Range", "bytes=" + std::to_string(from) + "-" + std::to_string(to - 1));
    handle = host->config().client->StartFetch(std::move(request), *transfer);
    transfers.push_back(std::move(transfer));
  }
  void Stop() {
    dead = true;
    handle.Cancel();
    stream->Stop();
  }
};

// A MediaSource of the page: its buffers, and the callback that tells script that one of them finished what it was doing.
struct MseItem {
  std::shared_ptr<media::MseSource> source;
  std::map<uint32_t, std::shared_ptr<media::MseBuffer>> buffers;
  qe::Persistent callback;
};

struct Item {
  std::shared_ptr<media::Player> player;
  std::shared_ptr<media::ByteStream> stream;
  std::shared_ptr<Fetcher> fetcher;
  qe::Persistent callback;
  std::vector<dom::Element*> elements;
  bool controlsOn = false;            // the element has controls: what they show changes with the player's state
  int lastWidth = 0, lastHeight = 0;  // the size the elements were laid out with
};

// What the realm keeps: its players. When the realm goes they are closed, and nothing more is told to script.
struct State : std::enable_shared_from_this<State> {
  State(Context& c, web::FetchHost& h) : ctx(&h.context()), host(&h) {}
  ~State() { CloseAll(); }
  Context* ctx;
  web::FetchHost* host;
  std::map<uint32_t, std::unique_ptr<Item>> items;
  std::map<uint32_t, std::unique_ptr<MseItem>> sources;
  std::map<uint32_t, std::pair<uint32_t, std::shared_ptr<media::MseBuffer>>> bufferIndex;  // buffer number -> (source number, buffer)
  uint32_t next = 1, nextBuffer = 1;
  std::shared_ptr<bool> alive = std::make_shared<bool>(true);

  void CloseAll() {
    *alive = false;
    for (auto& [id, item] : items) Release(*item);
    items.clear();
    sources.clear();
    bufferIndex.clear();
  }
  void Release(Item& item) {
    if (item.fetcher) item.fetcher->Stop();
    for (dom::Element* element : item.elements) media::DetachPlayer(element);
    item.elements.clear();
    if (item.stream) item.stream->Finish(true);
    item.player.reset();
  }
};

struct Guard {
  explicit Guard(std::shared_ptr<State> s) : state(std::move(s)) {}
  ~Guard() { state->CloseAll(); }
  std::shared_ptr<State> state;
};

State* StateOf(Context& ctx) {
  web::FetchHost* host = web::HostOf(ctx);
  if (!host) return nullptr;
  if (auto found = host->Extension(&g_key)) return static_cast<Guard*>(found.get())->state.get();
  auto guard = std::make_shared<Guard>(std::make_shared<State>(ctx, *host));
  host->SetExtension(&g_key, guard);
  return guard->state.get();
}


// What the player's thread (or a MediaSource's) calls when it has something to tell: one task of the loop for all that happened meanwhile, which looks at the player's size (a
// video that has one now, or another, is laid out again) and calls the script's callback.
enum class Kind { Player, Source };
std::function<void()> Notifier(State* state, uint32_t id, Kind kind) {
  auto pending = std::make_shared<std::atomic<bool>>(false);
  web::FetchHost* host = state->host;
  std::shared_ptr<bool> alive = state->alive;
  // (The player's thread calls this, and it may do so as the page is being let go of: the loop is the program's, the host (and what it holds) is not.)
  net::Loop* loop = host->config().loop;
  return [state, id, kind, pending, host, alive, loop] {
    if (pending->exchange(true)) return;
    loop->Post([state, id, kind, pending, host, alive] {
      pending->store(false);
      if (!*alive) return;
      Context& c = *state->ctx;
      qe::Persistent* callback = nullptr;
      if (kind == Kind::Source) {
        const auto found = state->sources.find(id);
        if (found == state->sources.end()) return;
        callback = &found->second->callback;
      } else {
        const auto found = state->items.find(id);
        if (found == state->items.end()) return;
        Item& item = *found->second;
        if (item.player && !item.elements.empty()) {
          const media::PlayerState s = item.player->State();
          if (s.videoWidth != item.lastWidth || s.videoHeight != item.lastHeight) {
            item.lastWidth = s.videoWidth;
            item.lastHeight = s.videoHeight;
            for (dom::Element* element : item.elements) {
              dom::NoteDamage(element, dom::kDamageAttributes);
              dom::NoteTreeChangeAt(element);
            }
          }
        }
        // (A paused video with controls: they show the time, which does not draw itself as a playing one's does.)
        if (item.controlsOn && item.player && !item.player->playing()) {
          for (dom::Element* element : item.elements) {
            dom::NoteDamage(element, dom::kDamageAttributes);
            dom::NoteTreeChangeAt(element);
          }
        }
        callback = &item.callback;
      }
      qe::Call(c, callback->Get(), qe::Undefined());
      if (qe::HasException(c)) c.clear_exception();
      host->config().afterScript();
    });
  };
}

Item* ItemOf(State& state, Context& ctx, const Value& id) {
  const auto found = state.items.find(qe::ToUint32(ctx, id));
  return found == state.items.end() ? nullptr : found->second.get();
}

// __solarMediaControlsLayout(width, height): where the parts of the controls are (media/Controls.h), as JSON text: {bar, play: [from, to] or null, ...}.
Value ControlsLayoutJson(Context& ctx, Value, qe::Args args, Value) {
  if (args.size() < 2) return qe::Undefined();
  const media::ControlsLayout c = media::LayoutControls(static_cast<float>(qe::ToNumber(ctx, args[0])), static_cast<float>(qe::ToNumber(ctx, args[1])));
  auto span = [](const media::ControlsSpan& s) { return s.shown ? "[" + std::to_string(s.from) + "," + std::to_string(s.to) + "]" : std::string("null"); };
  return qe::FromWtf8(ctx, std::string("{\"any\":") + (c.any ? "true" : "false") + ",\"bar\":" + std::to_string(c.bar) + ",\"play\":" + span(c.play) + ",\"progress\":" + span(c.progress) + ",\"time\":" + span(c.time) +
                               ",\"mute\":" + span(c.mute) + ",\"slider\":" + span(c.slider) + ",\"fullscreen\":" + span(c.fullscreen) + ",\"pip\":" + span(c.pip) + "}");
}

// __solarMediaCanPlay(type, codecs): 0, 1 or 2.
Value CanPlay(Context& ctx, Value, qe::Args args, Value) {
  if (args.empty()) return qe::FromNumber(0);
  return qe::FromNumber(media::CanPlayType(qe::ToWtf8(ctx, args[0]), args.size() > 1 ? qe::ToWtf8(ctx, args[1]) : ""));
}

// __solarMediaOpen(url, callback): the number of a player that plays the resource, or -1. The callback is called (with no arguments) when its state or events have
// something new.
Value Open(Context& ctx, Value, qe::Args args, Value) {
  State* state = StateOf(ctx);
  if (!state || args.size() < 2 || !qe::IsCallable(args[1])) return qe::FromNumber(-1);
  const std::string address = qe::ToWtf8(ctx, args[0]);
  auto item = std::make_unique<Item>();
  item->stream = std::make_shared<media::ByteStream>();
  item->callback = qe::Persistent(ctx, args[1]);
  const uint32_t id = state->next++;
  item->player = media::Player::Create(item->stream, Notifier(state, id, Kind::Player));
  if (address.rfind("blob:", 0) == 0) {
    if (auto blob = web::LookupBlobUrl(address)) {
      item->stream->SetTotal(blob->data->size());
      item->stream->Append(reinterpret_cast<const uint8_t*>(blob->data->data()), blob->data->size());
      item->stream->Finish(false);
    } else {
      item->stream->Finish(true);
    }
  } else if (auto parsed = url::Parse(address); parsed && (parsed->scheme == "http" || parsed->scheme == "https")) {
    item->fetcher = std::make_shared<Fetcher>();
    item->fetcher->host = state->host;
    item->fetcher->loop = state->host->config().loop;
    item->fetcher->stream = item->stream;
    item->fetcher->url = *parsed;
    std::shared_ptr<Fetcher> fetcher = item->fetcher;
    item->stream->SetFetcher([fetcher](uint64_t from, uint64_t to, uint64_t generation) {
      fetcher->loop->Post([fetcher, from, to, generation] { fetcher->Start(from, to, generation); });
    });
  } else {
    item->stream->Finish(true);
  }
  state->items[id] = std::move(item);
  return qe::FromNumber(id);
}

// __solarMediaControl(id, what, value)
Value Control(Context& ctx, Value, qe::Args args, Value) {
  State* state = StateOf(ctx);
  if (!state || args.size() < 2) return qe::Undefined();
  Item* item = ItemOf(*state, ctx, args[0]);
  if (!item || !item->player) return qe::Undefined();
  const std::string what = qe::ToWtf8(ctx, args[1]);
  const Value value = args.size() > 2 ? args[2] : qe::Undefined();
  if (what == "play") item->player->Play();
  else if (what == "pause") item->player->Pause();
  else if (what == "seek") item->player->Seek(qe::ToNumber(ctx, value));
  else if (what == "volume") item->player->SetVolume(qe::ToNumber(ctx, value));
  else if (what == "muted") item->player->SetMuted(qe::ToBoolean(value));
  else if (what == "rate") item->player->SetRate(qe::ToNumber(ctx, value));
  else if (what == "loop") item->player->SetLoop(qe::ToBoolean(value));
  else if (what == "controls") {
    // The controls (shown on a video that has the attribute) are on or off: the list is made again, since what it draws changes.
    const bool visible = qe::ToBoolean(value);
    item->controlsOn = true;
    item->player->SetControlsVisible(visible);
    for (dom::Element* element : item->elements) { dom::NoteDamage(element, dom::kDamageAttributes); dom::NoteTreeChangeAt(element); }
  } else if (what == "fullscreen") {
    item->player->SetFullscreen(qe::ToBoolean(value));
    for (dom::Element* element : item->elements) { dom::NoteDamage(element, dom::kDamageAttributes); dom::NoteTreeChangeAt(element); }
  } else if (what == "ahead") item->player->SetBufferAhead(static_cast<uint64_t>(qe::ToNumber(ctx, value)));
  else if (what == "close") {
    const uint32_t id = qe::ToUint32(ctx, args[0]);
    state->Release(*item);
    // (The player's thread may be calling back: the item goes in a later task.)
    state->host->config().loop->Post([alive = state->alive, state, id] {
      if (*alive) state->items.erase(id);
    });
  }
  return qe::Undefined();
}

// __solarMediaState(id): the state as JSON text.
Value StateJson(Context& ctx, Value, qe::Args args, Value) {
  State* state = StateOf(ctx);
  if (!state || args.empty()) return qe::Undefined();
  Item* item = ItemOf(*state, ctx, args[0]);
  if (!item || !item->player) return qe::Undefined();
  const media::PlayerState s = item->player->State();
  auto number = [](double v) { return std::isnan(v) ? std::string("null") : (std::isinf(v) ? std::string("1e999") : std::to_string(v)); };
  std::string json = "{\"readyState\":" + std::to_string(s.readyState) + ",\"duration\":" + number(s.duration) + ",\"videoWidth\":" + std::to_string(s.videoWidth) +
                     ",\"videoHeight\":" + std::to_string(s.videoHeight) + ",\"hasVideo\":" + (s.hasVideo ? "true" : "false") + ",\"hasAudio\":" + (s.hasAudio ? "true" : "false") +
                     ",\"currentTime\":" + number(s.currentTime) + ",\"seeking\":" + (s.seeking ? "true" : "false") + ",\"ended\":" + (s.ended ? "true" : "false") +
                     ",\"stalled\":" + (s.stalled ? "true" : "false") + ",\"error\":" + std::to_string(s.error) + ",\"errorMessage\":" + Escape(s.errorMessage) + ",\"buffered\":[";
  for (size_t i = 0; i < s.buffered.size(); ++i) json += (i ? "," : "") + std::string("[") + number(s.buffered[i].start) + "," + number(s.buffered[i].end) + "]";
  return qe::FromWtf8(ctx, json + "]}");
}

// __solarMediaEvents(id): the events since last asked, as a JSON array of names.
Value EventsJson(Context& ctx, Value, qe::Args args, Value) {
  State* state = StateOf(ctx);
  if (!state || args.empty()) return qe::FromWtf8(ctx, "[]");
  Item* item = ItemOf(*state, ctx, args[0]);
  if (!item || !item->player) return qe::FromWtf8(ctx, "[]");
  std::string json = "[";
  bool first = true;
  for (const std::string& name : item->player->TakeEvents()) {
    json += (first ? "" : ",") + Escape(name);
    first = false;
  }
  return qe::FromWtf8(ctx, json + "]");
}

// __solarMediaAttach(id, element): the element is drawn with the player's pictures (and laid out with their size). With no player (id < 0) it is let go.
Value Attach(Context& ctx, Value, qe::Args args, Value) {
  State* state = StateOf(ctx);
  if (!state || args.size() < 2) return qe::Undefined();
  dom::Element* element = dom::ThisElement(ctx, args[1]);
  if (!element) {
    ctx.clear_exception();
    return qe::Undefined();
  }
  const double id = qe::ToNumber(ctx, args[0]);
  if (id < 0) {
    media::DetachPlayer(element);
    return qe::Undefined();
  }
  Item* item = ItemOf(*state, ctx, args[0]);
  if (!item || !item->player) return qe::Undefined();
  media::AttachPlayer(element, item->player);
  item->elements.push_back(element);
  { dom::NoteDamage(element, dom::kDamageAttributes); dom::NoteTreeChangeAt(element); }
  return qe::Undefined();
}



// ---- Media Source Extensions ----

// __solarMseCreate(callback): the number of a new MediaSource.
Value MseCreate(Context& ctx, Value, qe::Args args, Value) {
  State* state = StateOf(ctx);
  if (!state || args.empty() || !qe::IsCallable(args[0])) return qe::FromNumber(-1);
  auto item = std::make_unique<MseItem>();
  item->callback = qe::Persistent(ctx, args[0]);
  const uint32_t id = state->next++;
  item->source = media::MseSource::Create(Notifier(state, id, Kind::Source));
  state->sources[id] = std::move(item);
  return qe::FromNumber(id);
}

// __solarMseAddBuffer(source, mime): the number of a buffer, or -1 if the type cannot be played.
Value MseAddBuffer(Context& ctx, Value, qe::Args args, Value) {
  State* state = StateOf(ctx);
  if (!state || args.size() < 2) return qe::FromNumber(-1);
  const auto found = state->sources.find(qe::ToUint32(ctx, args[0]));
  if (found == state->sources.end()) return qe::FromNumber(-1);
  auto buffer = found->second->source->AddBuffer(qe::ToWtf8(ctx, args[1]));
  if (!buffer) return qe::FromNumber(-1);
  const uint32_t id = state->nextBuffer++;
  found->second->buffers[id] = buffer;
  state->bufferIndex[id] = {found->first, buffer};
  return qe::FromNumber(id);
}

// __solarMseAppend(buffer, bytes): true, or false where it would be over the quota.
Value MseAppend(Context& ctx, Value, qe::Args args, Value) {
  State* state = StateOf(ctx);
  if (!state || args.size() < 2) return qe::FromBool(false);
  const auto found = state->bufferIndex.find(qe::ToUint32(ctx, args[0]));
  if (found == state->bufferIndex.end()) return qe::FromBool(false);
  auto bytes = qe::BytesOf(args[1]);
  if (!bytes) return qe::FromBool(false);
  return qe::FromBool(found->second.second->Append(bytes->data(), bytes->size()));
}

// __solarMseBuffer(buffer, what, a, b): "abort", "remove" (start, end), "offset" (seconds), or "state" (JSON text: updating, failed, buffered, bytes).
Value MseBuffer(Context& ctx, Value, qe::Args args, Value) {
  State* state = StateOf(ctx);
  if (!state || args.size() < 2) return qe::Undefined();
  const auto found = state->bufferIndex.find(qe::ToUint32(ctx, args[0]));
  if (found == state->bufferIndex.end()) return qe::Undefined();
  media::MseBuffer& buffer = *found->second.second;
  const std::string what = qe::ToWtf8(ctx, args[1]);
  if (what == "abort") buffer.Abort();
  else if (what == "remove" && args.size() > 3) buffer.Remove(qe::ToNumber(ctx, args[2]), qe::ToNumber(ctx, args[3]));
  else if (what == "offset" && args.size() > 2) buffer.SetTimestampOffset(qe::ToNumber(ctx, args[2]));
  else if (what == "state") {
    auto number = [](double v) { return std::isnan(v) ? std::string("null") : (std::isinf(v) ? std::string("1e999") : std::to_string(v)); };
    std::string json = std::string("{\"updating\":") + (buffer.updating() ? "true" : "false") + ",\"failed\":" + (buffer.failed() ? "true" : "false") + ",\"bytes\":" + std::to_string(buffer.bytes()) + ",\"buffered\":[";
    const auto ranges = buffer.Buffered();
    for (size_t i = 0; i < ranges.size(); ++i) json += (i ? "," : "") + std::string("[") + number(ranges[i].start) + "," + number(ranges[i].end) + "]";
    return qe::FromWtf8(ctx, json + "]}");
  }
  return qe::Undefined();
}

// __solarMseSource(source, what, value): "duration", "end", "reopen", "removeBuffer" (a buffer's number), "close".
Value MseSourceCall(Context& ctx, Value, qe::Args args, Value) {
  State* state = StateOf(ctx);
  if (!state || args.size() < 2) return qe::Undefined();
  const uint32_t id = qe::ToUint32(ctx, args[0]);
  const auto found = state->sources.find(id);
  if (found == state->sources.end()) return qe::Undefined();
  const std::string what = qe::ToWtf8(ctx, args[1]);
  media::MseSource& source = *found->second->source;
  if (what == "duration" && args.size() > 2) source.SetDuration(qe::ToNumber(ctx, args[2]));
  else if (what == "end") source.EndOfStream();
  else if (what == "reopen") source.Reopen();
  else if (what == "removeBuffer" && args.size() > 2) {
    const uint32_t number = qe::ToUint32(ctx, args[2]);
    const auto buffer = state->bufferIndex.find(number);
    if (buffer != state->bufferIndex.end()) {
      source.RemoveBuffer(buffer->second.second);
      found->second->buffers.erase(number);
      state->bufferIndex.erase(buffer);
    }
  } else if (what == "buffered") {
    std::string json = "[";
    const auto ranges = source.Buffered();
    for (size_t i = 0; i < ranges.size(); ++i) json += (i ? "," : "") + std::string("[") + std::to_string(ranges[i].start) + "," + std::to_string(ranges[i].end) + "]";
    return qe::FromWtf8(ctx, json + "]");
  }
  return qe::Undefined();
}

// __solarMediaOpenMse(source, callback): a player for what the page appends to the MediaSource (the number is as __solarMediaOpen's).
Value OpenMse(Context& ctx, Value, qe::Args args, Value) {
  State* state = StateOf(ctx);
  if (!state || args.size() < 2 || !qe::IsCallable(args[1])) return qe::FromNumber(-1);
  const auto source = state->sources.find(qe::ToUint32(ctx, args[0]));
  if (source == state->sources.end()) return qe::FromNumber(-1);
  auto item = std::make_unique<Item>();
  item->callback = qe::Persistent(ctx, args[1]);
  const uint32_t id = state->next++;
  item->player = media::Player::CreateMse(source->second->source, Notifier(state, id, Kind::Player));
  state->items[id] = std::move(item);
  return qe::FromNumber(id);
}

}  // namespace

// __solarMediaCaptions(element, text): the captions that show on the video now.
static Value Captions(Context& ctx, Value, qe::Args args, Value) {
  if (args.size() < 2) return qe::Undefined();
  dom::Element* element = dom::ThisElement(ctx, args[0]);
  if (!element) return qe::Undefined();
  const std::string text = qe::ToWtf8(ctx, args[1]);
  if (media::CaptionsOf(element) == text) return qe::Undefined();
  media::SetCaptions(element, text);
  dom::NoteDamage(element, dom::kDamageAttributes);
  return qe::Undefined();
}

void InstallMediaNatives(qe::Realm& realm) {
  Context& ctx = realm.GetContext();
  qe::DefineGlobalFunction(ctx, "__solarMediaCanPlay", CanPlay, 2);
  qe::DefineGlobalFunction(ctx, "__solarMediaControlsLayout", ControlsLayoutJson, 2);
  qe::DefineGlobalFunction(ctx, "__solarMediaCaptions", Captions, 2);
  qe::DefineGlobalFunction(ctx, "__solarMediaOpen", Open, 2);
  qe::DefineGlobalFunction(ctx, "__solarMediaControl", Control, 3);
  qe::DefineGlobalFunction(ctx, "__solarMediaState", StateJson, 1);
  qe::DefineGlobalFunction(ctx, "__solarMediaEvents", EventsJson, 1);
  qe::DefineGlobalFunction(ctx, "__solarMediaAttach", Attach, 2);
  qe::DefineGlobalFunction(ctx, "__solarMediaOpenMse", OpenMse, 2);
  qe::DefineGlobalFunction(ctx, "__solarMseCreate", MseCreate, 1);
  qe::DefineGlobalFunction(ctx, "__solarMseAddBuffer", MseAddBuffer, 2);
  qe::DefineGlobalFunction(ctx, "__solarMseAppend", MseAppend, 2);
  qe::DefineGlobalFunction(ctx, "__solarMseBuffer", MseBuffer, 4);
  qe::DefineGlobalFunction(ctx, "__solarMseSource", MseSourceCall, 3);
}

}  // namespace solar::webapi
