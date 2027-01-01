CXX = clang++
CXXFLAGS = -std=c++20 -Wall -Wextra -O2 -pthread -Iinclude -Itests -isystem $(QUANTA_DIR)/include -isystem $(QUANTA_DIR)/third_party/mimalloc/include $(HARFBUZZ_CFLAGS) -MD -MP

BUILD_DIR = build
OBJ_DIR = $(BUILD_DIR)/obj

URL_SOURCES = $(wildcard src/url/*.cpp)
URL_OBJECTS = $(URL_SOURCES:%.cpp=$(OBJ_DIR)/%.o)
NET_SOURCES = $(wildcard src/net/*.cpp)
NET_OBJECTS = $(NET_SOURCES:%.cpp=$(OBJ_DIR)/%.o)
# CSS: the tokenizer and, built on it, selectors (and later style sheets).
# (src/style is the style engine that replaces src/css/Style.cpp piece by piece.)
CSS_SOURCES = $(wildcard src/css/*.cpp) $(wildcard src/style/*.cpp)
CSS_OBJECTS = $(CSS_SOURCES:%.cpp=$(OBJ_DIR)/%.o)
# Fonts: the files are read and the text is shaped with HarfBuzz, which pkg-config finds as it does OpenSSL.
FONT_SOURCES = $(wildcard src/font/*.cpp)
FONT_OBJECTS = $(FONT_SOURCES:%.cpp=$(OBJ_DIR)/%.o)
# Text: Unicode properties and the algorithms on them (line breaking, bidi, case).
TEXT_SOURCES = $(wildcard src/text/*.cpp)
TEXT_OBJECTS = $(TEXT_SOURCES:%.cpp=$(OBJ_DIR)/%.o)
# Layout: the box tree of a document and where its boxes go.
LAYOUT_SOURCES = $(wildcard src/layout/*.cpp)
LAYOUT_OBJECTS = $(LAYOUT_SOURCES:%.cpp=$(OBJ_DIR)/%.o)
HARFBUZZ_CFLAGS = $(shell pkg-config --cflags harfbuzz 2>/dev/null)
HARFBUZZ_LIBS = $(shell pkg-config --libs harfbuzz libbrotlidec zlib 2>/dev/null)
# The HTML parser: the tokenizer and the tree builder, which make a DOM tree out of markup.
HTML_SOURCES = $(wildcard src/html/*.cpp)
HTML_OBJECTS = $(HTML_SOURCES:%.cpp=$(OBJ_DIR)/%.o)
# The document tree: nodes are Quanta cells, and the HTML parser and (later) style and layout work on them.
DOM_SOURCES = $(wildcard src/dom/*.cpp)
DOM_OBJECTS = $(DOM_SOURCES:%.cpp=$(OBJ_DIR)/%.o)

# Painting: the display list of a document, and (with Skia and SDL3, for solar-gui) its drawing in a window.
PAINT_SOURCES = src/paint/Color.cpp src/paint/Paint.cpp src/paint/CanvasRegistry.cpp
PAINT_OBJECTS = $(PAINT_SOURCES:%.cpp=$(OBJ_DIR)/%.o)
SKIA_DIR = third_party/skia
# (Skia is built with OpenGL and Vulkan: gn gen out/StaticVk with the args of out/Static and skia_use_vulkan = true. GPU_TEST_UTILS is defined by that build and changes
# the layout of what the headers declare, so it is defined here too.)
ifeq ($(shell uname -s),Linux)
SKIA_OUT = $(SKIA_DIR)/out/StaticVk
SKIA_CFLAGS = -I$(SKIA_DIR) -DSK_RELEASE -DSK_VULKAN -DGPU_TEST_UTILS=1 -I$(SKIA_DIR)/third_party/externals/vulkan-headers/include
else
# (Skia is built with Metal or Direct3D and OpenGL elsewhere, not Vulkan: docs/porting.md.)
SKIA_OUT = $(SKIA_DIR)/out/Static
SKIA_CFLAGS = -I$(SKIA_DIR) -DSK_RELEASE -DGPU_TEST_UTILS=1
endif
# (Skia's own static libraries, in one group: they refer to each other)
ifeq ($(shell uname -s),Linux)
SKIA_LIBS = -Wl,--start-group $(SKIA_OUT)/libskia.a $(SKIA_OUT)/libsvg.a $(SKIA_OUT)/libskresources.a $(SKIA_OUT)/libskshaper.a $(SKIA_OUT)/libraw_ptr.a $(SKIA_OUT)/liballocator_core.a $(SKIA_OUT)/liballocator_base.a \
            $(SKIA_OUT)/libfreetype2.a $(SKIA_OUT)/libpng.a $(SKIA_OUT)/libjpeg.a $(SKIA_OUT)/libwebp.a $(SKIA_OUT)/libwebp_sse41.a \
            $(SKIA_OUT)/libzlib.a $(SKIA_OUT)/libexpat.a $(SKIA_OUT)/libskcms.a $(SKIA_OUT)/libwuffs.a -Wl,--end-group
else ifeq ($(shell uname -s),Darwin)
# (macOS's linker finds what the archives need of each other without a group: all that was built is given, and the frameworks Skia reaches the system by.)
SKIA_LIBS = $(wildcard $(SKIA_OUT)/*.a) -framework CoreFoundation -framework CoreGraphics -framework CoreText -framework CoreServices -framework ApplicationServices -framework Foundation -framework AppKit -framework Metal -framework QuartzCore -framework IOKit -framework IOSurface
else
SKIA_LIBS = -Wl,--start-group $(wildcard $(SKIA_OUT)/*.lib) -Wl,--end-group -luser32 -lgdi32 -lole32 -ldwrite -lwinmm
endif
SDL_CFLAGS = $(shell pkg-config --cflags sdl3 2>/dev/null)
SDL_LIBS = $(shell pkg-config --libs sdl3 2>/dev/null)
# (Skia's OpenGL support reaches the platform's: GLX on Linux.)
ifeq ($(shell uname -s),Linux)
SDL_LIBS += -lGL
endif

UNAME := $(shell uname -s)
ifeq ($(UNAME),Linux)
PLATFORM = linux
else ifeq ($(UNAME),Darwin)
PLATFORM = macos
else ifneq (,$(findstring MINGW,$(UNAME))$(findstring MSYS,$(UNAME)))
PLATFORM = windows
else
PLATFORM = other
endif

# Where OpenSSL lives differs by platform, so its flags come from pkg-config. The event loop
# libraries are the platform's own: io_uring on Linux, Winsock on Windows, nothing extra elsewhere.
OPENSSL_CFLAGS = $(shell pkg-config --cflags openssl 2>/dev/null)
OPENSSL_LIBS = $(shell pkg-config --libs openssl 2>/dev/null)
# The content codings. The encoders are only for the tests' servers, but are linked everywhere.
COMPRESSION_PACKAGES = zlib libbrotlidec libbrotlienc libzstd
COMPRESSION_CFLAGS = $(shell pkg-config --cflags $(COMPRESSION_PACKAGES) 2>/dev/null)
COMPRESSION_LIBS = $(shell pkg-config --libs $(COMPRESSION_PACKAGES) 2>/dev/null)
HTTP2_CFLAGS = $(shell pkg-config --cflags libnghttp2 2>/dev/null)
HTTP2_LIBS = $(shell pkg-config --libs libnghttp2 2>/dev/null)
ifeq ($(PLATFORM),linux)
NET_LIBS = $(shell pkg-config --libs liburing) $(OPENSSL_LIBS) $(COMPRESSION_LIBS) $(HTTP2_LIBS)
else ifeq ($(PLATFORM),windows)
NET_LIBS = $(OPENSSL_LIBS) $(COMPRESSION_LIBS) $(HTTP2_LIBS) -lws2_32 -lmswsock
else
NET_LIBS = $(OPENSSL_LIBS) $(COMPRESSION_LIBS) $(HTTP2_LIBS)
endif
# Media (src/media): FFmpeg's libraries, found by pkg-config, linked dynamically. Windows and macOS builds ship the shared libraries of one fixed FFmpeg version
# next to the program (docs/media.md).
FFMPEG_PACKAGES = libavformat libavcodec libswscale libswresample libavutil
FFMPEG_CFLAGS = $(shell pkg-config --cflags $(FFMPEG_PACKAGES) 2>/dev/null)
FFMPEG_LIBS = $(shell pkg-config --libs $(FFMPEG_PACKAGES) 2>/dev/null)
# (The libraries are opened when the first media is played (src/media/Ffmpeg.cpp): only their headers are needed to build.)
ifeq ($(PLATFORM),linux)
NET_LIBS += -ldl
endif
CXXFLAGS += $(OPENSSL_CFLAGS) $(COMPRESSION_CFLAGS) $(HTTP2_CFLAGS) $(FFMPEG_CFLAGS)
# The headers of EGL and OpenGL ES are ANGLE's, on every system (the machine's own may not have them, as macOS and a runner do not): the program opens libEGL and libGLESv2 when WebGL is
# first used (src/paint/GlRuntime.cpp), and what it is built against is the headers.
ifneq ($(wildcard third_party/angle/include/EGL/egl.h),)
CXXFLAGS += -isystem third_party/angle/include
endif
# SOLAR_DEBUG_INFO=1: the program and its tests with their symbols, for a debugger to say where one stopped.
ifdef SOLAR_DEBUG_INFO
CXXFLAGS += -g
endif

# FAST=1 (the default on Linux): the speed and size of the program over the build's time. -O3 and ThinLTO across the program's own objects (style, layout, paint and the
# network code inline into one another), no PLT or interposition on calls into the program itself, every function and datum in a section of its own so the linker drops
# what nothing reaches and folds what is identical (--icf: less to page in, less resident). The relative relocations are packed (RELR: a megabyte of the file, read and
# resident in each process, becomes tens of kilobytes; glibc 2.36 and later load it). FAST=0 is the plain -O2 build, for a quick compile.
FAST ?= 1
ifeq ($(shell uname -s),Linux)
ifeq ($(FAST),1)
CXXFLAGS += -O3 -flto=thin -fno-semantic-interposition -fno-plt -fomit-frame-pointer -fno-math-errno -fno-trapping-math -ffunction-sections -fdata-sections -fvisibility-inlines-hidden
FAST_LINK = -Wl,--gc-sections -Wl,--icf=safe -Wl,-O2 -Wl,-z,pack-relative-relocs -Wl,--as-needed -Wl,--thinlto-cache-dir=$(BUILD_DIR)/lto-cache -Wl,--thinlto-cache-policy=cache_size_bytes=2g
endif
endif

# Profile-guided builds (Linux, clang): make pgo-train runs the benchmarks of tests/perf in an instrumented build and writes tools/pgo/solar.profdata; the profile is used by
# every build after it where this clang reads it (the probe is Quanta's: a profile from a newer LLVM is an error to an older clang, so it is skipped there). PGO=0 builds without it.
# (Off by default: Quanta's allocator object is bitcode with a profile summary of its own, and ThinLTO refuses to link it with a second one. PGO=1 fails until that is solved.)
PGO ?= 0
SOLAR_PROFDATA = tools/pgo/solar.profdata
ifdef SOLAR_PGO_GEN
CXXFLAGS += -fprofile-generate=$(SOLAR_PGO_GEN) -DSOLAR_PGO_GEN
else ifeq ($(PGO),1)
ifneq ($(wildcard $(SOLAR_PROFDATA)),)
SOLAR_PGO_OK := $(shell echo 'int main(){}' | $(CXX) -x c++ -fprofile-use=$(SOLAR_PROFDATA) -c -o /dev/null - >/dev/null 2>&1 && echo 1 || echo 0)
ifeq ($(SOLAR_PGO_OK),1)
CXXFLAGS += -fprofile-use=$(SOLAR_PROFDATA) -Wno-profile-instr-unprofiled -Wno-profile-instr-out-of-date -Wno-backend-plugin
endif
endif
endif

MEDIA_SOURCES = $(wildcard src/media/*.cpp)
MEDIA_OBJECTS = $(MEDIA_SOURCES:%.cpp=$(OBJ_DIR)/%.o)

WEB_SOURCES = $(wildcard src/web/*.cpp) $(wildcard src/web-api/*.cpp)
# What a realm with the page's APIs needs (the web APIs of a page reach into the document, layout and fonts).
PAGE_OBJECTS = $(DOM_OBJECTS) $(CSS_OBJECTS) $(FONT_OBJECTS) $(LAYOUT_OBJECTS) $(TEXT_OBJECTS) $(HTML_OBJECTS)
WEB_OBJECTS = $(WEB_SOURCES:%.cpp=$(OBJ_DIR)/%.o) $(MEDIA_OBJECTS) $(OBJ_DIR)/$(GEN_DIR)/WebApiScript.o $(OBJ_DIR)/$(GEN_DIR)/WebApiWorkerScript.o $(OBJ_DIR)/$(GEN_DIR)/StreamsScript.o $(OBJ_DIR)/$(GEN_DIR)/UiEventsScript.o $(OBJ_DIR)/$(GEN_DIR)/XhrScript.o $(OBJ_DIR)/$(GEN_DIR)/TypedOmScript.o $(OBJ_DIR)/$(GEN_DIR)/FontLoadingScript.o $(OBJ_DIR)/$(GEN_DIR)/LayoutScript.o $(OBJ_DIR)/$(GEN_DIR)/AnimationsScript.o

# The scripts in src/web/js are compiled into the program as C++ sources made from them.
GEN_DIR = build/gen
STREAMS_JS = $(sort $(wildcard src/web/js/streams-*.js))
$(GEN_DIR)/StreamsScript.cpp: $(STREAMS_JS) $(BUILD_DIR)/EmbedScripts
	@mkdir -p $(GEN_DIR)
	@echo "[EMBED] $@"
	@$(BUILD_DIR)/EmbedScripts Streams $(STREAMS_JS) > $@

UI_EVENTS_JS = $(sort $(wildcard src/web/js/events-*.js))
$(GEN_DIR)/UiEventsScript.cpp: $(UI_EVENTS_JS) $(BUILD_DIR)/EmbedScripts
	@mkdir -p $(GEN_DIR)
	@echo "[EMBED] $@"
	@$(BUILD_DIR)/EmbedScripts UiEvents $(UI_EVENTS_JS) > $@

# The Web APIs written in script (src/web-api/js: one file for an API, or a few in the order of their names).
WEB_API_JS = $(sort $(wildcard src/web-api/js/*.js))
$(GEN_DIR)/WebApiScript.cpp: $(WEB_API_JS) $(BUILD_DIR)/EmbedScripts
	@mkdir -p $(GEN_DIR)
	@echo "[EMBED] $@"
	@$(BUILD_DIR)/EmbedScripts +WebApi $(WEB_API_JS) > $@

# (And the global scope of a worker, in src/web-api/worker-js, with the APIs of the page's that a worker has as well: the ones that need nothing of the scope come
# before it, the ones that need navigator after.)
WEB_API_WORKER_JS = $(sort src/web-api/js/websocket.js src/web-api/js/eventsource.js src/web-api/js/cache.js src/web-api/js/indexeddb.js src/web-api/js/crypto.js src/web-api/js/compression.js src/web-api/js/permissions.js src/web-api/js/urlpattern.js src/web-api/js/prompts.js src/web-api/js/push.js src/web-api/js/canvas.js src/web-api/js/webgl-constants.js src/web-api/js/webgl.js) $(sort $(wildcard src/web-api/worker-js/*.js)) src/web-api/js/locks.js src/web-api/js/storage.js src/web-api/js/storage.opfs.js src/web-api/js/badging.js src/web-api/js/worker.js
$(GEN_DIR)/WebApiWorkerScript.cpp: $(WEB_API_WORKER_JS) $(BUILD_DIR)/EmbedScripts
	@mkdir -p $(GEN_DIR)
	@echo "[EMBED] $@"
	@$(BUILD_DIR)/EmbedScripts WebApiWorker $(WEB_API_WORKER_JS) > $@

$(BUILD_DIR)/EmbedIcons: tools/EmbedIcons.cpp
	@mkdir -p $(BUILD_DIR)
	@echo "[BUILD] $<"
	@$(CXX) -std=c++20 -Wall -Wextra -O2 -Iinclude -o $@ $<

# (The logo is not an icon: it keeps its own size and colours, and is embedded as it is.)
ICONS = $(sort $(filter-out assets/icons/solar.svg,$(wildcard assets/icons/*.svg)))
$(GEN_DIR)/SolarLogoScript.cpp: assets/icons/solar.svg $(BUILD_DIR)/EmbedScripts
	@mkdir -p $(GEN_DIR)
	@echo "[EMBED] $@"
	@$(BUILD_DIR)/EmbedScripts SolarLogo $< > $@
$(GEN_DIR)/IconsTable.cpp: $(ICONS) $(BUILD_DIR)/EmbedIcons
	@mkdir -p $(GEN_DIR)
	@echo "[EMBED] $@"
	@$(BUILD_DIR)/EmbedIcons $(ICONS) > $@

# The documents of the browser's own pages (src/gui/ui): each is embedded as a string (EmbedScripts <Name> <file>); the interface's two layouts share a style and a script.
UI_DOCUMENTS = ChromeUi:chrome.html SideTabsUi:sidetabs-ui.html SidebarUi:sidebar-ui.html NewTab:newtab.html SettingsPage:settings.html UiCommonCss:ui-common.css UiCommonJs:ui-common.js UiMenu:ui-menu.html DownloadsPage:downloads.html TaskManagerPage:taskmanager.html AboutContent:about-content.html UiDesign:ui-design.js
define UI_DOCUMENT_RULE
$$(GEN_DIR)/$(word 1,$(subst :, ,$(1)))Script.cpp: src/gui/ui/$(word 2,$(subst :, ,$(1))) $$(BUILD_DIR)/EmbedScripts
	@mkdir -p $$(GEN_DIR)
	@echo "[EMBED] $$@"
	@$$(BUILD_DIR)/EmbedScripts $(word 1,$(subst :, ,$(1))) src/gui/ui/$(word 2,$(subst :, ,$(1))) > $$@
endef
$(foreach doc,$(UI_DOCUMENTS),$(eval $(call UI_DOCUMENT_RULE,$(doc))))

# The filter lists of the content blocker (assets/filters), embedded as data.
FILTER_LISTS = $(sort $(wildcard assets/filters/*.txt))
$(GEN_DIR)/FilterListsScript.cpp: $(FILTER_LISTS) $(BUILD_DIR)/EmbedScripts
	@mkdir -p $(GEN_DIR)
	@echo "[EMBED] $@"
	@$(BUILD_DIR)/EmbedScripts FilterLists $(FILTER_LISTS) > $@

UI_DOCUMENT_OBJECTS = $(OBJ_DIR)/$(GEN_DIR)/FilterListsScript.o $(foreach doc,$(UI_DOCUMENTS),$(OBJ_DIR)/$(GEN_DIR)/$(word 1,$(subst :, ,$(doc)))Script.o) $(OBJ_DIR)/$(GEN_DIR)/IconsTable.o $(OBJ_DIR)/$(GEN_DIR)/SolarLogoScript.o

XHR_JS = $(sort $(wildcard src/web/js/xhr-*.js))
$(GEN_DIR)/XhrScript.cpp: $(XHR_JS) $(BUILD_DIR)/EmbedScripts
	@mkdir -p $(GEN_DIR)
	@echo "[EMBED] $@"
	@$(BUILD_DIR)/EmbedScripts Xhr $(XHR_JS) > $@

# (The geometry, DOMRect and the like, is a program of its own: a window makes it at once, and the rest of the Typed OM when a page touches it.)
TYPED_OM_GEOMETRY_JS = src/css/js/typedom-0-geometry.js
TYPED_OM_JS = $(filter-out $(TYPED_OM_GEOMETRY_JS),$(sort $(wildcard src/css/js/typedom-*.js)))
$(GEN_DIR)/TypedOmScript.cpp: $(TYPED_OM_JS) $(TYPED_OM_GEOMETRY_JS) $(BUILD_DIR)/EmbedScripts
	@mkdir -p $(GEN_DIR)
	@echo "[EMBED] $@"
	@$(BUILD_DIR)/EmbedScripts TypedOm $(TYPED_OM_JS) > $@
	@$(BUILD_DIR)/EmbedScripts TypedOmGeometry $(TYPED_OM_GEOMETRY_JS) >> $@

FONT_LOADING_JS = $(sort $(wildcard src/css/js/fontloading-*.js))
$(GEN_DIR)/FontLoadingScript.cpp: $(FONT_LOADING_JS) $(BUILD_DIR)/EmbedScripts
	@mkdir -p $(GEN_DIR)
	@echo "[EMBED] $@"
	@$(BUILD_DIR)/EmbedScripts FontLoading $(FONT_LOADING_JS) > $@

ANIMATIONS_JS = $(sort $(wildcard src/css/js/animations-*.js))
$(GEN_DIR)/AnimationsScript.cpp: $(ANIMATIONS_JS) $(BUILD_DIR)/EmbedScripts
	@mkdir -p $(GEN_DIR)
	@echo "[EMBED] $@"
	@$(BUILD_DIR)/EmbedScripts Animations $(ANIMATIONS_JS) > $@

LAYOUT_JS = $(sort $(wildcard src/layout/js/layout-*.js))
$(GEN_DIR)/LayoutScript.cpp: $(LAYOUT_JS) $(BUILD_DIR)/EmbedScripts
	@mkdir -p $(GEN_DIR)
	@echo "[EMBED] $@"
	@$(BUILD_DIR)/EmbedScripts Layout $(LAYOUT_JS) > $@

$(BUILD_DIR)/EmbedScripts: tools/EmbedScripts.cpp
	@mkdir -p $(BUILD_DIR)
	@echo "[BUILD] $<"
	@$(CXX) -std=c++20 -Wall -Wextra -O2 -o $@ $<

QUANTA_DIR = third_party/quanta
LIBQUANTA = $(QUANTA_DIR)/build/lib/libquanta.a
# Named on the link line, not archived: an archive member nothing references is dropped, so
# only a plain object makes the whole process allocate through mimalloc.
QUANTA_OVERRIDE = $(QUANTA_DIR)/build/lib/quanta_mimalloc_override.o
QUANTA_LIBS = $(LIBQUANTA) $(QUANTA_OVERRIDE)
# Quanta builds its allocator override as LLVM bitcode (ThinLTO), so the link goes through lld (on macOS the system linker reads bitcode itself,
# and clang there has no lld to name).
ifeq ($(shell uname -s),Darwin)
QUANTA_LINK = -flto=thin
else
QUANTA_LINK = -fuse-ld=lld -flto=thin $(FAST_LINK)
endif
# Intl (ICU4X): the library is linked in; its locale data is a file (quanta-icu.postcard) that Quanta looks for next to the executable
# (make -C third_party/quanta icu-data ICU4X=1 makes it, then copy build/quanta-icu.postcard here). ICU4X=0 builds without Intl.
ICU4X ?= 1
ifeq ($(ICU4X),1)
QUANTA_LIBS += $(QUANTA_DIR)/third_party/quanta_icu/target/release/libquanta_icu.a -ldl
endif

# IdnaTables.cpp must be regenerated from the same Unicode version's data files.
UNICODE_VERSION = 18.0.0
UCD_URL = https://www.unicode.org/Public/$(UNICODE_VERSION)
UCD_DIR = $(BUILD_DIR)/ucd
PSL_URL = https://publicsuffix.org/list/public_suffix_list.dat
PSL_FILE = $(BUILD_DIR)/psl/public_suffix_list.dat

.DEFAULT_GOAL := all
test-gui-process: solar
	@./tests/gui/process.sh

# make pgo-train: an instrumented build runs the benchmarks of tests/perf (layout in each way of laying out, style, a video page), and what it ran is written to tools/pgo/solar.profdata.
# (The profile is as old as the code it was taken from: a function that changed since is built without it. Run it again after big changes, and build with it: make clean-objects solar.)
PGO_DIR = $(BUILD_DIR)/pgo
pgo-train:
	@rm -rf $(PGO_DIR) && mkdir -p $(PGO_DIR) tools/pgo
	@rm -rf $(OBJ_DIR)/src
	@$(MAKE) --no-print-directory -o quanta solar SOLAR_PGO_GEN=$(abspath $(PGO_DIR))
	@cp solar $(PGO_DIR)/solar.gen
	@for l in flex grid float block; do LLVM_PROFILE_FILE=$(abspath $(PGO_DIR))/%p-%m.profraw SOLAR_BIN=$(PGO_DIR)/solar.gen python3 tests/perf/run.py --suite layout --cards 300,1000 --layout $$l >/dev/null || exit 1; done
	@for f in 100 300; do LLVM_PROFILE_FILE=$(abspath $(PGO_DIR))/%p-%m.profraw SOLAR_BIN=$(PGO_DIR)/solar.gen python3 tests/perf/run.py --suite style --feed $$f >/dev/null || exit 1; done
	@LLVM_PROFILE_FILE=$(abspath $(PGO_DIR))/%p-%m.profraw SOLAR_BIN=$(PGO_DIR)/solar.gen python3 tests/perf/run.py --suite yt >/dev/null
	@llvm-profdata merge -o $(SOLAR_PROFDATA) $(PGO_DIR)/*.profraw
	@rm -rf $(OBJ_DIR)/src
	@echo "[PGO] $(SOLAR_PROFDATA)"

.PHONY: pgo-train all test test-gui-process test-gc asan-test idna-tables public-suffix-tables html-tables clean quanta

all: solar solar-cli

# Quanta's checked-in profile for profile-guided builds is written by a recent LLVM, and an older clang (a CI image's) refuses it with an error rather than
# ignoring it: it is used only where a clang reads it (the probe Quanta's own build.sh makes).
QUANTA_PGO := $(shell echo 'int main(){}' | $(CXX) -x c++ -fprofile-use=$(QUANTA_DIR)/tools/pgo/quanta.profdata -c -o /dev/null - >/dev/null 2>&1 && echo 1 || echo 0)

quanta:
	@$(MAKE) --no-print-directory -C $(QUANTA_DIR) lib ICU4X=$(ICU4X) PGO=$(QUANTA_PGO)
	@if [ "$(ICU4X)" = 1 ]; then $(MAKE) --no-print-directory -C $(QUANTA_DIR) third_party/quanta_icu/target/release/libquanta_icu.a ICU4X=1; fi

$(QUANTA_LIBS): | quanta

# The browser: a page in a window (src/gui), and solar-cli, the command line for what is under it (addresses, fetches), which the tests and tools use.
$(OBJ_DIR)/src/paint/SkiaPainter.o $(OBJ_DIR)/src/paint/ListCodec.o $(OBJ_DIR)/src/paint/Canvas.o $(OBJ_DIR)/src/paint/CanvasNatives.o $(OBJ_DIR)/src/paint/WebGl.o $(OBJ_DIR)/src/paint/GlRuntime.o $(OBJ_DIR)/src/gui/Main.o $(OBJ_DIR)/src/gui/Compositor.o $(OBJ_DIR)/src/gui/Window.o $(OBJ_DIR)/src/gui/GpuRaster.o $(OBJ_DIR)/src/gui/GpuProcess.o $(OBJ_DIR)/src/gui/GpuClient.o $(OBJ_DIR)/src/gui/GpuSurface.o $(OBJ_DIR)/src/gui/VulkanSurface.o $(OBJ_DIR)/src/gui/SdlAudio.o $(OBJ_DIR)/src/gui/Capture.o $(OBJ_DIR)/src/gui/Notifier.o $(OBJ_DIR)/src/gui/Print.o $(OBJ_DIR)/src/gui/Pip.o: CXXFLAGS += $(SKIA_CFLAGS) $(SDL_CFLAGS)
# (Skia is built without run-time type information: what derives from one of its classes is too.)
$(OBJ_DIR)/src/gui/Print.o: CXXFLAGS += -fno-rtti

# Where the computer is (include/solar/gui/Location.h): macOS's is Objective-C++ and needs CoreLocation.
LOCATION_OBJECTS = $(OBJ_DIR)/src/gui/Location.o
ifeq ($(PLATFORM),macos)
LOCATION_OBJECTS += $(OBJ_DIR)/src/gui/LocationMac.o
SDL_LIBS += -framework CoreLocation -framework Foundation
endif
# The system's notifications (include/solar/gui/Notifier.h), the same way.
NOTIFIER_OBJECTS = $(OBJ_DIR)/src/gui/Notifier.o
ifeq ($(PLATFORM),macos)
NOTIFIER_OBJECTS += $(OBJ_DIR)/src/gui/NotifierMac.o
SDL_LIBS += -framework UserNotifications
endif
$(OBJ_DIR)/src/gui/NotifierMac.o: src/gui/NotifierMac.mm
	@mkdir -p $(dir $@)
	@echo "[BUILD] $<"
	@$(CXX) $(CXXFLAGS) -fobjc-arc -c $< -o $@

$(OBJ_DIR)/src/gui/LocationMac.o: src/gui/LocationMac.mm
	@mkdir -p $(dir $@)
	@echo "[BUILD] $<"
	@$(CXX) $(CXXFLAGS) -fobjc-arc -c $< -o $@

solar: $(OBJ_DIR)/src/paint/Canvas.o $(OBJ_DIR)/src/paint/CanvasNatives.o $(OBJ_DIR)/src/paint/WebGl.o $(OBJ_DIR)/src/paint/GlRuntime.o $(OBJ_DIR)/src/gui/Main.o $(OBJ_DIR)/src/gui/Compositor.o $(OBJ_DIR)/src/gui/Window.o $(OBJ_DIR)/src/gui/SdlAudio.o $(OBJ_DIR)/src/gui/GpuSurface.o $(OBJ_DIR)/src/gui/VulkanSurface.o $(OBJ_DIR)/src/gui/Wire.o $(OBJ_DIR)/src/gui/FrameBuffer.o $(OBJ_DIR)/src/gui/Navigation.o $(OBJ_DIR)/src/gui/RemoteAudio.o $(OBJ_DIR)/src/gui/RemoteStorage.o $(OBJ_DIR)/src/gui/Services.o $(OBJ_DIR)/src/gui/Session.o $(OBJ_DIR)/src/gui/Chrome.o $(OBJ_DIR)/src/gui/UiNatives.o $(OBJ_DIR)/src/gui/Capture.o $(OBJ_DIR)/src/gui/Print.o $(OBJ_DIR)/src/gui/Pip.o $(OBJ_DIR)/src/gui/PdfViewer.o $(OBJ_DIR)/src/gui/MemoryReport.o $(LOCATION_OBJECTS) $(NOTIFIER_OBJECTS) $(UI_DOCUMENT_OBJECTS) $(OBJ_DIR)/src/gui/Settings.o $(OBJ_DIR)/src/gui/Library.o $(OBJ_DIR)/src/gui/Sandbox.o $(OBJ_DIR)/src/gui/GpuRaster.o $(OBJ_DIR)/src/gui/GpuProcess.o $(OBJ_DIR)/src/gui/GpuClient.o $(OBJ_DIR)/src/gui/GpuWire.o $(OBJ_DIR)/src/gui/GlWire.o $(OBJ_DIR)/src/gui/RemoteGl.o $(OBJ_DIR)/src/gui/VideoDecode.o $(OBJ_DIR)/src/paint/SkiaPainter.o $(OBJ_DIR)/src/paint/ListCodec.o $(PAINT_OBJECTS) $(URL_OBJECTS) $(NET_OBJECTS) $(DOM_OBJECTS) $(CSS_OBJECTS) $(FONT_OBJECTS) $(LAYOUT_OBJECTS) $(TEXT_OBJECTS) $(HTML_OBJECTS) $(WEB_OBJECTS) $(QUANTA_LIBS)
	@echo "[LINK] $@"
	@$(CXX) $(CXXFLAGS) $(QUANTA_LINK) $(SAMPLER_LINK) -o $@ $^ $(NET_LIBS) $(HARFBUZZ_LIBS) $(SKIA_LIBS) $(SDL_LIBS)

# MEMORY_SAMPLER=1: with SOLAR_MEMORY set, the memory report says who holds what the allocators hold (src/gui/MemorySampler.cpp): the allocation functions are
# wrapped at the link, the engine's calls as Solar's. Off by default: a program built without it does not pass through the wrappers at all.
MEMORY_SAMPLER ?= 0
SAMPLER_WRAPPED = _Znwm _Znam _ZnwmRKSt9nothrow_t _ZnamRKSt9nothrow_t _ZnwmSt11align_val_t _ZnamSt11align_val_t _ZnwmSt11align_val_tRKSt9nothrow_t \
  _ZnamSt11align_val_tRKSt9nothrow_t _ZdlPv _ZdaPv _ZdlPvm _ZdaPvm _ZdlPvRKSt9nothrow_t _ZdaPvRKSt9nothrow_t _ZdlPvSt11align_val_t _ZdaPvSt11align_val_t \
  _ZdlPvmSt11align_val_t _ZdaPvmSt11align_val_t _ZdlPvSt11align_val_tRKSt9nothrow_t _ZdaPvSt11align_val_tRKSt9nothrow_t malloc calloc realloc free posix_memalign aligned_alloc
ifeq ($(MEMORY_SAMPLER),1)
SAMPLER_LINK = $(foreach f,$(SAMPLER_WRAPPED),-Wl,--wrap=$(f))
solar: $(OBJ_DIR)/src/gui/MemorySampler.o
endif

# PDF.js (Apache 2.0), which shows a PDF that is gone to (include/solar/gui/PdfViewer.h): its release is fetched once, checked, and unpacked into pdfjs/ next to the
# program. PDFJS=0 leaves it out, and PDFs are downloaded.
PDFJS ?= 1
PDFJS_VERSION = 6.5.438
PDFJS_SHA256 = fcbe9ba21d9911843e3502adc178a7f549a524a4055f887bedc942e5490c6ba1
PDFJS_URL = https://github.com/mozilla/pdf.js/releases/download/v$(PDFJS_VERSION)/pdfjs-$(PDFJS_VERSION)-dist.zip
PDFJS_ZIP = $(BUILD_DIR)/pdfjs/pdfjs-$(PDFJS_VERSION)-dist.zip
PDFJS_STAMP = pdfjs/.version-$(PDFJS_VERSION)

ifeq ($(PDFJS),1)
solar: | $(PDFJS_STAMP)
endif

$(PDFJS_ZIP):
	@mkdir -p $(dir $@)
	@echo "[FETCH] PDF.js $(PDFJS_VERSION)"
	@curl -sfL $(PDFJS_URL) -o $@.part
	@sum=$$( (sha256sum $@.part 2>/dev/null || shasum -a 256 $@.part) | cut -d' ' -f1 ); \
	if [ "$$sum" != "$(PDFJS_SHA256)" ]; then echo "PDF.js: $@.part has SHA-256 $$sum, not $(PDFJS_SHA256)"; exit 1; fi
	@mv $@.part $@

$(PDFJS_STAMP): $(PDFJS_ZIP)
	@mkdir -p pdfjs
	@unzip -q -o $< -d pdfjs -x '*.map' 'web/compressed.tracemonkey-pldi-09.pdf'
	@touch $@

$(OBJ_DIR)/tests/ListCodecTest.o: CXXFLAGS += $(SKIA_CFLAGS)

$(BUILD_DIR)/ListCodecTest: $(OBJ_DIR)/tests/ListCodecTest.o $(OBJ_DIR)/src/gui/GpuRaster.o $(OBJ_DIR)/src/paint/Canvas.o $(OBJ_DIR)/src/paint/CanvasNatives.o $(OBJ_DIR)/src/paint/WebGl.o $(OBJ_DIR)/src/paint/GlRuntime.o $(OBJ_DIR)/src/paint/SkiaPainter.o $(OBJ_DIR)/src/paint/ListCodec.o $(PAINT_OBJECTS) $(URL_OBJECTS) $(NET_OBJECTS) $(DOM_OBJECTS) $(CSS_OBJECTS) $(FONT_OBJECTS) $(LAYOUT_OBJECTS) $(TEXT_OBJECTS) $(HTML_OBJECTS) $(WEB_OBJECTS) $(QUANTA_LIBS)
	@echo "[LINK] $@"
	@$(CXX) $(CXXFLAGS) $(QUANTA_LINK) -o $@ $^ $(NET_LIBS) $(HARFBUZZ_LIBS) $(SKIA_LIBS) $(SDL_LIBS)

solar-cli: $(OBJ_DIR)/src/main.o $(URL_OBJECTS) $(NET_OBJECTS) $(DOM_OBJECTS) $(CSS_OBJECTS) $(FONT_OBJECTS) $(LAYOUT_OBJECTS) $(TEXT_OBJECTS) $(HTML_OBJECTS) $(WEB_OBJECTS) $(QUANTA_LIBS)
	@echo "[LINK] $@"
	@$(CXX) $(CXXFLAGS) $(QUANTA_LINK) -o $@ $^ $(NET_LIBS) $(HARFBUZZ_LIBS)

$(BUILD_DIR)/UrlTest: $(OBJ_DIR)/tests/UrlTest.o $(URL_OBJECTS)
	@echo "[LINK] $@"
	@$(CXX) $(CXXFLAGS) -o $@ $^

$(BUILD_DIR)/SearchParamsTest: $(OBJ_DIR)/tests/SearchParamsTest.o $(URL_OBJECTS)
	@echo "[LINK] $@"
	@$(CXX) $(CXXFLAGS) -o $@ $^

$(BUILD_DIR)/Http1ParserTest: $(OBJ_DIR)/tests/Http1ParserTest.o $(OBJ_DIR)/src/net/Http1Parser.o
	@echo "[LINK] $@"
	@$(CXX) $(CXXFLAGS) -o $@ $^

$(BUILD_DIR)/NetTest: $(OBJ_DIR)/tests/NetTest.o $(OBJ_DIR)/tests/support/TestServer.o $(OBJ_DIR)/tests/support/Compress.o $(URL_OBJECTS) $(NET_OBJECTS)
	@echo "[LINK] $@"
	@$(CXX) $(CXXFLAGS) -Itests -o $@ $^ $(NET_LIBS)

$(BUILD_DIR)/AddressRaceTest: $(OBJ_DIR)/tests/AddressRaceTest.o $(OBJ_DIR)/src/net/AddressRace.o
	@echo "[LINK] $@"
	@$(CXX) $(CXXFLAGS) -o $@ $^

$(BUILD_DIR)/ContentFilterTest: $(OBJ_DIR)/tests/ContentFilterTest.o $(OBJ_DIR)/src/net/ContentFilter.o
	@echo "[LINK] $@"
	@$(CXX) $(CXXFLAGS) -o $@ $^

$(BUILD_DIR)/HstsTest: $(OBJ_DIR)/tests/HstsTest.o $(OBJ_DIR)/src/net/Hsts.o $(URL_OBJECTS)
	@echo "[LINK] $@"
	@$(CXX) $(CXXFLAGS) -o $@ $^

$(BUILD_DIR)/ResolverTest: $(OBJ_DIR)/tests/ResolverTest.o $(NET_OBJECTS) $(URL_OBJECTS)
	@echo "[LINK] $@"
	@$(CXX) $(CXXFLAGS) $(QUANTA_LINK) -o $@ $^ $(NET_LIBS)

$(BUILD_DIR)/LoopTest: $(OBJ_DIR)/tests/LoopTest.o $(NET_OBJECTS) $(URL_OBJECTS)
	@echo "[LINK] $@"
	@$(CXX) $(CXXFLAGS) $(QUANTA_LINK) -o $@ $^ $(NET_LIBS)

$(BUILD_DIR)/HttpClientTest: $(OBJ_DIR)/tests/HttpClientTest.o $(OBJ_DIR)/tests/support/TestServer.o $(OBJ_DIR)/tests/support/Compress.o $(URL_OBJECTS) $(NET_OBJECTS)
	@echo "[LINK] $@"
	@$(CXX) $(CXXFLAGS) $(QUANTA_LINK) -o $@ $^ $(NET_LIBS)

$(BUILD_DIR)/WireTest: $(OBJ_DIR)/tests/WireTest.o $(OBJ_DIR)/src/gui/GlWire.o $(OBJ_DIR)/src/gui/GpuWire.o $(OBJ_DIR)/src/gui/Wire.o $(OBJ_DIR)/src/gui/FrameBuffer.o $(URL_OBJECTS) $(NET_OBJECTS)
	@echo "[LINK] $@"
	@$(CXX) $(CXXFLAGS) $(QUANTA_LINK) -o $@ $^ $(NET_LIBS)

$(BUILD_DIR)/SessionTest: $(OBJ_DIR)/tests/SessionTest.o $(OBJ_DIR)/src/web-api/Storage.o $(OBJ_DIR)/src/web-api/WebStorageArea.o $(OBJ_DIR)/src/gui/Services.o $(OBJ_DIR)/src/gui/Session.o $(OBJ_DIR)/src/gui/Chrome.o $(OBJ_DIR)/src/gui/Settings.o $(OBJ_DIR)/src/gui/Library.o $(UI_DOCUMENT_OBJECTS) $(OBJ_DIR)/src/gui/Wire.o $(OBJ_DIR)/tests/support/TestServer.o $(URL_OBJECTS) $(NET_OBJECTS)
	@echo "[LINK] $@"
	@$(CXX) $(CXXFLAGS) $(QUANTA_LINK) -o $@ $^ $(NET_LIBS)

$(BUILD_DIR)/SandboxTest: $(OBJ_DIR)/tests/SandboxTest.o $(OBJ_DIR)/src/gui/Sandbox.o $(OBJ_DIR)/src/gui/FrameBuffer.o
	@echo "[LINK] $@"
	@$(CXX) $(CXXFLAGS) -o $@ $^ -lpthread

$(BUILD_DIR)/SettingsTest: $(OBJ_DIR)/tests/SettingsTest.o $(OBJ_DIR)/src/gui/Settings.o $(OBJ_DIR)/src/gui/Chrome.o $(UI_DOCUMENT_OBJECTS) $(URL_OBJECTS)
	@echo "[LINK] $@"
	@$(CXX) $(CXXFLAGS) -o $@ $^ -lpthread

$(BUILD_DIR)/StorageTest: $(OBJ_DIR)/tests/StorageTest.o $(OBJ_DIR)/src/web-api/Storage.o
	@echo "[LINK] $@"
	@$(CXX) $(CXXFLAGS) -o $@ $^ -lpthread

$(BUILD_DIR)/IpcTest: $(OBJ_DIR)/tests/IpcTest.o $(OBJ_DIR)/tests/support/TestServer.o $(URL_OBJECTS) $(NET_OBJECTS)
	@echo "[LINK] $@"
	@$(CXX) $(CXXFLAGS) $(QUANTA_LINK) -o $@ $^ $(NET_LIBS)

$(BUILD_DIR)/PageFetchTest: $(OBJ_DIR)/tests/PageFetchTest.o $(OBJ_DIR)/tests/support/TestServer.o $(URL_OBJECTS) $(NET_OBJECTS)
	@echo "[LINK] $@"
	@$(CXX) $(CXXFLAGS) $(QUANTA_LINK) -o $@ $^ $(NET_LIBS)

$(BUILD_DIR)/NetworkThreadTest: $(OBJ_DIR)/tests/NetworkThreadTest.o $(OBJ_DIR)/tests/support/TestServer.o $(URL_OBJECTS) $(NET_OBJECTS)
	@echo "[LINK] $@"
	@$(CXX) $(CXXFLAGS) $(QUANTA_LINK) -o $@ $^ $(NET_LIBS)

$(BUILD_DIR)/TlsTest: $(OBJ_DIR)/tests/TlsTest.o $(OBJ_DIR)/tests/support/TestServer.o $(OBJ_DIR)/tests/support/TlsTestServer.o $(OBJ_DIR)/tests/support/Pki.o $(URL_OBJECTS) $(NET_OBJECTS)
	@echo "[LINK] $@"
	@$(CXX) $(CXXFLAGS) $(QUANTA_LINK) -o $@ $^ $(NET_LIBS)

$(BUILD_DIR)/Http2Test: $(OBJ_DIR)/tests/Http2Test.o $(OBJ_DIR)/tests/support/Http2TestServer.o $(OBJ_DIR)/tests/support/TlsTestServer.o $(OBJ_DIR)/tests/support/Pki.o $(OBJ_DIR)/tests/support/Compress.o $(URL_OBJECTS) $(NET_OBJECTS)
	@echo "[LINK] $@"
	@$(CXX) $(CXXFLAGS) $(QUANTA_LINK) -o $@ $^ $(NET_LIBS)

$(BUILD_DIR)/ContentDecoderTest: $(OBJ_DIR)/tests/ContentDecoderTest.o $(OBJ_DIR)/tests/support/Compress.o $(OBJ_DIR)/src/net/ContentDecoder.o $(OBJ_DIR)/src/net/Http1Parser.o
	@echo "[LINK] $@"
	@$(CXX) $(CXXFLAGS) -o $@ $^ $(COMPRESSION_LIBS)

$(BUILD_DIR)/PublicSuffixTest: $(OBJ_DIR)/tests/PublicSuffixTest.o $(URL_OBJECTS)
	@echo "[LINK] $@"
	@$(CXX) $(CXXFLAGS) -o $@ $^

$(BUILD_DIR)/CookiesTest: $(OBJ_DIR)/tests/CookiesTest.o $(OBJ_DIR)/src/net/Cookies.o $(OBJ_DIR)/src/net/HttpDate.o $(URL_OBJECTS)
	@echo "[LINK] $@"
	@$(CXX) $(CXXFLAGS) -o $@ $^

$(BUILD_DIR)/HttpCacheTest: $(OBJ_DIR)/tests/HttpCacheTest.o $(OBJ_DIR)/src/net/HttpCache.o $(OBJ_DIR)/src/net/HttpDate.o $(OBJ_DIR)/src/net/Http1Parser.o
	@echo "[LINK] $@"
	@$(CXX) $(CXXFLAGS) -o $@ $^

$(BUILD_DIR)/FetchHeadersTest: $(OBJ_DIR)/tests/FetchHeadersTest.o $(OBJ_DIR)/src/net/FetchHeaders.o
	@echo "[LINK] $@"
	@$(CXX) $(CXXFLAGS) -o $@ $^

$(BUILD_DIR)/CorsTest: $(OBJ_DIR)/tests/CorsTest.o $(OBJ_DIR)/src/net/Cors.o $(OBJ_DIR)/src/net/FetchHeaders.o $(OBJ_DIR)/src/net/Http1Parser.o
	@echo "[LINK] $@"
	@$(CXX) $(CXXFLAGS) -o $@ $^

$(BUILD_DIR)/NormalizerTest: $(OBJ_DIR)/tests/NormalizerTest.o $(URL_OBJECTS)
	@echo "[LINK] $@"
	@$(CXX) $(CXXFLAGS) -o $@ $^

$(BUILD_DIR)/ValidationErrorTest: $(OBJ_DIR)/tests/ValidationErrorTest.o $(URL_OBJECTS)
	@echo "[LINK] $@"
	@$(CXX) $(CXXFLAGS) -o $@ $^

$(BUILD_DIR)/UrlBindingsTest: $(OBJ_DIR)/tests/UrlBindingsTest.o $(URL_OBJECTS) $(PAGE_OBJECTS) $(WEB_OBJECTS) $(NET_OBJECTS) $(QUANTA_LIBS)
	@echo "[LINK] $@"
	@$(CXX) $(CXXFLAGS) $(QUANTA_LINK) -o $@ $^ $(NET_LIBS) $(HARFBUZZ_LIBS)

$(BUILD_DIR)/UrlRealmsTest: $(OBJ_DIR)/tests/UrlRealmsTest.o $(URL_OBJECTS) $(PAGE_OBJECTS) $(WEB_OBJECTS) $(NET_OBJECTS) $(QUANTA_LIBS)
	@echo "[LINK] $@"
	@$(CXX) $(CXXFLAGS) $(QUANTA_LINK) -o $@ $^ $(NET_LIBS) $(HARFBUZZ_LIBS)

# The value grammar does not need the DOM either.
$(BUILD_DIR)/CssValuesTest: $(OBJ_DIR)/tests/CssValuesTest.o $(OBJ_DIR)/src/css/Tokenizer.o $(OBJ_DIR)/src/css/Syntax.o $(OBJ_DIR)/src/css/Values.o $(OBJ_DIR)/src/css/Calc.o $(OBJ_DIR)/src/css/Color.o $(OBJ_DIR)/src/css/Shorthands.o $(OBJ_DIR)/src/css/Properties.o $(OBJ_DIR)/src/css/PropertyData.o $(URL_OBJECTS)
	@echo "[LINK] $@"
	@$(CXX) $(CXXFLAGS) -o $@ $^

$(BUILD_DIR)/StyleValueTest: $(OBJ_DIR)/tests/StyleValueTest.o $(OBJ_DIR)/src/style/Value.o $(OBJ_DIR)/src/css/Tokenizer.o $(OBJ_DIR)/src/css/Syntax.o $(OBJ_DIR)/src/css/Values.o $(OBJ_DIR)/src/css/Calc.o $(OBJ_DIR)/src/css/Color.o $(OBJ_DIR)/src/css/Shorthands.o $(OBJ_DIR)/src/css/Properties.o $(OBJ_DIR)/src/css/PropertyData.o $(URL_OBJECTS)
	@echo "[LINK] $@"
	@$(CXX) $(CXXFLAGS) -o $@ $^

# The font reader needs HarfBuzz and zlib, nothing else.
$(BUILD_DIR)/BidiTest: $(OBJ_DIR)/tests/BidiTest.o $(TEXT_OBJECTS)
	@echo "[LINK] $@"
	@$(CXX) $(CXXFLAGS) -o $@ $^

$(BUILD_DIR)/FontTest: $(OBJ_DIR)/tests/FontTest.o $(FONT_OBJECTS)
	@echo "[LINK] $@"
	@$(CXX) $(CXXFLAGS) -o $@ $^ $(HARFBUZZ_LIBS)

# The tokenizer does not need the DOM, and its test runs without Quanta.
$(BUILD_DIR)/HtmlTokenizerTest: $(OBJ_DIR)/tests/HtmlTokenizerTest.o $(OBJ_DIR)/src/html/Tokenizer.o $(OBJ_DIR)/src/html/Entities.o $(OBJ_DIR)/src/html/EntityTables.o $(URL_OBJECTS)
	@echo "[LINK] $@"
	@$(CXX) $(CXXFLAGS) -o $@ $^

$(BUILD_DIR)/HtmlTreeTest: $(OBJ_DIR)/tests/HtmlTreeTest.o $(HTML_OBJECTS) $(DOM_OBJECTS) $(CSS_OBJECTS) $(FONT_OBJECTS) $(LAYOUT_OBJECTS) $(TEXT_OBJECTS) $(URL_OBJECTS) $(WEB_OBJECTS) $(NET_OBJECTS) $(QUANTA_LIBS)
	@echo "[LINK] $@"
	@$(CXX) $(CXXFLAGS) $(QUANTA_LINK) -o $@ $^ $(NET_LIBS) $(HARFBUZZ_LIBS)

$(BUILD_DIR)/DomTest: $(OBJ_DIR)/tests/DomTest.o $(URL_OBJECTS) $(PAGE_OBJECTS) $(WEB_OBJECTS) $(NET_OBJECTS) $(QUANTA_LIBS)
	@echo "[LINK] $@"
	@$(CXX) $(CXXFLAGS) $(QUANTA_LINK) -o $@ $^ $(NET_LIBS) $(HARFBUZZ_LIBS)

$(BUILD_DIR)/WptTest: $(OBJ_DIR)/tests/WptTest.o $(OBJ_DIR)/tests/support/TestServer.o $(OBJ_DIR)/tests/support/TlsTestServer.o $(OBJ_DIR)/tests/support/Pki.o $(URL_OBJECTS) $(DOM_OBJECTS) $(CSS_OBJECTS) $(FONT_OBJECTS) $(LAYOUT_OBJECTS) $(TEXT_OBJECTS) $(HTML_OBJECTS) $(WEB_OBJECTS) $(NET_OBJECTS) $(QUANTA_LIBS)
	@echo "[LINK] $@"
	@$(CXX) $(CXXFLAGS) $(QUANTA_LINK) -o $@ $^ $(NET_LIBS) $(HARFBUZZ_LIBS)

# WptTest with the canvas and WebGL (Skia and the machine's GL), for the pages that draw: tools/wptrun.py runs it for html/canvas.
$(OBJ_DIR)/tests/WptCanvasTest.o: tests/WptTest.cpp
	@mkdir -p $(dir $@)
	@echo "[BUILD] $<"
	@$(CXX) $(CXXFLAGS) $(SKIA_CFLAGS) -DSOLAR_WPT_CANVAS -c -o $@ $<

$(BUILD_DIR)/WptCanvasTest: $(OBJ_DIR)/tests/WptCanvasTest.o $(OBJ_DIR)/tests/support/TestServer.o $(OBJ_DIR)/tests/support/TlsTestServer.o $(OBJ_DIR)/tests/support/Pki.o $(OBJ_DIR)/src/paint/Canvas.o $(OBJ_DIR)/src/paint/CanvasNatives.o $(OBJ_DIR)/src/paint/WebGl.o $(OBJ_DIR)/src/paint/GlRuntime.o $(PAINT_OBJECTS) $(URL_OBJECTS) $(DOM_OBJECTS) $(CSS_OBJECTS) $(FONT_OBJECTS) $(LAYOUT_OBJECTS) $(TEXT_OBJECTS) $(HTML_OBJECTS) $(WEB_OBJECTS) $(NET_OBJECTS) $(QUANTA_LIBS)
	@echo "[LINK] $@"
	@$(CXX) $(CXXFLAGS) $(QUANTA_LINK) -o $@ $^ $(NET_LIBS) $(HARFBUZZ_LIBS) $(SKIA_LIBS)

$(BUILD_DIR)/FetchBindingsTest: $(OBJ_DIR)/tests/FetchBindingsTest.o $(OBJ_DIR)/tests/support/TestServer.o $(URL_OBJECTS) $(PAGE_OBJECTS) $(WEB_OBJECTS) $(NET_OBJECTS) $(QUANTA_LIBS)
	@echo "[LINK] $@"
	@$(CXX) $(CXXFLAGS) $(QUANTA_LINK) -o $@ $^ $(NET_LIBS) $(HARFBUZZ_LIBS)

$(BUILD_DIR)/GenIdnaTables: tools/GenIdnaTables.cpp
	@mkdir -p $(BUILD_DIR)
	@echo "[BUILD] $<"
	@$(CXX) -std=c++20 -Wall -Wextra -O2 -o $@ $<

# The .any.js files that pass whole (tests/wpt-solar/anyjs-passing.txt: url, dom, webidl, encoding, fetch, streams, FileAPI and our own); the rest of WPT's are not run.
WPT_ANY = $(shell cat tests/wpt-solar/anyjs-passing.txt)

PORTABLE_TESTS = FontTest BidiTest CssValuesTest StyleValueTest HtmlTokenizerTest UrlTest SearchParamsTest ValidationErrorTest NormalizerTest PublicSuffixTest CookiesTest HttpCacheTest FetchHeadersTest CorsTest Http1ParserTest ContentDecoderTest AddressRaceTest HstsTest ContentFilterTest
PORTABLE_NET_TESTS = LoopTest ResolverTest NetTest HttpClientTest TlsTest Http2Test NetworkThreadTest PageFetchTest
# What reaches into POSIX (descriptors passed between processes, setenv, the browser's processes): not on Windows yet. And what is Linux's own: the sandbox.
POSIX_TESTS = IpcTest WireTest SessionTest StorageTest SettingsTest
LINUX_TESTS = SandboxTest
NET_TESTS = $(PORTABLE_NET_TESTS) $(if $(filter-out windows,$(PLATFORM)),$(POSIX_TESTS)) $(if $(filter linux,$(PLATFORM)),$(LINUX_TESTS))
# (ListCodecTest has Skia in it: where Skia is not built, as in CI, it is not run.)
QUANTA_TESTS = UrlBindingsTest UrlRealmsTest FetchBindingsTest DomTest HtmlTreeTest $(if $(wildcard $(SKIA_OUT)/libskia.a),ListCodecTest)
ifeq ($(PLATFORM),linux)
TESTS = $(PORTABLE_TESTS) $(NET_TESTS) $(QUANTA_TESTS)
else
TESTS = $(PORTABLE_TESTS) $(NET_TESTS)
endif

# What `test` says is whether the program's parts build and their own tests pass: the WPT is not in it (a page of the WPT that fails is not a build that fails, and it hid the one in the
# other); `test-wpt-all` runs it (the workflow wpt.yml does).
# SOLAR_LOOP_BACKEND picks the event loop the network tests run on. Linux has two, and both are
# run: io_uring where the kernel has it, and epoll everywhere.
test: $(addprefix $(BUILD_DIR)/,$(TESTS))
	@for t in $(TESTS); do echo "[RUN] $$t"; $(BUILD_DIR)/$$t || { echo "[FAILED] $$t"; exit 1; }; done
ifeq ($(PLATFORM),linux)
	@for t in $(NET_TESTS) FetchBindingsTest; do SOLAR_LOOP_BACKEND=readiness $(BUILD_DIR)/$$t || exit 1; done
endif

# All of the WPT that is kept to pass: the .any.js files, and the DOM and CSS pages.
test-wpt-all: $(BUILD_DIR)/WptTest
	@$(BUILD_DIR)/WptTest $(WPT_ANY)
	@python3 tools/wptrun.py --check tests/wpt-solar/dom-passing.txt tests/wpt-solar/css-passing.txt

# Only the WPT pages of the passing lists (DOM and CSS), the part that changes with the engine: no unit tests.
test-wpt: $(BUILD_DIR)/WptTest
	@python3 tools/wptrun.py --check tests/wpt-solar/dom-passing.txt tests/wpt-solar/css-passing.txt

# The WPT tests and the fetch binding tests again with the collector run at every allocation. Quanta
# is tested that way itself, so this is for what Solar's own bindings keep alive (Persistents, Visit).
test-gc: $(BUILD_DIR)/WptTest $(BUILD_DIR)/FetchBindingsTest
	@QUANTA_GC_STRESS=2 $(BUILD_DIR)/FetchBindingsTest
	@QUANTA_GC_STRESS=2 $(BUILD_DIR)/WptTest $(WPT_ANY) > /dev/null

# The tests that do not need Quanta, built with AddressSanitizer, UndefinedBehaviorSanitizer and
# leak detection and run. Each is compiled straight from its sources.
ASAN_FLAGS = -std=c++20 -g -O1 -fsanitize=address,undefined -fno-sanitize-recover=undefined -Iinclude -Itests -pthread
ASAN_URL = $(URL_SOURCES)
ASAN_NET = $(NET_SOURCES) tests/support/TestServer.cpp tests/support/Compress.cpp
ASAN_TLS = tests/support/TlsTestServer.cpp tests/support/Pki.cpp
ASAN_HTTP2 = tests/support/Http2TestServer.cpp
asan-test:
	@mkdir -p $(BUILD_DIR)/asan
	@for t in UrlTest SearchParamsTest ValidationErrorTest NormalizerTest PublicSuffixTest; do \
	    echo "[ASAN] $$t"; \
	    $(CXX) $(ASAN_FLAGS) -o $(BUILD_DIR)/asan/$$t tests/$$t.cpp $(ASAN_URL) && $(BUILD_DIR)/asan/$$t || exit 1; \
	done
	@echo "[ASAN] HstsTest"
	@$(CXX) $(ASAN_FLAGS) -o $(BUILD_DIR)/asan/HstsTest tests/HstsTest.cpp src/net/Hsts.cpp $(ASAN_URL) && $(BUILD_DIR)/asan/HstsTest
	@echo "[ASAN] CookiesTest"
	@$(CXX) $(ASAN_FLAGS) -o $(BUILD_DIR)/asan/CookiesTest tests/CookiesTest.cpp src/net/Cookies.cpp src/net/HttpDate.cpp $(ASAN_URL) && $(BUILD_DIR)/asan/CookiesTest
	@echo "[ASAN] HttpCacheTest"
	@$(CXX) $(ASAN_FLAGS) -o $(BUILD_DIR)/asan/HttpCacheTest tests/HttpCacheTest.cpp src/net/HttpCache.cpp src/net/HttpDate.cpp src/net/Http1Parser.cpp && $(BUILD_DIR)/asan/HttpCacheTest
	@echo "[ASAN] FetchHeadersTest"
	@$(CXX) $(ASAN_FLAGS) -o $(BUILD_DIR)/asan/FetchHeadersTest tests/FetchHeadersTest.cpp src/net/FetchHeaders.cpp && $(BUILD_DIR)/asan/FetchHeadersTest
	@echo "[ASAN] AddressRaceTest"
	@$(CXX) $(ASAN_FLAGS) -o $(BUILD_DIR)/asan/AddressRaceTest tests/AddressRaceTest.cpp src/net/AddressRace.cpp && $(BUILD_DIR)/asan/AddressRaceTest
	@echo "[ASAN] Http1ParserTest"
	@$(CXX) $(ASAN_FLAGS) -o $(BUILD_DIR)/asan/Http1ParserTest tests/Http1ParserTest.cpp src/net/Http1Parser.cpp && $(BUILD_DIR)/asan/Http1ParserTest
	@echo "[ASAN] ContentDecoderTest"
	@$(CXX) $(ASAN_FLAGS) $(COMPRESSION_CFLAGS) -o $(BUILD_DIR)/asan/ContentDecoderTest tests/ContentDecoderTest.cpp tests/support/Compress.cpp src/net/ContentDecoder.cpp src/net/Http1Parser.cpp $(COMPRESSION_LIBS) && $(BUILD_DIR)/asan/ContentDecoderTest
	@for t in $(NET_TESTS); do \
	    extra=""; [ $$t = TlsTest ] && extra="$(ASAN_TLS)"; [ $$t = Http2Test ] && extra="$(ASAN_TLS) $(ASAN_HTTP2)"; \
	    $(CXX) $(ASAN_FLAGS) $(OPENSSL_CFLAGS) $(COMPRESSION_CFLAGS) -o $(BUILD_DIR)/asan/$$t tests/$$t.cpp $(ASAN_NET) $$extra $(ASAN_URL) $(NET_LIBS) || exit 1; \
	    for b in uring readiness; do \
	        echo "[ASAN] $$t on $$b"; \
	        SOLAR_LOOP_BACKEND=$$b $(BUILD_DIR)/asan/$$t || exit 1; \
	    done; \
	done

# It needs the URL parser to turn the list's names into hosts, but not the list it is making.
$(BUILD_DIR)/GenPublicSuffix: tools/GenPublicSuffix.cpp $(filter-out %/PublicSuffix.o %/PublicSuffixTables.o,$(URL_OBJECTS))
	@echo "[LINK] $@"
	@$(CXX) $(CXXFLAGS) -o $@ $^

# The list changes daily; regenerate to take a newer one, and commit the result with its version.
public-suffix-tables: $(BUILD_DIR)/GenPublicSuffix
	@mkdir -p $(dir $(PSL_FILE))
	@curl -sfL $(PSL_URL) -o $(PSL_FILE)
	@$(BUILD_DIR)/GenPublicSuffix $(PSL_FILE) > src/url/PublicSuffixTables.cpp
	@echo "[OK] src/url/PublicSuffixTables.cpp"

ENTITIES_URL = https://html.spec.whatwg.org/entities.json
ENTITIES_FILE = $(BUILD_DIR)/html/entities.json

$(BUILD_DIR)/GenEntities: tools/GenEntities.cpp
	@mkdir -p $(BUILD_DIR)
	@echo "[BUILD] $<"
	@$(CXX) -std=c++20 -Wall -Wextra -O2 -o $@ $<

# The named character references. They change rarely; regenerate to take a newer list.
html-tables: $(BUILD_DIR)/GenEntities
	@mkdir -p $(dir $(ENTITIES_FILE))
	@curl -sfL $(ENTITIES_URL) -o $(ENTITIES_FILE)
	@$(BUILD_DIR)/GenEntities $(ENTITIES_FILE) > src/html/EntityTables.cpp
	@echo "[OK] src/html/EntityTables.cpp"

idna-tables: $(BUILD_DIR)/GenIdnaTables
	@mkdir -p $(UCD_DIR)
	@curl -sfL $(UCD_URL)/idna/IdnaMappingTable.txt -o $(UCD_DIR)/IdnaMappingTable.txt
	@for f in UnicodeData.txt DerivedNormalizationProps.txt extracted/DerivedJoiningType.txt extracted/DerivedBidiClass.txt; do \
	    curl -sfL $(UCD_URL)/ucd/$$f -o $(UCD_DIR)/$$(basename $$f) || exit 1; \
	done
	@$(BUILD_DIR)/GenIdnaTables $(UCD_DIR) > src/url/IdnaTables.cpp
	@echo "[OK] src/url/IdnaTables.cpp (Unicode $(UNICODE_VERSION))"

$(OBJ_DIR)/%.o: %.cpp
	@mkdir -p $(dir $@)
	@echo "[BUILD] $<"
	@$(CXX) $(CXXFLAGS) -c $< -o $@

clean:
	@rm -rf $(BUILD_DIR) solar

-include $(wildcard $(OBJ_DIR)/*/*.d $(OBJ_DIR)/*/*/*.d)
