/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

#pragma once

#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "solar/font/Face.h"

// The fonts that can be used: those installed on the system, and those a document brings with @font-face, matched to what a
// style asks for as CSS Fonts 4 says (https://drafts.csswg.org/css-fonts-4/#font-matching-algorithm).
namespace solar::font {

enum class SlantStyle { Normal, Italic, Oblique };

struct Request {
  std::vector<std::string> families;  // family names and generic families, in order
  double weight = 400;
  double width = 100;  // a percentage
  SlantStyle style = SlantStyle::Normal;
  double obliqueAngle = 14;
};

// What a font says of the values it covers, which may be ranges (a variable font, an @font-face descriptor).
struct Coverage {
  double weightMin = 400, weightMax = 400;
  double widthMin = 100, widthMax = 100;
  SlantStyle style = SlantStyle::Normal;
  double obliqueMin = 14, obliqueMax = 14;
  // The code points it is for (unicode-range): empty is all of them.
  std::vector<std::pair<char32_t, char32_t>> unicodeRanges;
};

// A font that is on its way: its loader says so (DeferLoad) and gives nothing, and the font is asked again later instead of being taken as one that cannot be had.
void DeferLoad();
size_t DeferredLoads();

class Database {
 public:
  // A font of the system or of a document: the family it is called by, what it covers, and how to get at it (called once, when it is
  // first wanted; nothing means the font could not be loaded).
  struct Source {
    std::string family;
    Coverage coverage;
    std::function<std::shared_ptr<Face>()> load;
  };
  void Add(Source source);
  // The fonts in the directories the platform keeps its fonts in (and, with a directory, in that too), found when first asked.
  void AddDirectory(const std::string& directory);

  // The face for the request: the first family in it that has a font. `weight` and the rest then pick among that family's fonts.
  // For a variable font the face is at the values asked for. With a code point, only the fonts whose unicode-range has it are looked at: a family declared in
  // parts (a rule for each script) is one font made of them, and each part is loaded when a character of its range is wanted.
  std::shared_ptr<Face> Match(const Request& request, char32_t codePoint = 0);
  // Every face that would do for the request, in order: each family's best, for the characters the first ones do not have.
  std::vector<std::shared_ptr<Face>> MatchAll(const Request& request);
  // A face with the character, looked for in all the fonts; the request's styles preferred.
  std::shared_ptr<Face> Fallback(char32_t codePoint, const Request& request);

  // A face by its full name or PostScript name, which local() in a src names.
  std::shared_ptr<Face> FindLocal(const std::string& name);
  // How many fonts have been loaded: what was answered while one was on its way may be answered otherwise after.
  size_t Loads() const { return loads_; }
  // The sources by the order they were added in: how many, whether one has been loaded (0 not yet, 1 with a face, 2 and failed), and loading it.
  size_t Count();
  int State(size_t index);
  bool Load(size_t index);
  // The names of the families, for tests.
  std::vector<std::string> Families();
  // The generic family's candidates, best first.
  static const std::vector<std::string>& GenericCandidates(const std::string& generic);

  // The database of the system's installed fonts (made on first use).
  static Database& System();

 private:
  struct Entry {
    Source source;
    std::string fullName, postScriptName;  // for local()
    std::shared_ptr<Face> face;
    bool loaded = false;
    bool loading = false;
    std::vector<uint64_t> blocks;  // Face::CoveredBlocks of the font, when known (a system font); none is not known
    std::map<std::string, std::shared_ptr<Face>> variations;  // a variable font at the values it has been asked at: one face for each, so that text in it is one run
  };
  void EnsureScanned();
  std::shared_ptr<Face> FaceOf(Entry& entry);
  std::shared_ptr<Face> BestIn(const std::string& family, const Request& request, char32_t codePoint = 0);
  std::vector<Entry*> InFamily(const std::string& family);

  std::recursive_mutex mutex_;  // (a font that is fetched lets script run, which asks for fonts again)
  std::vector<std::unique_ptr<Entry>> entries_;
  size_t loads_ = 0;
  std::multimap<std::string, Entry*> byFamily_;  // lowercased
  std::vector<std::string> directories_;
  bool scanned_ = false;
  bool scanning_ = false;
  bool systemDirectories_ = false;
  std::map<char32_t, std::shared_ptr<Face>> fallbackAny_;  // what Fallback found in all the fonts for a character (none too), until the fonts change
};

}  // namespace solar::font
