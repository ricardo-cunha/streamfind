#ifndef MASS_SPEC_READER_MZML_PRECURSOR_HPP
#define MASS_SPEC_READER_MZML_PRECURSOR_HPP

#include "readers/reader.hpp"

#include <cctype>
#include <limits>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace mass_spec::reader::mzml::detail
{
inline int scan_number_from_id(const std::string_view id, const int fallback)
{
    auto marker = id.rfind("scanId=");
    std::size_t marker_length = 7;
    if (marker == std::string_view::npos)
    {
        marker = id.rfind("scan=");
        marker_length = 5;
    }
    if (marker == std::string_view::npos)
        return fallback;

    std::size_t position = marker + marker_length;
    int value = 0;
    bool found_digit = false;
    for (; position < id.size() && std::isdigit(static_cast<unsigned char>(id[position])); ++position)
    {
        const int digit = id[position] - '0';
        if (value > (std::numeric_limits<int>::max() - digit) / 10)
            return fallback;
        value = value * 10 + digit;
        found_digit = true;
    }
    return found_digit ? value : fallback;
}

inline std::vector<int> resolve_precursor_scans(const std::vector<std::string> &spectrum_ids,
                                                const std::vector<int> &scan_numbers,
                                                const std::vector<std::string> &precursor_refs)
{
    if (spectrum_ids.size() != scan_numbers.size() || spectrum_ids.size() != precursor_refs.size())
        throw std::invalid_argument("mzML spectrum IDs, scan numbers, and precursor references must align");

    std::unordered_map<std::string, int> scan_by_spectrum_id;
    scan_by_spectrum_id.reserve(spectrum_ids.size());
    for (std::size_t index = 0; index < spectrum_ids.size(); ++index)
    {
        if (!spectrum_ids[index].empty())
            scan_by_spectrum_id.emplace(spectrum_ids[index], scan_numbers[index]);
    }

    std::vector<int> resolved(precursor_refs.size(), MASS_SPEC_MISSING_SCAN_NUMBER);
    for (std::size_t index = 0; index < precursor_refs.size(); ++index)
    {
        if (precursor_refs[index].empty())
            continue;
        const auto parent = scan_by_spectrum_id.find(precursor_refs[index]);
        if (parent != scan_by_spectrum_id.end())
            resolved[index] = parent->second;
    }
    return resolved;
}
} // namespace mass_spec::reader::mzml::detail

#endif // MASS_SPEC_READER_MZML_PRECURSOR_HPP
