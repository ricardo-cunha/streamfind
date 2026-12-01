#include "readers/reader_sciex_polarity.hpp"

#include <stdexcept>
#include <vector>

namespace mass_spec::reader::sciex::tests
{
void require(const bool condition, const char *message)
{
  if (!condition)
    throw std::runtime_error(message);
}
}

int main()
{
  using mass_spec::reader::sciex::detail::polarity_from_experiment_header;
  using mass_spec::reader::sciex::tests::require;

  std::vector<std::uint8_t> positive(88, 0);
  require(polarity_from_experiment_header(positive) == 1,
          "WIFF positive mode code did not map to +1.");

  auto negative = positive;
  negative[86] = 1;
  require(polarity_from_experiment_header(negative) == -1,
          "WIFF negative mode code did not map to -1.");

  auto unsupported = positive;
  unsupported[86] = 2;
  require(polarity_from_experiment_header(unsupported) == 0,
          "Unknown WIFF mode code did not remain unknown.");
  require(polarity_from_experiment_header(std::vector<std::uint8_t>(87, 0)) == 0,
          "Truncated WIFF experiment header did not remain unknown.");
  return 0;
}
