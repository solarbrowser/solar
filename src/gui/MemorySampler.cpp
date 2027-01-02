/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

// Who holds the memory of the allocator (built with MEMORY_SAMPLER=1, and at work with SOLAR_MEMORY set): the program is linked with its allocation functions wrapped
// (-Wl,--wrap), so that every allocation of the program's own code, the engine's and Solar's, passes here on its way to the allocator. One in about every 32 KB
// allocated is taken as a sample, with the stack it was made from; a sample that is freed is taken off. What is left is what is held now, by who made it: the
// engine (Quanta), each part of Solar, Skia, the libraries. The functions are found from the program's own symbol table, when the report is written; nothing else
// is kept of them. The engine's code is not changed: its calls to the allocator are wrapped at the link, as Solar's are.

#include "solar/gui/MemoryReport.h"

#include <mimalloc.h>

#include <cxxabi.h>
#include <elf.h>
#include <unwind.h>
#include <ctime>
#include <fcntl.h>
#include <link.h>
#include <malloc.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <map>
#include <new>
#include <string>
#include <vector>

namespace {

constexpr int64_t kInterval = 32 * 1024;
constexpr int kFrames = 16;
constexpr size_t kSlots = size_t{1} << 17;   // samples that can be live at once (4 GB held, at one in 32 KB)
constexpr size_t kStacks = size_t{1} << 16;  // different stacks kept (a page of a big site makes tens of thousands)
constexpr size_t kBloomBits = size_t{1} << 22;

struct CodeRange {
  uintptr_t start, end;
};
struct Slot {
  void* ptr;
  uint64_t weight;
  uint32_t stack;
  bool fromC;  // malloc's (the C library's allocator), not operator new's (the engine's)
};
struct Stack {
  uint64_t hash;
  uint32_t depth;
  void* frames[kFrames];
};

Slot g_slots[kSlots];
Stack g_stacks[kStacks];
uint64_t g_bloomA[kBloomBits / 64], g_bloomB[kBloomBits / 64];
std::atomic<uint64_t*> g_bloom{g_bloomA};
std::atomic<size_t> g_live{0};
size_t g_stackCount = 1;  // (0 is the stack of the samples that found no room)
std::atomic_flag g_lock = ATOMIC_FLAG_INIT;
const bool g_on = std::getenv("SOLAR_MEMORY") != nullptr;
thread_local bool t_inside = false;
thread_local int64_t t_until = kInterval;
thread_local uint64_t t_random = 0x9E3779B97F4A7C15ull;

struct Guard {
  Guard() { while (g_lock.test_and_set(std::memory_order_acquire)) {} }
  ~Guard() { g_lock.clear(std::memory_order_release); }
};

inline uint64_t Mix(uint64_t x) {
  x ^= x >> 33;
  x *= 0xff51afd7ed558ccdull;
  x ^= x >> 33;
  x *= 0xc4ceb9fe1a85ec53ull;
  x ^= x >> 33;
  return x;
}
inline size_t BloomBit(const void* p) { return static_cast<size_t>(Mix(reinterpret_cast<uintptr_t>(p)) & (kBloomBits - 1)); }

// The next sample comes after about the interval, not exactly it (so that a loop of allocations of one size is not always taken at the same place in it).
inline int64_t NextInterval() {
  t_random = t_random * 6364136223846793005ull + 1442695040888963407ull;
  return kInterval / 2 + static_cast<int64_t>((t_random >> 33) % static_cast<uint64_t>(kInterval));
}

// (`share`: how full, in tenths, the table may be made by this one: whole stacks leave room for the shorter ones that stand for them when it is full.)
uint32_t StackId(void** frames, int depth, size_t share = 7) {
  uint64_t h = 1469598103934665603ull;
  for (int i = 0; i < depth; ++i) h = Mix(h ^ reinterpret_cast<uintptr_t>(frames[i]));
  size_t at = h & (kStacks - 1);
  for (size_t probe = 0; probe < 64; ++probe, at = (at + 1) & (kStacks - 1)) {
    Stack& s = g_stacks[at];
    if (s.depth == 0) {
      if (g_stackCount * 10 > kStacks * share) return 0;
      ++g_stackCount;
      s.hash = h;
      s.depth = static_cast<uint32_t>(depth);
      std::memcpy(s.frames, frames, sizeof(void*) * static_cast<size_t>(depth));
      return static_cast<uint32_t>(at);
    }
    if (s.hash == h && s.depth == static_cast<uint32_t>(depth) && std::memcmp(s.frames, frames, sizeof(void*) * static_cast<size_t>(depth)) == 0) return static_cast<uint32_t>(at);
  }
  return 0;
}

void Insert(void* p, uint64_t weight, uint32_t stack, bool fromC) {
  size_t at = Mix(reinterpret_cast<uintptr_t>(p)) & (kSlots - 1);
  for (size_t probe = 0; probe < kSlots; ++probe, at = (at + 1) & (kSlots - 1)) {
    if (!g_slots[at].ptr || g_slots[at].ptr == p) {
      if (!g_slots[at].ptr) g_live.fetch_add(1, std::memory_order_relaxed);
      g_slots[at] = Slot{p, weight, stack, fromC};
      const size_t bit = BloomBit(p);
      g_bloom.load(std::memory_order_relaxed)[bit / 64] |= uint64_t{1} << (bit % 64);
      return;
    }
  }
}

// Taken off with the slots after it moved back (no tombstones: linear probing stays short).
void Remove(void* p) {
  size_t at = Mix(reinterpret_cast<uintptr_t>(p)) & (kSlots - 1);
  for (size_t probe = 0; probe < kSlots; ++probe, at = (at + 1) & (kSlots - 1)) {
    if (!g_slots[at].ptr) return;
    if (g_slots[at].ptr == p) break;
  }
  if (g_slots[at].ptr != p) return;
  g_live.fetch_sub(1, std::memory_order_relaxed);
  size_t hole = at;
  for (size_t next = (hole + 1) & (kSlots - 1);; next = (next + 1) & (kSlots - 1)) {
    if (!g_slots[next].ptr) break;
    const size_t home = Mix(reinterpret_cast<uintptr_t>(g_slots[next].ptr)) & (kSlots - 1);
    // (The entry at next may move to the hole if its home is not in the stretch after the hole up to next.)
    const bool between = hole <= next ? (home > hole && home <= next) : (home > hole || home <= next);
    if (between) continue;
    g_slots[hole] = g_slots[next];
    hole = next;
  }
  g_slots[hole] = Slot{nullptr, 0, 0, false};
}

// The program's own functions, from its symbol table: where each starts, its size and its (mangled) name.
struct Symbols {
  struct Entry {
    uintptr_t start, size;
    uint32_t name;
  };
  std::vector<Entry> entries;
  std::string names;
  uintptr_t base = 0;
  bool loaded = false;

