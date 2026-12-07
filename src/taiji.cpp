#include "numeric_range_blocks.h"

#include <iostream>
#include <memory>
#include <string_view>

namespace {
constexpr size_t block_bytes = 32U << 20;
constexpr std::array<uint8_t, 4> legacy_tag{'T', 'J', 'S', 1};
constexpr std::array<uint8_t, 4> tag{'T', 'J', 'S', 3};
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

void compress() {
  write(tag);
  auto storage = std::make_unique_for_overwrite<uint8_t[]>(block_bytes);
  std::span<uint8_t> block(storage.get(), block_bytes);
  do {
    std::cin.read(reinterpret_cast<char*>(block.data()), block.size());
    const size_t size = std::cin.gcount();
    if (std::cin.bad() || (std::cin.fail() && !std::cin.eof())) throw std::runtime_error("input read failed");
    if (!size) break;
    const auto input = std::span(block).first(size);
    if (taiji::numeric::prefer_numeric(input)) {
      auto packet = taiji::numeric::pack(input);
      write_length(packet.size());
      write(packet);
      continue;
    }
    const auto frame = exchange_range_bytes(input);
    write_length(inner_tag.size() + frame.size());
    write(inner_tag);
    write(frame);
  } while (!std::cin.eof());
  write_length(0);
}

void decompress() {
  std::array<uint8_t, 4> header{};
  read(header);
  if (header != tag && header != legacy_tag) throw std::runtime_error("incorrect stream format");
  const bool numeric_allowed = header == tag;
  bool short_block = false;
  for (;;) {
    read(header);
    const size_t size = RangeState::read_word(header.data());
    if (!size) break;
    if (short_block || size < inner_tag.size() + 8 || size > 2 * block_bytes + 128)
      throw std::runtime_error("invalid block length");
    std::vector<uint8_t> frame(size);
    read(frame);
    if (numeric_allowed && !std::memcmp(frame.data(), "TLB1", 4)) {
      auto raw = taiji::numeric::unpack(frame);
      write(raw);
      short_block = raw.size() < block_bytes;
      continue;
    }
    const auto body = std::span(frame).subspan(inner_tag.size());
    const size_t restored = RangeState::read_word(body.data());
    if (!std::equal(inner_tag.begin(), inner_tag.end(), frame.begin()) || !restored || restored > block_bytes)
      throw std::runtime_error("invalid block frame");
    write(exchange_range_bytes<false>(body));
    short_block = restored < block_bytes;
  }
  if (std::cin.get() != std::char_traits<char>::eof() || std::cin.bad())
    throw std::runtime_error("trailing data");
}
}  // namespace

int main(int argc, char** argv) {
  std::ios::sync_with_stdio(false);
  std::cin.tie(nullptr);
  if (argc != 2) return 2;
  try {
    const std::string_view operation = argv[1];
    if (operation == "compress") compress();
    else if (operation == "decompress") decompress();
    else return 2;
    std::cout.flush();
    return !std::cout;
  } catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 2;
  }
}
