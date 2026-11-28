# Media (video and audio)

`<video>` and `<audio>` are played by `src/media` (a `Player` per element: a thread that demuxes and decodes with FFmpeg, a clock that the sound drives, and the latest
picture kept for whoever draws) and written as elements in `src/web-api/js/media.js` (the attributes, the resource selection, the events and promises), with the natives
of `src/web-api/Media.cpp` between the two. The window draws the current picture of a playing video each frame (`DrawVideo` in the display list asks the player for it); the
sound goes to SDL (`src/gui/SdlAudio.cpp`; programs without a window play without sound).

## FFmpeg

FFmpeg is **not linked**: `src/media/Ffmpeg.cpp` opens its shared libraries (`libavformat`, `libavcodec`, `libavutil`, `libswscale`, `libswresample`) the first time media
is played, by the sonames of the **major versions the program was built against** (the headers at build time decide). A machine without them plays no media
(`canPlayType` answers "", and an element gets `MEDIA_ERR_SRC_NOT_SUPPORTED`); everything else works.

* **Linux**: the system's libraries (`pkg-config` finds the headers; the package that has the development files of FFmpeg is needed to build).
* **Windows**: ship the DLLs of one LGPL "shared" build of FFmpeg beside the program: `avformat-N.dll`, `avcodec-N.dll`, `avutil-N.dll`, `swscale-N.dll`, `swresample-N.dll`
  with the N the build was made against (the loader looks for exactly these names, which are the DLLs' own). Not yet tried on Windows.
* **macOS**: put `libavformat.N.dylib` and the others in the app bundle's `Contents/Frameworks` (or next to the program) with an `@rpath` that reaches them. Not yet tried on macOS.

Build the headers' version and the shipped libraries from the same FFmpeg release. The codecs that matter for the web are the open ones (VP8, VP9, AV1, Opus, Vorbis, FLAC); H.264,
AAC and HEVC are patented formats: a build that includes them is the distributor's licence question (the operating system's own decoders — AVFoundation, Media Foundation —
are the later way round it, behind the same `Player`).

## Recording

`MediaRecorder` (in `src/web-api/js/mediastream.js`) records the camera and microphone of a `getUserMedia` stream. `src/media/Recorder.cpp` encodes them in the page's process
with FFmpeg's `libopus` and `libvpx` into WebM (or, for sound alone, Ogg), on a thread of its own, so the same code records on every system the libraries are shipped to; a
build of FFmpeg without those two encoders makes `isTypeSupported` answer false. Not done: other codecs (VP9, H.264, MP4), and streams that do not come from a device (a
canvas's `captureStream`, Web Audio's `createMediaStreamDestination`).

## Download

A network resource is fetched in ranges (`ByteStream` in `include/solar/media/Player.h`, with `Fetcher` in `src/web-api/Media.cpp` doing the HTTP): 4 MB at a time, with a
`Range` header, as far ahead of what is decoded as 16 MB (2 MB for a video that is paused and only wanted its metadata: `preload` and `play()` change it), from where a seek
goes, and what is far from the reader is let go of past 96 MB. A file with its index at the end (an MP4 not made for the web) is read from its end first, as FFmpeg asks. A
server that does not do ranges (a 200 for the range request) is read whole, in one fetch, and all of it is kept. `buffered` is the byte ranges kept, taken as proportional to
time. Not done: the HTTP cache is not used for the pieces, and nothing is kept on disk.

## Controls and full screen

A video with `controls` has a bar drawn by the program over the bottom of the picture (`DrawControls` in `src/paint/SkiaPainter.cpp`): play or pause, the position with what
is buffered and a thumb, the time (in the system's UI font), the sound with a volume slider, and full screen, on a shade that rises from the picture; shown while it is paused or
the pointer has moved lately. Where each part is comes from one place, `include/solar/media/Controls.h` (a part that there is no room for is left out: from 480 px wide the
slider, from 320 the time, from 200 full screen); the painter draws there and `src/web-api/js/media.js` takes the clicks there (the position and the slider can be
dragged), and the keys (space and k, the arrows, j and l, m, f, 0-9, Home and End) while the pointer is over the video or it is full screen. Double-click is full screen.

Full screen (`src/web-api/js/fullscreen.js`): `requestFullscreen` on any element makes it fill the window and the window full screen (`SDL_SetWindowFullscreen`); the element has
the attribute `data-solar-fullscreen`, which `:fullscreen` matches and the user agent style sheet lays it out by (fixed, over everything: not a true top layer, so an ancestor
with a transform keeps it inside). Escape leaves it. Not done: captions, speed and quality menus, picture-in-picture, a controls bar that adapts to touch.
