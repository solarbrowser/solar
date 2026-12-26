/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

#pragma once

#include <cstdint>
#include <cstring>
#ifdef __linux__
#include <sys/mman.h>
#include <unistd.h>
#endif

#include "solar/web/Scripts.h"

namespace solar::gui {

// The filter lists are several megabytes of the program, read through when rules are made of them: their pages are given back after, to be read from the file again
// should they be asked for (they are read-only data of the program, which is as the file has it).
inline void ReleaseFilterLists() {
#ifdef __linux__
  static const uintptr_t page = static_cast<uintptr_t>(::sysconf(_SC_PAGESIZE));
  for (const char* const* piece = web::kScriptFilterLists; *piece; ++piece) {
    const uintptr_t start = reinterpret_cast<uintptr_t>(*piece), end = start + std::strlen(*piece);
    const uintptr_t first = (start + page - 1) & ~(page - 1), last = end & ~(page - 1);
    if (last > first) ::madvise(reinterpret_cast<void*>(first), last - first, MADV_DONTNEED);
  }
#endif
}

}  // namespace solar::gui
