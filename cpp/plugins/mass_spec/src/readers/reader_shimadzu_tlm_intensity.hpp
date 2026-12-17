#pragma once

#include <cstdint>

namespace mass_spec::reader::shimadzu_lcd::detail
{
// The most significant bit of the TLM intensity word is a flag. Including
// it in the intensity creates a discontinuity of 2^31 within a peak.
constexpr std::uint32_t tlm_intensity(const std::uint32_t word)
{
  return word & 0x7fffffffu;
}
}
