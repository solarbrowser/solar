/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

#include "solar/css/StyleRecord.h"

#include <cstdio>
#include <cstdlib>
#include <memory>
#include <unordered_map>
#include <vector>

#include <quanta/Embed.h>

#include "solar/css/Cssom.h"
#include "solar/css/Style.h"
#include "solar/dom/Damage.h"

namespace solar::css {
namespace {

namespace qe = Quanta::Embed;

const char* RecordPath() {
  static const char* path = std::getenv("SOLAR_STYLE_RECORD");
  return path;
}

std::string Quoted(const std::string& text) {
  std::string out = "\"";
  for (const char c : text) {
    if (c == '"' || c == '\\') {
      out += '\\';
      out += c;
    } else if (c == '\n') {
      out += "\\n";
    } else if (static_cast<unsigned char>(c) < 0x20 || c == '<') {  // (< so that the file can stand inside a script element)
      char escape[8];
      std::snprintf(escape, sizeof escape, "\\u%04x", static_cast<unsigned char>(c));
      out += escape;
    } else {
      out += c;
    }
  }
  return out + "\"";
}

// What is kept of the one document that is recorded: the first page of the web or of a file with a window that asks (the browser's own interface is a document too, in a process
// of its own that was given the same path).
struct Recorder {
  dom::Document* document = nullptr;
  std::FILE* file = nullptr;
  std::unordered_map<const void*, int> ids;
  std::vector<std::unique_ptr<qe::Persistent>> held;  // (what has an id is not collected: its address would be given to another)
  struct Sheet {
    size_t rules = 0;
  };
  std::unordered_map<const CssStyleSheet*, Sheet> sheets;
  std::string order;
  uint64_t sheetsVersion = ~uint64_t(0);

  int Id(Quanta::DOMObject* object) {
    const int id = static_cast<int>(ids.size()) + 1;
    ids.emplace(object, id);
    held.push_back(std::make_unique<qe::Persistent>(*document->context, qe::FromObject(object)));
    return id;
  }

  void Line(const std::string& line) {
    std::fputs(line.c_str(), file);
    std::fputc('\n', file);
  }

  std::string Attributes(const dom::Element* element) {
    std::string out = "[";
    for (const dom::Attr* attribute : element->attributes) {
      out += (out.size() > 1 ? ",[" : "[") + Quoted(attribute->QualifiedName()) + "," + Quoted(attribute->value) + "]";
    }
    return out + "]";
  }

  std::string Children(dom::Node* parent) {
    std::string out = "[";
    for (dom::Node* child = parent->firstChild; child; child = child->nextSibling) {
      const std::string spec = Spec(child);
      if (!spec.empty()) out += (out.size() > 1 ? "," : "") + spec;
    }
    return out + "]";
  }

  // The node as it is: by its id when it was written down before, in whole when it is new. Empty for what style does not see.
  std::string Spec(dom::Node* node) {
    if (!node->IsElement() && !node->IsText()) return "";
    const auto known = ids.find(node);
    if (known != ids.end()) return std::to_string(known->second);
    const int id = Id(node);
    if (node->IsText()) return "{\"i\":" + std::to_string(id) + ",\"x\":" + Quoted(static_cast<dom::CharacterData*>(node)->data) + "}";
    dom::Element* element = static_cast<dom::Element*>(node);
    std::string out = "{\"i\":" + std::to_string(id) + ",\"t\":" + Quoted(element->localName);
    if (!element->IsHtml()) out += ",\"n\":" + Quoted(std::string(element->namespaceUri));
    out += ",\"a\":" + Attributes(element) + ",\"c\":" + Children(element);
    if (element->shadowRoot) {
      const auto root = ids.find(element->shadowRoot);
      const int rootId = root != ids.end() ? root->second : Id(element->shadowRoot);
      out += ",\"s\":{\"i\":" + std::to_string(rootId) + ",\"c\":" + Children(element->shadowRoot) + "}";
    }
    return out + "}";
  }

