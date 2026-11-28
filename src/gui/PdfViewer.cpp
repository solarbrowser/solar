/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

#include "solar/gui/PdfViewer.h"

#include <cctype>
#include <cstdio>
#include <fstream>
#include <random>
#include <span>
#include <sstream>

#include "solar/url/Parser.h"

namespace solar::gui {

namespace {

// (.internal is a name that is nobody's on the network.)
constexpr const char* kHost = "pdf-viewer.solar.internal";

std::string Token() {
  std::random_device random;
  std::string token;
  for (int i = 0; i < 4; ++i) {
    char part[9];
    std::snprintf(part, sizeof part, "%08x", static_cast<unsigned>(random()));
    token += part;
  }
  return token;
}

std::string Encoded(const std::string& text) {
  std::string out;
  for (const char c : text) {
    const unsigned char u = static_cast<unsigned char>(c);
    if (std::isalnum(u) || c == '-' || c == '_' || c == '.' || c == '~') {
      out += c;
    } else {
      char escape[4];
      std::snprintf(escape, sizeof escape, "%%%02X", u);
      out += escape;
    }
  }
  return out;
}

std::string Decoded(const std::string& text) {
  std::string out;
  for (size_t i = 0; i < text.size(); ++i) {
    if (text[i] == '%' && i + 2 < text.size() && std::isxdigit(static_cast<unsigned char>(text[i + 1])) && std::isxdigit(static_cast<unsigned char>(text[i + 2]))) {
      out += static_cast<char>(std::stoi(text.substr(i + 1, 2), nullptr, 16));
      i += 2;
    } else {
      out += text[i];
    }
  }
  return out;
}

std::string Escaped(const std::string& text) {
  std::string out;
  for (const char c : text) {
    if (c == '&') out += "&amp;";
    else if (c == '<') out += "&lt;";
    else if (c == '"') out += "&quot;";
    else out += c;
  }
  return out;
}

const char* TypeOf(const std::string& file) {
  static const std::pair<const char*, const char*> types[] = {{".html", "text/html; charset=utf-8"}, {".mjs", "text/javascript"}, {".js", "text/javascript"}, {".css", "text/css"},
                                                              {".json", "application/json"},         {".ftl", "text/plain; charset=utf-8"}, {".svg", "image/svg+xml"}, {".png", "image/png"},
                                                              {".gif", "image/gif"},                 {".wasm", "application/wasm"}, {".ttf", "font/ttf"}};
  for (const auto& [ending, type] : types) {
    if (file.ends_with(ending)) return type;
  }
  return "application/octet-stream";
}

// The file of the release a path of the origin names, if it is one of its files.
bool ReadViewerFile(const url::Url& url, std::string& out) {
  std::filesystem::path file = PdfViewerDirectory();
  if (file.empty() || url.path.empty()) return false;
  for (const std::string& segment : url.path) {
    if (segment.empty() || segment == ".." || segment == "." || segment.find_first_of("%\\/") != std::string::npos) return false;
    file /= segment;
  }
  std::error_code error;
  if (!std::filesystem::is_regular_file(file, error)) return false;
  std::ifstream in(file, std::ios::binary);
  if (!in) return false;
  std::stringstream contents;
  contents << in.rdbuf();
  out = contents.str();
  return true;
}

std::string PathOf(const url::Url& url) {
  std::string path;
  for (const std::string& segment : url.path) path += "/" + segment;
  return path;
}

}  // namespace

std::string PdfViewerNetwork::Show(const std::string& address, std::string bytes) {
  std::string name;
  if (const std::optional<url::Url> parsed = url::Parse(address); parsed && !parsed->path.empty()) name = parsed->path.back();
  if (name.empty()) name = "document";
  std::string lower = name;
  for (char& c : lower) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  if (!lower.ends_with(".pdf")) name += ".pdf";
  documentPath_ = "/document/" + Token() + "/" + name;
  document_ = std::make_shared<const std::string>(std::move(bytes));
  return "<!doctype html><meta charset=\"utf-8\"><title>" + Escaped(Decoded(name)) +
         "</title><style>html,body{margin:0;height:100%;overflow:hidden;background:#2a2a2e}iframe{border:0;display:block;width:100%;height:100%}</style>"
         "<iframe src=\"https://" +
         kHost + "/web/viewer.html?file=" + Encoded(documentPath_) + "\" allow=\"fullscreen; clipboard-write\" allowfullscreen onload=\"this.focus()\"></iframe>";
}

net::FetchHandle PdfViewerNetwork::StartFetch(net::PageRequest request, net::PageFetchHandler& handler) {
  if (request.url.scheme != "https" || request.url.host != kHost) return network_.StartFetch(std::move(request), handler);
  const uint64_t id = next_++;
  waiting_.insert(id);
  loop_.Post([this, id, url = request.url, &handler] { Answer(id, url, handler); });
  return MakeHandle(this, id);
}

void PdfViewerNetwork::Cancel(uint64_t id) {
  if (!waiting_.erase(id)) network_.Cancel(id);
}

void PdfViewerNetwork::Answer(uint64_t id, const url::Url& url, net::PageFetchHandler& handler) {
  // (A call of the handler can cancel the fetch: it is asked about before each of them.)
  if (!waiting_.count(id)) return;
  std::shared_ptr<const std::string> body;
  net::PageResponse response;
  response.url = url;
  response.url.fragment.reset();
  response.status = 200;
  response.statusText = "OK";
  const std::string path = PathOf(url);
  if (document_ && path == documentPath_) {
    body = document_;
    response.headers = {{"content-type", "application/pdf"}, {"content-length", std::to_string(body->size())}};
  } else if (std::string contents; ReadViewerFile(url, contents)) {
    body = std::make_shared<const std::string>(std::move(contents));
    response.headers = {{"content-type", TypeOf(path)}};
  } else {
    response.status = 404;
    response.statusText = "Not Found";
    body = std::make_shared<const std::string>();
  }
  handler.OnResponse(response);
  if (!waiting_.count(id)) return;
  if (!body->empty()) handler.OnBody(std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(body->data()), body->size()));
  if (!waiting_.erase(id)) return;
  handler.OnEnd();
}

}  // namespace solar::gui