  void Load() {
    loaded = true;
    dl_iterate_phdr([](dl_phdr_info* info, size_t, void* arg) {
      static_cast<Symbols*>(arg)->base = info->dlpi_addr;
      return 1;  // (the first is the program)
    }, this);
    const int fd = ::open("/proc/self/exe", O_RDONLY);
    if (fd < 0) return;
    struct stat st{};
    if (::fstat(fd, &st) != 0) { ::close(fd); return; }
    void* map = ::mmap(nullptr, static_cast<size_t>(st.st_size), PROT_READ, MAP_PRIVATE, fd, 0);
    ::close(fd);
    if (map == MAP_FAILED) return;
    const auto* bytes = static_cast<const uint8_t*>(map);
    const auto* header = reinterpret_cast<const Elf64_Ehdr*>(bytes);
    if (std::memcmp(header->e_ident, ELFMAG, SELFMAG) == 0 && header->e_ident[EI_CLASS] == ELFCLASS64) {
      const auto* sections = reinterpret_cast<const Elf64_Shdr*>(bytes + header->e_shoff);
      for (int pass = 0; pass < 2 && entries.empty(); ++pass) {
        for (int i = 0; i < header->e_shnum; ++i) {
          if (sections[i].sh_type != (pass == 0 ? SHT_SYMTAB : SHT_DYNSYM)) continue;
          const Elf64_Shdr& strings = sections[sections[i].sh_link];
          const auto* symbols = reinterpret_cast<const Elf64_Sym*>(bytes + sections[i].sh_offset);
          const size_t count = sections[i].sh_size / sizeof(Elf64_Sym);
          for (size_t k = 0; k < count; ++k) {
            if (ELF64_ST_TYPE(symbols[k].st_info) != STT_FUNC || !symbols[k].st_value) continue;
            entries.push_back(Entry{static_cast<uintptr_t>(symbols[k].st_value), static_cast<uintptr_t>(std::max<Elf64_Xword>(symbols[k].st_size, 1)), static_cast<uint32_t>(names.size())});
            names += reinterpret_cast<const char*>(bytes + strings.sh_offset + symbols[k].st_name);
            names += '\0';
          }
        }
      }
    }
    ::munmap(map, static_cast<size_t>(st.st_size));
    std::sort(entries.begin(), entries.end(), [](const Entry& a, const Entry& b) { return a.start < b.start; });
  }
  // The mangled name of the function an address is in, or null (not the program's: a library's, or code the engine made).
  const char* NameOf(const void* address) const {
    const uintptr_t at = reinterpret_cast<uintptr_t>(address) - base;
    auto it = std::upper_bound(entries.begin(), entries.end(), at, [](uintptr_t a, const Entry& e) { return a < e.start; });
    if (it == entries.begin()) return nullptr;
    --it;
    if (at >= it->start + it->size) return nullptr;
    return names.c_str() + it->name;
  }
};

Symbols g_symbols;
// Where a stack is not followed further: the first functions of the engine's fibers, whose stacks end with an address that is not one.
CodeRange g_stops[8];
size_t g_stopCount = 0;

// (Under the lock, once.)
void LoadSymbols() {
  if (g_symbols.loaded) return;
  g_symbols.Load();
  for (const Symbols::Entry& entry : g_symbols.entries) {
    const char* name = g_symbols.names.c_str() + entry.name;
    // (By a part of the name: _mco_main is built as C++, so its symbol is _ZL9_mco_mainP8mco_coro, and a generator's body runs under it with no fiber_entry between.)
    if (g_stopCount < std::size(g_stops) && (std::strstr(name, "_mco_main") || std::strstr(name, "fiber_entry") || std::strcmp(name, "start_thread") == 0)) {
      g_stops[g_stopCount++] = CodeRange{g_symbols.base + entry.start, g_symbols.base + entry.start + entry.size};
    }
  }
}

// The stretches of memory that hold code (the program's, the libraries', the engine's machine code), from /proc/self/maps: a stack is followed only while its
// addresses are in one, since the engine's fibers end theirs with an address that is none, and to follow it is to crash.
CodeRange g_code[8192];
size_t g_codeCount = 0;
int64_t g_codeReadAt = -1'000'000;
char g_mapsText[1 << 20];

int64_t NowMs() {
  timespec ts{};
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return static_cast<int64_t>(ts.tv_sec) * 1000 + ts.tv_nsec / 1'000'000;
}

// (Under the lock: it is the one that reads the maps.)
void ReadCode() {
  g_codeReadAt = NowMs();
  const int fd = ::open("/proc/self/maps", O_RDONLY);
  if (fd < 0) return;
  size_t length = 0;
  for (ssize_t got; length + 1 < sizeof g_mapsText && (got = ::read(fd, g_mapsText + length, sizeof g_mapsText - 1 - length)) > 0;) length += static_cast<size_t>(got);
  ::close(fd);
  g_mapsText[length] = 0;
  size_t count = 0;
  for (char* line = g_mapsText; *line && count < std::size(g_code);) {
    char* end = nullptr;
    const uintptr_t start = std::strtoull(line, &end, 16);
    const uintptr_t stop = end && *end == '-' ? std::strtoull(end + 1, &end, 16) : 0;
    if (end && *end == ' ' && end[1] && end[2] && end[3] == 'x') g_code[count++] = CodeRange{start, stop};
    char* next = std::strchr(line, '\n');
    if (!next) break;
    line = next + 1;
  }
  g_codeCount = count;
}

bool InCode(uintptr_t address) {
  for (size_t i = 0; i < g_codeCount; ++i) if (address >= g_code[i].start && address < g_code[i].end) return true;
  return false;
}

struct Walk {
  void** frames;
  int count, limit;
};
_Unwind_Reason_Code Step(_Unwind_Context* context, void* arg) {
  auto* walk = static_cast<Walk*>(arg);
  const uintptr_t ip = _Unwind_GetIP(context);
  if (!ip || walk->count >= walk->limit) return _URC_END_OF_STACK;
  if (!InCode(ip)) {
    // (Code mapped since the maps were read, a library loaded: read them again, not more than once a second.)
    if (NowMs() - g_codeReadAt < 1000) return _URC_END_OF_STACK;
    ReadCode();
    if (!InCode(ip)) return _URC_END_OF_STACK;
  }
  walk->frames[walk->count++] = reinterpret_cast<void*>(ip);
  for (size_t i = 0; i < g_stopCount; ++i) if (ip >= g_stops[i].start && ip < g_stops[i].end) return _URC_END_OF_STACK;
  return _URC_NO_REASON;
}

inline void Note(void* p, size_t size, bool fromC = false) {
  if (!g_on || !p || t_inside) return;
  t_until -= static_cast<int64_t>(size);
  if (t_until > 0) return;
  t_inside = true;
  const uint64_t weight = size >= static_cast<size_t>(kInterval) ? size : static_cast<uint64_t>(kInterval);
  t_until = NextInterval();
  void* frames[kFrames + 2];
  {
    Guard guard;
    if (g_codeCount == 0) ReadCode();
    LoadSymbols();
    Walk walk{frames, 0, kFrames + 2};
    _Unwind_Backtrace(Step, &walk);
    // (The first two are this and the wrapper.)
    const int skip = std::min(walk.count, 2);
    // (With no room for the whole stack, its first frames: they are where the report looks for who made it, and what they are is most often kept already.)
    const int depth = walk.count - skip;
    uint32_t stack = StackId(frames + skip, depth);
    if (stack == 0 && depth > 6) stack = StackId(frames + skip, 6, 8);
    if (stack == 0 && depth > 3) stack = StackId(frames + skip, 3, 9);
    Insert(p, weight, stack, fromC);
  }
  t_inside = false;
}

inline void Forget(void* p) {
  // (Not for what the sampler itself frees: nothing of its own is a sample, and it may hold the lock.)
  if (!g_on || !p || t_inside || g_live.load(std::memory_order_relaxed) == 0) return;
  const size_t bit = BloomBit(p);
  if (!(g_bloom.load(std::memory_order_relaxed)[bit / 64] & (uint64_t{1} << (bit % 64)))) return;
  Guard guard;
  Remove(p);
}

// The library an address is in (its file's name), for what is not the program's.
std::string LibraryOf(const void* address) {
  struct Find {
    uintptr_t at;
    std::string name;
  } find{reinterpret_cast<uintptr_t>(address), {}};
  dl_iterate_phdr([](dl_phdr_info* info, size_t, void* arg) {
    auto* f = static_cast<Find*>(arg);
    for (int i = 0; i < info->dlpi_phnum; ++i) {
      const ElfW(Phdr)& ph = info->dlpi_phdr[i];
      if (ph.p_type != PT_LOAD) continue;
      const uintptr_t start = info->dlpi_addr + ph.p_vaddr;
      if (f->at >= start && f->at < start + ph.p_memsz) {
        const char* path = info->dlpi_name && *info->dlpi_name ? info->dlpi_name : "the program";
        const char* slash = std::strrchr(path, '/');
        f->name = slash ? slash + 1 : path;
        return 1;
      }
    }
    return 0;
  }, &find);
  return find.name;
}

// What a mangled name says of where the function is: the engine, a part of Solar (its namespace below solar::), Skia, the standard library, or the allocator.
std::string PartOf(const char* mangled) {
  std::string_view m(mangled);
  if (m.starts_with("__wrap_") || m.starts_with("__real_") || m.starts_with("mi_") || m.starts_with("_mi_") || m == "malloc" || m == "calloc" || m == "realloc") return "alloc";
  // (_ZN [K] <length><name>, or _ZZN for what is local to a function: the first name is the namespace.)
  size_t i = 0;
  if (m.starts_with("_ZZN")) i = 4;
  else if (m.starts_with("_ZN")) i = 3;
  else if (m.starts_with("_Z")) i = 2;
  else return "other";
  while (i < m.size() && (m[i] == 'K' || m[i] == 'V' || m[i] == 'r')) ++i;
  if (m.substr(i).starts_with("St") || m.substr(i).starts_with("Sa") || m.substr(i).starts_with("Ss") || m.substr(i).starts_with("9__gnu_cxx")) return "std";
  if (m.substr(i).starts_with("nw") || m.substr(i).starts_with("na") || m.substr(i).starts_with("dl") || m.substr(i).starts_with("da")) return "alloc";
  size_t length = 0;
  while (i < m.size() && m[i] >= '0' && m[i] <= '9') length = length * 10 + static_cast<size_t>(m[i++] - '0');
  if (!length || i + length > m.size()) return "other";
  const std::string_view first = m.substr(i, length);
  if (first == "Quanta") return "Quanta";
  if (first.starts_with("Sk") || first.starts_with("Gr") || first == "skgpu" || first == "skia" || first == "sktext" || first == "skif") return "Skia";
  if (first == "solar") {
    i += length;
    size_t second = 0;
    while (i < m.size() && m[i] >= '0' && m[i] <= '9') second = second * 10 + static_cast<size_t>(m[i++] - '0');
    if (second && i + second <= m.size()) return "solar::" + std::string(m.substr(i, second));
    return "solar";
  }
  if (first.starts_with("hb_") || first == "OT" || first == "AAT" || first == "CFF") return "HarfBuzz";
  return "other";
}

std::string Demangled(const char* mangled) {
  int status = 0;
  char* out = abi::__cxa_demangle(mangled, nullptr, nullptr, &status);
  std::string result = status == 0 && out ? out : mangled;
  std::free(out);
  for (size_t at; (at = result.find("(anonymous namespace)::")) != std::string::npos;) result.erase(at, 23);
  // (The parameters and the template arguments are left off: the function's name is enough to tell where.)
  std::string shorter;
  int angle = 0;
  for (size_t i = 0; i < result.size(); ++i) {
    const char c = result[i];
    if (c == '(' && angle == 0) break;
    if (c == '<') { if (angle++ == 0) shorter += "<>"; continue; }
    if (c == '>') { --angle; continue; }
    if (angle == 0) shorter += c;
  }
  return shorter.size() > 110 ? shorter.substr(0, 110) : shorter;
}

}  // namespace

