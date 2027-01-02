/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <map>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

// Playing media (https://html.spec.whatwg.org/multipage/media.html): a Player takes the bytes of a resource as they arrive, finds the tracks in them with FFmpeg's
// libavformat, decodes with libavcodec, and plays: the sound goes to the program's audio output, the pictures are kept for whoever draws the element, and the clock
// that decides which picture is the current one is the sound's (or, with none, the wall's). A Player runs on a thread of its own; what it has to tell is a state
// to read and events to take, and a callback that says there is something new (it may be called from any thread).
namespace solar::media {

// The bytes of a resource. Two ways of filling it:
//  * Append and Finish, for what comes in order and is all kept (a blob, what a page appends to a MediaSource);
//  * for the network, a fetcher: the stream asks for the piece it wants (an HTTP Range request), the bytes come with Put, and what the reader is not near is let go of, so a
//    long video is neither downloaded whole nor kept whole. The reader (the player's thread) says where it is by reading; the stream fetches from there, 4 MB at a time, until
//    it has 16 MB ahead of the reader, and a read of somewhere that is not there (a seek) makes it fetch from that place.
class ByteStream {
 public:
  using Fetcher = std::function<void(uint64_t from, uint64_t to, uint64_t generation)>;  // [from, to): the fetch before it is no longer wanted

  void Append(const uint8_t* data, size_t size);
  // The end of what is appended: `failed` if the transfer broke off.
  void Finish(bool failed);

  // Ranges. `SetFetcher` makes the stream fetch what is read. The fetcher is called from whichever thread needed the data, and does not wait.
  void SetFetcher(Fetcher fetcher);
  void SetTotal(uint64_t total);
  // The server does not do ranges: the whole resource comes in one fetch, from the start, and all of it is kept.
  void SetSequential();
  // Bytes of the fetch of this generation, from `offset`.
  void Put(uint64_t generation, uint64_t offset, const uint8_t* data, size_t size);
  // The fetch of this generation is over (`ok` false if it broke off; `endOfResource` when the server had nothing at its start: the resource is shorter than thought).
  void FetchDone(uint64_t generation, bool ok, bool endOfResource = false);
  // How far ahead of the reader the stream fetches (16 MB by default: a video that is going to be played; a paused one that has not been asked for more keeps less).
  void SetAhead(uint64_t bytes);
  // Gives up: nothing more is asked for.
  void Stop();

  // For the reader: up to `size` bytes from `offset`, waiting until there are some or the stream is at its end (0), `interrupted` says to stop (-1), the wait has gone on
  // for `timeoutMs` (-2), or the transfer broke off (-3).
  int64_t Read(uint64_t offset, uint8_t* out, size_t size, const std::function<bool()>& interrupted, int timeoutMs = 1000000000);
  // The size, once it is known, or -1.
  int64_t Size() const;
  // Waits until the size is known (for a stream that is read from its end).
  bool WaitForSize(const std::function<bool()>& interrupted);
  // How much was appended in all (for the streams that are appended to).
  uint64_t available() const;
  // The byte ranges that are kept, in order.
  std::vector<std::pair<uint64_t, uint64_t>> Coverage() const;
  uint64_t total() const;
  bool finished() const;
  bool failed() const;
  // Wakes a reader that is waiting, so that it looks at what it is waiting on again.
  void Poke();

 private:
  void PlanLocked(std::unique_lock<std::mutex>& lock);
  void EvictLocked();
  void Request(std::unique_lock<std::mutex>& lock, uint64_t from);
  uint64_t CoveredFromLocked(uint64_t from) const;  // the first offset at or after `from` that is not kept

