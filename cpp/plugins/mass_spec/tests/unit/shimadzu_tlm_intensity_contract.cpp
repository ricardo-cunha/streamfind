#include "readers/reader_shimadzu_tlm_intensity.hpp"

using mass_spec::reader::shimadzu_lcd::detail::tlm_intensity;

static_assert(tlm_intensity(0u) == 0u);
static_assert(tlm_intensity(14817984u) == 14817984u);
static_assert(tlm_intensity(0x81158f7du) == 18190205u);
static_assert(tlm_intensity(0x81312d00u) == 20000000u);

int main() {}