namespace solar::gui::memory {

// (What of the samples held came from the C library's allocator and what from operator new, so that the report can say how much of each allocator's memory in use was seen.)
bool SamplerSplit(double& fromC, double& fromNew) {
  if (!g_on) return false;
  fromC = fromNew = 0;
  Guard guard;
  for (const Slot& slot : g_slots) if (slot.ptr) (slot.fromC ? fromC : fromNew) += static_cast<double>(slot.weight);
  return true;
}

// (What MemoryReport.cpp writes, when the program was built with the sampler: the held bytes by part and by function.)
bool SamplerReport(std::vector<std::pair<std::string, double>>& parts, std::vector<std::pair<std::string, double>>& functions, std::vector<std::pair<std::string, double>>& large, std::vector<std::pair<std::string, double>>& solarParts) {
  if (!g_on) return false;
  t_inside = true;
  {
    Guard guard;
    LoadSymbols();
  }
  const Symbols& symbols = g_symbols;
  std::vector<std::pair<uint32_t, uint64_t>> held;
  // (The C allocator's blocks of 128 KB and more, which it most often maps one by one: each is sampled, with its size.)
  std::vector<std::pair<uint32_t, uint64_t>> big;
  {
    Guard guard;
    held.reserve(g_live.load());
    for (const Slot& slot : g_slots) if (slot.ptr) {
      held.emplace_back(slot.stack, slot.weight);
      if (slot.fromC && slot.weight >= (uint64_t{128} << 10)) big.emplace_back(slot.stack, slot.weight);
    }
    // (The filter of which pointers are samples is made again from those that are, so that it does not fill with ones freed long ago.)
    uint64_t* next = g_bloom.load() == g_bloomA ? g_bloomB : g_bloomA;
    std::memset(next, 0, sizeof g_bloomA);
    for (const Slot& slot : g_slots) if (slot.ptr) { const size_t bit = BloomBit(slot.ptr); next[bit / 64] |= uint64_t{1} << (bit % 64); }
    g_bloom.store(next);
  }
  std::map<uint32_t, uint64_t> byStack;
  for (const auto& [stack, weight] : held) byStack[stack] += weight;
  std::map<std::string, double> byPart, byFunction;
  std::map<std::string, std::map<std::string, double>> inPart;  // Solar's parts, by function
  std::map<uint32_t, std::string> whoOf;  // the function, or the part where none was found
  for (const auto& [id, weight] : byStack) {
    std::string part = "not found (no room for its stack)";
    std::string function;
    if (id != 0) {
      const Stack copy = g_stacks[id];
      part = "not found (made by code with no name, or no stack)";
      for (uint32_t f = 0; f < copy.depth; ++f) {
        const char* name = symbols.NameOf(copy.frames[f]);
        if (!name) {
          const std::string library = LibraryOf(copy.frames[f]);
          if (library.empty()) continue;  // (code the engine made: its caller says more)
          if (library.find("libstdc++") != std::string::npos || library.find("libc.so") != std::string::npos || library.find("libgcc") != std::string::npos) continue;
          part = "library " + library;
          break;
        }
        const std::string where = PartOf(name);
        if (where == "alloc" || where == "std" || where == "other") {
          if (where == "other" && f + 1 == copy.depth) part = "other";
          continue;
        }
        part = where;
        function = Demangled(name);
        break;
      }
    }
    byPart[part] += static_cast<double>(weight);
    if (!function.empty()) byFunction[function] += static_cast<double>(weight);
    if (!function.empty() && part.starts_with("solar::")) inPart[part][function] += static_cast<double>(weight);
    whoOf[id] = function.empty() ? part : part + ": " + function;
  }
  std::map<std::string, std::pair<double, size_t>> bigBy;
  for (const auto& [id, weight] : big) {
    auto& entry = bigBy[whoOf[id]];
    entry.first += static_cast<double>(weight);
    ++entry.second;
  }
  large.clear();
  for (const auto& [who, entry] : bigBy) large.emplace_back(who + " (" + std::to_string(entry.second) + (entry.second == 1 ? " block)" : " blocks)"), entry.first);
  std::sort(large.begin(), large.end(), [](const auto& a, const auto& b) { return a.second > b.second; });
  // (What the sampler itself holds, its tables, is its own memory: not the allocators'.)
  solar::gui::memory::Set("the memory report's own tables", static_cast<double>(sizeof g_slots + sizeof g_stacks + sizeof g_bloomA + sizeof g_bloomB), solar::gui::memory::Pool::OwnMaps);
  parts.assign(byPart.begin(), byPart.end());
  std::sort(parts.begin(), parts.end(), [](const auto& a, const auto& b) { return a.second > b.second; });
  functions.assign(byFunction.begin(), byFunction.end());
  std::sort(functions.begin(), functions.end(), [](const auto& a, const auto& b) { return a.second > b.second; });
  if (functions.size() > 25) functions.resize(25);
  // (Each of Solar's parts of 2 MB and more, with the four functions that hold the most of it: the short report keeps these, where the largest functions overall are the engine's.)
  solarParts.clear();
  for (const auto& [part, byIt] : inPart) {
    const double total = byPart[part];
    if (total < 2.0 * 1024 * 1024) continue;
    std::vector<std::pair<std::string, double>> top(byIt.begin(), byIt.end());
    std::sort(top.begin(), top.end(), [](const auto& a, const auto& b) { return a.second > b.second; });
    std::string line = part + ":";
    for (size_t i = 0; i < top.size() && i < 4; ++i) {
      std::string name = top[i].first;
      if (name.starts_with(part + "::")) name = name.substr(part.size() + 2);
      char mb[32];
      std::snprintf(mb, sizeof mb, " %.1f", top[i].second / (1024.0 * 1024.0));
      line += (i ? ", " : " ") + name + mb;
    }
    solarParts.emplace_back(line, total);
  }
  std::sort(solarParts.begin(), solarParts.end(), [](const auto& a, const auto& b) { return a.second > b.second; });
  t_inside = false;
  return true;
}

}  // namespace solar::gui::memory

