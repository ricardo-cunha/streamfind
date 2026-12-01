#ifndef STREAMFIND_MASS_SPEC_READER_SCIEX_POLARITY_HPP
#define STREAMFIND_MASS_SPEC_READER_SCIEX_POLARITY_HPP

#include <cstddef>
#include <cstdint>
#include <vector>

namespace mass_spec::reader::sciex::detail
{
// WIFF ExperimentHeader stores its ion-mode code as a little-endian uint16 at
// byte 86: 0 is positive and 1 is negative. Return zero for truncated or
// unrecognized headers so callers preserve unknown polarity instead of guess.
inline int polarity_from_experiment_header(const std::vector<std::uint8_t> &bytes) noexcept
{
  constexpr std::size_t polarity_offset = 86;
  if (bytes.size() < polarity_offset + sizeof(std::uint16_t))
    return 0;

  const auto code = static_cast<std::uint16_t>(bytes[polarity_offset]) |
                    static_cast<std::uint16_t>(bytes[polarity_offset + 1] << 8);
  if (code == 0)
    return 1;
  if (code == 1)
    return -1;
  return 0;
}
}

#endif
