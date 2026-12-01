#include "readers/reader_mzml_precursor.hpp"

#include <stdexcept>
#include <string>
#include <vector>

namespace mass_spec::reader::mzml::tests
{
void require(const bool condition, const char *message)
{
    if (!condition)
        throw std::runtime_error(message);
}
}

int main()
{
    using mass_spec::reader::MASS_SPEC_MISSING_SCAN_NUMBER;
    using mass_spec::reader::mzml::detail::resolve_precursor_scans;
    using mass_spec::reader::mzml::detail::scan_number_from_id;
    using mass_spec::reader::mzml::tests::require;

    const int fallback = -9;
    require(scan_number_from_id("controller=0 scan=123", fallback) == 123,
            "The scan= spectrum identifier was not parsed.");
    require(scan_number_from_id("controller=0 scanId=0", fallback) == 0,
            "A scanId= zero was not preserved.");
    require(scan_number_from_id("spectrum-without-scan", fallback) == fallback,
            "A missing scan identifier did not use the fallback.");
    require(scan_number_from_id("scanId=", fallback) == fallback,
            "An empty scan identifier did not use the fallback.");
    require(scan_number_from_id("scan=999999999999999999999", fallback) == fallback,
            "An overflowing scan identifier did not use the fallback.");

    const std::vector<std::string> ids{
        "controller=0 scan=100",
        "controller=0 scanId=0",
        "controller=0 scan=7"};
    const std::vector<int> scans{100, 0, 7};
    const std::vector<std::string> refs{
        "controller=0 scanId=0",
        "",
        "missing-spectrum"};
    const auto resolved = resolve_precursor_scans(ids, scans, refs);
    require(resolved == std::vector<int>{0, MASS_SPEC_MISSING_SCAN_NUMBER,
                                         MASS_SPEC_MISSING_SCAN_NUMBER},
            "Precursor references did not resolve after the spectrum list was indexed.");

    bool rejected_misaligned_inputs = false;
    try
    {
        (void)resolve_precursor_scans(ids, scans, {"only-one-reference"});
    }
    catch (const std::invalid_argument &)
    {
        rejected_misaligned_inputs = true;
    }
    require(rejected_misaligned_inputs,
            "Misaligned mzML precursor-reference inputs were accepted.");
    return 0;
}