// (What the engine's quanta_mimalloc_override.o also does, which the sampler's build leaves out: transparent huge pages off for the allocator's own memory. Without it a
// program built with the sampler had tens to hundreds of megabytes more resident than one built without, of its allocator's pages held in huge pages.)
__attribute__((constructor(101))) static void SamplerAllocatorDefaults() { mi_option_set_default(mi_option_allow_thp, 0); }

// The allocation functions of C++, here in place of the engine's (quanta_mimalloc_override.o, which a program built with the sampler leaves out): they are the program's,
// so that what the C++ library's own code allocates (the growing of a string, done in libstdc++.so) passes here too. --wrap reaches only the calls of the objects linked,
// and that library's went to the allocator unseen: a page's strings were in no part of the report.
void operator delete(void* p) noexcept { Forget(p); mi_free(p); }
void operator delete[](void* p) noexcept { Forget(p); mi_free(p); }
void operator delete(void* p, const std::nothrow_t&) noexcept { Forget(p); mi_free(p); }
void operator delete[](void* p, const std::nothrow_t&) noexcept { Forget(p); mi_free(p); }
void* operator new(std::size_t n) noexcept(false) { void* p = mi_new(n); Note(p, n); return p; }
void* operator new[](std::size_t n) noexcept(false) { void* p = mi_new(n); Note(p, n); return p; }
void* operator new(std::size_t n, const std::nothrow_t&) noexcept { void* p = mi_new_nothrow(n); Note(p, n); return p; }
void* operator new[](std::size_t n, const std::nothrow_t&) noexcept { void* p = mi_new_nothrow(n); Note(p, n); return p; }
void operator delete(void* p, std::size_t n) noexcept { Forget(p); mi_free_size(p, n); }
void operator delete[](void* p, std::size_t n) noexcept { Forget(p); mi_free_size(p, n); }
void operator delete(void* p, std::align_val_t al) noexcept { Forget(p); mi_free_aligned(p, static_cast<size_t>(al)); }
void operator delete[](void* p, std::align_val_t al) noexcept { Forget(p); mi_free_aligned(p, static_cast<size_t>(al)); }
void operator delete(void* p, std::size_t n, std::align_val_t al) noexcept { Forget(p); mi_free_size_aligned(p, n, static_cast<size_t>(al)); }
void operator delete[](void* p, std::size_t n, std::align_val_t al) noexcept { Forget(p); mi_free_size_aligned(p, n, static_cast<size_t>(al)); }
void operator delete(void* p, std::align_val_t al, const std::nothrow_t&) noexcept { Forget(p); mi_free_aligned(p, static_cast<size_t>(al)); }
void operator delete[](void* p, std::align_val_t al, const std::nothrow_t&) noexcept { Forget(p); mi_free_aligned(p, static_cast<size_t>(al)); }
void* operator new(std::size_t n, std::align_val_t al) noexcept(false) { void* p = mi_new_aligned(n, static_cast<size_t>(al)); Note(p, n); return p; }
void* operator new[](std::size_t n, std::align_val_t al) noexcept(false) { void* p = mi_new_aligned(n, static_cast<size_t>(al)); Note(p, n); return p; }
void* operator new(std::size_t n, std::align_val_t al, const std::nothrow_t&) noexcept { void* p = mi_new_aligned_nothrow(n, static_cast<size_t>(al)); Note(p, n); return p; }
void* operator new[](std::size_t n, std::align_val_t al, const std::nothrow_t&) noexcept { void* p = mi_new_aligned_nothrow(n, static_cast<size_t>(al)); Note(p, n); return p; }

