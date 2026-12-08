#pragma once

#include "bit_mixer.h"

namespace taiji::mix {
template<size_t N>
struct SymbolWindow {
  std::array<uint8_t, N> ring{};
  std::array<unsigned, 256> count{};
  std::array<unsigned, 33> cumulative{};
  size_t next = 0, used = 0;

  void push(uint8_t c) {
    if (used == N) --count[ring[next]];
    else ++used;
    ring[next] = c;
    ++count[c];
    next = (next + 1) % N;
  }

  void prepare(const std::array<uint8_t, 256>& symbols) {
    for (size_t i = 0; i < 32; ++i)
      cumulative[i+1] = cumulative[i] + count[symbols[i]];
  }

  unsigned mass(unsigned endpoint) const {
    if (endpoint <= 32) return endpoint + 64 * cumulative[endpoint];
    return endpoint + 64*cumulative[32] + 64*(unsigned(used)-cumulative[32])*(endpoint-32)/224;
  }

  unsigned split(unsigned low, unsigned cut, unsigned high) const {
    const unsigned total = mass(high) - mass(low);
    return static_cast<unsigned>((4096ULL * (mass(high)-mass(cut)) + total/2) / total);
  }

  unsigned repeats(uint8_t c) const { return (4096*count[c]+2048)/(used+1); }
};

class RankMixer {
  SymbolWindow<64> recent;
  SymbolWindow<512> region;
  std::array<Weights<4>, 4*65> weights;
  std::array<int, 65> moving;
  std::array<std::array<unsigned, 3>, 4*65> reliability;
  unsigned version;

public:
  explicit RankMixer(unsigned model) : version(model) {
    weights.fill({{160, 40, 40, 16}});
    moving.fill(2048);
    reliability.fill({21846, 21845, 21845});
  }

  void push(uint8_t symbol) { recent.push(symbol); region.push(symbol); }

  void prepare(const std::array<uint8_t, 256>& symbols) {
    recent.prepare(symbols);
    region.prepare(symbols);
  }

  template<class Exchange>
  bool predict(unsigned slot, unsigned run, unsigned base, unsigned short_p, unsigned long_p,
               bool actual, Exchange& exchange) {
    static const LogOdds odds;
    const auto feature = [&](int p) { return odds.stretch[std::clamp(p, 1, 4095)]; };
    const std::array<int, 4> features{feature(base), feature(short_p), feature(long_p), feature(moving[slot])};
    const unsigned ctx = 4*slot + std::min<unsigned>(3, std::bit_width(run));
    auto& w = weights[ctx];
    const auto probability = [&](const Weights<4>& model) {
      const int score = std::clamp(model.predict(features), -LogOdds::LIMIT, LogOdds::LIMIT);
      return odds.squash[score+LogOdds::LIMIT];
    };
    const unsigned learned = probability(w);
    unsigned p = learned;
    auto& shares = reliability[ctx];
    std::array<unsigned, 3> forecasts{};
    if (version == 6) {
      static constexpr Weights<4> fixed{{160, 40, 40, 16}};
      forecasts = {base, probability(fixed), learned};
      p = (std::inner_product(shares.begin(), shares.end(), forecasts.begin(), 0U) + 32768) >> 16;
    }
    const bool result = exchange(p, actual);
    const int target = result ? 4096 : 0;
    if (version >= 5) w.observe(features, target - int(learned));
    if (version == 6) {
      std::array<uint32_t, 3> evidence;
      for (size_t j = 0; j < 3; ++j)
        evidence[j] = shares[j] * (result ? forecasts[j] : 4096-forecasts[j]);
      const unsigned total = std::accumulate(evidence.begin(), evidence.end(), 0U);
      // Reserve a small common share so that a predictor can recover after a change of context.
      shares[0] = 21 + unsigned((uint64_t(evidence[0])*65472) / total);
      shares[1] = 21 + unsigned((uint64_t(evidence[1])*65472) / total);
      shares[2] = 65536 - shares[0] - shares[1];
    }
    moving[slot] += (target-moving[slot]) / 16;
    return result;
  }

  template<class Exchange>
  bool repeat(uint8_t last, unsigned run, unsigned base, bool actual, Exchange& exchange) {
    return predict(64, run, base, recent.repeats(last), region.repeats(last), actual, exchange);
  }

  template<class Exchange>
  bool rank(unsigned slot, unsigned run, unsigned base, unsigned low, unsigned cut, unsigned high,
            bool actual, Exchange& exchange) {
    return predict(slot, run, base, recent.split(low,cut,high), region.split(low,cut,high), actual, exchange);
  }
};
}  // namespace taiji::mix
