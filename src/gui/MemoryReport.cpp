/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

#include "solar/gui/MemoryReport.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <thread>
#include <unordered_set>
#include <vector>

#include <malloc.h>

#include "mimalloc.h"
#include "mimalloc-stats.h"
#include "quanta/core/gc/BlockAllocator.h"
#include "quanta/core/gc/Heap.h"
#include "quanta/core/gc/HeapBlock.h"
#include "solar/css/Cssom.h"
#include "solar/css/Style.h"
#include "solar/dom/Node.h"
#include "solar/layout/Box.h"
#include "solar/layout/Style.h"

namespace solar::gui::memory {

// (MemorySampler.cpp, in a program built with MEMORY_SAMPLER=1: who holds what the allocators hold.)
bool SamplerReport(std::vector<std::pair<std::string, double>>& parts, std::vector<std::pair<std::string, double>>& functions, std::vector<std::pair<std::string, double>>& large, std::vector<std::pair<std::string, double>>& solarParts) __attribute__((weak));
bool SamplerSplit(double& fromC, double& fromNew) __attribute__((weak));

namespace {

struct Part {
  double bytes = 0;
  Pool pool = Pool::Malloc;
  size_t count = 0;
  std::string unit;
};

std::mutex& PartsLock() {
  static std::mutex lock;
  return lock;
}
std::map<std::string, Part>& Parts() {
  static std::map<std::string, Part> parts;
  return parts;
}
// What FillAllocator found: in use, and kept in the pages unused (-1: not yet).
std::atomic<double> g_inUse{-1}, g_pagesFree{-1};
std::atomic<int64_t> g_inUseAtMs{0};  // when FillAllocator last counted, since the report started

// When the process's report began (Start): the reports are at a period, a second, two, ... after it, and "at" says which.
std::chrono::steady_clock::time_point& Began() {
  static std::chrono::steady_clock::time_point began = std::chrono::steady_clock::now();
  return began;
}
int64_t SinceBeganMs() { return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - Began()).count(); }

std::string& Role() {
  static std::string role = "?";
  return role;
}

int PeriodSeconds() {
  static const int seconds = [] {
    const char* value = std::getenv("SOLAR_MEMORY");
    const int n = value ? std::atoi(value) : 0;
    return n > 1 ? n : 10;
  }();
  return seconds;
}

constexpr double kMB = 1024.0 * 1024.0;

// What /proc says of the process: all of it resident, what of that is its own (anonymous), the files' and the shared.
struct Resident {
  double all = 0, anonymous = 0, files = 0, shared = 0;
  double unique = -1;  // what only this process has resident (its private pages, of files too): what Firefox's about:processes shows a process to have
  bool known = false;
};
Resident ReadResident() {
  Resident r;
  FILE* f = std::fopen("/proc/self/status", "r");
  if (!f) return r;
  char line[256];
  while (std::fgets(line, sizeof line, f)) {
    long kb = 0;
    if (std::sscanf(line, "VmRSS: %ld kB", &kb) == 1) { r.all = kb * 1024.0; r.known = true; }
    else if (std::sscanf(line, "RssAnon: %ld kB", &kb) == 1) r.anonymous = kb * 1024.0;
    else if (std::sscanf(line, "RssFile: %ld kB", &kb) == 1) r.files = kb * 1024.0;
    else if (std::sscanf(line, "RssShmem: %ld kB", &kb) == 1) r.shared = kb * 1024.0;
  }
  std::fclose(f);
  // (Pages this process shares with another, as a page's process shares what it had from the one it was forked from, are not its own here.)
  if (FILE* rollup = std::fopen("/proc/self/smaps_rollup", "r")) {
    double privateBytes = 0;
    bool any = false;
    while (std::fgets(line, sizeof line, rollup)) {
      long kb = 0;
      if (std::sscanf(line, "Private_Clean: %ld kB", &kb) == 1 || std::sscanf(line, "Private_Dirty: %ld kB", &kb) == 1) {
        privateBytes += kb * 1024.0;
        any = true;
      }
    }
    std::fclose(rollup);
    if (any) r.unique = privateBytes;
  }
  return r;
}

void Write() {
  const Resident r = ReadResident();
  mi_stats_t stats;
  std::memset(&stats, 0, sizeof stats);
  stats.size = sizeof stats;
  stats.version = 0;
  const bool haveStats = mi_stats_get(&stats);
  size_t elapsed = 0, user = 0, system = 0, rss = 0, peakRss = 0, commit = 0, peakCommit = 0, faults = 0;
  mi_process_info(&elapsed, &user, &system, &rss, &peakRss, &commit, &peakCommit, &faults);
  const double committed = haveStats && stats.committed.current > 0 ? static_cast<double>(stats.committed.current) : static_cast<double>(commit);
  // (What is in use: from the walk of the pages when there was one, else what the allocator counts when it was built with its statistics, else not known.)
  double inUse = g_inUse.load();
  const double pagesFree = g_pagesFree.load();
  if (inUse < 0) inUse = haveStats ? static_cast<double>(std::max<int64_t>(0, stats.malloc_normal.current) + std::max<int64_t>(0, stats.malloc_huge.current)) : 0;
  // Who holds it, by the stacks of sampled allocations (in a program built with MEMORY_SAMPLER=1).
  std::vector<std::pair<std::string, double>> sampledParts, sampledFunctions, sampledLarge, sampledSolar;
  const bool sampled = SamplerReport && SamplerReport(sampledParts, sampledFunctions, sampledLarge, sampledSolar);
  std::map<std::string, Part> parts;
  std::string role;
  {
    std::lock_guard lock(PartsLock());
    parts = Parts();
    role = Role();
  }
  const int64_t nowMs = SinceBeganMs();
  const long at = static_cast<long>((nowMs + 500) / 1000);
  const char* who = role.c_str();
  std::string out;
  char line[512];
  const auto add = [&](const char* format, auto... args) {
    std::snprintf(line, sizeof line, format, args...);
    out += "[solar-memory] ";
    out += who;
    out += ' ';
    out += line;
    out += '\n';
  };
  add("---- at %ld s ----", at);
  if (r.known && r.unique >= 0) add("resident %.1f MB: own %.1f, files %.1f, shared %.1f (peak %.1f); its alone %.1f (as Firefox's about:processes counts a process)", r.all / kMB, r.anonymous / kMB, r.files / kMB, r.shared / kMB, static_cast<double>(peakRss) / kMB, r.unique / kMB);
  else if (r.known) add("resident %.1f MB: own %.1f, files %.1f, shared %.1f (peak %.1f)", r.all / kMB, r.anonymous / kMB, r.files / kMB, r.shared / kMB, static_cast<double>(peakRss) / kMB);
  else add("resident %.1f MB (peak %.1f)", static_cast<double>(rss) / kMB, static_cast<double>(peakRss) / kMB);
  // (What is in use is counted by the threads that may walk the allocator, as they come to it: it is said how long before the report that was, when it was not just before.)
  const double countedAgo = static_cast<double>(nowMs - g_inUseAtMs.load()) / 1000.0;
  if (g_inUse.load() >= 0 && countedAgo > 1.0) add("(what the allocator has in use below was counted %.1f s before this report: the samples are of now)", countedAgo);
  if (inUse > 0 && pagesFree >= 0) add("allocator %.1f MB taken from the system: %.1f in use, %.1f free in its pages, %.1f more not in pages (some of it given back and not resident)", committed / kMB, inUse / kMB, pagesFree / kMB, std::max(0.0, committed - inUse - pagesFree) / kMB);
  else if (inUse > 0) add("allocator %.1f MB taken from the system, %.1f in use", committed / kMB, inUse / kMB);
  else add("allocator %.1f MB taken from the system (what is in use was not counted yet)", committed / kMB);
#if defined(__GLIBC__)
  // (What is allocated with malloc, not new, goes to the C library's allocator: the libraries', and some of the program's.)
  const struct mallinfo2 c = mallinfo2();
  const double cInUse = static_cast<double>(c.uordblks + c.hblkhd);
  add("C allocator %.1f MB in use (%.1f of it mapped for large blocks), %.1f free in its heap", cInUse / kMB, static_cast<double>(c.hblkhd) / kMB, static_cast<double>(c.fordblks) / kMB);
#else
  const double cInUse = 0;
#endif
  double named[5] = {0, 0, 0, 0, 0};
  for (const auto& [name, part] : parts) {
    named[static_cast<int>(part.pool)] += part.bytes;
    static const char* const where[] = {"", " (collector)", " (own maps)", " (on the card)", ""};
    if (part.pool == Pool::Count) add("%s: %zu %s", name.c_str(), part.count, part.unit.c_str());
    else if (part.count) add("%s %.1f MB%s, %zu %s", name.c_str(), part.bytes / kMB, where[static_cast<int>(part.pool)], part.count, part.unit.empty() ? "" : part.unit.c_str());
    else add("%s %.1f MB%s", name.c_str(), part.bytes / kMB, where[static_cast<int>(part.pool)]);
  }
  if (inUse > 0) add("not named above, in the allocators %.1f MB (of %.1f in use)", std::max(0.0, inUse + cInUse - named[static_cast<int>(Pool::Malloc)]) / kMB, (inUse + cInUse) / kMB);
  if (sampled) {
    double total = 0;
    for (const auto& [name, bytes] : sampledParts) total += bytes;
    add("held, by who made it (sampled, about): %.1f MB of the allocators' %.1f in use", total / kMB, (inUse + cInUse) / kMB);
    if (double fromC = 0, fromNew = 0; SamplerSplit && SamplerSplit(fromC, fromNew)) {
      add("  of them: %.1f MB of the engine's allocator's %.1f in use, %.1f MB of the C allocator's %.1f", fromNew / kMB, inUse / kMB, fromC / kMB, cInUse / kMB);
    }
    for (const auto& [name, bytes] : sampledParts) if (bytes >= 0.05 * kMB) add("  by %s %.1f MB", name.c_str(), bytes / kMB);
    for (const auto& [name, bytes] : sampledFunctions) if (bytes >= 0.2 * kMB) add("    in %s %.1f MB", name.c_str(), bytes / kMB);
    for (const auto& [line, bytes] : sampledSolar) add("  of Solar's, %s MB (of %.1f)", line.c_str(), bytes / kMB);
    for (const auto& [who, bytes] : sampledLarge) if (bytes >= 0.5 * kMB) add("  C allocator's blocks of 128 KB and more, by %s %.1f MB", who.c_str(), bytes / kMB);
  }
  if (r.known) {
    // (Of what is the process's own: what the allocator took, the collector's heap and the maps that were named; the rest is the stacks, the libraries' own memory, the
    // graphics drivers' and what else maps memory for itself.)
    // (The allocator's part is what it has in use and free in its pages, which are touched; what it took and has not in pages may not be resident.)
    const double allocator = (inUse > 0 ? inUse + std::max(0.0, pagesFree) : committed) + cInUse;
    const double accounted = allocator + named[static_cast<int>(Pool::CollectorHeap)] + named[static_cast<int>(Pool::OwnMaps)];
    add("not named, of its own memory %.1f MB (own %.1f less the allocators' %.1f, the collector's %.1f and the named maps' %.1f)", std::max(0.0, r.anonymous - accounted) / kMB, r.anonymous / kMB, allocator / kMB,
        named[static_cast<int>(Pool::CollectorHeap)] / kMB, named[static_cast<int>(Pool::OwnMaps)] / kMB);
  }
  // SOLAR_MEMORY_SHORT=1: the lines that say where the memory is, and the largest few of who holds it (a report of some twenty lines a process, not a hundred).
  static const bool shortReport = std::getenv("SOLAR_MEMORY_SHORT") != nullptr;
  if (shortReport) {
    std::string kept;
    int parts = 0, functions = 0, blocks = 0, solars = 0;
    for (size_t at = 0; at < out.size();) {
      const size_t end = out.find('\n', at);
      const std::string_view line(out.data() + at, (end == std::string::npos ? out.size() : end) - at);
      at = end == std::string::npos ? out.size() : end + 1;
      const std::string_view rest = line.substr(std::min(line.size(), std::strlen("[solar-memory] ") + role.size() + 1));
      const bool keep = rest.starts_with("----") || rest.starts_with("resident") || rest.starts_with("allocator") || rest.starts_with("C allocator") || rest.starts_with("script: collector's heap in use") ||
                        rest.starts_with("style: sheets") || rest.starts_with("video: decoded") || rest.starts_with("held, by") || rest.starts_with("  of them") || rest.starts_with("not named, of its own") ||
                        (rest.starts_with("  by ") && parts++ < 5) || (rest.starts_with("    in ") && functions++ < 8) || (rest.starts_with("  C allocator's blocks") && blocks++ < 5) || (rest.starts_with("  of Solar's") && solars++ < 6);
      if (keep) (kept += line) += '\n';
    }
    out.swap(kept);
  }
  std::fputs(out.c_str(), stderr);
  std::fflush(stderr);
}

struct DocumentCount {
  size_t elements = 0, texts = 0, comments = 0, others = 0, shadowRoots = 0, attributes = 0, frames = 0, documents = 0;
  double nodeBytes = 0, textBytes = 0, attributeBytes = 0;
  std::unordered_set<const void*> styles;
  size_t atoms = 0;
  size_t sheets = 0, rules = 0;
  size_t trees = 0, boxes = 0, lineItems = 0;
  double boxBytes = 0, boxTextBytes = 0, lineBytes = 0;
};

size_t CountRules(const std::vector<css::CssRule*>& rules) {
  size_t n = rules.size();
  for (const css::CssRule* rule : rules) if (rule && !rule->rules.empty()) n += CountRules(rule->rules);
  return n;
}

void CountLayout(const layout::Tree& tree, DocumentCount& c) {
  if (!tree.root) return;
  ++c.trees;
  std::vector<const layout::Box*> stack = {tree.root.get()};
  while (!stack.empty()) {
    const layout::Box* box = stack.back();
    stack.pop_back();
    ++c.boxes;
    c.boxBytes += sizeof(layout::Box);
    c.boxTextBytes += static_cast<double>(box->text.size()) + static_cast<double>(box->processed.size());
    for (const layout::Line& line : box->lines) {
      c.lineItems += line.items.size();
      c.lineBytes += sizeof(layout::Line) + static_cast<double>(line.items.size()) * sizeof(layout::LineItem);
    }
    for (const auto& child : box->children) stack.push_back(child.get());
  }
}

void CountDocument(dom::Document* document, DocumentCount& c, int depth) {
  if (!document || depth > 6) return;
  ++c.documents;
  c.sheets += 0;
  for (css::CssStyleSheet* sheet : css::SheetsOfTreeRoot(document)) {
    if (!sheet) continue;
    ++c.sheets;
    c.rules += CountRules(sheet->rules);
  }
  if (document->layoutTree) CountLayout(*document->layoutTree, c);
  std::vector<dom::Node*> stack = {document};
  std::vector<dom::Document*> inner;
  while (!stack.empty()) {
    dom::Node* node = stack.back();
    stack.pop_back();
    switch (node->nodeType) {
      case dom::NodeType::Element: {
        auto* element = static_cast<dom::Element*>(node);
        ++c.elements;
        c.nodeBytes += sizeof(dom::Element);
        if (element->extras) c.nodeBytes += sizeof(dom::Element::Extras);
        if (element->rare) c.nodeBytes += sizeof(dom::Element::Rare);
        for (const dom::Attr* attr : element->attributes) {
          ++c.attributes;
          c.attributeBytes += sizeof(dom::Attr) + static_cast<double>(attr->value.capacity());
        }
        if (element->layoutStyle) c.styles.insert(element->layoutStyle.get());
        if (element->styleAtoms) ++c.atoms;
        if (element->extras && element->extras->contentDocument && element->extras->contentDocument != document) {
          ++c.frames;
          inner.push_back(element->extras->contentDocument);
        }
        break;
      }
      case dom::NodeType::Text:
      case dom::NodeType::CdataSection:
        ++c.texts;
        c.nodeBytes += sizeof(dom::CharacterData);
        c.textBytes += static_cast<double>(static_cast<dom::CharacterData*>(node)->data.capacity());
        break;
      case dom::NodeType::Comment:
      case dom::NodeType::ProcessingInstruction:
        ++c.comments;
        c.nodeBytes += sizeof(dom::CharacterData);
        c.textBytes += static_cast<double>(static_cast<dom::CharacterData*>(node)->data.capacity());
        break;
      default:
        ++c.others;
        c.nodeBytes += sizeof(dom::Node);
        break;
    }
    if (node->lists && node->lists->shadowRoot) {
      ++c.shadowRoots;
      stack.push_back(node->lists->shadowRoot);
    }
    for (dom::Node* child = node->firstChild; child; child = child->nextSibling) stack.push_back(child);
  }
  for (dom::Document* frame : inner) CountDocument(frame, c, depth + 1);
}

}  // namespace