// The C library's allocation functions, here in place of its own: the program's definitions are the ones that every shared library's calls reach as well (FFmpeg's,
// FreeType's, the graphics drivers'), and they pass the call on to the C library's allocator by its other names. --wrap reached only the calls of the objects linked, and
// the libraries' memory was in no part of the report.
extern "C" {
void* __libc_malloc(size_t);
void __libc_free(void*);
void* __libc_calloc(size_t, size_t);
void* __libc_realloc(void*, size_t);
void* __libc_memalign(size_t, size_t);

void* malloc(size_t n) { void* p = __libc_malloc(n); Note(p, n, true); return p; }
void* calloc(size_t k, size_t n) { void* p = __libc_calloc(k, n); Note(p, k * n, true); return p; }
void* realloc(void* old, size_t n) {
  Forget(old);
  void* p = __libc_realloc(old, n);
  // (A failed realloc leaves the old block as it was: it stays held, not sampled.)
  Note(p, n, true);
  return p;
}
void free(void* p) { Forget(p); __libc_free(p); }
void* memalign(size_t alignment, size_t n) { void* p = __libc_memalign(alignment, n); Note(p, n, true); return p; }
void* aligned_alloc(size_t alignment, size_t n) { void* p = __libc_memalign(alignment, n); Note(p, n, true); return p; }
int posix_memalign(void** out, size_t alignment, size_t n) {
  if (alignment < sizeof(void*) || (alignment & (alignment - 1)) != 0) return EINVAL;
  void* p = __libc_memalign(alignment, n);
  if (!p) return ENOMEM;
  Note(p, n, true);
  *out = p;
  return 0;
}
void* valloc(size_t n) { void* p = __libc_memalign(static_cast<size_t>(::sysconf(_SC_PAGESIZE)), n); Note(p, n, true); return p; }
void* pvalloc(size_t n) {
  const size_t page = static_cast<size_t>(::sysconf(_SC_PAGESIZE));
  void* p = __libc_memalign(page, (n + page - 1) / page * page);
  Note(p, n, true);
  return p;
}
}
