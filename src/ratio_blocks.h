#pragma once

#include "raster_residual.h"
#include "text_symbols.h"
#include <lzma.h>

namespace taiji::ratio {
using column::Bytes;
using column::View;

inline Bytes xz_block(View raw, bool x86) {
  Bytes out{'T','J','X',1};
  column::put_word(out, raw.size());
  size_t pos = out.size();
  out.resize(pos + lzma_stream_buffer_bound(raw.size()));
  constexpr uint32_t preset = 9 | LZMA_PRESET_EXTREME;
  lzma_options_lzma options{};
  if (lzma_lzma_preset(&options, preset)) throw std::runtime_error("invalid XZ preset");
  lzma_filter filters[] = {
    {LZMA_FILTER_X86, nullptr}, {LZMA_FILTER_LZMA2, &options}, {LZMA_VLI_UNKNOWN, nullptr}
  };
  const auto result = lzma_stream_buffer_encode(filters + (x86 ? 0 : 1), LZMA_CHECK_CRC64, nullptr,
                                                 raw.data(), raw.size(), out.data(), &pos, out.size());
  if (result != LZMA_OK) throw std::runtime_error("XZ encoding failed");
  out.resize(pos);
  return out;
}

inline Bytes unpack_xz(View frame) {
  if (frame.size() < 9 || frame[3] != 1) throw std::runtime_error("invalid XZ block");
  const auto n = column::word(frame.subspan(4));
  if (!n || n > column::limit) throw std::runtime_error("invalid XZ block length");
  Bytes out(n);
  uint64_t memory = 128U << 20;
  size_t consumed = 8, written = 0;
  if (lzma_stream_buffer_decode(&memory, 0, nullptr, frame.data(), &consumed, frame.size(),
                                out.data(), &written, n) != LZMA_OK || written != n || consumed != frame.size())
    throw std::runtime_error("invalid XZ payload");
  return out;
}

inline Bytes field_block(View raw, View modes) {
  const auto body = xz_block(planes::transform<false>(raw, modes), false);
  Bytes out{'T','J','P',1, static_cast<uint8_t>(modes.size())};
  column::put_word(out, crc32(0, raw.data(), raw.size()));
  out.insert(out.end(), modes.begin(), modes.end());
  out.insert(out.end(), body.begin(), body.end());
  return out;
}

inline Bytes unpack_fields(View frame) {
  if (frame.size() < 9 || frame[3] != 1) throw std::runtime_error("invalid field block");
  const unsigned width = frame[4];
  if (!width || width > planes::max_width || frame.size() < 9 + width + 9)
    throw std::runtime_error("invalid field width");
  auto body = frame.subspan(9 + width);
  if (body[0] != 'T' || body[1] != 'J' || body[2] != 'X') throw std::runtime_error("invalid field payload");
  auto raw = planes::transform<true>(unpack_xz(body), frame.subspan(9, width));
  if (crc32(0, raw.data(), raw.size()) != column::word(frame.subspan(5))) throw std::runtime_error("field checksum mismatch");
  return raw;
}

inline Bytes raster_block(View raw, raster::Layout layout, bool adaptive, bool local = false, bool corrected = false) {
  local = local || corrected;
  auto errors = raster::transform<false>(raw, layout, adaptive, corrected);
  auto body = local ? raster::code_errors<true>(errors, raw.size(), layout.stride) : xz_block(errors, false);
  Bytes out{'T','J','G',uint8_t(corrected ? 3 : local ? 2 : 1), uint8_t(layout.big + 2 * adaptive), uint8_t(layout.stride >> 8), uint8_t(layout.stride)};
  column::put_word(out, crc32(0, raw.data(), raw.size()));
  if (local) column::put_word(out, raw.size());
  out.insert(out.end(), body.begin(), body.end());
  return out;
}

inline Bytes unpack_raster(View frame) {
  if (frame.size() < 19 || (frame[3] < 1 || frame[3] > 3) || frame[4] > 3) throw std::runtime_error("invalid raster block");
  const raster::Layout layout{unsigned(frame[5]) * 256 + frame[6], bool(frame[4] & 1)};
  Bytes errors;
  if (frame[3] >= 2) {
    const unsigned size = column::word(frame.subspan(11));
    if (!size || size > column::limit) throw std::runtime_error("invalid raster size");
    errors = raster::code_errors<false>(frame.subspan(15), size, layout.stride);
  } else errors = unpack_xz(frame.subspan(11));
  auto decoded = raster::transform<true>(errors, layout, frame[4] & 2, frame[3] == 3);
  if (crc32(0, decoded.data(), decoded.size()) != column::word(frame.subspan(7))) throw std::runtime_error("raster checksum mismatch");
  return decoded;
}

inline Bytes text_block(View raw, View symbols) {
  auto candidate = xz_block(symbols, false);
  const auto [sorted, primary] = column::sort_rotations(symbols);
  for (unsigned version : {2, 3}) {
    auto frame = column::packet(symbols, sorted, primary, version);
    if (frame.size() < candidate.size()) candidate.swap(frame);
  }
  Bytes out{'T','J','T',1};
  column::put_word(out, raw.size());
  column::put_word(out, crc32(0, raw.data(), raw.size()));
  out.insert(out.end(), candidate.begin(), candidate.end());
  return out;
}

inline Bytes unpack_text(View frame) {
  if (frame.size() < 24 || frame[3] != 1) throw std::runtime_error("invalid text header");
  const auto n = column::word(frame.subspan(4));
  if (!n || n > column::limit) throw std::runtime_error("invalid text length");
  const auto body = frame.subspan(12);
  if (body[0] != 'T' || body[1] != 'J' || (body[2] != 'B' && body[2] != 'X'))
    throw std::runtime_error("invalid text payload");
  const auto symbols = body[2] == 'B' ? column::restore(body) : unpack_xz(body);
  auto raw = text::expand(symbols, n);
  if (crc32(0, raw.data(), n) != column::word(frame.subspan(8))) throw std::runtime_error("text checksum mismatch");
  return raw;
}

inline void compete(View raw, Bytes& best, uint32_t& mode) {
  auto xz = xz_block(raw, false);
  auto x86 = xz_block(raw, true);
  const auto [sorted, primary] = column::sort_rotations(raw);
  auto no_gap = column::packet(raw, sorted, primary, 1);
  auto ranked = column::packet(raw, sorted, primary, 2);
  auto recent = column::packet(raw, sorted, primary, 3);
  auto mixed = column::packet(raw, sorted, primary, 6);
  for (auto* frame : {&xz, &no_gap, &ranked, &x86, &recent, &mixed}) {
    if (frame->size() < best.size()) {
      best.swap(*frame);
      mode = 0;
    }
  }
  const unsigned width = planes::record_width(raw);
  size_t plain_bytes = 0, predicted_bytes = 0;
  if (width) {
    Bytes modes(width, 0);
    auto fields = field_block(raw, modes);
    plain_bytes = fields.size();
    modes = planes::choose_modes(raw, width);
    if (std::any_of(modes.begin(), modes.end(), [](uint8_t m) { return m != 0; })) {
      auto predicted = field_block(raw, modes);
      predicted_bytes = predicted.size();
      if (predicted.size() < fields.size()) fields.swap(predicted);
    } else predicted_bytes = plain_bytes;
    if (fields.size() < best.size()) {
      best.swap(fields);
      mode = 0;
    }
  }
  size_t line_bytes = 0, edge_bytes = 0, adaptive_bytes = 0;
  size_t local_edge_bytes = 0, local_adaptive_bytes = 0;
  size_t corrected_bytes = 0;
  unsigned stride = 0;
  if (width == 2) {
    const auto layout = raster::discover(raw);
    stride = layout.stride;
    auto line = raster_block(raw, {1, layout.big}, false);
    line_bytes = line.size();
    auto edge = raster_block(raw, layout, false);
    auto adaptive = raster_block(raw, layout, true);
    edge_bytes = edge.size();
    adaptive_bytes = adaptive.size();
    if (adaptive.size() < edge.size()) edge.swap(adaptive);
    if (line.size() < edge.size()) edge.swap(line);
    auto local_edge = raster_block(raw, layout, false, true);
    auto local_adaptive = raster_block(raw, layout, true, true);
    local_edge_bytes = local_edge.size();
    local_adaptive_bytes = local_adaptive.size();
    if (local_edge.size() < edge.size()) edge.swap(local_edge);
    if (local_adaptive.size() < edge.size()) edge.swap(local_adaptive);
    for (bool use_adaptive : {false, true}) {
      auto corrected = raster_block(raw, layout, use_adaptive, true, true);
      if (!corrected_bytes || corrected.size() < corrected_bytes) corrected_bytes = corrected.size();
      if (corrected.size() < edge.size()) edge.swap(corrected);
    }
    if (edge.size() < best.size()) {
      best.swap(edge);
      mode = 0;
    }
  }
  size_t text_bytes = 0;
  if (text::mostly_text(raw)) {
    for (auto vocabulary : {text::Vocabulary::tags, text::Vocabulary::words, text::Vocabulary::both}) {
      for (bool extended : {false, true}) {
        auto symbols = text::substitute(raw, vocabulary, extended);
        if (symbols.empty()) continue;
        auto frame = text_block(raw, symbols);
        if (!text_bytes || frame.size() < text_bytes) text_bytes = frame.size();
        if (frame.size() < best.size()) {
          best.swap(frame);
          mode = 0;
        }
      }
    }
  }
}
}  // namespace taiji::ratio