bool On() {
  static const bool on = std::getenv("SOLAR_MEMORY") != nullptr;
  return on;
}

void Start(const char* role) {
  if (!On()) return;
  static std::once_flag once;
  std::call_once(once, [role] {
    {
      std::lock_guard lock(PartsLock());
      Role() = role;
    }
    Began() = std::chrono::steady_clock::now();
    std::thread([] {
      // SOLAR_MEMORY_SHORT=1: one report, at the second SOLAR_MEMORY says, and a line that says it was written.
      static const bool once = std::getenv("SOLAR_MEMORY_SHORT") != nullptr;
      for (int k = 1;; ++k) {
        std::this_thread::sleep_until(Began() + std::chrono::seconds(PeriodSeconds()) * k);
        Write();
        if (once) {
          std::string role;
          {
            std::lock_guard lock(PartsLock());
            role = Role();
          }
          std::fprintf(stderr, "[solar-memory] %s done: this process's report is written; Solar can be closed once every process has said so\n", role.c_str());
          std::fflush(stderr);
          return;
        }
      }
    }).detach();
  });
}

void SetRole(const char* role) {
  if (!On()) return;
  std::lock_guard lock(PartsLock());
  Role() = role;
}

bool Due(std::chrono::steady_clock::time_point& last) {
  if (!On()) return false;
  // (In the half second before a report, once for it: what the report writes was counted for it. Filled at the period after the thread's last time, as it was,
  // what a report of a long period wrote had been counted near the start.)
  const auto now = std::chrono::steady_clock::now();
  const auto period = std::chrono::duration_cast<std::chrono::steady_clock::duration>(std::chrono::seconds(PeriodSeconds()));
  const auto next = Began() + period * ((now - Began()) / period + 1);
  const auto window = std::chrono::milliseconds(500);
  if (next - now > window || last >= next - window) return false;
  last = now;
  return true;
}

