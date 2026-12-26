/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "solar/css/RareString.h"

// The CSS tokenizer (https://drafts.csswg.org/css-syntax/#tokenization): text in, tokens out. Selectors
// are parsed from its tokens, and so are style sheets.
namespace solar::css {

struct Token {
  enum class Type : uint8_t {
    Ident,
    Function,    // an identifier and the "(" after it
    AtKeyword,
    Hash,
    String,
    BadString,
    Url,
    BadUrl,
    Delim,
    Number,
    Percentage,
    Dimension,
    Whitespace,
    Cdo,         // <!--
    Cdc,         // -->
    Colon,
    Semicolon,
    Comma,
    LeftBracket,
    RightBracket,
    LeftParen,
    RightParen,
    LeftBrace,
    RightBrace,
    EndOfFile,
  };
  // (Every value that is kept is made of these, and a big sheet is a million of them: the small members are together, and a number's text is a pointer to what
  // only numbers have.)
  Type type = Type::EndOfFile;
  bool isInteger = false;
  bool hasSign = false;       // a number written with a leading + or -
  bool hashIsId = false;      // a hash that is also a valid identifier: #foo and not #1f
  char32_t delim = 0;
  // An identifier's, function's, at-keyword's, hash's or string's text (escapes decoded), a url's address,
  // or a dimension's unit.
  std::string value;
  double number = 0;
  RareString representation;  // a number's text as it was written

  bool Is(Type other) const { return type == other; }
  bool IsDelim(char32_t c) const { return type == Type::Delim && delim == c; }
};

std::vector<Token> Tokenize(std::string_view text);

// The tokens of a text one at a time, for a reader that looks no further than the next one: a sheet of megabytes is not held as a million tokens
// (a hundred bytes each) at once. `text` must outlive the reader. Gives EndOfFile at the end, and again after it.
class TokenReader {
 public:
  explicit TokenReader(std::string_view text);
  ~TokenReader();
  TokenReader(const TokenReader&) = delete;
  TokenReader& operator=(const TokenReader&) = delete;
  Token Next();
  // Just after the { of a block: the text up to the } that ends it, which is read past, when that text is plain enough to be read as declarations straight from it
  // (no string, comment, escape, block, bracket or at-rule; ASCII). False, with nothing read, otherwise.
  bool TakeSimpleBlock(std::string_view& out);
  // The same for any block (of rules, say), when nothing in it could hide a bracket from a count of them: no string, comment or url(); ASCII.
  bool TakeBalancedBlock(std::string_view& out);

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

// Appends a code point as UTF-8.
void AppendUtf8(std::string& out, char32_t c);
// The CSS identifier serialization of `text` (CSS.escape).
std::string EscapeIdentifier(std::string_view text);

}  // namespace solar::css