  mutable std::mutex mutex_;
  std::condition_variable cv_;
  std::map<uint64_t, std::string> chunks_;
  uint64_t appended_ = 0;
  uint64_t total_ = 0;
  bool finished_ = false, failed_ = false, sequential_ = false, stopped_ = false;
  Fetcher fetcher_;
  uint64_t generation_ = 0;
  bool fetching_ = false;
  uint64_t fetchStart_ = 0, fetchEnd_ = 0;  // [start, end) of the fetch that is going
  uint64_t readPos_ = 0;
  int errors_ = 0;
  size_t kept_ = 0;
  uint64_t ahead_ = uint64_t{16} << 20;
};

// A picture that is kept where it was decoded (the GPU's process, by the card's decoder) and is here a number it is known by; letting go of this lets go of it there.
class HeldPicture {
 public:
  explicit HeldPicture(uint64_t id) : id(id) {}
  virtual ~HeldPicture() = default;
  // Brings its pixels here (Nv12), for what is done with them in this process: a canvas, a recording, drawing without a GPU. False where they are not to be had any more.
  virtual bool Read(std::vector<uint8_t>& pixels) const = 0;
  const uint64_t id;
};

// One picture of a video, opaque. Bgra: B, G, R, A in a byte each (the byte order of the platform's N32 on little-endian machines). I420: the picture as most decoders give it,
// a plane of Y and then one of U and one of V at half the size each way (rounded up), for a drawer that has the GPU to make the colors.
// Nv12: as a card's decoder gives it, the same with U and V in one plane, by turns.
struct VideoFrame {
  enum class Format : uint8_t { Bgra, I420, Nv12 };
  enum class Matrix : uint8_t { Bt601, Bt709, Bt2020 };
  int width = 0, height = 0;  // in pixels
  Format format = Format::Bgra;
  Matrix matrix = Matrix::Bt601;
  bool fullRange = false;
  std::vector<uint8_t> pixels;  // (empty where the picture is held elsewhere)
  std::shared_ptr<const HeldPicture> held;
  double pts = 0;
  uint64_t serial = 0;  // which picture this is (it changes with each)

  static size_t Bytes(Format format, int width, int height) {
    const size_t area = static_cast<size_t>(width) * static_cast<size_t>(height);
    return format == Format::Bgra ? area * 4 : area + 2 * (static_cast<size_t>(width + 1) / 2) * (static_cast<size_t>(height + 1) / 2);
  }
  // The picture as B, G, R, A, converted on the first asking where it is not kept so. Null where that cannot be done.
  const uint8_t* Bgra() const;

 private:
  mutable std::once_flag convert_;
  mutable std::vector<uint8_t> converted_;
};

// Whether players hand pictures on in the decoder's planes: only where what draws them has a GPU, since converting later costs the same and happens on the drawing's thread.
void SetPlanarFrames(bool planar);
bool PlanarFrames();

// What plays the sound. The program gives the factory (the GUI has SDL's); with none the media plays without sound.
class AudioOutput {
 public:
  virtual ~AudioOutput() = default;
  // Opens a playback stream of float samples, interleaved, `channels` of them to a frame.
  virtual bool Start(int sampleRate, int channels) = 0;
  virtual void Queue(const float* samples, size_t frames) = 0;
  // Frames given and not yet played.
  virtual size_t QueuedFrames() = 0;
  virtual void Pause(bool paused) = 0;
  // Forgets what was given and not played.
  virtual void Clear() = 0;
};
using AudioOutputFactory = std::function<std::unique_ptr<AudioOutput>()>;
void SetAudioOutputFactory(AudioOutputFactory factory);
// A new stream of the program's audio output (null where there is none: the sound is not played).
std::unique_ptr<AudioOutput> MakeAudioOutput();

// https://html.spec.whatwg.org/multipage/media.html#ready-states
enum ReadyState { kHaveNothing = 0, kHaveMetadata = 1, kHaveCurrentData = 2, kHaveFutureData = 3, kHaveEnoughData = 4 };

struct TimeRange {
  double start = 0, end = 0;
};

struct PlayerState {
  int readyState = kHaveNothing;
  double duration = 0;  // NaN until known
  int videoWidth = 0, videoHeight = 0;  // as displayed (the sample aspect ratio applied)
  bool hasVideo = false, hasAudio = false;
  double currentTime = 0;
  bool seeking = false, ended = false, stalled = false;
  int error = 0;  // MEDIA_ERR_*: 0 none, 2 network, 3 decode, 4 not supported
  std::string errorMessage;
  std::vector<TimeRange> buffered;
  // What the controls (the ones the program draws on a video that has `controls`) show.
  bool playing = false;  // play() was asked and not pause()
  double volume = 1;
  bool muted = false;
  bool controlsVisible = false;
  bool fullscreen = false;
};

// What a picture of a video is drawn from: the player of this process, or what stands for it where the picture is drawn in another (the GPU's process: it is given the frames and the state).
class VideoSource {
 public:
  virtual ~VideoSource() = default;
  virtual PlayerState State() = 0;
  virtual std::shared_ptr<const VideoFrame> Frame() = 0;
};

class Player : public VideoSource {
 public:
  // Starts playing from the stream (paused). `changed` is called, from any thread, when the state or the events have something new.
  static std::shared_ptr<Player> Create(std::shared_ptr<ByteStream> stream, std::function<void()> changed);
  // The same over a MediaSource (media/Mse.h): what plays is what the page has appended.
  static std::shared_ptr<Player> CreateMse(std::shared_ptr<class MseSource> source, std::function<void()> changed);
  ~Player() override;
  Player(const Player&) = delete;
  Player& operator=(const Player&) = delete;