void Set(const std::string& part, double bytes, Pool pool, size_t count, const std::string& unit) {
  if (!On()) return;
  std::lock_guard lock(PartsLock());
  Parts()[part] = Part{bytes, pool, count, unit};
}

void FillDocument(dom::Document* document) {
  if (!On() || !document) return;
  DocumentCount c;
  CountDocument(document, c, 0);
  Set("dom: nodes", c.nodeBytes, Pool::Malloc, c.elements + c.texts + c.comments + c.others, "nodes (" + std::to_string(c.elements) + " elements, " + std::to_string(c.texts) + " texts, " + std::to_string(c.shadowRoots) + " shadow roots, " + std::to_string(c.documents) + " documents)");
  Set("dom: text", c.textBytes, Pool::Malloc);
  Set("dom: attributes", c.attributeBytes, Pool::Malloc, c.attributes, "attributes");
  Set("style: boxes' styles", static_cast<double>(c.styles.size()) * sizeof(layout::BoxStyle), Pool::Malloc, c.styles.size(), "styles");
  Set("style: sheets", 0, Pool::Count, c.sheets, "sheets, " + std::to_string(c.rules) + " rules (their bytes are in what is not named)");
  Set("layout: boxes", c.boxBytes, Pool::Malloc, c.boxes, "boxes in " + std::to_string(c.trees) + " trees");
  Set("layout: boxes' text", c.boxTextBytes, Pool::Malloc);
  Set("layout: lines", c.lineBytes, Pool::Malloc, c.lineItems, "line items");
}

