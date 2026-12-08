#pragma once

#include "record_planes.h"

namespace taiji::raster {
using column::View;
using column::Bytes;

inline unsigned sample(View raw, size_t i, bool big) {
  const size_t low = 2 * i + big;
  return raw[low] | (unsigned(raw[low ^ 1]) << 8);
}

inline unsigned distance(int a, int b) {
  const unsigned d = static_cast<uint16_t>(a-b);
  return std::min(d,65536U-d);
}

inline unsigned edge_prediction(unsigned left, unsigned above, unsigned above_left) {
  return std::clamp(int(left) + int(above) - int(above_left),
                    int(std::min(left, above)), int(std::max(left, above)));
}

struct Layout { unsigned stride; bool big; };

inline Layout discover(View raw) {
  const size_t words = raw.size() / 2;
  const size_t max_stride = std::min<size_t>(4096, words / 4);
  std::vector<unsigned> values(words);
  std::array<uint64_t,2> order{};
  const size_t step = std::max<size_t>(1,words / 2048);
  for (size_t i=1; i<words; i+=step)
    for (unsigned b=0; b<2; ++b) order[b] += distance(sample(raw,i,b),sample(raw,i-1,b));
  const bool big = order[1] < order[0];
  for (size_t i=0; i<words; ++i) values[i]=sample(raw,i,big);
  std::array<size_t,2048> indices{};
  uint32_t state=51479;
  for (auto& i : indices) {
    state=1664525U*state+1013904223U;
    i=max_stride + 1 + ((uint64_t{state}*(words-max_stride-1)) >> 32);
  }
  unsigned stride=1;
  uint64_t best=UINT64_MAX;
  for (unsigned s=8; s<=max_stride; ++s) {
    uint64_t cost=0;
    for (auto i : indices) {
      const auto guess=edge_prediction(values[i-1],values[i-s],values[i-s-1]);
      cost+=std::bit_width(distance(values[i],guess));
    }
    if (cost < best) { best=cost; stride=s; }
  }
  return {stride,big};
}

struct Bias {
  int total = 0;
  unsigned samples = 0;

  int correction() const {
    if (!samples) return 0;
    return std::clamp(total / int(samples + 2), -512, 512);
  }