  void Play();
  void Pause();
  // How much of the resource is fetched ahead of what is decoded (bytes).
  void SetBufferAhead(uint64_t bytes);
  void Seek(double seconds);
  void SetVolume(double volume);
  void SetMuted(bool muted);
  void SetRate(double rate);
  void SetLoop(bool loop);
  void SetControlsVisible(bool visible);
  void SetFullscreen(bool fullscreen);

  PlayerState State() override;
  // The events there have been since the last call, by the names of the media events ("loadedmetadata", "canplay", "seeked", "ended", ...), in order.
  std::vector<std::string> TakeEvents();
  // The picture to show now (the clock decides), or null if there is none yet. Cheap; call it when drawing.
  std::shared_ptr<const VideoFrame> Frame() override;
  // Whether the player is playing (the program keeps drawing while one is).
  bool playing() const { return playing_.load(); }

  struct Impl;

 private:
  Player();
  std::unique_ptr<Impl> impl_;
  std::atomic<bool> playing_{false};
  friend struct Impl;
};

// Whether FFmpeg has what plays the type: 0 for no, 1 for maybe, 2 for probably (the strings canPlayType gives are "", "maybe" and "probably").
int CanPlayType(const std::string& mime, const std::string& codecs);

// The picture that was last drawn and the number of pictures that are playing (the window keeps drawing while there are some).
int PlayingCount();
uint64_t FrameCounter();  // changes when any player has a new picture
// How long until a player that is playing has a picture to show that is not shown yet, in seconds: 0 when one is due now (or a live source is playing, whose pictures come
// when they come), a large number when none is. The window draws a playing video when its next picture is due, not at every refresh of the screen (a 30 fps video on a
// 165 Hz screen was drawn 165 times a second, the same picture five times over).
double NextPictureIn();

// The player of an element (the document's video or audio), for layout and painting to look at; set by the script's natives.
void AttachPlayer(const void* element, std::shared_ptr<Player> player);
void DetachPlayer(const void* element);
std::shared_ptr<Player> PlayerOf(const void* element);
// A source of pictures that is not a player (a camera's) shown by a video element, and what an element shows, of either kind.
void AttachLive(const void* element, std::shared_ptr<VideoSource> source);
std::shared_ptr<VideoSource> SourceOf(const void* element);
// A live source began (1) or ended (-1): the program keeps drawing while there is one.
void AddLivePictures(int change);
// The text of the captions that show on a video now (its lines are separated by newlines): a script keeps it, the painter draws it.
void SetCaptions(const void* element, std::string text);
std::string CaptionsOf(const void* element);
// A video that is in the picture-in-picture window: the page says so where it was.
void SetElsewhere(const void* element, bool elsewhere);
bool IsElsewhere(const void* element);

// What the players there are hold of the pictures they decoded (for SOLAR_MEMORY): how many players, the pictures waiting and shown, their bytes here, and how many of them are
// pictures on the graphics card (held by the card's decoder, not here).
void HeldPictures(size_t& players, size_t& pictures, size_t& bytes, size_t& onCard);

}  // namespace solar::media
