#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>

template<int Mode>
struct RangeSpanLengths {
  static_assert(1 <= Mode && Mode <= 10);
  static constexpr size_t width = 16;

  size_t previous_end = 0;
  size_t previous_distance = 0;
  bool previous_full = false;
  std::array<int, 24> pooled{};
  std::array<std::array<int, 17>, 8> local{};
  std::array<int, 16> startup_probability{};
  std::array<uint8_t, 16> startup_observations{};
  using EventCounts = std::array<int, 3>;
  std::array<EventCounts, 4> event_pooled{};
  std::array<EventCounts, 8> event_local{};

  static int startup_slot(size_t distance, int prefix_length) {
    return 4 * distance_band(distance) + suffix_band(prefix_length);
  }

  bool allow_start(int slot) const {
    return startup_observations[slot] >= 8 && startup_probability[slot] >= 3072;
  }

  void observe_start(int slot, bool hit) {
    auto& p = startup_probability[slot];
    learn(p, p ? p : 2048, hit);
    if (startup_observations[slot] < 8) ++startup_observations[slot];
  }

  template<typename RangeBit>
  size_t exchange(size_t actual, size_t position, size_t distance, int prefix_length, RangeBit range_bit) {
    const int continuation = previous_full && previous_end == position && previous_distance == distance;
    const int group = 2 * distance_band(distance) + continuation;
    const auto code = [&](int& state, int node, bool exact, int prior) {
      const int p = state ? state : prior;
      auto& cell = local[group][node];
      const int chance = Mode >= 3 && cell ? (p + cell) / 2 : p;
      const int bit = range_bit(chance, exact);
      learn(state, p, bit);
      if constexpr (Mode >= 3) learn(cell, cell ? cell : p, bit);
      return bit;
    };
    const int suffix_group = suffix_band(prefix_length);
    const auto partial = [&] {
      size_t branch = 1;
      for (size_t half = width / 2, depth = 0; half; half /= 2, depth++) {
        const bool forced = Mode >= 6 && half == 1 && branch == width / 2;
        const int bit = forced ? 1 : code(pooled[Mode == 1 ? depth : branch], branch, (actual & half) != 0, 2048);
        branch = 2 * branch + bit;
      }
      return branch - width;
    };
    size_t copied = width;
    if constexpr (Mode == 7) {
      const int event = classify(actual, suffix_group, group, range_bit);
      if (event == 0) copied = 0;
      if (event == 1) copied = partial();
    } else if ((Mode == 6 || Mode >= 8) && code(pooled[20 + suffix_group], 16, actual == 0, 2048)) {
      copied = 0;
    } else if (!code(pooled[16 + suffix_group], 0, actual == width, 3072)) {
      copied = partial();
    }
    previous_end = position + copied;
    previous_distance = distance;
    previous_full = copied == width;
    return copied;
  }

 private:
  template<typename RangeBit>
  int classify(size_t actual, int suffix, int group, RangeBit range_bit) {
    auto& wide = event_pooled[suffix];
    auto& narrow = event_local[group];
    const int pooled_sum = wide[0] + wide[1] + wide[2] + 3;
    EventCounts weights{};
    for (int k = 0; k < 3; k++) weights[k] = pooled_sum * narrow[k] + 16 * (wide[k] + 1);
    const int first = std::max_element(weights.begin(), weights.end()) - weights.begin();
    const int low = first == 0 ? 1 : 0;
    const int high = 3 - first - low;
    const int label = actual == 0 ? 0 : actual == width ? 2 : 1;
    const auto probability = [](int count, int total) {
      return std::clamp((4096 * count + total / 2) / total, 1, 4095);
    };
    const int rest = weights[low] + weights[high];
    const int event = range_bit(probability(weights[first], rest + weights[first]), label == first) ? first
                    : range_bit(probability(weights[low], rest), label == low) ? low : high;
    count_event(wide, event);
    count_event(narrow, event);
    return event;
  }

  static void count_event(EventCounts& counts, int event) {
    ++counts[event];
    if (counts[0] + counts[1] + counts[2] >= 128) for (auto& count : counts) count /= 2;
  }

  static int distance_band(size_t distance) {
    return (distance >= 256) + (distance >= 4096) + (distance >= 65536);
  }

  static int suffix_band(int prefix_length) {
    return (prefix_length >= 16) + (prefix_length >= 32) + (prefix_length >= 64);
  }

  static void learn(int& state, int p, int bit) {
    state = bit ? p + ((4095 - p + 15) >> 4) : p - ((p - 1 + 15) >> 4);
  }
};