  void observe(int error) {
    if (samples == 64) {
      total /= 2;
      samples /= 2;
    }
    total += std::clamp(error, -1024, 1024);
    ++samples;
  }
};

inline int gradient_bin(int delta) {
  const int level = std::min<int>(4, (std::bit_width(unsigned(std::abs(delta))) + 1) / 2);
  return delta < 0 ? -level : level;
}

template<bool decode>
Bytes transform(View input, Layout layout, bool adaptive, bool corrected = false) {
  const size_t words = input.size()/2;
  if (!layout.stride || layout.stride>4096) throw std::runtime_error("invalid raster stride");
  Bytes out(input.size());
  std::vector<uint16_t> last_row(layout.stride);
  std::array<std::array<unsigned,3>,64> losses{};
  std::array<Bias, 729> biases{};
  unsigned left=0, above_left=0;
  size_t x=0;
  for (size_t i=0; i<words; ++i) {
    const unsigned above=last_row[x];
    const unsigned edge=edge_prediction(left,above,above_left);
    const unsigned h=std::min<unsigned>(7,std::bit_width(distance(left,above_left)));
    const unsigned v=std::min<unsigned>(7,std::bit_width(distance(above,above_left)));
    auto& costs=losses[8*h+v];
    const std::array<unsigned,3> guesses{edge,left,above};
    const unsigned which=adaptive ? std::min_element(costs.begin(),costs.end())-costs.begin() : 0;
    const unsigned baseline=i<layout.stride ? left : guesses[which];
    unsigned prediction = baseline;
    int direction = 1;
    Bias* bias = nullptr;
    if (corrected && i >= layout.stride) {
      const unsigned right = x + 1 < layout.stride ? last_row[x+1] : above;
      const int a = gradient_bin(int(left) - int(above_left));
      const int b = gradient_bin(int(above) - int(above_left));
      const int c = gradient_bin(int(right) - int(above));
      direction = (a ? a : b ? b : c) < 0 ? -1 : 1;
      const int key = 364 + direction * (81*a + 9*b + c);
      bias = &biases[key];
      prediction = std::clamp(int(baseline) + direction * bias->correction(), 0, 65535);
    }
    unsigned value;
    if constexpr (decode) {
      const unsigned z=input[i] | (unsigned(input[words+i])<<8);
      value=static_cast<uint16_t>(prediction+((z&1) ? -int((z+1)/2) : int(z/2)));
      const size_t low=2*i+layout.big;
      out[low]=uint8_t(value);
      out[low^1]=uint8_t(value>>8);
    } else {
      value=sample(input,i,layout.big);
      const int e=int(static_cast<uint16_t>(value-prediction+32768))-32768;
      const unsigned z=e<0 ? -2*e-1 : 2*e;
      out[i]=uint8_t(z);
      out[words+i]=uint8_t(z>>8);
    }
    if (bias) bias->observe(direction * (int(value) - int(baseline)));
    if (adaptive) for (size_t k=0; k<guesses.size(); ++k)
      costs[k]=costs[k]-(costs[k]>>5)+std::min(4095U,distance(value,guesses[k]));
    above_left=above;
    left=value;
    last_row[x]=value;
    if (++x==layout.stride) x=0;
  }
  if (input.size()%2) out.back()=input.back();
  return out;
}
template<bool encode>
Bytes code_errors(View input, size_t size, unsigned stride) {
  if (!stride || stride > 4096) throw std::runtime_error("invalid residual stride");
  Bytes out;
  if constexpr (!encode) out.resize(size);
  column::BinaryRange<encode> code(input,out);
  const size_t words=size/2;
  using Model=std::array<column::Counts,136>;
  std::array<Model,17> global{};
  std::vector<Model> local(17*8*4);
  std::vector<unsigned> row(stride);
  unsigned last=0, average=0, x=0;
  for (size_t i=0; i<words; ++i) {
    const unsigned above=row[x];
    const unsigned scale=std::bit_width((average/16 + last + above)/3);
    const unsigned near=std::min<unsigned>(7,std::bit_width(last)/2);
    const unsigned far=std::min<unsigned>(3,std::bit_width(above)/3);
    auto& prior=global[scale];
    auto& model=local[(8*scale+near)*4+far];
    const auto exchange=[&](unsigned slot, bool actual) {
      const bool bit=code(model[slot].predict(prior[slot].predict(2048,2),16),actual);
      prior[slot].observe(bit);
      model[slot].observe(bit);
      return bit;
    };
    unsigned target=1;
    if constexpr (encode) target+=input[i] | (unsigned(input[words+i])<<8);
    unsigned width=0;
    while (width<16 && exchange(width,target>=(2U<<width))) ++width;
    unsigned value=1U<<width;
    if (width<16) {
      const unsigned base=16+width*(width-1)/2;
      for (unsigned j=0;j<width;++j) {
        const unsigned mask=1U<<(width-1-j);
        if (exchange(base+j,target&mask)) value|=mask;
      }
    }
    last=value-1;
    if constexpr (!encode) {
      out[i]=uint8_t(last);
      out[words+i]=uint8_t(last>>8);
    }
    row[x]=last;
    if (++x==stride) x=0;
    average=average-((average+8)/16)+std::min(last,65535U);
  }
  if (size%2) {
    unsigned tail=0;
    for (unsigned mask=128; mask; mask>>=1) {
      bool bit=false;
      if constexpr (encode) bit=input.back()&mask;
      if (code(2048,bit)) tail|=mask;
    }
    if constexpr (!encode) out.back()=uint8_t(tail);
  }
  code.finish();
  return out;
}
}  // namespace taiji::raster
