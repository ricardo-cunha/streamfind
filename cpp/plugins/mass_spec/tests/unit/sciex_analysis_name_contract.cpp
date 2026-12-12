#include "readers/reader_sciex_analysis_name.hpp"

#include <stdexcept>
#include <string>
#include <vector>

namespace mass_spec::reader::sciex::tests
{
void require(const bool condition, const char *message)
{
  if (!condition)
    throw std::runtime_error(message);
}

std::vector<std::uint8_t> utf16le_fields(const std::vector<std::string> &fields)
{
  std::vector<std::uint8_t> bytes;
  for (const auto &field : fields)
  {
    for (const unsigned char character : field)
    {
      bytes.push_back(character);
      bytes.push_back(0);
    }
    bytes.insert(bytes.end(), {0, 0});
  }
  return bytes;
}
}

int main()
{
  using mass_spec::reader::sciex::detail::analysis_name_from_dabe_data;
  using mass_spec::reader::sciex::tests::require;
  using mass_spec::reader::sciex::tests::utf16le_fields;

  const auto numeric_name = analysis_name_from_dabe_data(
      utf16le_fields({"d", "1", "D:\\data\\run.wiff", "method.msm"}));
  require(numeric_name == "1", "Single-character vial label was not retained.");

  const auto quoted_name = analysis_name_from_dabe_data(
      utf16le_fields({"d", "  \"261203-86 :1.000\"  ", "method.msm"}));
  require(quoted_name == "261203-86 :1.000",
          "Quoted vial label was not trimmed correctly.");

  require(!analysis_name_from_dabe_data(
               utf16le_fields({"d", "", "D:\\data\\run.wiff", "method.msm"}))
               .has_value(),
          "A WIFF or method path was used when the vial label was empty.");
  require(!analysis_name_from_dabe_data(
               utf16le_fields({"prefix", "method.msm"}))
               .has_value(),
          "A method name was accepted without the DABE vial-label marker.");
  return 0;
}
