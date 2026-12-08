#include "numeric_range_blocks.h"
#include "ratio_blocks.h"

#include <iostream>
#include <memory>
#include <string_view>
#ifdef _WIN32
#include <cstdio>
#include <fcntl.h>
#include <io.h>
#endif

namespace {
constexpr size_t block_bytes = 32U << 20;
constexpr std::array<uint8_t, 4> legacy_tag{'T', 'J', 'S', 1};
constexpr std::array<uint8_t, 4> tag{'T', 'J', 'S', 3};
constexpr std::array<uint8_t, 4> order_tag{'T', 'J', 'S', 5};
constexpr std::array<uint8_t, 4> context_tag{'T', 'J', 'S', 7};
constexpr std::array<uint8_t, 4> ratio_tag{'T', 'J', 'S', 9};
constexpr uint32_t backward = 1u << 31;
constexpr auto inner_tag = range_frame_tag();

void write(std::span<const uint8_t> data) {
  std::cout.write(reinterpret_cast<const char*>(data.data()), data.size());
  if (!std::cout) throw std::runtime_error("short write");
}

void read(std::span<uint8_t> data) {
  if (!std::cin.read(reinterpret_cast<char*>(data.data()), data.size()))
    throw std::runtime_error("short read");
}

void write_length(uint32_t size) {
  const std::array<uint8_t, 4> header{uint8_t(size >> 24), uint8_t(size >> 16), uint8_t(size >> 8), uint8_t(size)};
  write(header);
}

std::vector<uint8_t> pack_block(std::span<const uint8_t> input, bool extended) {
  if (taiji::numeric::prefer_numeric(input)) return taiji::numeric::pack(input);
  auto frame = exchange_range_bytes(input, extended);
  frame.insert(frame.begin(), inner_tag.begin(), inner_tag.end());
  return frame;
}

void compress(bool try_orders, bool extended = false, bool ratio = false) {
  const auto format = ratio ? ratio_tag : extended ? context_tag : try_orders ? order_tag : tag;
  write(format);
  auto storage = std::make_unique_for_overwrite<uint8_t[]>(block_bytes);
  std::span<uint8_t> block(storage.get(), block_bytes);
  do {
    std::cin.read(reinterpret_cast<char*>(block.data()), block.size());
    const size_t size = std::cin.gcount();
    if (std::cin.bad() || (std::cin.fail() && !std::cin.eof())) throw std::runtime_error("input read failed");
    if (!size) break;
    const auto input = std::span(block).first(size);
    auto best = pack_block(input, extended);
    uint32_t mode = 0;
    if (try_orders && size > 1) {
      std::reverse(input.begin(), input.end());
      auto other = pack_block(input, extended);
      if (other.size() < best.size()) {
        best.swap(other);
        mode = backward;
      }
      if (ratio) std::reverse(input.begin(), input.end());
    }
    if (ratio) taiji::ratio::compete(input, best, mode);
    write_length(mode | static_cast<uint32_t>(best.size()));
    write(best);
  } while (!std::cin.eof());
  write_length(0);
}

void decompress() {
  std::array<uint8_t, 4> header{};
  read(header);
  const bool extended = header == context_tag;
  const bool ratio = header == ratio_tag;
  const bool ordered = header == order_tag || extended || ratio;
  if (!ordered && header != tag && header != legacy_tag) throw std::runtime_error("incorrect stream format");
  const bool numeric_allowed = header != legacy_tag;
  bool short_block = false;
  for (;;) {
    read(header);
    const uint32_t word = RangeState::read_word(header.data());
    if (!word) break;
    const bool reversed = ordered && (word & backward);
    const size_t size = reversed ? word & ~backward : word;
    if (short_block || size < inner_tag.size() + 8 || size > 2 * block_bytes + 128)
      throw std::runtime_error("invalid block length");
    std::vector<uint8_t> frame(size);
    read(frame);
    std::vector<uint8_t> raw;
    if (ratio && !std::memcmp(frame.data(), "TJT", 3)) {
      raw = taiji::ratio::unpack_text(frame);
    } else if (ratio && !std::memcmp(frame.data(), "TJG", 3)) {
      raw = taiji::ratio::unpack_raster(frame);
    } else if (ratio && !std::memcmp(frame.data(), "TJP", 3)) {
      raw = taiji::ratio::unpack_fields(frame);
    } else if (ratio && !std::memcmp(frame.data(), "TJB", 3)) {
      raw = taiji::column::restore(frame);
    } else if (ratio && !std::memcmp(frame.data(), "TJX", 3)) {
      raw = taiji::ratio::unpack_xz(frame);
    } else if (numeric_allowed && !std::memcmp(frame.data(), "TLB1", 4)) {
      raw = taiji::numeric::unpack(frame);
    } else {
      const auto body = std::span(frame).subspan(inner_tag.size());
      const size_t restored = RangeState::read_word(body.data());
      if (!std::equal(inner_tag.begin(), inner_tag.end(), frame.begin()) || !restored || restored > block_bytes)
        throw std::runtime_error("invalid block frame");
      raw = exchange_range_bytes<false>(body, extended);
    }
    if (reversed) std::reverse(raw.begin(), raw.end());
    write(raw);
    short_block = raw.size() < block_bytes;
  }
  if (std::cin.get() != std::char_traits<char>::eof() || std::cin.bad())
    throw std::runtime_error("trailing data");
}
}  // namespace

int main(int argc, char** argv) {
#ifdef _WIN32
  if (_setmode(_fileno(stdin), _O_BINARY) == -1 || _setmode(_fileno(stdout), _O_BINARY) == -1) {
    std::cerr << "cannot open standard streams in binary mode\n";
    return 2;
  }
#endif
  std::ios::sync_with_stdio(false);
  std::cin.tie(nullptr);
  if (argc != 2) return 2;
  try {
    const std::string_view operation = argv[1];
    if (operation == "--version") std::cout << "Taiji 1.4.0-dev\n";
    else if (operation == "compress") compress(false);
    else if (operation == "compress-bidir") compress(true);
    else if (operation == "compress-context") compress(true, true);
    else if (operation == "compress-ratio") compress(true, false, true);
    else if (operation == "decompress") decompress();
    else return 2;
    std::cout.flush();
    return !std::cout;
  } catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 2;
  }
}