  void Changes() {
    dom::Element* root = document->DocumentElement();
    if (root && !ids.count(root)) Line("{\"o\":\"root\",\"c\":" + Spec(root) + "}");
    for (const dom::DamageEntry& entry : dom::EnableDamage(document).Take()) {
      const auto known = ids.find(entry.node);
      if (known == ids.end()) continue;
      const std::string id = std::to_string(known->second);
      if (entry.node->IsElement() && (entry.flags & dom::kDamageAttributes)) Line("{\"o\":\"a\",\"i\":" + id + ",\"a\":" + Attributes(static_cast<dom::Element*>(entry.node)) + "}");
      if (entry.flags & dom::kDamageChildren) Line("{\"o\":\"c\",\"i\":" + id + ",\"c\":" + Children(entry.node) + "}");
      if (entry.node->IsText() && (entry.flags & dom::kDamageText)) Line("{\"o\":\"t\",\"i\":" + id + ",\"x\":" + Quoted(static_cast<dom::CharacterData*>(entry.node)->data) + "}");
    }
    Sheets();
  }

  static std::string RuleText(const CssStyleSheet* sheet, size_t from) {
    std::string out;
    for (size_t i = from; i < sheet->rules.size(); ++i) out += (out.empty() ? "" : ",") + Quoted(sheet->rules[i]->CssText());
    return "[" + out + "]";
  }

  // The sheets of the document, when something of them changed: the new ones whole, the ones that grew by the rules they got (taken to be at the end).
  void Sheets() {
    if (sheetsVersion == SheetsVersion()) return;
    sheetsVersion = SheetsVersion();
    std::string now;
    for (CssStyleSheet* sheet : SheetsOfTreeRoot(document)) {
      if (sheet->disabled) continue;
      const bool known = ids.count(sheet) != 0;
      const int id = known ? ids[sheet] : Id(sheet);
      Sheet& state = sheets[sheet];
      std::string media;
      if (sheet->media) {
        for (const std::string& query : sheet->media->queries) media += (media.empty() ? "" : ", ") + query;
      }
      if (!known || sheet->rules.size() < state.rules) {
        Line("{\"o\":\"sheet\",\"i\":" + std::to_string(id) + ",\"m\":" + Quoted(media) + ",\"r\":" + RuleText(sheet, 0) + "}");
      } else if (sheet->rules.size() > state.rules) {
        Line("{\"o\":\"rules\",\"i\":" + std::to_string(id) + ",\"r\":" + RuleText(sheet, state.rules) + "}");
      }
      state.rules = sheet->rules.size();
      now += (now.empty() ? "" : ",") + std::to_string(id);
    }
    if (now != order) {
      order = now;
      Line("{\"o\":\"sheets\",\"l\":[" + order + "]}");
    }
  }
};

Recorder* RecorderFor(dom::Document* document) {
  static Recorder recorder;
  if (!document || !document->window || document->frameElement || !document->context) return nullptr;
  if (!document->url.starts_with("http") && !document->url.starts_with("file:")) return nullptr;
  if (!recorder.document) {
    std::FILE* file = std::fopen(RecordPath(), "w");
    if (!file) return nullptr;
    recorder.document = document;
    recorder.file = file;
    dom::EnableDamage(document);
  }
  return recorder.document == document ? &recorder : nullptr;
}

}  // namespace

bool StyleRecording() { return RecordPath() != nullptr; }

void RecordStyleRead(dom::Element* element, const std::string& pseudo, const std::string& property) {
  Recorder* recorder = RecorderFor(element->nodeDocument);
  if (!recorder) return;
  recorder->Changes();
  const auto known = recorder->ids.find(element);
  if (known == recorder->ids.end()) return;  // (not in the document)
  recorder->Line("{\"o\":\"q\",\"i\":" + std::to_string(known->second) + ",\"p\":" + Quoted(property) + ",\"ps\":" + Quoted(pseudo) + "}");
  std::fflush(recorder->file);
}

void RecordLayout(dom::Document* document, const char* cause) {
  Recorder* recorder = RecorderFor(document);
  if (!recorder) return;
  recorder->Changes();
  recorder->Line("{\"o\":\"l\",\"c\":" + Quoted(cause) + "}");
  std::fflush(recorder->file);
}

}  // namespace solar::css
