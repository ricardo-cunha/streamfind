#ifndef STREAMFIND_MASS_SPEC_READER_SCIEX_ANALYSIS_NAME_HPP
#define STREAMFIND_MASS_SPEC_READER_SCIEX_ANALYSIS_NAME_HPP

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace mass_spec::reader::sciex::detail
{
inline std::optional<std::string> analysis_name_from_dabe_data(
    const std::vector<std::uint8_t> &bytes)
{
  std::vector<std::string> fields;
  std::string field;
  for (std::size_t offset = 0; offset + 1 < bytes.size(); offset += 2)
  {
    const auto character = bytes[offset];
    if (bytes[offset + 1] == 0 && character >= 32 && character <= 126)
    {
      field.push_back(static_cast<char>(character));
      continue;
    }
    if (!field.empty())
      fields.push_back(std::move(field));
    field.clear();
  }
  if (!field.empty())
    fields.push_back(std::move(field));

  // SampleDABE/DATA stores a one-character "d" marker followed by the vial
  // label. Read that field by position so later acquisition-method and WIFF
  // paths can never be mistaken for the analysis name.
  if (fields.size() < 2 || fields.front() != "d")
    return std::nullopt;

  auto name = std::move(fields[1]);
  const auto trim_character = [](const unsigned char character) {
    return std::isspace(character) != 0 || character == '\'' || character == '"';
  };
  while (!name.empty() && trim_character(static_cast<unsigned char>(name.front())))
    name.erase(name.begin());
  while (!name.empty() && trim_character(static_cast<unsigned char>(name.back())))
    name.pop_back();
  if (name.empty())
    return std::nullopt;

  std::string lowercase_name = name;
  std::transform(lowercase_name.begin(), lowercase_name.end(), lowercase_name.begin(),
                 [](const unsigned char character) {
                   return static_cast<char>(std::tolower(character));
                 });
  if (lowercase_name == "none" || name.find('/') != std::string::npos ||
      name.find('\\') != std::string::npos ||
      lowercase_name.ends_with(".wiff") || lowercase_name.ends_with(".dam") ||
      lowercase_name.ends_with(".msm"))
    return std::nullopt;

  return name;
}
}

#endif