namespace {
struct AreaSum {
  double used = 0, free = 0;
};
bool SumArea(const mi_heap_t*, const mi_heap_area_t* area, void* block, size_t, void* arg) {
  if (block || !area) return true;
  auto* sum = static_cast<AreaSum*>(arg);
  const double used = static_cast<double>(area->used) * static_cast<double>(area->block_size);
  sum->used += used;
  sum->free += std::max(0.0, static_cast<double>(area->committed) - static_cast<double>(area->used) * static_cast<double>(area->full_block_size));
  return true;
}
}  // namespace

void FillAllocator() {
  if (!On()) return;
  AreaSum sum;
  mi_heap_visit_blocks(mi_heap_main(), false, SumArea, &sum);
  g_inUse.store(sum.used);
  g_pagesFree.store(sum.free);
  g_inUseAtMs.store(SinceBeganMs());
}

void FillCollector() {
  if (!On()) return;
  const Quanta::Heap* heap = Quanta::Heap::active_or_null();
  if (!heap) return;
  const Quanta::Heap::Stats stats = heap->stats();
  Set("script: collector's heap in use", static_cast<double>(stats.block_count) * Quanta::HeapBlock::kBlockSize, Pool::CollectorHeap, stats.live_cells, "live cells, " + std::to_string(stats.live_bytes >> 20) + " MB of them live");
  Set("script: collector's large cells", static_cast<double>(stats.large_bytes), Pool::Count, stats.large_count, "large cells, " + std::to_string(stats.large_bytes >> 20) + " MB");
  Set("script: collector's heap mapped", static_cast<double>(stats.chunk_count) * Quanta::BlockAllocator::kChunkSize, Pool::Count, stats.chunk_count, "chunks of 4 MB mapped, " + std::to_string((stats.chunk_count * Quanta::BlockAllocator::kChunkSize) >> 20) + " MB");
}

}  // namespace solar::gui::memory
