#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>
#include "range_span_lengths.h"
#include "range_span_contest.h"
#include "range_copy_ticket.h"
#include "range_competing_span.h"
#include "range_forward_witness.h"

struct NoRangeContext { static constexpr bool enabled = false; };

struct SuffixProbabilities {
  static constexpr uint32_t bits = 22;
  std::array<uint32_t, 1U << bits> three{}, six{};
  uint64_t history = 0;

  struct Node { uint32_t* cell; uint32_t tag; };

  static uint64_t key(uint64_t bytes) {
    bytes = (bytes ^ (bytes >> 30)) * 0xbf58476d1ce4e5b9ULL;
    return (bytes ^ (bytes >> 27)) * 0x94d049bb133111ebULL;
  }

  static Node node(std::array<uint32_t, 1U << bits>& table, uint64_t context, uint32_t prefix) {
    const uint64_t mixed = (context ^ (uint64_t{prefix} * 0x9e3779b97f4a7c15ULL)) * 0xd6e8feb86659fd93ULL;
    return {&table[mixed >> (64 - bits)], uint32_t((mixed >> 18) & 16383)};
  }
};

struct RangeState {
  static constexpr unsigned history_bits = 20;
  static constexpr unsigned head_bits = 18;
  static constexpr int confirm_model = 0;
  static constexpr bool match_enabled = true;
  std::array<uint32_t, 256> plain;
  std::array<uint32_t, 1 << 16> last;
  std::array<uint32_t, 1 << 20> pairs;
  std::array<uint32_t, 1 << 22> deep;
  std::array<uint32_t, 1U << head_bits> heads;
  std::array<uint8_t, 1U << history_bits> window;
  uint32_t history;
  int64_t position, match_old, match_length;
  RangeCopyTicket<4, history_bits> copy_ticket;
  RangeCompetingSpan<false> patch_tile;
  static_assert(history_bits == 20);
  RangeForwardWitness<1, 3, 24, 3, 64> witness;
  std::unique_ptr<SuffixProbabilities> suffixes;
  int64_t match_start;

  static uint32_t read_word(const uint8_t *p) {
    return (uint32_t{p[0]} << 24) | (uint32_t{p[1]} << 16) | (uint32_t{p[2]} << 8) | p[3];
  }

