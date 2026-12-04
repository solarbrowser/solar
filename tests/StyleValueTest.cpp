/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

// The typed values of the style engine: what they are read as and written back. Given files of CSS, every declaration of them is read, and the typed value is compared with
// what the value's syntax makes of the same text.

#include <cstdio>
#include <fstream>
#include <map>
#include <sstream>
#include <string>

#include "solar/css/Syntax.h"
#include "solar/css/Values.h"
#include "solar/style/Value.h"

namespace {

using solar::style::Value;

int failures = 0, checks = 0;

void Check(const std::string& property, const std::string& text, Value::Kind kind, const std::string& written) {
  ++checks;
  const solar::style::PropertyId id = solar::style::PropertyIdOf(property);
  const Value value = solar::style::ParseValue(id, solar::css::ParseComponentValues(text));
  if (value.kind == kind && value.Text() == written) return;
  ++failures;
  std::printf("FAIL %s: %s -> kind %d \"%s\", expected kind %d \"%s\"\n", property.c_str(), text.c_str(), static_cast<int>(value.kind), value.Text().c_str(), static_cast<int>(kind), written.c_str());
}

struct Corpus {
  std::map<int, long> kinds;
  long declarations = 0, longhands = 0, differ = 0;

  void Declaration(const solar::css::Declaration& declaration) {
    ++declarations;
    const solar::style::PropertyId id = solar::style::PropertyIdOf(declaration.name);
    if (id == solar::style::kNoProperty || !solar::style::Definition(id).longhands.empty()) return;
    ++longhands;
    const Value value = solar::style::ParseValue(id, declaration.value);
    ++kinds[static_cast<int>(value.kind)];
    if (!value.Valid() || value.kind == Value::Kind::Pending || value.kind == Value::Kind::Wide) return;
    solar::css::ValueMatch match;
    if (!solar::css::MatchPropertyValue(solar::style::Definition(id), solar::css::ParseComponentValues(solar::css::SerializeValue(declaration.value)), match)) return;
    const std::string expected = solar::css::SerializeValue(match.normalized);
    if (value.Text() != expected && ++differ <= 20) std::printf("DIFFER %s: \"%s\" typed \"%s\"\n", declaration.name.c_str(), expected.c_str(), value.Text().c_str());
  }

  void Block(const solar::css::ComponentValues& block) {
    for (const solar::css::BlockItem& item : solar::css::ParseBlockContents(block)) {
      if (item.isDeclaration) Declaration(item.declaration);
      else if (item.rule.hasBlock) Block(item.rule.block);
    }
  }
};

}  // namespace

int main(int argc, char** argv) {
  using K = Value::Kind;
  Check("display", " BLOCK ", K::Keyword, "block");
  Check("width", "10px", K::Dimension, "10px");
  Check("width", "1.5EM", K::Dimension, "1.5em");
  Check("width", "50%", K::Percentage, "50%");
  Check("width", "0", K::Dimension, "0px");
  Check("opacity", ".5", K::Number, "0.5");
  Check("color", "#f00", K::Color, "rgb(255, 0, 0)");
  Check("color", "rgb(0 128 0 / 50%)", K::Color, "rgba(0, 128, 0, 0.5)");
  Check("color", "Red", K::Keyword, "red");
  Check("width", "inherit", K::Wide, "inherit");
  Check("width", "var(--a)", K::Pending, "var(--a)");
  Check("width", "calc(1px + 2px)", K::Other, "calc(3px)");
  Check("width", "red", K::Invalid, "");
  Check("-webkit-box-shadow", "none", K::Keyword, "none");

  Corpus corpus;
  for (int i = 1; i < argc; ++i) {
    std::ifstream file(argv[i], std::ios::binary);
    std::stringstream text;
    text << file.rdbuf();
    for (const solar::css::Rule& rule : solar::css::ParseStylesheetContents(text.str())) {
      if (rule.hasBlock) corpus.Block(rule.block);
    }
  }
  if (corpus.declarations) {
    const char* names[] = {"invalid", "wide", "keyword", "number", "percentage", "dimension", "color", "pending", "other"};
    std::printf("corpus: %ld declarations, %ld longhands, %ld differ |", corpus.declarations, corpus.longhands, corpus.differ);
    for (const auto& [kind, count] : corpus.kinds) std::printf(" %s %ld", names[kind], count);
    std::printf("\n");
  }
  std::printf("StyleValueTest: %d checks, %d failed\n", checks, failures);
  return failures || corpus.differ ? 1 : 0;
}
