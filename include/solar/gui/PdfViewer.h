/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

// A PDF that is navigated to is shown by PDF.js (https://mozilla.github.io/pdf.js/), whose release the Makefile puts in a directory next to the program.
//
// The viewer is not run in the origin of the site the file came from: it reads a file that nobody vouches for, and what went wrong in it would be script of that site. The
// page at the file's address is only a frame of an origin of the viewer's own, which exists in the renderer alone: nothing of it is asked of the network.
#pragma once

#include <cstdlib>
#include <filesystem>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <string_view>

#include "solar/gui/Platform.h"
#include "solar/net/HttpClient.h"
#include "solar/net/Loop.h"
#include "solar/net/PageFetch.h"

namespace solar::gui {

// Where PDF.js is (SOLAR_PDFJS names another directory): empty where it is not there, and a PDF is then a file to keep like any other.
inline std::string PdfViewerDirectory() {
  static const std::string directory = [] {
    const char* chosen = std::getenv("SOLAR_PDFJS");
    const std::filesystem::path at = chosen ? std::filesystem::path(chosen) : std::filesystem::path(ExecutablePath()).parent_path() / "pdfjs";
    std::error_code error;
    return std::filesystem::is_regular_file(at / "web" / "viewer.html", error) ? at.string() : std::string();
  }();
  return directory;
}

inline bool IsPdfType(std::string_view contentType) {
  std::string type(contentType.substr(0, contentType.find(';')));
  while (!type.empty() && type.back() == ' ') type.pop_back();
  for (char& c : type) {
    if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
  }
  return type == "application/pdf" || type == "application/x-pdf";
}

// The network as the pages of a renderer see it, with the viewer's origin in it: what is asked of that origin is answered here, everything else by `network`.
class PdfViewerNetwork final : public net::NetworkService {
 public:
  PdfViewerNetwork(net::Loop& loop, net::NetworkService& network) : loop_(loop), network_(network) {}

  // Keeps the file that came from `address` (the one kept before is let go) and gives the markup of the page that shows it.
  std::string Show(const std::string& address, std::string bytes);

  net::FetchHandle StartFetch(net::PageRequest request, net::PageFetchHandler& handler) override;
  void Cancel(uint64_t id) override;
  net::WebSocketHandle ConnectWebSocket(const url::Url& url, net::WebSocketHandler& handler, net::WebSocketOptions options) override {
    return network_.ConnectWebSocket(url, handler, std::move(options));
  }
  void SendWebSocket(uint64_t id, std::string data, bool binary) override { network_.SendWebSocket(id, std::move(data), binary); }
  void CloseWebSocket(uint64_t id, uint16_t code, std::string reason) override { network_.CloseWebSocket(id, code, std::move(reason)); }
  void AbortWebSocket(uint64_t id) override { network_.AbortWebSocket(id); }

 private:
  void Answer(uint64_t id, const url::Url& url, net::PageFetchHandler& handler);

  net::Loop& loop_;
  net::NetworkService& network_;
  std::string documentPath_;  // "/document/<token>/<name>": the token is what keeps another page from asking for the file
  std::shared_ptr<const std::string> document_;
  std::set<uint64_t> waiting_;
  uint64_t next_ = uint64_t{1} << 62;  // apart from the numbers of `network_`
};

}  // namespace solar::gui