  template <bool writing, typename Context = NoRangeContext, bool bounded = false>
  std::vector<uint8_t> exchange(const uint8_t *input, size_t size, Context *context = nullptr, size_t capacity = 0) {
    static_assert(!bounded || writing);
    if constexpr (bounded) if (capacity < 8) return {};
    const size_t n = writing ? size : read_word(input);
    std::vector<uint8_t> output;
    if constexpr (writing) {
      output.reserve(bounded ? std::min(n + 8, capacity) : n + 8);
      for (int shift = 24; shift >= 0; shift -= 8) output.push_back(n >> shift);
    } else {
      output.resize(n);
    }
    size_t read = 8;
    bool too_long = false;
    uint32_t lo = 0, hi = UINT32_MAX, code = writing ? 0 : read_word(input + 4);
    const auto information = [&] {
      return 8.0 * (output.size() - 4) + 32.0 - std::log2(static_cast<double>(uint64_t{hi} - lo + 1));
    };
    const auto range_bit = [&](int chance, int actual) {
      const uint32_t split = lo + ((uint64_t{hi - lo} * chance) >> 12);
      const int bit = writing ? actual : code <= split;
      if (bit) hi = split;
      else lo = split + 1;
      while (((lo ^ hi) >> 24) == 0) {
        if constexpr (writing) {
          if constexpr (bounded) {
            if (output.size() == capacity - 4) too_long = true;
            else output.push_back(hi >> 24);
          } else output.push_back(hi >> 24);
        } else {
          code = (code << 8) | (read < size ? input[read] : 0);
          read++;
        }
        lo <<= 8;
        hi = (hi << 8) | 255;
      }
      return bit;
    };
    static_assert(confirm_model == 0 && match_enabled);
    RangeSpanLengths<10> spans;
    RangeSpanContest<10> contest;
    for (size_t i = 0; i < n; i++) {
      if constexpr (bounded) if (too_long) return {};
      int guess = match_enabled ? predict_match(history) : -1;
      const bool ticket_allowed = guess < 0 && !contest.active && !copy_ticket.study;
      bool exclude_guess = false;
      const auto byte_model = [&] {
        uint32_t *extra = nullptr;
        if constexpr (Context::enabled) extra = context->current();
        return ByteModel{*this, history, extra};
      };
      const auto learn_byte = [&](const auto& model, uint8_t byte) {
        int prefix = 1;
        for (int slot = 7; slot >= 0; slot--) {
          const int bit = (byte >> slot) & 1;
          model.cells(prefix).learn(bit);
          prefix = (prefix << 1) | bit;
        }
      };
      const auto replay_tile = [&](const auto& tile, size_t distance) {
        size_t e = 0;
        for (size_t k = 0; k < tile.span; k++) {
          if (k) {
            const auto implicit = predict_match(history);
            (void)implicit;
          }
          auto byte = window[(position - distance) & window_mask];
          if (e < tile.count && tile.edits[e].index == k) byte ^= tile.edits[e++].delta;
          learn_byte(byte_model(), byte);
          history = (history << 8) | byte;
          advance_match(byte);
          if constexpr (Context::enabled) context->observe(byte);
          if constexpr (!writing) output[i + k] = byte;
        }
        i += tile.span - 1;
      };
      const auto reference_byte = [&](size_t k, size_t distance) {
        return window[(position - distance + (k < distance ? k : k % distance)) & window_mask];
      };
      const auto quote = [&](size_t span, size_t skip = 0) { return copy_ticket.prices->enclosed(i + skip, i + skip + span); };
      if (!copy_ticket.study && !contest.active && guess >= (8 << 8) && n - i >= decltype(patch_tile)::width) {
        const size_t distance = position - match_old;
        const auto tile = patch_tile.template exchange<writing>(guess >> 8, distance, n - i, range_bit, quote,
          [&](size_t k) -> uint8_t {
            const auto expected = k < distance ? reference_byte(k, distance) : input[i + k - distance];
            return input[i + k] ^ expected;
          }, [&](size_t k) { return reference_byte(k, distance); });
        if (tile.send) {
          replay_tile(tile, distance);
          continue;
        }
      }
      if (!copy_ticket.study && !contest.active && guess < (8 << 8) &&
          position >= decltype(witness)::width && n - i >= decltype(witness)::width && witness.offer_at(i)) {
        const auto found = witness.template exchange<writing>(guess, history, input, i, n - i, range_bit,
                                                               quote, reference_byte);
        if (found.tile.send) {
          replay_tile(found.tile, found.distance);
          continue;
        }
      }
      const auto copy_match = [&]<bool learn_literals>(size_t span) {
        for (size_t k = 0; k < span; k++) {
          if (k) {
            remember_head(history);
          }
          const uint8_t byte = window[match_old & window_mask];
          if constexpr (learn_literals) {
            const auto model = byte_model();
            if (contest.sample) {
              const int prediction = (std::min<int64_t>(match_length, 64) << 8) | byte;
              contest.literal_event(model.hit_mass(prediction), true);
            }
            learn_byte(model, byte);
          }
          history = (history << 8) | byte;
          advance_match(byte);
          if constexpr (Context::enabled) context->observe(byte);
          if constexpr (!writing) output[i + k] = byte;
        }
      };
      constexpr size_t width = decltype(spans)::width;
      bool has_span = guess >= (8 << 8) && n - i >= width;
      has_span &= !contest.active;
      int observed_guess = -1;
      uint32_t observed_mass = 0;
      const bool fresh = has_span && match_start == position;
      int startup_slot = -1, startup_byte = -1;
      if constexpr (10 == 4) has_span &= !fresh;
      if constexpr (10 >= 5) {
        if (fresh) {
          startup_slot = spans.startup_slot(position - match_old, guess >> 8);
          startup_byte = guess & 255;
          has_span = spans.allow_start(startup_slot);
        }
      }
      if (has_span) {
        contest.begin(i, position - match_old, guess >> 8, position - match_start);
        has_span = contest.send_span;
      }
      if (contest.active && !has_span) {
        observed_guess = guess & 255;
        if (contest.sample) observed_mass = byte_model().hit_mass(guess);
      }
      if (has_span) {
        const size_t distance = position - match_old;
        size_t actual = 0;
        if constexpr (writing) {
          for (; actual < width; actual++) {
            const uint8_t expected = actual < distance ? window[(match_old + actual) & window_mask]
                                                       : input[i + actual - distance];
            if (input[i + actual] != expected) break;
          }
        }
        const size_t copied = spans.exchange(actual, i, distance, guess >> 8, [&](int chance, int val) {
          return contest.length_bit(chance, range_bit(chance, val));
        });
        if constexpr (10 >= 5) {
          if (startup_slot >= 0) spans.observe_start(startup_slot, copied > 0);
          startup_slot = -1;
        }
        if constexpr (writing) if (copy_ticket.study && copied) copy_ticket.study->record(i + copied, information());
        if (copied) copy_match.template operator()<true>(copied);
        if (copied == width) {
          contest.finish();
          i += width - 1;
          continue;
        }
        if (copied) {
          i += copied;
          remember_head(history);
          guess = (std::min<int64_t>(match_length, 64) << 8) | window[match_old & window_mask];
        }
        if (contest.sample) contest.literal_event(byte_model().hit_mass(guess), false);
        contest.finish();
        exclude_guess = true;
      }
      const auto model = byte_model();
      constexpr uint32_t mass_one = 1 << 24;
      std::array<uint32_t, 8> rejected_mass;
      const int& rejected = guess;
      if (exclude_guess) {
        const uint32_t rejected_byte = 256 | (rejected & 255);
        uint32_t mass = mass_one;
        for (int slot = 0; slot < 8; slot++) {
          const int rejected_bit = (rejected_byte >> slot) & 1;
          const int prefix_shift = slot + 1;
          const int chance = model.cells(rejected_byte >> prefix_shift).chance(guess, rejected_bit);
          mass = (uint64_t{mass} * (rejected_bit ? chance : 4096 - chance)) >> 12;
          rejected_mass[slot] = mass;
        }
      }
      int prefix = 1;
      for (int slot = 7; slot >= 0; slot--) {
        const auto cells = model.cells(prefix);
        const int prediction = (static_cast<uint32_t>(guess) >> slot) & 1;
        const int rejected_bit = prediction;
        int bit;
        if (exclude_guess && rejected >= 0 && slot == 0) {
          bit = rejected_bit ^ 1;
        } else {
          int chance = cells.chance(guess, prediction);
          if (exclude_guess && rejected >= 0) {
            const uint32_t excluded = rejected_mass[slot];
            const uint32_t remaining = mass_one - excluded;
            const uint32_t ones = (static_cast<uint32_t>(chance) << 12) - (rejected_bit ? excluded : 0);
            chance = std::clamp<int>((uint64_t{ones} * 4096 + remaining / 2) / remaining, 1, 4095);
          }
          bit = range_bit(chance, writing ? (input[i] >> slot) & 1 : 0);
        }
        cells.learn(bit);
        prefix = (prefix << 1) | bit;
        if (prediction != bit) guess = -1;
      }
      const auto byte = static_cast<uint8_t>(prefix);
      if constexpr (writing) if (copy_ticket.study) copy_ticket.study->record(i + 1, information());
      if (startup_slot >= 0) spans.observe_start(startup_slot, byte == startup_byte);
      if (observed_guess >= 0) {
        const bool hit = byte == observed_guess;
        if (contest.sample) contest.literal_event(observed_mass, hit);
        if (hit) ++contest.copied;
        if (!hit || contest.copied == width) {
          spans.exchange(contest.copied, contest.start, contest.distance, contest.prefix_length,
                         [&](int chance, int val) { return contest.length_bit(chance, val); });
          contest.finish();
        }
      }
      history = (history << 8) | byte;
      if constexpr (match_enabled) advance_match(byte);
      if constexpr (Context::enabled) context->observe(byte);
      if constexpr (!writing) output[i] = byte;
      if (ticket_allowed) {
        const auto copy = copy_ticket.template exchange<writing>(byte, position, writing ? input + i + 1 : nullptr,
                                                                 n - i - 1, range_bit);
        for (size_t k = 0; k < copy.length; k++) {
          const int implicit = predict_match(history);
          (void)implicit;
          const auto copied = window[(position - copy.distance) & window_mask];
          learn_byte(byte_model(), copied);
          history = (history << 8) | copied;
          advance_match(copied);
          if constexpr (Context::enabled) context->observe(copied);
          if constexpr (!writing) output[i + k + 1] = copied;
        }
        i += copy.length;
      }
    }
    if constexpr (bounded) if (too_long) return {};
    if constexpr (writing) for (int shift = 24; shift >= 0; shift -= 8) output.push_back(lo >> shift);
    return output;
  }

