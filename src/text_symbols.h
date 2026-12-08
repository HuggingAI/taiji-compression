#pragma once

#include "sorted_column.h"

#include <string_view>
#include <unordered_map>

namespace taiji::text {
using column::Bytes;
using column::View;
using Token = std::string_view;

inline bool letter(char c) { return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z'); }

inline bool mostly_text(View raw) {
  if (raw.size() < 1024) return false;
  size_t printable = 0, sampled = 0;
  for (size_t i = 0; i < raw.size(); i += std::max<size_t>(1, raw.size() / 2048)) {
    const auto c = raw[i];
    printable += (c >= 32 && c < 127) || c == '\t' || c == '\n' || c == '\r';
    ++sampled;
  }
  return printable * 5 >= sampled * 4;
}

enum class Vocabulary { tags, words, both };

template<class Visit>
void tokens(Token data, Vocabulary vocabulary, Visit visit) {
  for (size_t i = 0; i < data.size();) {
    const size_t start = i++;
    if (vocabulary != Vocabulary::words && data[start] == '<') {
      size_t j = i;
      while (j < data.size() && j - i < 127 && data[j] != '<' && data[j] != '>' &&
             data[j] != '\n' && data[j] != '\r') ++j;
      if (j != i && j < data.size() && data[j] == '>') i = j + 1;
    } else if (vocabulary != Vocabulary::tags && letter(data[start])) {
      while (i < data.size() && i - start < 32 && letter(data[i])) ++i;
    }
    if (i - start >= 3) visit(start, data.substr(start, i - start));
  }
}

inline Bytes substitute(View raw, Vocabulary vocabulary, bool extended) {
  const Token data(reinterpret_cast<const char*>(raw.data()), raw.size());
  std::unordered_map<Token, unsigned> counts;
  tokens(data, vocabulary, [&](size_t, Token token) {
    auto it = counts.find(token);
    if (it != counts.end()) ++it->second;
    else if (counts.size() < 131072) counts.emplace(token, 1);
  });
  constexpr unsigned short_codes = 111;
  const unsigned direct = extended ? short_codes : 127;
  const unsigned limit = extended ? short_codes + 4096 : 127;
  std::vector<std::pair<size_t, Token>> ranked;
  for (auto [token, count] : counts) {
    if (count >= 4) ranked.emplace_back((token.size() - 1) * count - token.size() - 1, token);
  }
  const size_t n = std::min<size_t>(ranked.size(), limit);
  if (!n) return {};
  std::partial_sort(ranked.begin(), ranked.begin() + n, ranked.end(), [](const auto& a, const auto& b) {
    return a.first != b.first ? a.first > b.first : a.second < b.second;
  });
  counts.clear();
  Bytes out{uint8_t(extended), uint8_t(n >> 8), uint8_t(n)};
  for (unsigned i = 0; i < n; ++i) {
    const auto token = ranked[i].second;
    counts.emplace(token, i);
    out.push_back(uint8_t(token.size()));
    out.insert(out.end(), token.begin(), token.end());
  }
  size_t cursor = 0;
  auto literals = [&](size_t end) {
    while (cursor < end) {
      const auto c = raw[cursor++];
      if (c >= 128) out.push_back(255);
      out.push_back(c);
    }
  };
  tokens(data, vocabulary, [&](size_t index, Token token) {
    auto it = counts.find(token);
    if (it == counts.end()) return;
    literals(index);
    const auto id = it->second;
    if (id < direct) out.push_back(uint8_t(128 + id));
    else {
      out.push_back(uint8_t(239 + (id - direct) / 256));
      out.push_back(uint8_t(id - direct));
    }
    cursor = index + token.size();
  });
  literals(raw.size());
  if (out.size() >= raw.size()) return {};
  return out;
}

inline Bytes expand(View data, size_t size) {
  if (data.size() < 3 || data[0] > 1 || !size || size > column::limit)
    throw std::runtime_error("invalid text symbols");
  const unsigned direct = data[0] ? 111 : 127;
  const unsigned n = unsigned(data[1]) * 256 + data[2];
  if (!n || n > (data[0] ? 4207U : 127U)) throw std::runtime_error("invalid text dictionary");
  std::vector<View> table;
  size_t pos = 3;
  for (unsigned i = 0; i < n; ++i) {
    if (pos == data.size()) throw std::runtime_error("short text dictionary");
    const auto len = data[pos++];
    if (len < 3 || len > 129 || len > data.size() - pos) throw std::runtime_error("invalid text token");
    table.push_back(data.subspan(pos, len));
    pos += len;
  }
  Bytes out;
  out.reserve(size);
  while (pos < data.size()) {
    unsigned c = data[pos++];
    if (out.size() == size) throw std::runtime_error("oversized text block");
    if (c < 128) out.push_back(c);
    else if (c == 255) {
      if (pos == data.size() || data[pos] < 128) throw std::runtime_error("invalid text escape");
      out.push_back(data[pos++]);
    } else {
      unsigned id = c - 128;
      if (id >= direct) {
        if (pos == data.size()) throw std::runtime_error("short text code");
        id = direct + (id - direct) * 256 + data[pos++];
      }
      if (id >= n || table[id].size() > size - out.size()) throw std::runtime_error("invalid text reference");
      out.insert(out.end(), table[id].begin(), table[id].end());
    }
  }
  if (out.size() != size) throw std::runtime_error("short text block");
  return out;
}
}  // namespace taiji::text
