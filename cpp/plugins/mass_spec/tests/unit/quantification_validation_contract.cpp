#include "utils/quantification.hpp"

#include <iostream>

using Json = nlohmann::json;

namespace streamfind::mass_spec::quantification::test_detail
{
Json targets()
{
    return Json::array({
        {{"target_id", "caffeine"}, {"role", "analyte"}, {"internal_standard_id", "caffeine_d9"},
         {"rt", 1020.0}, {"rt_tolerance", 30.0}, {"response_metric", "area"},
         {"normalization", "internal_standard"},
         {"quantifier_polarity", 1}, {"quantifier_precursor_mz", 195.1},
         {"quantifier_product_mz", 138.1},
         {"qualifier_polarity", 1}, {"qualifier_precursor_mz", 195.1},
         {"qualifier_product_mz", 110.1}},
        {{"target_id", "caffeine_d9"}, {"role", "internal_standard"}, {"rt", 1018.0},
         {"rt_tolerance", 30.0}, {"response_metric", "area"}, {"normalization", "none"},
         {"quantifier_polarity", 1},
         {"quantifier_precursor_mz", 204.1}, {"quantifier_product_mz", 144.1}}});
}
}

int main()
{
    const auto target_rows = streamfind::mass_spec::quantification::test_detail::targets();
    if (!streamfind::mass_spec::quantification::utils::validate_method(target_rows).empty())
        return 2;

    const Json assignments = Json::array({
        {{"analysis", "cal_5ugL"}, {"target_id", "caffeine"}, {"sample_type", "calibrator"},
         {"calibration_level", 5}, {"nominal_concentration", 5.0}},
        {{"analysis", "unknown_1"}, {"target_id", "caffeine"}, {"sample_type", "unknown"}}});
    if (!streamfind::mass_spec::quantification::utils::validate_assignments(assignments).empty())
        return 3;
    if (!streamfind::mass_spec::quantification::utils::validate_assignments(Json::array()).empty())
        return 11;

    const Json known_analyses = Json::array({{{"analysis", "cal_5ugL"}}, {{"analysis", "unknown_1"}}});
    if (!streamfind::mass_spec::quantification::utils::validate_assignment_analyses(assignments, known_analyses).empty())
        return 14;
    const auto unknown_analysis_errors =
        streamfind::mass_spec::quantification::utils::validate_assignment_analyses(assignments, Json::array({{{"analysis", "cal_5ugL"}}}));
    if (unknown_analysis_errors.size() != 1 ||
        unknown_analysis_errors.front().message.find("unknown analysis: unknown_1") == std::string::npos)
        return 15;
    const auto ambiguous_analysis_errors = streamfind::mass_spec::quantification::utils::validate_assignment_analyses(
        Json::array({assignments.front()}), Json::array({{{"analysis", "cal_5ugL"}}, {{"analysis", "cal_5ugL"}}}));
    if (ambiguous_analysis_errors.size() != 1 ||
        ambiguous_analysis_errors.front().message.find("ambiguous: cal_5ugL") == std::string::npos)
        return 16;

    auto invalid = target_rows;
    invalid[0]["quantifier_product_mz"] = 0.0;
    if (streamfind::mass_spec::quantification::utils::validate_method(invalid).empty())
        return 4;
    invalid = assignments;
    invalid[1]["sample_type"] = "calibrator";
    invalid[1]["nominal_concentration"] = -1.0;
    if (streamfind::mass_spec::quantification::utils::validate_assignments(invalid).empty())
        return 5;
    invalid = target_rows;
    invalid[0]["internal_standard_id"] = "caffeine";
    if (streamfind::mass_spec::quantification::utils::validate_method(invalid).empty())
        return 6;
    auto policy = target_rows;
    policy[0]["replicate_mode"] = "average_by_level";
    if (!streamfind::mass_spec::quantification::utils::validate_method(policy).empty())
        return 7;
    invalid = policy;
    invalid[0]["replicate_mode"] = "median_by_level";
    if (streamfind::mass_spec::quantification::utils::validate_method(invalid).empty())
        return 8;
    invalid = policy;
    invalid[1]["replicate_mode"] = "individual";
    if (streamfind::mass_spec::quantification::utils::validate_method(invalid).empty())
        return 10;
    invalid = assignments;
    invalid.push_back(assignments[0]);
    if (streamfind::mass_spec::quantification::utils::validate_assignments(invalid).empty())
        return 12;
    invalid = assignments;
    invalid[1]["analysis"] = "";
    if (streamfind::mass_spec::quantification::utils::validate_assignments(invalid).empty())
        return 13;

    std::cout << "quantification validation contract passed\n";
    return 0;
}