 private:
  struct BitCells {
    uint32_t &plain, &last, &pairs;
    uint32_t &deep;
    uint32_t *extra;
    uint32_t tag2, tag4;
    SuffixProbabilities::Node three{}, six{};

    static uint32_t tagged(uint32_t cell, uint32_t tag) {
      return cell >> 18 == tag ? cell : 0;
    }

    int base_chance() const {
      int p = combine(combine(combine(2048, plain), last), tagged(pairs, tag2));
      if (three.cell) p = combine(p, tagged(*three.cell, three.tag));
      p = combine(p, tagged(deep, tag4));
      if (six.cell) p = combine(p, tagged(*six.cell, six.tag));
      if (extra) p += (combine(p, *extra) - p) / 4;
      return p;
    }

    static int prediction_weight(int guess) {
      return std::min(3968, 1024 + ((guess >> 8) - 4) * 128);
    }

    static int add_prediction(int p, int weight, int prediction) {
      return p + ((((prediction ? 4095 : 1) - p) * weight) >> 12);
    }

    int chance(int guess, int prediction) const {
      int p = base_chance();
      if (guess >= 0) p = add_prediction(p, prediction_weight(guess), prediction);
      return std::clamp(p, 1, 4095);
    }

    void learn(int bit) const {
      plain = update(plain, bit);
      last = update(last, bit);
      pairs = (tag2 << 18) | update(tagged(pairs, tag2), bit);
      deep = (tag4 << 18) | update(tagged(deep, tag4), bit);
      if (three.cell) *three.cell = (three.tag << 18) | update(tagged(*three.cell, three.tag), bit);
      if (six.cell) *six.cell = (six.tag << 18) | update(tagged(*six.cell, six.tag), bit);
      if (extra) *extra = update(*extra, bit);
    }
  };

