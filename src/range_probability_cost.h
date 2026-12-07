#pragma once

#include <array>
#include <bit>
#include <cstdint>

inline int range_mass_cost_q8(uint32_t mass) {
  if (mass >= 1U << 24) return 0;
  if (!mass) return 24 * 256;
  constexpr std::array<int, 17> log{256, 234, 212, 193, 174, 156, 138, 122, 106, 91, 77, 63, 49, 36, 24, 12, 0};
  const int shift = 24 - std::bit_width(mass);
  const uint32_t norm = mass << shift;
  const int bin = (norm >> 19) - 16;
  const int fraction = norm & ((1U << 19) - 1);
  return 256 * shift + log[bin] - ((log[bin] - log[bin + 1]) * fraction >> 19);
}
