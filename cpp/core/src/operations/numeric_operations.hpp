#pragma once

#include "streamfind/project.hpp"

namespace streamfind::core_operations::detail {
Json prepare_numeric_pair(OperationExecutionContext &, const Json &, const std::string &, const Json &);
Json numeric_common_grid(OperationExecutionContext &, const Json &, const std::string &, const Json &);
Json interpolate_numeric(OperationExecutionContext &, const Json &, const std::string &, const Json &);
Json stack_numeric_rows(OperationExecutionContext &, const Json &, const std::string &, const Json &);
Json numeric_matrix_shape(OperationExecutionContext &, const Json &, const std::string &, const Json &);
Json subtract_numeric_reference(OperationExecutionContext &, const Json &, const std::string &, const Json &);
Json summarize_numeric_rows(OperationExecutionContext &, const Json &, const std::string &, const Json &);
Json estimate_numeric_baseline(OperationExecutionContext &, const Json &, const std::string &, const Json &);
Json detect_numeric_peaks(OperationExecutionContext &, const Json &, const std::string &, const Json &);
Json match_numeric_peak(OperationExecutionContext &, const Json &, const std::string &, const Json &);
Json integrate_numeric_interval(OperationExecutionContext &, const Json &, const std::string &, const Json &);
Json summarize_numeric_measurements(OperationExecutionContext &, const Json &, const std::string &, const Json &);
Json paired_extremum(OperationExecutionContext &, const Json &, const std::string &, const Json &);
Json highest_numeric_peak(OperationExecutionContext &, const Json &, const std::string &, const Json &);
Json numeric_arithmetic(OperationExecutionContext &, const Json &, const std::string &, const Json &);
Json numeric_array_at(OperationExecutionContext &, const Json &, const std::string &, const Json &);
Json numeric_array_from_values(OperationExecutionContext &, const Json &, const std::string &, const Json &);
Json inverse_linear_fit(OperationExecutionContext &, const Json &, const std::string &, const Json &);
Json lookup_real_string(OperationExecutionContext &, const Json &, const std::string &, const Json &);
}