  struct ByteModel {
    RangeState &state;
    uint32_t h1, h2, h4;
    uint32_t *extra;
    uint64_t h3 = 0, h6 = 0;

    ByteModel(RangeState &owner, uint32_t history, uint32_t *plane)
        : state(owner), h1(history & 65535), h2((h1 ^ (h1 >> 7)) * 0x7feb352dU),
          h4((history ^ (history >> 15)) * 0x846ca68bU), extra(plane) {
      if (state.suffixes) {
        h3 = SuffixProbabilities::key(history & 0xffffff);
        h6 = SuffixProbabilities::key(state.suffixes->history & 0xffffffffffffULL);
      }
    }

    BitCells cells(uint32_t prefix) const {
      const uint32_t node = prefix;
      BitCells result{state.plain[prefix], state.last[((h1 & 255) << 8) | node],
              state.pairs[((h2 & 4095) << 8) | node], state.deep[((h4 & 16383) << 8) | node],
              extra ? extra + prefix : nullptr, h2 >> 18, h4 >> 18};
      if (state.suffixes) {
        result.three = SuffixProbabilities::node(state.suffixes->three, h3, prefix);
        result.six = SuffixProbabilities::node(state.suffixes->six, h6, prefix);
      }
      return result;
    }

    uint32_t hit_mass(int guess) const {
      const uint32_t path = 256 | (guess & 255);
      uint32_t mass = 1U << 24;
      for (int slot = 7; slot >= 0; slot--) {
        const int bit = (path >> slot) & 1;
        const auto p = cells(path >> (slot + 1)).chance(guess, bit);
        mass = (uint64_t{mass} * (bit ? p : 4096 - p)) >> 12;
      }
      return mass;
    }
  };
  static constexpr auto mix = [] {
    std::array<int, 64> weights{};
    for (int n = 0; n < 64; n++) weights[n] = n * 256 / (n + 5);
    return weights;
  }();
  static constexpr int64_t window_mask = (1U << history_bits) - 1;

  static int combine(int p, uint32_t cell) {
    const uint32_t n = cell & 63;
    if (!n) return p;
    return p + (((static_cast<int>(cell >> 6 & 4095) - p) * mix[n]) >> 8);
  }

  static uint32_t update(uint32_t cell, int bit) {
    const int n = cell & 63;
    const int p = n ? (cell >> 6) & 4095 : 2048;
    const int step = 2 + (n >= 3) + (n >= 9) + (n >= 21) + (n >= 45);
    const int error = (bit ? 4095 : 1) - p;
    const int magnitude = error < 0 ? -error : error;
    const int change = (magnitude + (1 << step) - 1) >> step;
    return ((p + (error < 0 ? -change : change)) << 6) | std::min(n + 1, 63);
  }

  static uint32_t head_slot(uint32_t key) {
    return ((key ^ (key >> 13)) * 0x9e3779b1U) >> (32 - head_bits);
  }

  int64_t remember_head(uint32_t key) {
    const uint32_t index = head_slot(key);
    const int64_t found = static_cast<int64_t>(heads[index]) - 1;
    heads[index] = position + 1;
    return found;
  }

  bool usable_head(int64_t found) const {
    return found >= 4 && position - found < window_mask + 1 - 64;
  }

  int suffix(int64_t found) const {
    int run = 0;
    while (run < 64 && run < found && window[(position - run - 1) & window_mask] ==
                                      window[(found - run - 1) & window_mask]) run++;
    return run;
  }

  void track(int64_t found, int run) {
    match_old = found;
    match_length = run;
    match_start = position;
  }

  int predict_match(uint32_t key) {
    const int64_t found = remember_head(key);
    if (match_old < 0 && usable_head(found)) {
      const int run = suffix(found);
      if (run >= 4) track(found, run);
    }
    if (match_old < 0) return -1;
    return (std::min<int64_t>(match_length, 64) << 8) | window[match_old & window_mask];
  }

  void advance_match(uint8_t byte) {
    if (suffixes) suffixes->history = (suffixes->history << 8) | byte;
    if (match_old >= 0) {
      if (window[match_old & window_mask] != byte) match_old = -1;
      else {
        match_old++;
        match_length++;
      }
    }
    window[position++ & window_mask] = byte;
    if (!copy_ticket.study) copy_ticket.remember(history, position);
  }
};
