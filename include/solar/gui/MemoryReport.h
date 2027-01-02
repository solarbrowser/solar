/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

#pragma once

#include <chrono>
#include <cstddef>
#include <string>

namespace solar::dom {
struct Document;
}

// SOLAR_MEMORY=1 (or a number of seconds, 10 by default): each process writes to its error output, every that many seconds, where its memory is: all of it (resident, and
// of that what is its own and not a file's), what the allocator holds and what of that is in use, the collector's heap, and the parts of the page that the process can
// count (its document, styles, boxes, pictures, video and sound, what was fetched, fonts), with what is left that nothing named. Only sizes and counts are written:
// no address, and nothing of what the page says. With the variable unset nothing is counted and nothing is started.
namespace solar::gui::memory {

bool On();
// The thread that writes the report, for the process: "browser", "page" (a tab's, or "ui" for the browser's own bar), "gpu". Once; nothing without SOLAR_MEMORY.
void Start(const char* role);
// The kind of a tab's process, once its document says it ("ui" for the browser's own bar and panels).
void SetRole(const char* role);
// True once a period (for the thread that fills a part): `last` is its own.
bool Due(std::chrono::steady_clock::time_point& last);

// Where the bytes of a part are: in the allocator (malloc), in the collector's heap, outside both in the process (its own maps), on the graphics card, or a count alone.
enum class Pool { Malloc, CollectorHeap, OwnMaps, Card, Count };
// A part, as the thread that can count it last found it (what the report writes).
void Set(const std::string& part, double bytes, Pool pool, size_t count = 0, const std::string& unit = {});

// The document's nodes, styles, style sheets and boxes, and its frames' (the page's own thread).
void FillDocument(dom::Document* document);
// The collector's heap of the thread's engine (its own thread).
void FillCollector();
// What of the allocator's memory is in use and what it keeps in its pages unused: its pages are walked (not their blocks), from a thread that may do that (the page's, between
// two steps of its loop, as SOLAR_MIHIST does).
void FillAllocator();

}  // namespace solar::gui::memory
