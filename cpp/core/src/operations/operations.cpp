#include "streamfind/core_operations.hpp"
#include "numeric_operations.hpp"

#include "streamfind/catalogue_binding.hpp"
#include "streamfind/data_proxy_protocol.hpp"
#include "streamfind/operation_execution_context.hpp"
#include "streamfind/result_table_schema.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <atomic>
#include <chrono>
#include <charconv>
#include <limits>
#include <map>
#include <string_view>
#include <set>
#include <memory>
#include <regex>
#include <stdexcept>
#include <string>
#include <utility>
#include <functional>
#include <arrow/api.h>
#include <arrow/array/concatenate.h>
#include <arrow/buffer.h>
#include <arrow/csv/api.h>
#include <arrow/io/interfaces.h>
#include <cstring>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace streamfind::core_operations {
namespace detail {

std::unique_ptr<data_proxy::ArrowFileBatchReader> open_result_reader(
    OperationExecutionContext &, const std::string &, const std::string &, const std::string &);

void validate_paths(const Json &parameters) {
    const auto &paths = parameters.at("paths");
    if (!paths.is_array())
        throw std::invalid_argument("paths must be an array");
    for (const auto &path : paths) {
        if (!path.is_string() || path.get<std::string>().empty())
            throw std::invalid_argument("paths must contain non-empty strings");
    }
}

bool is_integer_value(const Json &value) {
    return value.is_number_integer() || value.is_number_unsigned();
}

std::uint64_t unsigned_magnitude(std::int64_t value) {
    return value < 0 ? static_cast<std::uint64_t>(-(value + 1)) + 1
                     : static_cast<std::uint64_t>(value);
}

bool integer_is_exact_double(std::uint64_t value) {
    constexpr auto significant_bits = static_cast<unsigned int>(std::numeric_limits<double>::digits);
    const auto width = static_cast<unsigned int>(std::bit_width(value));
    return width <= significant_bits || std::countr_zero(value) >= width - significant_bits;
}

bool integer_is_exact_double(std::int64_t value) {
    return integer_is_exact_double(unsigned_magnitude(value));
}

void require_finite_number(const Json &value, const std::string &name) {
    if (!value.is_number()) throw std::invalid_argument(name + " must be a non-null number");
    if (value.is_number_float() && !std::isfinite(value.get<double>()))
        throw std::invalid_argument(name + " must be finite");
}

int compare_numeric(const Json &left, const Json &right) {
    require_finite_number(left, "left operand");
    require_finite_number(right, "right operand");
    const bool left_integer = is_integer_value(left);
    const bool right_integer = is_integer_value(right);
    if (left_integer && right_integer) {
        const bool left_unsigned = left.is_number_unsigned();
        const bool right_unsigned = right.is_number_unsigned();
        if (left_unsigned && right_unsigned) {
            const auto a = left.get<std::uint64_t>();
            const auto b = right.get<std::uint64_t>();
            return a < b ? -1 : a > b ? 1 : 0;
        }
        if (!left_unsigned && !right_unsigned) {
            const auto a = left.get<std::int64_t>();
            const auto b = right.get<std::int64_t>();
            return a < b ? -1 : a > b ? 1 : 0;
        }
        if (!left_unsigned) {
            const auto a = left.get<std::int64_t>();
            const auto b = right.get<std::uint64_t>();
            if (a < 0) return -1;
            const auto unsigned_a = static_cast<std::uint64_t>(a);
            return unsigned_a < b ? -1 : unsigned_a > b ? 1 : 0;
        }
        const auto a = left.get<std::uint64_t>();
        const auto b = right.get<std::int64_t>();
        if (b < 0) return 1;
        const auto unsigned_b = static_cast<std::uint64_t>(b);
        return a < unsigned_b ? -1 : a > unsigned_b ? 1 : 0;
    }
    if (left_integer) {
        const bool exact = left.is_number_unsigned()
            ? integer_is_exact_double(left.get<std::uint64_t>())
            : integer_is_exact_double(left.get<std::int64_t>());
        if (!exact)
            throw std::invalid_argument("mixed integer and real comparison would lose integer precision");
    }
    if (right_integer) {
        const bool exact = right.is_number_unsigned()
            ? integer_is_exact_double(right.get<std::uint64_t>())
            : integer_is_exact_double(right.get<std::int64_t>());
        if (!exact)
            throw std::invalid_argument("mixed integer and real comparison would lose integer precision");
    }
    const auto a = left.get<double>();
    const auto b = right.get<double>();
    return a < b ? -1 : a > b ? 1 : 0;
}

long double numeric_value(const Json &value, const std::string &name) {
    require_finite_number(value, name);
    if (value.is_number_unsigned()) return static_cast<long double>(value.get<std::uint64_t>());
    if (value.is_number_integer()) return static_cast<long double>(value.get<std::int64_t>());
    return static_cast<long double>(value.get<double>());
}

const Json &input_payload(const Json &input) {
    if (input.is_object() && input.contains("result_id") && input.contains("payload"))
        return input.at("payload");
    return input;
}

const Json &required_port_value(const Json &inputs, const char *port) {
    if (!inputs.is_object())
        throw std::invalid_argument(std::string("Connect a data input: ") + port + ".");
    const auto input = inputs.find(port);
    if (input == inputs.end())
        throw std::invalid_argument(std::string("Connect a data input: ") + port + ".");
    return input_payload(*input);
}

void require_non_null_scalar(const Json &value, const std::string &name) {
    if (value.is_null()) throw std::invalid_argument(name + " must not be null");
    if (value.is_array() || value.is_object())
        throw std::invalid_argument(name + " must be a scalar value");
}

bool compatible_json_value_types(const Json &left, const Json &right) {
    if (left.is_number() && right.is_number()) return true;
    if (left.type() != right.type()) return false;
    if (left.is_object()) {
        if (left.size() != right.size()) return false;
        for (auto item = left.begin(); item != left.end(); ++item)
            if (!right.contains(item.key()) ||
                !compatible_json_value_types(item.value(), right.at(item.key()))) return false;
    }
    if (left.is_array()) {
        if (left.empty() || right.empty()) return left.empty() && right.empty();
        for (const auto &item : left)
            if (!compatible_json_value_types(left.front(), item)) return false;
        for (const auto &item : right)
            if (!compatible_json_value_types(right.front(), item)) return false;
        return compatible_json_value_types(left.front(), right.front());
    }
    return true;
}

const Json &required_many_port_values(const Json &inputs, const char *port) {
    const auto &values = required_port_value(inputs, port);
    if (!values.is_array() || values.empty())
        throw std::invalid_argument(std::string(port) + " must contain at least one connected input");
    return values;
}

void validate_boolean_operands(const Json &values) {
    for (std::size_t index = 0; index < values.size(); ++index)
        if (!input_payload(values.at(index)).is_boolean())
            throw std::invalid_argument("values[" + std::to_string(index) + "] must be a Boolean");
}

void validate_approx_equal(const Json &parameters) {
    const auto absolute = parameters.at("atol").get<double>();
    const auto relative = parameters.at("rtol").get<double>();
    if (!std::isfinite(absolute) || absolute < 0 || !std::isfinite(relative) || relative < 0)
        throw std::invalid_argument("atol and rtol must be finite and non-negative");
}

Json boolean_and(OperationExecutionContext &, const Json &, const std::string &, const Json &inputs) {
    const auto &values = required_many_port_values(inputs, "values");
    validate_boolean_operands(values);
    for (const auto &value : values) if (!input_payload(value).get<bool>()) return false;
    return true;
}

Json boolean_or(OperationExecutionContext &, const Json &, const std::string &, const Json &inputs) {
    const auto &values = required_many_port_values(inputs, "values");
    validate_boolean_operands(values);
    for (const auto &value : values) if (input_payload(value).get<bool>()) return true;
    return false;
}

Json boolean_not(OperationExecutionContext &, const Json &, const std::string &, const Json &inputs) {
    const auto &value = required_port_value(inputs, "value");
    if (!value.is_boolean()) throw std::invalid_argument("value must be a non-null Boolean");
    return !value.get<bool>();
}

Json equal(OperationExecutionContext &, const Json &, const std::string &, const Json &inputs) {
    const auto &left = required_port_value(inputs, "left");
    const auto &right = required_port_value(inputs, "right");
    require_non_null_scalar(left, "left operand");
    require_non_null_scalar(right, "right operand");
    if (left.is_number() && right.is_number()) return compare_numeric(left, right) == 0;
    if (left.type() != right.type()) return false;
    if (left.is_string() || left.is_boolean()) return left == right;
    throw std::invalid_argument("equal supports strings, Booleans, and numbers only");
}

Json greater_than(OperationExecutionContext &, const Json &, const std::string &, const Json &inputs) {
    return compare_numeric(required_port_value(inputs, "left"),
                           required_port_value(inputs, "right")) > 0;
}

Json less_than(OperationExecutionContext &, const Json &, const std::string &, const Json &inputs) {
    return compare_numeric(required_port_value(inputs, "left"),
                           required_port_value(inputs, "right")) < 0;
}

Json approximately_equal(OperationExecutionContext &, const Json &parameters,
                         const std::string &, const Json &inputs) {
    validate_approx_equal(parameters);
    const auto left = numeric_value(required_port_value(inputs, "left"), "left operand");
    const auto right = numeric_value(required_port_value(inputs, "right"), "right operand");
    const auto absolute = static_cast<long double>(parameters.at("atol").get<double>());
    const auto relative = static_cast<long double>(parameters.at("rtol").get<double>());
    const auto scale = std::max(std::fabs(left), std::fabs(right));
    if (scale == 0) return true;
    const auto scaled_difference = std::fabs(left / scale - right / scale);
    return scaled_difference <= absolute / scale + relative;
}

Json in_range(OperationExecutionContext &, const Json &parameters,
              const std::string &, const Json &inputs) {
    const auto value = numeric_value(required_port_value(inputs, "value"), "value");
    const auto minimum = numeric_value(required_port_value(inputs, "minimum"), "minimum");
    const auto maximum = numeric_value(required_port_value(inputs, "maximum"), "maximum");
    if (minimum > maximum) throw std::invalid_argument("minimum must not exceed maximum");
    const bool above_minimum = parameters.at("include_minimum").get<bool>()
        ? value >= minimum : value > minimum;
    const bool below_maximum = parameters.at("include_maximum").get<bool>()
        ? value <= maximum : value < maximum;
    return above_minimum && below_maximum;
}

Json is_null(OperationExecutionContext &, const Json &, const std::string &, const Json &inputs) {
    return required_port_value(inputs, "value").is_null();
}

Json is_finite(OperationExecutionContext &, const Json &, const std::string &, const Json &inputs) {
    const auto &value = required_port_value(inputs, "value");
    if (!value.is_number()) throw std::invalid_argument("value must be a non-null number");
    return !value.is_number_float() || std::isfinite(value.get<double>());
}

Json coalesce(OperationExecutionContext &, const Json &, const std::string &, const Json &inputs) {
    const auto &left = required_port_value(inputs, "left");
    const auto &right = required_port_value(inputs, "right");
    if (left.is_null()) {
        if (!right.is_null()) require_non_null_scalar(right, "right operand");
        return right;
    }
    if (right.is_null()) {
        require_non_null_scalar(left, "left operand");
        return left;
    }
    require_non_null_scalar(left, "left operand");
    require_non_null_scalar(right, "right operand");
    if (!compatible_json_value_types(left, right))
        throw std::invalid_argument("coalesce values must have compatible scalar types");
    return left;
}

Json if_value(OperationExecutionContext &, const Json &, const std::string &, const Json &inputs) {
    const auto &condition = required_port_value(inputs, "condition");
    const auto &when_true = required_port_value(inputs, "when_true");
    const auto &when_false = required_port_value(inputs, "when_false");
    if (!condition.is_boolean()) throw std::invalid_argument("condition must be a Boolean");
    const auto &selected = condition.get<bool>() ? when_true : when_false;
    if (!compatible_json_value_types(when_true, when_false))
        throw std::invalid_argument("if values must have compatible output types");
    return selected;
}

Json assert_condition(OperationExecutionContext &, const Json &parameters, const std::string &, const Json &inputs) {
    const auto &condition = required_port_value(inputs, "condition");
    if (!condition.is_boolean()) throw std::invalid_argument("condition must be a Boolean");
    if (!condition.get<bool>())
        throw std::runtime_error(parameters.at("message").get<std::string>());
    return true;
}

Json fail_workflow(OperationExecutionContext &, const Json &parameters, const std::string &, const Json &) {
    throw std::runtime_error(parameters.at("message").get<std::string>());
}

Json select_paths(OperationExecutionContext &, const Json &parameters,
                  const std::string &operation_instance, const Json &) {
    validate_paths(parameters);
    (void)operation_instance;
    return parameters.at("paths");
}

Json constant_value(OperationExecutionContext &, const Json &parameters,
                    const std::string &, const Json &) {
    return parameters.at("value");
}

Json publish_converted_table(OperationExecutionContext &, const std::string &, const std::string &,
                             const std::vector<std::string> &, const Json &, const std::vector<Json> &, const Json &);

Json create_table_variable(OperationExecutionContext &context, const Json &parameters,
                           const std::string &instance, const Json &) {
    const auto &table = parameters.at("value");
    const auto &declared = table.at("columns");
    if (!declared.is_array() || declared.empty())
        throw std::invalid_argument("Initial table must declare at least one typed column");
    std::vector<std::string> names;
    Json types = Json::array();
    std::vector<Json> columns;
    for (const auto &column : declared) {
        names.push_back(column.at("name").get<std::string>());
        types.push_back(column.at("type"));
        columns.push_back(column.at("values"));
    }
    const auto reference = publish_converted_table(context, "streamfind.variables.create_table",
        instance, names, types, columns, Json::object());
    return {{"emitted_results", {{"table", reference}}}};
}

Json workflow_variable(OperationExecutionContext &, const Json &, const std::string &, const Json &) {
    throw std::logic_error("Workflow variables are handled by the workflow executor");
}

Json scalar_to_string(OperationExecutionContext &, const Json &, const std::string &, const Json &inputs) {
    const auto &value = required_port_value(inputs, "value");
    if (value.is_string()) return value.get<std::string>();
    if (value.is_number() || value.is_boolean() || value.is_null()) return value.dump();
    throw std::invalid_argument("value must be a scalar JSON value; objects and arrays cannot be converted to text");
}

Json scalar_to_json(OperationExecutionContext &, const Json &, const std::string &, const Json &inputs) {
    const auto &value = required_port_value(inputs, "value");
    if (value.is_structured())
        throw std::invalid_argument("value must be a scalar JSON value");
    return value;
}

Json scalar_to_integer(OperationExecutionContext &, const Json &, const std::string &, const Json &inputs) {
    const auto &value = required_port_value(inputs, "value");
    if (value.is_number_unsigned()) {
        const auto number = value.get<std::uint64_t>();
        if (number > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()))
            throw std::invalid_argument("value is outside the supported integer range");
        return static_cast<std::int64_t>(number);
    }
    if (value.is_number_integer()) return value.get<std::int64_t>();
    if (!value.is_number_float())
        throw std::invalid_argument("value must be a JSON number with no fractional part");
    const auto number = value.get<double>();
    constexpr double minimum = -9223372036854775808.0;
    constexpr double maximum_exclusive = 9223372036854775808.0;
    if (!std::isfinite(number) || std::trunc(number) != number ||
        number < minimum || number >= maximum_exclusive)
        throw std::invalid_argument("value must be an in-range integer with no fractional part");
    return static_cast<std::int64_t>(number);
}

Json number_to_real(OperationExecutionContext &, const Json &, const std::string &, const Json &inputs) {
    const auto &value = required_port_value(inputs, "value");
    if (!value.is_number()) throw std::invalid_argument("value must be a JSON number");
    if (value.is_number_unsigned() && !integer_is_exact_double(value.get<std::uint64_t>()))
        throw std::invalid_argument("value cannot be represented exactly as a real number");
    if (value.is_number_integer() && !integer_is_exact_double(value.get<std::int64_t>()))
        throw std::invalid_argument("value cannot be represented exactly as a real number");
    const auto number = value.get<double>();
    if (!std::isfinite(number)) throw std::invalid_argument("value must be finite");
    return number;
}

Json scalar_to_boolean(OperationExecutionContext &, const Json &, const std::string &, const Json &inputs) {
    const auto &value = required_port_value(inputs, "value");
    if (value.is_boolean()) return value.get<bool>();
    if (value.is_string()) {
        const auto &text = value.get_ref<const std::string &>();
        if (text == "true") return true;
        if (text == "false") return false;
    }
    if (value.is_number()) {
        if (value == 0) return false;
        if (value == 1) return true;
    }
    throw std::invalid_argument("value must be a Boolean, the exact string true or false, or numeric zero or one");
}

std::string quote_identifier(const std::string &value) {
    std::string quoted = "\"";
    for (const char character : value)
        quoted += character == '\"' ? "\"\"" : std::string(1, character);
    return quoted + "\"";
}

std::string quote_sql_string(const std::string &value) {
    std::string quoted = "'";
    for (const char character : value)
        quoted += character == '\'' ? "''" : std::string(1, character);
    return quoted + "'";
}

std::string filesystem_path_utf8(const std::filesystem::path &path) {
    const auto value = path.generic_u8string();
    return {reinterpret_cast<const char *>(value.data()), value.size()};
}

std::filesystem::path filesystem_path_from_utf8(const std::string &value) {
    return std::filesystem::path(std::u8string(
        reinterpret_cast<const char8_t *>(value.data()), value.size()));
}

std::uint64_t unsigned_parameter(const Json &parameters, const char *name,
                                std::uint64_t maximum) {
    const auto found = parameters.find(name);
    if (found == parameters.end() || !is_integer_value(*found))
        throw std::invalid_argument(std::string(name) + " must be a positive integer");
    std::uint64_t result = 0;
    if (found->is_number_unsigned()) {
        result = found->get<std::uint64_t>();
    } else {
        const auto signed_value = found->get<std::int64_t>();
        if (signed_value <= 0)
            throw std::invalid_argument(std::string(name) + " must be a positive integer");
        result = static_cast<std::uint64_t>(signed_value);
    }
    if (result > maximum)
        throw std::invalid_argument(std::string(name) + " exceeds its supported maximum of " +
                                    std::to_string(maximum));
    return result;
}

std::string ascii_fold(std::string value) {
    for (auto &character : value)
        if (character >= 'A' && character <= 'Z')
            character = static_cast<char>(character - 'A' + 'a');
    return value;
}

std::string glob_as_regex(const std::string &pattern) {
    std::string expression = "^";
    for (std::size_t index = 0; index < pattern.size(); ++index) {
        const auto character = pattern[index];
        if (character == '*' && index + 1 < pattern.size() && pattern[index + 1] == '*') {
            ++index;
            if (index + 1 < pattern.size() && pattern[index + 1] == '/') {
                expression += "(.*/)?";
                ++index;
            } else {
                expression += ".*";
            }
        } else if (character == '*') {
            expression += "[^/]*";
        } else if (character == '?') {
            expression += "[^/]";
        } else {
            if (std::string_view(".^$|()[]{}+\\").find(character) != std::string_view::npos)
                expression += '\\';
            expression += character;
        }
    }
    expression += '$';
    return expression;
}

void validate_list_files(const Json &parameters) {
    const auto root = parameters.at("root");
    const auto pattern = parameters.at("pattern");
    if (!root.is_string() || root.get<std::string>().empty())
        throw std::invalid_argument("root must be a non-empty directory path");
    if (!pattern.is_string() || pattern.get<std::string>().empty() || pattern.get<std::string>().size() > 2048)
        throw std::invalid_argument("pattern must be a non-empty glob of at most 2048 bytes");
    if (!parameters.at("recursive").is_boolean() || !parameters.at("case_sensitive").is_boolean() ||
        !parameters.at("allow_empty").is_boolean())
        throw std::invalid_argument("recursive, case_sensitive, and allow_empty must be Booleans");
    if (parameters.contains("absolute_paths") && !parameters.at("absolute_paths").is_boolean())
        throw std::invalid_argument("absolute_paths must be a Boolean");
    static_cast<void>(unsigned_parameter(parameters, "max_entries", 1000000));
    static_cast<void>(unsigned_parameter(parameters, "max_results", 1000000));
}

Json list_files(OperationExecutionContext &context, const Json &parameters,
                const std::string &, const Json &) {
    validate_list_files(parameters);
    const auto root_text = parameters.at("root").get<std::string>();
    std::error_code error;
    auto root = filesystem_path_from_utf8(root_text);
    if (!root.is_absolute()) root = std::filesystem::absolute(root, error);
    if (error) throw std::runtime_error("Cannot resolve discovery root '" + root_text + "': " + error.message());
    root = std::filesystem::canonical(root, error);
    if (error || !std::filesystem::is_directory(root, error) || error)
        throw std::invalid_argument("Discovery root is not a readable directory: " + root_text +
                                    (error ? " (" + error.message() + ")" : std::string{}));

    auto pattern = parameters.at("pattern").get<std::string>();
    std::replace(pattern.begin(), pattern.end(), '\\', '/');
    const bool match_relative_path = pattern.find('/') != std::string::npos;
    const bool case_sensitive = parameters.at("case_sensitive").get<bool>();
    if (!case_sensitive) pattern = ascii_fold(std::move(pattern));
    std::regex matcher;
    try {
        matcher = std::regex(glob_as_regex(pattern), std::regex::ECMAScript);
    } catch (const std::regex_error &exception) {
        throw std::invalid_argument("Invalid file pattern '" + pattern + "': " + exception.what());
    }

    const auto max_entries = unsigned_parameter(parameters, "max_entries", 1000000);
    const auto max_results = unsigned_parameter(parameters, "max_results", 1000000);
    const bool recursive = parameters.at("recursive").get<bool>();
    const bool absolute_paths = parameters.value("absolute_paths", false);
    std::uint64_t visited = 0;
    std::vector<std::string> paths;
    std::map<std::string, std::string> identities;
    const auto options = std::filesystem::directory_options::none;
    std::filesystem::recursive_directory_iterator iterator(root, options, error);
    if (error)
        throw std::runtime_error("Cannot list discovery root '" + root_text + "': " + error.message());
    const std::filesystem::recursive_directory_iterator end;
    while (iterator != end) {
        if (context.cancellation_requested())
            throw std::runtime_error("File discovery was cancelled.");
        const auto path = iterator->path();
        const auto relative = path.lexically_relative(root);
        const auto relative_text = filesystem_path_utf8(relative);
        if (++visited > max_entries)
            throw std::runtime_error("File discovery exceeded max_entries=" + std::to_string(max_entries) +
                                     " below root '" + root_text + "'.");
        const auto status = iterator->symlink_status(error);
        if (error)
            throw std::runtime_error("Cannot inspect discovered path '" + relative_text + "': " + error.message());
        if (std::filesystem::is_directory(status) && !recursive)
            iterator.disable_recursion_pending();
        if (std::filesystem::is_symlink(status)) {
            iterator.increment(error);
            if (error)
                throw std::runtime_error("Cannot continue file discovery after '" + relative_text + "': " + error.message());
            continue;
        }
        if (std::filesystem::is_regular_file(status)) {
            auto candidate = match_relative_path ? relative_text : filesystem_path_utf8(path.filename());
            if (!case_sensitive) candidate = ascii_fold(std::move(candidate));
            if (std::regex_match(candidate, matcher)) {
                auto identity = std::filesystem::canonical(path, error);
                if (error)
                    throw std::runtime_error("Cannot resolve matching file '" + relative_text + "': " + error.message());
                const auto identity_text = filesystem_path_utf8(identity);
                const auto [found, inserted] = identities.emplace(identity_text, relative_text);
                if (!inserted)
                    throw std::runtime_error("Duplicate file identity discovered at '" + relative_text +
                                             "' and '" + found->second + "'.");
                paths.push_back(absolute_paths ? filesystem_path_utf8(path) : relative_text);
                if (paths.size() > max_results)
                    throw std::runtime_error("File discovery exceeded max_results=" +
                                             std::to_string(max_results) + " below root '" + root_text + "'.");
            }
        }
        iterator.increment(error);
        if (error)
            throw std::runtime_error("Cannot continue file discovery after '" + relative_text + "': " + error.message());
    }
    std::sort(paths.begin(), paths.end());
    if (paths.empty() && !parameters.at("allow_empty").get<bool>())
        throw std::runtime_error("File pattern '" + pattern + "' matched no files below root '" + root_text + "'.");
    return paths;
}

class CsvTextInputStream final : public arrow::io::InputStream {
public:
    CsvTextInputStream(const std::filesystem::path &path, std::string encoding)
        : encoding_(std::move(encoding)), input_(path, std::ios::binary) {
        if (!input_) throw std::invalid_argument("CSV input could not be opened");
        std::array<unsigned char, 3> prefix{};
        input_.read(reinterpret_cast<char *>(prefix.data()),
                    static_cast<std::streamsize>(prefix.size()));
        const auto count = static_cast<std::size_t>(input_.gcount());
        input_.clear();
        std::streamoff skip = 0;
        if (encoding_ == "utf-8" && count >= 3 && prefix[0] == 0xef &&
            prefix[1] == 0xbb && prefix[2] == 0xbf) {
            skip = 3;
        } else if (encoding_ == "utf-16") {
            if (count >= 2 && prefix[0] == 0xfe && prefix[1] == 0xff) {
                utf16_big_endian_ = true;
                skip = 2;
            } else if (count >= 2 && prefix[0] == 0xff && prefix[1] == 0xfe) {
                skip = 2;
            }
        }
        input_.seekg(skip, std::ios::beg);
        if (!input_) throw std::runtime_error("CSV input could not be positioned after its encoding marker");
    }

    arrow::Status Close() override {
        if (!closed_) input_.close();
        closed_ = true;
        return arrow::Status::OK();
    }

    arrow::Result<std::int64_t> Tell() const override { return position_; }
    bool closed() const override { return closed_; }

    arrow::Result<std::int64_t> Read(std::int64_t nbytes, void *out) override {
        if (closed_) return arrow::Status::IOError("CSV input stream is closed");
        if (nbytes < 0 || (nbytes > 0 && out == nullptr))
            return arrow::Status::Invalid("invalid CSV input read request");
        if (nbytes == 0) return std::int64_t{0};
        try {
            while (!source_eof_ && available_bytes() < static_cast<std::uint64_t>(nbytes))
                fill_converted_buffer();
            const auto count = static_cast<std::int64_t>(std::min<std::uint64_t>(
                available_bytes(), static_cast<std::uint64_t>(nbytes)));
            if (count > 0) {
                std::memcpy(out, converted_.data() + converted_offset_, static_cast<std::size_t>(count));
                converted_offset_ += static_cast<std::size_t>(count);
                position_ += count;
                compact_converted_buffer();
            }
            return count;
        } catch (const std::exception &error) {
            return arrow::Status::IOError(error.what());
        }
    }

    arrow::Result<std::shared_ptr<arrow::Buffer>> Read(std::int64_t nbytes) override {
        if (nbytes < 0) return arrow::Status::Invalid("invalid CSV input read size");
        ARROW_ASSIGN_OR_RAISE(auto allocation, arrow::AllocateBuffer(nbytes));
        ARROW_ASSIGN_OR_RAISE(auto count, Read(nbytes, allocation->mutable_data()));
        std::shared_ptr<arrow::Buffer> buffer(std::move(allocation));
        return arrow::SliceBuffer(std::move(buffer), 0, count);
    }

private:
    static constexpr std::size_t raw_buffer_size = 64 * 1024;

    std::uint64_t available_bytes() const {
        return static_cast<std::uint64_t>(converted_.size() - converted_offset_);
    }

    void compact_converted_buffer() {
        if (converted_offset_ == converted_.size()) {
            converted_.clear();
            converted_offset_ = 0;
        } else if (converted_offset_ >= raw_buffer_size) {
            converted_.erase(0, converted_offset_);
            converted_offset_ = 0;
        }
    }

    std::size_t read_raw(std::array<unsigned char, raw_buffer_size> &buffer) {
        input_.read(reinterpret_cast<char *>(buffer.data()),
                    static_cast<std::streamsize>(buffer.size()));
        const auto count = static_cast<std::size_t>(input_.gcount());
        if (input_.bad()) throw std::runtime_error("failed while reading CSV input");
        if (input_.eof()) source_eof_ = true;
        return count;
    }

    void append_codepoint(std::uint32_t value) {
        if (value <= 0x7f) {
            converted_.push_back(static_cast<char>(value));
        } else if (value <= 0x7ff) {
            converted_.push_back(static_cast<char>(0xc0 | (value >> 6)));
            converted_.push_back(static_cast<char>(0x80 | (value & 0x3f)));
        } else if (value <= 0xffff) {
            converted_.push_back(static_cast<char>(0xe0 | (value >> 12)));
            converted_.push_back(static_cast<char>(0x80 | ((value >> 6) & 0x3f)));
            converted_.push_back(static_cast<char>(0x80 | (value & 0x3f)));
        } else {
            converted_.push_back(static_cast<char>(0xf0 | (value >> 18)));
            converted_.push_back(static_cast<char>(0x80 | ((value >> 12) & 0x3f)));
            converted_.push_back(static_cast<char>(0x80 | ((value >> 6) & 0x3f)));
            converted_.push_back(static_cast<char>(0x80 | (value & 0x3f)));
        }
    }

    void append_utf16_unit(std::uint16_t unit) {
        if (pending_high_surrogate_ != 0) {
            if (unit < 0xdc00 || unit > 0xdfff)
                throw std::runtime_error("CSV input contains an invalid UTF-16 surrogate pair");
            const auto codepoint = 0x10000u +
                ((static_cast<std::uint32_t>(pending_high_surrogate_ - 0xd800) << 10) |
                 static_cast<std::uint32_t>(unit - 0xdc00));
            pending_high_surrogate_ = 0;
            append_codepoint(codepoint);
            return;
        }
        if (unit >= 0xd800 && unit <= 0xdbff) {
            pending_high_surrogate_ = unit;
        } else if (unit >= 0xdc00 && unit <= 0xdfff) {
            throw std::runtime_error("CSV input contains an unpaired UTF-16 low surrogate");
        } else {
            append_codepoint(unit);
        }
    }

    void transcode_utf16(const unsigned char *data, std::size_t count) {
        for (std::size_t index = 0; index < count; ++index) {
            const auto byte = data[index];
            if (pending_utf16_byte_ < 0) {
                pending_utf16_byte_ = byte;
                continue;
            }
            const auto first = static_cast<std::uint16_t>(pending_utf16_byte_);
            const auto second = static_cast<std::uint16_t>(byte);
            const auto unit = utf16_big_endian_
                ? static_cast<std::uint16_t>((first << 8) | second)
                : static_cast<std::uint16_t>((second << 8) | first);
            pending_utf16_byte_ = -1;
            append_utf16_unit(unit);
        }
    }

    void fill_converted_buffer() {
        std::array<unsigned char, raw_buffer_size> raw{};
        const auto count = read_raw(raw);
        if (encoding_ == "utf-8") {
            converted_.append(reinterpret_cast<const char *>(raw.data()), count);
        } else if (encoding_ == "latin-1") {
            for (std::size_t index = 0; index < count; ++index)
                append_codepoint(raw[index]);
        } else {
            transcode_utf16(raw.data(), count);
        }
        if (source_eof_) {
            if (encoding_ == "utf-16" && pending_utf16_byte_ >= 0)
                throw std::runtime_error("CSV input ends with an incomplete UTF-16 code unit");
            if (encoding_ == "utf-16" && pending_high_surrogate_ != 0)
                throw std::runtime_error("CSV input ends with an incomplete UTF-16 surrogate pair");
        }
    }

    std::string encoding_;
    std::ifstream input_;
    std::string converted_;
    std::size_t converted_offset_{0};
    std::int64_t position_{0};
    int pending_utf16_byte_{-1};
    std::uint16_t pending_high_surrogate_{0};
    bool utf16_big_endian_{false};
    bool source_eof_{false};
    bool closed_{false};
};

std::uint64_t maximum_csv_line_bytes(const std::filesystem::path &path, const std::string &encoding,
                                     const std::function<bool()> &cancellation_requested) {
    std::ifstream input(path, std::ios::binary);
    if (!input) throw std::invalid_argument("CSV input could not be opened for line-size inspection");
    std::array<char, 65536> buffer{};
    std::uint64_t current_line_bytes = 0;
    std::uint64_t maximum_line_bytes = 0;
    int utf16_first_byte = -1;
    const auto account_line = [&] {
        maximum_line_bytes = std::max(maximum_line_bytes, current_line_bytes);
        current_line_bytes = 0;
    };
    while (input) {
        if (cancellation_requested && cancellation_requested())
            throw std::runtime_error("CSV read was cancelled");
        input.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
        const auto count = input.gcount();
        for (std::streamsize index = 0; index < count; ++index) {
            const auto byte = static_cast<unsigned char>(buffer[static_cast<std::size_t>(index)]);
            if (encoding == "utf-16") {
                if (utf16_first_byte < 0) {
                    utf16_first_byte = byte;
                    continue;
                }
                const bool newline =
                    (utf16_first_byte == '\r' && byte == 0) || (utf16_first_byte == 0 && byte == '\r') ||
                    (utf16_first_byte == '\n' && byte == 0) || (utf16_first_byte == 0 && byte == '\n');
                if (newline) {
                    account_line();
                } else {
                    if (current_line_bytes > std::numeric_limits<std::uint64_t>::max() - 2)
                        throw std::invalid_argument("CSV line size exceeds the supported range");
                    current_line_bytes += 2;
                }
                utf16_first_byte = -1;
            } else if (byte == '\r' || byte == '\n') {
                account_line();
            } else {
                if (current_line_bytes == std::numeric_limits<std::uint64_t>::max())
                    throw std::invalid_argument("CSV line size exceeds the supported range");
                ++current_line_bytes;
            }
        }
    }
    if (input.bad()) throw std::runtime_error("Failed while inspecting CSV line lengths");
    if (utf16_first_byte >= 0) ++current_line_bytes;
    account_line();
    if (maximum_line_bytes > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()) - 2)
        throw std::invalid_argument("CSV line size exceeds the supported range");
    return maximum_line_bytes;
}

std::int32_t csv_block_size(const std::filesystem::path &path, const std::string &encoding,
                            const std::function<bool()> &cancellation_requested) {
    const auto line_bytes = maximum_csv_line_bytes(path, encoding, cancellation_requested);
    const auto expansion = encoding == "utf-8" ? std::uint64_t{1} : std::uint64_t{2};
    constexpr auto arrow_maximum = static_cast<std::uint64_t>(std::numeric_limits<std::int32_t>::max());
    constexpr std::uint64_t parser_margin = 64;
    if (line_bytes > (arrow_maximum - parser_margin) / expansion)
        throw std::invalid_argument("CSV line exceeds the maximum block size supported by Arrow CSV");
    const auto required = line_bytes * expansion + parser_margin;
    return static_cast<std::int32_t>(std::max<std::uint64_t>(1u << 20, required));
}

char detect_csv_delimiter(const std::filesystem::path &path, const std::string &encoding,
                          const Json &parameters) {
    auto input = std::make_shared<CsvTextInputStream>(path, encoding);
    std::array<char, 65536> sample{};
    const auto read = input->Read(static_cast<std::int64_t>(sample.size()), sample.data());
    if (!read.ok()) throw std::runtime_error("CSV dialect inspection failed: " + read.status().ToString());
    const auto quote = parameters.at("quote").get<std::string>().front();
    const auto escape = parameters.at("escape").get<std::string>().front();
    constexpr std::array<char, 4> candidates{',', '\t', ';', '|'};
    std::array<std::size_t, candidates.size()> counts{};
    bool quoted = false;
    bool escaped = false;
    const auto length = static_cast<std::size_t>(*read);
    for (std::size_t index = 0; index < length; ++index) {
        const auto character = sample[index];
        if (escaped) { escaped = false; continue; }
        if (quoted && escape != quote && character == escape) { escaped = true; continue; }
        if (character == quote) {
            if (quoted && escape == quote && index + 1 < length && sample[index + 1] == quote) {
                ++index;
                continue;
            }
            quoted = !quoted;
            continue;
        }
        if (!quoted && (character == '\r' || character == '\n')) break;
        if (!quoted)
            for (std::size_t candidate = 0; candidate < candidates.size(); ++candidate)
                if (character == candidates[candidate]) ++counts[candidate];
    }
    const auto selected = static_cast<std::size_t>(
        std::distance(counts.begin(), std::max_element(counts.begin(), counts.end())));
    return counts[selected] == 0 ? ',' : candidates[selected];
}

arrow::csv::ReadOptions csv_read_options(const Json &parameters, std::int32_t block_size,
                                         const std::vector<std::string> *known_names = nullptr) {
    auto options = arrow::csv::ReadOptions::Defaults();
    options.use_threads = false;
    options.block_size = block_size;
    if (known_names != nullptr) {
        options.column_names = *known_names;
        options.skip_rows = parameters.at("header").get<bool>() ? 1 : 0;
    } else {
        const auto &names = parameters.at("column_names");
        if (!names.empty()) {
            options.column_names = names.get<std::vector<std::string>>();
            options.skip_rows = parameters.at("header").get<bool>() ? 1 : 0;
        } else {
            options.autogenerate_column_names = !parameters.at("header").get<bool>();
        }
    }
    return options;
}

arrow::csv::ParseOptions csv_parse_options(char delimiter, const Json &parameters,
                                            std::string &invalid_row_detail) {
    auto options = arrow::csv::ParseOptions::Defaults();
    options.delimiter = delimiter;
    options.quote_char = parameters.at("quote").get<std::string>().front();
    options.escape_char = parameters.at("escape").get<std::string>().front();
    options.escaping = options.escape_char != options.quote_char;
    options.double_quote = true;
    options.newlines_in_values = true;
    options.invalid_row_handler = [&invalid_row_detail](const arrow::csv::InvalidRow &row) {
        invalid_row_detail = "row " + std::to_string(row.number) + " has " +
            std::to_string(row.actual_columns) + " columns; expected " +
            std::to_string(row.expected_columns);
        return arrow::csv::InvalidRowResult::Error;
    };
    return options;
}

std::shared_ptr<arrow::DataType> csv_arrow_type(const std::string &name) {
    if (name == "string") return arrow::utf8();
    if (name == "integer") return arrow::int64();
    if (name == "real") return arrow::float64();
    if (name == "boolean") return arrow::boolean();
    throw std::invalid_argument("unsupported CSV column type: " + name);
}

std::shared_ptr<arrow::csv::StreamingReader> open_csv_reader(
    const std::filesystem::path &path, const std::string &encoding,
    const arrow::csv::ReadOptions &read_options,
    const arrow::csv::ParseOptions &parse_options,
    const arrow::csv::ConvertOptions &convert_options,
    std::string &invalid_row_detail) {
    auto input = std::make_shared<CsvTextInputStream>(path, encoding);
    auto reader_result = arrow::csv::StreamingReader::Make(
        arrow::io::default_io_context(), input, read_options, parse_options, convert_options);
    if (!reader_result.ok()) {
        auto detail = invalid_row_detail.empty() ? std::string{} : ": " + invalid_row_detail;
        throw std::runtime_error(reader_result.status().ToString() + detail);
    }
    return *reader_result;
}

Json csv_runtime_schema(const std::shared_ptr<arrow::Schema> &schema) {
    if (!schema || schema->num_fields() == 0)
        throw std::invalid_argument("CSV input has no columns");
    Json columns = Json::array();
    std::set<std::string> names;
    for (const auto &field : schema->fields()) {
        if (!field || field->name().empty() || !names.insert(field->name()).second)
            throw std::invalid_argument("CSV input has an empty or duplicate column name");
        const auto id = field->type()->id();
        std::string type;
        if (id == arrow::Type::BOOL) type = "boolean";
        else if (id == arrow::Type::INT8 || id == arrow::Type::INT16 ||
                 id == arrow::Type::INT32 || id == arrow::Type::INT64 ||
                 id == arrow::Type::UINT8 || id == arrow::Type::UINT16 ||
                 id == arrow::Type::UINT32 || id == arrow::Type::UINT64) type = "integer";
        else if (id == arrow::Type::FLOAT || id == arrow::Type::DOUBLE) type = "real";
        else type = "string";
        columns.push_back(Json{{"name", field->name()}, {"type", type}, {"nullable", true}});
    }
    return columns;
}

std::shared_ptr<arrow::RecordBatch> normalize_csv_batch(
    const std::shared_ptr<arrow::RecordBatch> &batch,
    const std::shared_ptr<arrow::Schema> &output_schema) {
    std::vector<std::shared_ptr<arrow::Array>> columns;
    columns.reserve(static_cast<std::size_t>(batch->num_columns()));
    for (int index = 0; index < batch->num_columns(); ++index) {
        const auto &source = batch->column(index);
        const auto &target = output_schema->field(index)->type();
        if (source->type()->Equals(target)) {
            columns.push_back(source);
            continue;
        }
        if (target->id() == arrow::Type::STRING) {
            arrow::StringBuilder builder;
            for (std::int64_t row = 0; row < batch->num_rows(); ++row) {
                if (source->IsNull(row)) {
                    const auto status = builder.AppendNull();
                    if (!status.ok()) throw std::runtime_error(status.ToString());
                    continue;
                }
                std::string value;
                if (source->type_id() == arrow::Type::STRING) {
                    value = std::static_pointer_cast<arrow::StringArray>(source)->GetString(row);
                } else if (source->type_id() == arrow::Type::LARGE_STRING) {
                    value = std::static_pointer_cast<arrow::LargeStringArray>(source)->GetString(row);
                } else {
                    const auto scalar = source->GetScalar(row);
                    if (!scalar.ok()) throw std::runtime_error(scalar.status().ToString());
                    value = (*scalar)->ToString();
                }
                const auto status = builder.Append(value);
                if (!status.ok()) throw std::runtime_error(status.ToString());
            }
            std::shared_ptr<arrow::Array> normalized;
            const auto status = builder.Finish(&normalized);
            if (!status.ok()) throw std::runtime_error(status.ToString());
            columns.push_back(std::move(normalized));
            continue;
        }
        if (target->id() == arrow::Type::INT64) {
            arrow::Int64Builder builder;
            for (std::int64_t row = 0; row < batch->num_rows(); ++row) {
                if (source->IsNull(row)) {
                    const auto status = builder.AppendNull();
                    if (!status.ok()) throw std::runtime_error(status.ToString());
                    continue;
                }
                const auto scalar = source->GetScalar(row);
                if (!scalar.ok()) throw std::runtime_error(scalar.status().ToString());
                const auto text = (*scalar)->ToString();
                std::int64_t value = 0;
                const auto parsed = std::from_chars(text.data(), text.data() + text.size(), value);
                if (parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size())
                    throw std::runtime_error("CSV column '" + batch->schema()->field(index)->name() +
                                             "' contains an integer outside the supported range at batch row " +
                                             std::to_string(row + 1));
                const auto status = builder.Append(value);
                if (!status.ok()) throw std::runtime_error(status.ToString());
            }
            std::shared_ptr<arrow::Array> normalized;
            const auto status = builder.Finish(&normalized);
            if (!status.ok()) throw std::runtime_error(status.ToString());
            columns.push_back(std::move(normalized));
            continue;
        }
        if (target->id() == arrow::Type::DOUBLE) {
            arrow::DoubleBuilder builder;
            for (std::int64_t row = 0; row < batch->num_rows(); ++row) {
                if (source->IsNull(row)) {
                    const auto status = builder.AppendNull();
                    if (!status.ok()) throw std::runtime_error(status.ToString());
                    continue;
                }
                const auto scalar = source->GetScalar(row);
                if (!scalar.ok()) throw std::runtime_error(scalar.status().ToString());
                const auto text = (*scalar)->ToString();
                double value = 0;
                const auto parsed = std::from_chars(text.data(), text.data() + text.size(), value);
                if (parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size())
                    throw std::runtime_error("CSV column '" + batch->schema()->field(index)->name() +
                                             "' contains a real value that cannot be represented at batch row " +
                                             std::to_string(row + 1));
                const auto status = builder.Append(value);
                if (!status.ok()) throw std::runtime_error(status.ToString());
            }
            std::shared_ptr<arrow::Array> normalized;
            const auto status = builder.Finish(&normalized);
            if (!status.ok()) throw std::runtime_error(status.ToString());
            columns.push_back(std::move(normalized));
            continue;
        }
        if (target->id() == arrow::Type::BOOL) {
            arrow::BooleanBuilder builder;
            for (std::int64_t row = 0; row < batch->num_rows(); ++row) {
                if (source->IsNull(row)) {
                    const auto status = builder.AppendNull();
                    if (!status.ok()) throw std::runtime_error(status.ToString());
                    continue;
                }
                const auto scalar = source->GetScalar(row);
                if (!scalar.ok()) throw std::runtime_error(scalar.status().ToString());
                auto text = (*scalar)->ToString();
                std::transform(text.begin(), text.end(), text.begin(), [](unsigned char character) {
                    return static_cast<char>(std::toupper(character));
                });
                if (text != "TRUE" && text != "FALSE" && text != "1" && text != "0")
                    throw std::runtime_error("CSV column '" + batch->schema()->field(index)->name() +
                                             "' contains an invalid Boolean at batch row " +
                                             std::to_string(row + 1));
                const auto status = builder.Append(text == "TRUE" || text == "1");
                if (!status.ok()) throw std::runtime_error(status.ToString());
            }
            std::shared_ptr<arrow::Array> normalized;
            const auto status = builder.Finish(&normalized);
            if (!status.ok()) throw std::runtime_error(status.ToString());
            columns.push_back(std::move(normalized));
            continue;
        }
        throw std::runtime_error("CSV column '" + batch->schema()->field(index)->name() +
                                 "' has an unsupported output type " + target->ToString());
    }
    return arrow::RecordBatch::Make(output_schema, batch->num_rows(), std::move(columns));
}

void validate_csv_options(const Json &parameters) {
    const auto path = parameters.at("csv_input_path");
    if (!path.is_string() || path.get<std::string>().empty())
        throw std::invalid_argument("csv_input_path must be a non-empty filesystem path");
    const auto header = parameters.at("header");
    if (!header.is_boolean()) throw std::invalid_argument("header must be a Boolean");
    const auto delimiter = parameters.value("delimiter", std::string("auto"));
    if (delimiter != "auto" && (delimiter.empty() || delimiter.size() != 1 ||
        delimiter.find_first_of("\r\n") != std::string::npos))
        throw std::invalid_argument("delimiter must be auto or one single-byte character");
    const auto encoding = parameters.at("encoding");
    if (!encoding.is_string() || (encoding != "utf-8" && encoding != "utf-16" && encoding != "latin-1"))
        throw std::invalid_argument("encoding must be utf-8, utf-16, or latin-1");
    for (const auto *name : {"quote", "escape"}) {
        const auto value = parameters.at(name);
        if (!value.is_string() || value.get<std::string>().size() != 1)
            throw std::invalid_argument(std::string(name) + " must contain exactly one UTF-8 byte");
    }
    const auto &names = parameters.at("column_names");
    if (!names.is_array()) throw std::invalid_argument("column_names must be an array of strings");
    std::set<std::string> unique_names;
    for (std::size_t index = 0; index < names.size(); ++index) {
        if (!names.at(index).is_string() || names.at(index).get<std::string>().empty() ||
            !unique_names.insert(names.at(index).get<std::string>()).second)
            throw std::invalid_argument("column_names must contain unique non-empty strings; invalid entry at index " +
                                        std::to_string(index));
    }
    const auto &types = parameters.at("column_types");
    if (!types.is_array()) throw std::invalid_argument("column_types must be an array of strings");
    for (std::size_t index = 0; index < types.size(); ++index) {
        if (!types.at(index).is_string())
            throw std::invalid_argument("column_types[" + std::to_string(index) + "] must be a string");
        static_cast<void>(csv_arrow_type(types.at(index).get<std::string>()));
    }
    if (!types.empty() && !names.empty() && types.size() != names.size())
        throw std::invalid_argument("column_types and column_names must have the same number of entries");
    if (!header.get<bool>() && names.empty())
        throw std::invalid_argument("headerless CSV input requires declared column_names");
    const auto &null_tokens = parameters.at("null_tokens");
    if (!null_tokens.is_array()) throw std::invalid_argument("null_tokens must be an array of strings");
    for (std::size_t index = 0; index < null_tokens.size(); ++index)
        if (!null_tokens.at(index).is_string())
            throw std::invalid_argument("null_tokens[" + std::to_string(index) + "] must be a string");
    static_cast<void>(unsigned_parameter(parameters, "max_rows", 5000000));
}

void validate_csv_path(const Json &parameters) {
    const auto path = parameters.at("csv_path").get<std::string>();
    if (path.empty())
        throw std::invalid_argument("csvPath must not be empty");
}

Json csv_list_item_json(const std::shared_ptr<arrow::Scalar> &scalar) {
    if (!scalar || !scalar->is_valid) return nullptr;
    if (const auto string_scalar = std::dynamic_pointer_cast<arrow::StringScalar>(scalar))
        return std::string(string_scalar->view());
    if (const auto list_scalar = std::dynamic_pointer_cast<arrow::BaseListScalar>(scalar)) {
        Json values = Json::array();
        if (!list_scalar->value) return values;
        values.get_ref<Json::array_t &>().reserve(static_cast<std::size_t>(list_scalar->value->length()));
        for (std::int64_t index = 0; index < list_scalar->value->length(); ++index) {
            const auto item = list_scalar->value->GetScalar(index);
            if (!item.ok()) throw std::runtime_error(item.status().ToString());
            values.push_back(csv_list_item_json(*item));
        }
        return values;
    }

    const auto rendered = scalar->ToString();
    try {
        return Json::parse(rendered);
    } catch (...) {
        return rendered;
    }
}

void validate_json_path(const Json &parameters) {
    const auto path = parameters.at("json_path").get<std::string>();
    if (path.empty())
        throw std::invalid_argument("json_path must not be empty");
}

Json write_table_csv(OperationExecutionContext &context, const Json &parameters,
                     const std::string &operation_instance, const Json &inputs) {
    validate_csv_path(parameters);
    const auto input = inputs.find("table");
    if (input == inputs.end() || !input->is_object())
        throw std::invalid_argument("Connect a table input.");
    const auto csv_path = parameters.at("csv_path").get<std::string>();
    std::string result_id;
    const auto result_ref = input->find("$result_ref");
    if (result_ref != input->end() && result_ref->is_string())
        result_id = result_ref->get<std::string>();
    if (result_id.empty()) {
        const auto descriptor_id = input->find("result_id");
        if (descriptor_id != input->end() && descriptor_id->is_string())
            result_id = descriptor_id->get<std::string>();
    }
    if (result_id.empty())
        throw std::invalid_argument("The connected table input must reference a published result.");
    if (context.data_proxy_session_id().empty() || context.data_proxy_run_id().empty())
        throw std::runtime_error("CSV result export requires an active service worker session.");

    static std::atomic_uint64_t request_sequence{0};
    const auto request_id = "csv-export-" + std::to_string(request_sequence.fetch_add(1));
    const auto schema_request = data_proxy::request(
        request_id + "-describe", context.data_proxy_session_id(), context.data_proxy_run_id(), {},
        operation_instance, {}, Json{{"method", "describe_result"}, {"result_id", result_id}});
    const auto schema_response = data_proxy::Envelope::from_json(context.request_data(schema_request));
    if (!schema_response.error_code.empty())
        throw std::runtime_error(schema_response.error_code + ": " + schema_response.error_message);
    const auto schema = schema_response.payload.value("schema", Json::array());
    if (!schema.is_array()) throw std::runtime_error("Published table result has an invalid schema.");

    static std::atomic_uint64_t export_sequence{0};
    const std::filesystem::path destination(csv_path);
    auto temporary_output = destination;
    temporary_output += ".streamfind-" +
        std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + "-" +
        std::to_string(export_sequence.fetch_add(1)) + ".tmp";
    struct TemporaryOutputCleanup {
        std::filesystem::path path;
        bool published{false};
        ~TemporaryOutputCleanup() {
            if (published) return;
            std::error_code ignored;
            std::filesystem::remove(path, ignored);
        }
    } cleanup{temporary_output};
    std::ofstream output(temporary_output, std::ios::out | std::ios::binary | std::ios::trunc);
    if (!output) throw std::invalid_argument("csv_path is not writable");
    const auto csv_cell = [](const Json &value) {
        if (value.is_null()) return std::string{};
        const auto text = value.is_string() ? value.get<std::string>() : value.dump();
        if (text.find_first_of(",\"\r\n") == std::string::npos) return text;
        std::string escaped = "\"";
        for (const auto character : text) escaped += character == '"' ? "\"\"" : std::string(1, character);
        return escaped + "\"";
    };
    std::vector<std::string> columns;
    columns.reserve(schema.size());
    for (const auto &column : schema) {
        if (!column.is_object() || !column.value("name", Json{}).is_string())
            throw std::runtime_error("Published table result has an invalid column definition.");
        columns.push_back(column.at("name").get<std::string>());
    }
    for (std::size_t index = 0; index < columns.size(); ++index) {
        if (index != 0) output << ',';
        output << csv_cell(columns[index]);
    }
    output << "\r\n";

    auto reader = open_result_reader(context, operation_instance, result_id, request_id);
    std::uint64_t offset = 0;
    for (;;) {
        const auto batch = reader->read_typed(offset, 4096, columns);
        if (!batch) break;
        for (std::int64_t row = 0; row < batch->num_rows(); ++row) {
            for (std::size_t index = 0; index < columns.size(); ++index) {
                if (index != 0) output << ',';
                const auto array = batch->column(static_cast<int>(index));
                if (array->IsNull(row)) continue;
                const auto scalar = array->GetScalar(row);
                if (!scalar.ok()) throw std::runtime_error(scalar.status().ToString());
                const auto string_scalar = std::dynamic_pointer_cast<arrow::StringScalar>(*scalar);
                const auto list_scalar = std::dynamic_pointer_cast<arrow::BaseListScalar>(*scalar);
                const Json value = list_scalar
                    ? csv_list_item_json(*scalar)
                    : string_scalar ? Json(std::string(string_scalar->view())) : Json((*scalar)->ToString());
                output << csv_cell(value);
            }
            output << "\r\n";
        }
        offset += static_cast<std::uint64_t>(batch->num_rows());
    }
    output.flush();
    if (!output) throw std::runtime_error("Failed while writing CSV output");
    output.close();
    if (!output) throw std::runtime_error("Failed while closing CSV output");
#ifdef _WIN32
    if (!MoveFileExW(temporary_output.c_str(), destination.c_str(),
                     MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
        throw std::runtime_error("cannot publish CSV output (Windows error " +
                                 std::to_string(GetLastError()) + ")");
#else
    std::error_code publish_error;
    std::filesystem::rename(temporary_output, destination, publish_error);
    if (publish_error) throw std::runtime_error("cannot publish CSV output: " + publish_error.message());
#endif
    cleanup.published = true;
    (void)operation_instance;
    return Json{{"status", "finished"}, {"csvPath", csv_path}};
}

Json write_json(OperationExecutionContext &, const Json &parameters,
                const std::string &operation_instance, const Json &inputs) {
    validate_json_path(parameters);
    const auto input = inputs.find("json");
    if (input == inputs.end() || !input->is_object())
        throw std::invalid_argument("Connect a JSON input.");
    const auto payload = input->find("payload");
    if (payload == input->end())
        throw std::invalid_argument("The connected JSON artifact has no payload.");
    const Json value = *payload;
    std::ofstream output(parameters.at("json_path").get<std::string>(), std::ios::out | std::ios::trunc);
    if (!output)
        throw std::invalid_argument("json_path is not writable");
    output << value.dump(2) << '\n';
    if (!output)
        throw std::runtime_error("Failed while writing JSON output");
    (void)operation_instance;
    return Json{{"status", "finished"}, {"jsonPath", parameters.at("json_path")}};
}

Json read_csv(OperationExecutionContext &context, const Json &parameters,
              const std::string &instance, const Json &) {
    validate_csv_options(parameters);
    const auto csv_path = parameters.at("csv_input_path").get<std::string>();
    const auto input_path = filesystem_path_from_utf8(csv_path);
    std::error_code file_error;
    const auto input_size = std::filesystem::file_size(input_path, file_error);
    if (file_error || !std::filesystem::is_regular_file(input_path, file_error) || file_error)
        throw std::invalid_argument("CSV input is not a readable regular file: " + csv_path +
                                    (file_error ? " (" + file_error.message() + ")" : std::string{}));
    const auto source_time = std::filesystem::last_write_time(input_path, file_error);
    if (file_error)
        throw std::runtime_error("Cannot inspect CSV file '" + csv_path + "': " + file_error.message());

    const auto encoding = parameters.at("encoding").get<std::string>();
    const auto read_block_size = csv_block_size(
        input_path, encoding, [&context] { return context.cancellation_requested(); });
    const auto requested_delimiter = parameters.value("delimiter", std::string("auto"));
    const auto delimiter = requested_delimiter == "auto"
        ? detect_csv_delimiter(input_path, encoding, parameters)
        : requested_delimiter.front();
    std::string invalid_row_detail;
    auto parse_options = csv_parse_options(delimiter, parameters, invalid_row_detail);
    auto convert_options = arrow::csv::ConvertOptions::Defaults();
    convert_options.strings_can_be_null = true;
    for (const auto &token : parameters.at("null_tokens")) {
        const auto text = token.get<std::string>();
        if (std::find(convert_options.null_values.begin(), convert_options.null_values.end(), text) ==
            convert_options.null_values.end())
            convert_options.null_values.push_back(text);
    }
    std::shared_ptr<arrow::csv::StreamingReader> reader;
    try {
        reader = open_csv_reader(input_path, encoding,
            csv_read_options(parameters, read_block_size), parse_options, convert_options,
            invalid_row_detail);
    } catch (const std::exception &exception) {
        throw std::runtime_error("CSV file '" + csv_path + "' schema inspection failed: " + exception.what());
    }
    const auto source_schema = reader->schema();
    if (!source_schema || source_schema->num_fields() == 0)
        throw std::invalid_argument("CSV file '" + csv_path + "' has no columns");

    const auto &declared_names = parameters.at("column_names");
    const auto &declared_types = parameters.at("column_types");
    if (!declared_names.empty() && declared_names.size() != static_cast<std::size_t>(source_schema->num_fields()))
        throw std::invalid_argument("CSV file '" + csv_path + "' has " + std::to_string(source_schema->num_fields()) +
                                    " columns, but column_names declares " +
                                    std::to_string(declared_names.size()) + ".");
    if (!declared_types.empty() && declared_types.size() != static_cast<std::size_t>(source_schema->num_fields()))
        throw std::invalid_argument("CSV file '" + csv_path + "' has " + std::to_string(source_schema->num_fields()) +
                                    " columns, but column_types declares " +
                                    std::to_string(declared_types.size()) + ".");

    std::vector<std::string> column_names;
    column_names.reserve(static_cast<std::size_t>(source_schema->num_fields()));
    for (const auto &field : source_schema->fields()) column_names.push_back(field->name());
    if (!declared_types.empty()) {
        convert_options.column_types.clear();
        for (std::size_t index = 0; index < declared_types.size(); ++index)
            convert_options.column_types.emplace(column_names[index],
                csv_arrow_type(declared_types.at(index).get<std::string>()));
        invalid_row_detail.clear();
        try {
            reader = open_csv_reader(input_path, encoding,
                csv_read_options(parameters, read_block_size, &column_names), parse_options,
                convert_options, invalid_row_detail);
        } catch (const std::exception &exception) {
            throw std::runtime_error("CSV file '" + csv_path + "' schema inspection failed: " + exception.what());
        }
    }
    const auto columns = csv_runtime_schema(reader->schema());
    const auto output_schema = result_table_arrow_schema(columns);
    const auto descriptor = Json{{"contract_id", "table"}, {"kind", "table"},
                                 {"format", "arrow-ipc-file"}, {"schema", columns},
                                 {"producer_operation", "streamfind.inputs.read_csv"},
                                 {"producer_instance", instance},
                                 {"workflow_revision", context.workflow_revision()},
                                 {"source_path", csv_path}, {"source_size_bytes", input_size},
                                 {"reader_options", { {"header", parameters.at("header")},
                                     {"delimiter", requested_delimiter}, {"detected_delimiter", std::string(1, delimiter)},
                                     {"encoding", encoding},
                                     {"quote", parameters.at("quote")},
                                     {"escape", parameters.at("escape")},
                                     {"null_tokens", parameters.at("null_tokens")},
                                     {"column_names", declared_names}, {"column_types", declared_types},
                                     {"strict_mode", true}, {"parser", "apache-arrow-csv"} }}};
    const auto allocation = context.outputs().begin(descriptor);
    const auto handle = allocation.value("output_handle", std::string{});
    if (handle.empty()) throw std::runtime_error("runtime did not allocate CSV output");
    try {
        const auto maximum_rows = unsigned_parameter(parameters, "max_rows", 5000000);
        std::uint64_t row_count = 0;
        std::uint64_t sequence = 0;
        for (;;) {
            if (context.cancellation_requested())
                throw std::runtime_error("CSV read was cancelled");
            std::shared_ptr<arrow::RecordBatch> batch;
            const auto status = reader->ReadNext(&batch);
            if (!status.ok()) {
                const auto detail = invalid_row_detail.empty() ? std::string{} : ": " + invalid_row_detail;
                throw std::runtime_error(status.ToString() + detail);
            }
            if (!batch) break;
            const auto batch_rows = static_cast<std::uint64_t>(batch->num_rows());
            if (batch_rows > maximum_rows - row_count)
                throw std::runtime_error("CSV file exceeded max_rows=" + std::to_string(maximum_rows));
            const auto normalized = normalize_csv_batch(batch, output_schema);
            context.outputs().write_table_batch(handle, sequence++, normalized);
            row_count += batch_rows;
            if (input_size > 0) {
                const auto bytes_read = std::max<std::int64_t>(0, reader->bytes_read());
                context.report_progress(
                    std::min(1.0, static_cast<double>(bytes_read) / static_cast<double>(input_size)),
                    "Read CSV " + std::to_string(row_count) + " rows");
            }
        }
        file_error.clear();
        const auto final_size = std::filesystem::file_size(input_path, file_error);
        if (file_error)
            throw std::runtime_error("CSV file '" + csv_path + "' could not be rechecked after parsing: " +
                                     file_error.message());
        const auto final_time = std::filesystem::last_write_time(input_path, file_error);
        if (file_error || final_size != input_size || final_time != source_time)
            throw std::runtime_error("CSV file '" + csv_path + "' changed while it was being read; no table was published.");
        const auto reference = context.outputs().finish(handle);
        return {{"status", "finished"}, {"rows", row_count}, {"emitted_results", {{"table", reference}}}};
    } catch (const std::exception &exception) {
        context.outputs().abort(handle, "CSV output failed for " + csv_path);
        throw std::runtime_error("CSV file '" + csv_path + "' could not be published: " + exception.what());
    } catch (...) {
        context.outputs().abort(handle, "CSV output failed for " + csv_path);
        throw;
    }
}

const Json &required_input(const Json &inputs, const char *port) {
    const auto found = inputs.find(port);
    if (found == inputs.end() || !found->is_object())
        throw std::invalid_argument(std::string("Connect a table input: ") + port + ".");
    return *found;
}

std::string required_result_id(const Json &input, const char *port) {
    const auto reference = input.find("$result_ref");
    if (reference != input.end() && reference->is_string() && !reference->get<std::string>().empty())
        return reference->get<std::string>();
    const auto result_id = input.find("result_id");
    if (result_id != input.end() && result_id->is_string() && !result_id->get<std::string>().empty())
        return result_id->get<std::string>();
    throw std::invalid_argument(std::string("Table input does not reference a published result: ") + port);
}

std::string source_output_port(const Json &input, const char *fallback) {
    for (const auto *field : {"output_port_id", "output_port", "contract_id"}) {
        const auto value = input.find(field);
        if (value != input.end() && value->is_string() && !value->get<std::string>().empty())
            return value->get<std::string>();
    }
    return fallback;
}

std::uint64_t required_result_row_count(const Json &descriptor, const char *port) {
    const auto found = descriptor.find("row_count");
    if (found == descriptor.end() || (!found->is_number_unsigned() && !found->is_number_integer()))
        throw std::invalid_argument(std::string("Published table has no valid row_count: ") + port);
    if (!found->is_number_unsigned() && found->is_number_integer() && found->get<std::int64_t>() < 0)
        throw std::invalid_argument(std::string("Published table has a negative row_count: ") + port);
    return found->get<std::uint64_t>();
}

Json request_result_descriptor(OperationExecutionContext &context, const std::string &instance,
                               const std::string &result_id, const std::string &request_id) {
    const auto response = data_proxy::Envelope::from_json(context.request_data(data_proxy::request(
        request_id, context.data_proxy_session_id(), context.data_proxy_run_id(), {}, instance, {},
        Json{{"method", "describe_result"}, {"result_id", result_id}})));
    if (!response.error_code.empty())
        throw std::runtime_error(response.error_code + ": " + response.error_message);
    const auto format = response.payload.value("format", std::string{});
    if (response.payload.value("kind", std::string{}) != "table" ||
        (format != "arrow-ipc-file" && format != "table-segments"))
        throw std::invalid_argument("Connected result is not a published Arrow table: " + result_id);
    return response.payload;
}

std::unique_ptr<data_proxy::ArrowFileBatchReader> open_result_reader(
    OperationExecutionContext &context, const std::string &instance,
    const std::string &result_id, const std::string &request_id) {
    const auto request = [&context, instance, request_id](const std::string &method, const std::string &id) {
        const auto response = data_proxy::Envelope::from_json(context.request_data(data_proxy::request(
            request_id + "-" + method, context.data_proxy_session_id(), context.data_proxy_run_id(), {},
            instance, {}, Json{{"method", method}, {"result_id", id}})));
        if (!response.error_code.empty())
            throw std::runtime_error(response.error_code + ": " + response.error_message);
        return response.payload;
    };
    return std::make_unique<data_proxy::ArrowFileBatchReader>(result_id,
        [request](const std::string &id) { return request("describe_result", id); },
        [&context, request](const std::string &id) {
            if (request("lease_result_input", id).value("lease_id", std::string{}).empty())
                throw std::runtime_error("Service did not grant a result read handle for " + id);
            return context.receive_result_input_handle();
        });
}

std::string artifact_element_type(const std::string &declared_type) {
    if (declared_type == "real" || declared_type == "number" || declared_type == "DOUBLE" ||
        declared_type == "FLOAT" || declared_type == "REAL") return "float64";
    if (declared_type == "integer" || declared_type == "BIGINT" || declared_type == "INTEGER" ||
        declared_type == "INT" || declared_type == "SMALLINT" || declared_type == "TINYINT") return "int64";
    if (declared_type == "string" || declared_type == "VARCHAR" || declared_type == "TEXT" ||
        declared_type == "STRING") return "string";
    if (declared_type == "boolean" || declared_type == "BOOLEAN" || declared_type == "BOOL") return "boolean";
    throw std::invalid_argument("unsupported conversion column type: " + declared_type);
}

void require_arrow_status(const arrow::Status &status) {
    if (!status.ok()) throw std::runtime_error(status.ToString());
}

double json_number_as_float64(const Json &value, const std::string &where) {
    if (!value.is_number()) throw std::invalid_argument(where + " must be a non-null number");
    if (value.is_number_float()) {
        const auto number = value.get<double>();
        if (!std::isfinite(number)) throw std::invalid_argument(where + " must be finite");
        return number;
    }
    if (value.is_number_unsigned()) {
        const auto number = value.get<std::uint64_t>();
        if (!integer_is_exact_double(number))
            throw std::invalid_argument(where + " cannot be represented exactly as float64");
        return static_cast<double>(number);
    }
    const auto number = value.get<std::int64_t>();
    if (!integer_is_exact_double(number))
        throw std::invalid_argument(where + " cannot be represented exactly as float64");
    return static_cast<double>(number);
}

std::int64_t json_number_as_int64(const Json &value, const std::string &where) {
    if (value.is_number_unsigned()) {
        const auto number = value.get<std::uint64_t>();
        if (number > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()))
            throw std::invalid_argument(where + " is outside the int64 range");
        return static_cast<std::int64_t>(number);
    }
    if (value.is_number_integer()) return value.get<std::int64_t>();
    throw std::invalid_argument(where + " must be an integer");
}

double arrow_number_as_float64(const std::shared_ptr<arrow::Scalar> &scalar,
                               const std::string &column, std::uint64_t row) {
    const auto where = "column '" + column + "' at one-based row " + std::to_string(row);
    if (!scalar || !scalar->is_valid) throw std::invalid_argument(where + " is null");
    if (const auto value = std::dynamic_pointer_cast<arrow::DoubleScalar>(scalar)) {
        if (!std::isfinite(value->value)) throw std::invalid_argument(where + " is not finite");
        return value->value;
    }
    if (const auto value = std::dynamic_pointer_cast<arrow::FloatScalar>(scalar)) {
        if (!std::isfinite(value->value)) throw std::invalid_argument(where + " is not finite");
        return static_cast<double>(value->value);
    }
    if (const auto value = std::dynamic_pointer_cast<arrow::Int64Scalar>(scalar)) {
        if (!integer_is_exact_double(value->value))
            throw std::invalid_argument(where + " cannot be represented exactly as float64");
        return static_cast<double>(value->value);
    }
    if (const auto value = std::dynamic_pointer_cast<arrow::Int32Scalar>(scalar)) return value->value;
    if (const auto value = std::dynamic_pointer_cast<arrow::Int16Scalar>(scalar)) return value->value;
    if (const auto value = std::dynamic_pointer_cast<arrow::Int8Scalar>(scalar)) return value->value;
    if (const auto value = std::dynamic_pointer_cast<arrow::UInt64Scalar>(scalar)) {
        if (!integer_is_exact_double(value->value))
            throw std::invalid_argument(where + " cannot be represented exactly as float64");
        return static_cast<double>(value->value);
    }
    if (const auto value = std::dynamic_pointer_cast<arrow::UInt32Scalar>(scalar)) return value->value;
    if (const auto value = std::dynamic_pointer_cast<arrow::UInt16Scalar>(scalar)) return value->value;
    if (const auto value = std::dynamic_pointer_cast<arrow::UInt8Scalar>(scalar)) return value->value;
    throw std::invalid_argument(where + " is not a supported integer or real value");
}

Json arrow_primitive_to_json(const std::shared_ptr<arrow::Scalar> &scalar,
                             const std::string &declared_type,
                             const std::string &column, std::uint64_t row) {
    if (!scalar || !scalar->is_valid) return nullptr;
    const auto type = artifact_element_type(declared_type);
    const auto where = "column '" + column + "' at one-based row " + std::to_string(row);
    if (type == "float64") return json_number_as_float64(
        [&]() -> Json {
            if (const auto value = std::dynamic_pointer_cast<arrow::DoubleScalar>(scalar)) return value->value;
            if (const auto value = std::dynamic_pointer_cast<arrow::FloatScalar>(scalar)) return value->value;
            if (const auto value = std::dynamic_pointer_cast<arrow::Int64Scalar>(scalar)) return value->value;
            if (const auto value = std::dynamic_pointer_cast<arrow::Int32Scalar>(scalar)) return value->value;
            if (const auto value = std::dynamic_pointer_cast<arrow::Int16Scalar>(scalar)) return value->value;
            if (const auto value = std::dynamic_pointer_cast<arrow::Int8Scalar>(scalar)) return value->value;
            if (const auto value = std::dynamic_pointer_cast<arrow::UInt64Scalar>(scalar)) return value->value;
            if (const auto value = std::dynamic_pointer_cast<arrow::UInt32Scalar>(scalar)) return value->value;
            if (const auto value = std::dynamic_pointer_cast<arrow::UInt16Scalar>(scalar)) return value->value;
            if (const auto value = std::dynamic_pointer_cast<arrow::UInt8Scalar>(scalar)) return value->value;
            throw std::invalid_argument(where + " is incompatible with its declared real type");
        }(), where);
    if (type == "int64") {
        if (const auto value = std::dynamic_pointer_cast<arrow::Int64Scalar>(scalar)) return value->value;
        if (const auto value = std::dynamic_pointer_cast<arrow::UInt64Scalar>(scalar)) {
            if (value->value > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()))
                throw std::invalid_argument(where + " is outside the int64 range");
            return value->value;
        }
        if (const auto value = std::dynamic_pointer_cast<arrow::Int32Scalar>(scalar)) return value->value;
        if (const auto value = std::dynamic_pointer_cast<arrow::Int16Scalar>(scalar)) return value->value;
        if (const auto value = std::dynamic_pointer_cast<arrow::Int8Scalar>(scalar)) return value->value;
        if (const auto value = std::dynamic_pointer_cast<arrow::UInt32Scalar>(scalar)) return value->value;
        if (const auto value = std::dynamic_pointer_cast<arrow::UInt16Scalar>(scalar)) return value->value;
        if (const auto value = std::dynamic_pointer_cast<arrow::UInt8Scalar>(scalar)) return value->value;
        throw std::invalid_argument(where + " is incompatible with its declared integer type");
    }
    if (type == "string") {
        if (const auto value = std::dynamic_pointer_cast<arrow::StringScalar>(scalar))
            return std::string(value->view());
        if (const auto value = std::dynamic_pointer_cast<arrow::LargeStringScalar>(scalar))
            return std::string(value->view());
        throw std::invalid_argument(where + " is incompatible with its declared string type");
    }
    if (const auto value = std::dynamic_pointer_cast<arrow::BooleanScalar>(scalar)) return value->value;
    throw std::invalid_argument(where + " is incompatible with its declared Boolean type");
}

Json publish_json_artifact(OperationExecutionContext &context, const std::string &operation,
                           const std::string &instance, const std::string &port,
                           const std::string &contract, const Json &payload,
                           const Json &artifact, const Json &provenance = Json::object()) {
    const Json descriptor{{"contract_id", contract}, {"kind", "json"}, {"format", "json"},
                          {"media_type", "application/json"}, {"output_port", port},
                          {"artifact", artifact}, {"producer_operation", operation},
                          {"producer_instance", instance},
                          {"workflow_revision", context.workflow_revision()}};
    const auto allocation = context.outputs().begin(descriptor);
    const auto handle = allocation.value("output_handle", std::string{});
    if (handle.empty()) throw std::runtime_error("runtime did not allocate JSON output " + port);
    try {
        const auto encoded = payload.dump();
        context.outputs().write(handle, 0,
            std::vector<unsigned char>(encoded.begin(), encoded.end()));
        Json metadata{{"contract_id", contract}, {"kind", "json"},
                      {"media_type", "application/json"},
                      {"producer_operation", operation}, {"producer_instance", instance},
                      {"workflow_revision", context.workflow_revision()}};
        if (!provenance.empty()) metadata["provenance"] = provenance;
        return context.outputs().finish(handle, metadata);
    } catch (...) {
        context.outputs().abort(handle, "typed JSON artifact publication failed for " + port);
        throw;
    }
}

Json source_row_provenance(const Json &descriptor, const std::string &result_id) {
    Json provenance{{"source_result_id", result_id}, {"source_row_numbering", "one_based_table_row"}};
    if (descriptor.contains("source_path")) provenance["source_path"] = descriptor.at("source_path");
    if (descriptor.contains("source_size_bytes")) provenance["source_size_bytes"] = descriptor.at("source_size_bytes");
    return provenance;
}

Json array_artifact(const std::string &element_type, std::size_t count,
                    Json axis, const std::string &meaning = {}) {
    Json artifact{{"schema_version", 1}, {"shape", "array"},
                  {"element_type", element_type}, {"dimensions", Json::array({count})},
                  {"axes", Json::array({std::move(axis)})},
                  {"element_nullable", false}, {"layout", "row_major"}};
    if (!meaning.empty()) artifact["meaning"] = meaning;
    return artifact;
}

std::shared_ptr<arrow::RecordBatch> read_aligned_window(
    data_proxy::ArrowFileBatchReader &reader, const std::shared_ptr<arrow::Schema> &schema,
    std::uint64_t offset, std::uint64_t limit);

std::uint64_t conversion_row_limit(const Json &parameters) {
    const auto maximum = unsigned_parameter(parameters, "max_rows", 250000);
    if (maximum == 0 || maximum > 250000)
        throw std::invalid_argument("max_rows must be between 1 and 250000 for typed JSON conversions");
    return maximum;
}

std::pair<std::size_t, Json> table_column_index(const Json &schema, const std::string &name) {
    if (!schema.is_array()) throw std::invalid_argument("source table has no published column schema");
    for (std::size_t index = 0; index < schema.size(); ++index) {
        if (schema.at(index).value("name", std::string{}) == name)
            return {index, schema.at(index)};
    }
    throw std::invalid_argument("source table has no column named '" + name + "'");
}

Json table_column_to_array(OperationExecutionContext &context, const Json &parameters,
                           const std::string &instance, const Json &inputs) {
    const auto &input = required_input(inputs, "table");
    const auto result_id = required_result_id(input, "table");
    const auto source = request_result_descriptor(context, instance, result_id, "table-to-array-schema");
    const auto column_name = parameters.at("column_name").get<std::string>();
    const auto meaning = parameters.at("values_definition").get<std::string>();
    if (column_name.empty() || meaning.empty() || meaning.size() > 256)
        throw std::invalid_argument("column_name must be non-empty and values_definition must contain 1 to 256 bytes");
    const auto [column_index, column] = table_column_index(source.at("schema"), column_name);
    const auto declared_type = column.value("type", std::string{});
    const auto source_element_type = artifact_element_type(declared_type);
    if (source_element_type != "float64" && source_element_type != "int64")
        throw std::invalid_argument("column '" + column_name + "' must have an integer or real type");
    const auto rows = required_result_row_count(source, "table");
    const auto max_rows = conversion_row_limit(parameters);
    if (rows > max_rows)
        throw std::invalid_argument("source table has " + std::to_string(rows) +
                                    " rows, exceeding max_rows=" + std::to_string(max_rows));
    const auto policy = parameters.value("null_policy", std::string("fail"));
    if (policy != "fail" && policy != "drop_pair")
        throw std::invalid_argument("null_policy must be fail or drop_pair");

    Json values = Json::array();
    Json source_rows = Json::array();
    const auto input_schema = result_table_arrow_schema(source.at("schema"));
    auto reader = open_result_reader(context, instance, result_id, "table-to-array-read");
    for (std::uint64_t offset = 0; offset < rows;) {
        if (context.cancellation_requested()) throw Error(ErrorCode::Cancelled, "table to array conversion was cancelled");
        const auto count = std::min<std::uint64_t>(4096, rows - offset);
        const auto batch = read_aligned_window(*reader, input_schema, offset, count);
        if (!batch || static_cast<std::uint64_t>(batch->num_rows()) != count ||
            static_cast<std::size_t>(batch->num_columns()) != source.at("schema").size())
            throw std::runtime_error("source table batch count does not match its published descriptor");
        const auto array = batch->column(static_cast<int>(column_index));
        for (std::int64_t row = 0; row < batch->num_rows(); ++row) {
            const auto one_based_row = offset + static_cast<std::uint64_t>(row) + 1;
            auto scalar_result = array->GetScalar(row);
            if (!scalar_result.ok()) throw std::runtime_error(scalar_result.status().ToString());
            if (!(*scalar_result)->is_valid) {
                if (policy == "fail")
                    throw std::invalid_argument("column '" + column_name + "' is null at one-based row " +
                                                std::to_string(one_based_row));
                continue;
            }
            values.push_back(arrow_number_as_float64(*scalar_result, column_name, one_based_row));
            source_rows.push_back(one_based_row);
        }
        offset += count;
    }
    const auto provenance = source_row_provenance(source, result_id);
    const auto source_reference = publish_json_artifact(context, "streamfind.converters.table_column_to_array",
        instance, "source_rows", "source_rows", source_rows,
        array_artifact("int64", source_rows.size(), {{"id", "row"}}, "one-based source table row"), provenance);
    auto axis = Json::object();
    axis["id"] = "row";
    axis["coordinates_result_id"] = source_reference.value("result_id", std::string{});
    if (axis.at("coordinates_result_id").get<std::string>().empty())
        throw std::runtime_error("source row array was published without a result ID");
    const auto values_reference = publish_json_artifact(context, "streamfind.converters.table_column_to_array",
        instance, "values", "values", values,
        array_artifact("float64", values.size(), axis, meaning), provenance);
    return {{"status", "finished"}, {"rows", values.size()},
            {"emitted_results", {{"values", values_reference}, {"source_rows", source_reference}}}};
}

Json table_xy_to_arrays(OperationExecutionContext &context, const Json &parameters,
                        const std::string &instance, const Json &inputs) {
    const auto &input = required_input(inputs, "table");
    const auto result_id = required_result_id(input, "table");
    const auto source = request_result_descriptor(context, instance, result_id, "table-xy-schema");
    const auto x_name = parameters.at("x_column").get<std::string>();
    const auto y_name = parameters.at("y_column").get<std::string>();
    const auto x_meaning = parameters.at("x_values_definition").get<std::string>();
    const auto y_meaning = parameters.at("y_values_definition").get<std::string>();
    if (x_name.empty() || y_name.empty() || x_name == y_name)
        throw std::invalid_argument("x_column and y_column must name two different non-empty columns");
    for (const auto &[name, meaning] : {std::pair<std::string, std::string>{"x_values_definition", x_meaning},
                                        {"y_values_definition", y_meaning}})
        if (meaning.empty() || meaning.size() > 256)
            throw std::invalid_argument(name + " must contain 1 to 256 bytes");
    const auto [x_index, x_column] = table_column_index(source.at("schema"), x_name);
    const auto [y_index, y_column] = table_column_index(source.at("schema"), y_name);
    for (const auto &[name, column] : {std::pair<std::string, Json>{x_name, x_column}, {y_name, y_column}}) {
        const auto type = artifact_element_type(column.value("type", std::string{}));
        if (type != "float64" && type != "int64")
            throw std::invalid_argument("column '" + name + "' must have an integer or real type");
    }
    const auto rows = required_result_row_count(source, "table");
    const auto max_rows = conversion_row_limit(parameters);
    if (rows > max_rows)
        throw std::invalid_argument("source table has " + std::to_string(rows) +
                                    " rows, exceeding max_rows=" + std::to_string(max_rows));
    const auto policy = parameters.value("null_policy", std::string("fail"));
    if (policy != "fail" && policy != "drop_pair")
        throw std::invalid_argument("null_policy must be fail or drop_pair");

    Json x_values = Json::array();
    Json y_values = Json::array();
    Json source_rows = Json::array();
    const auto input_schema = result_table_arrow_schema(source.at("schema"));
    auto reader = open_result_reader(context, instance, result_id, "table-xy-read");
    for (std::uint64_t offset = 0; offset < rows;) {
        if (context.cancellation_requested()) throw Error(ErrorCode::Cancelled, "paired array conversion was cancelled");
        const auto count = std::min<std::uint64_t>(4096, rows - offset);
        const auto batch = read_aligned_window(*reader, input_schema, offset, count);
        if (!batch || static_cast<std::uint64_t>(batch->num_rows()) != count ||
            static_cast<std::size_t>(batch->num_columns()) != source.at("schema").size())
            throw std::runtime_error("source table batch count does not match its published descriptor");
        for (std::int64_t row = 0; row < batch->num_rows(); ++row) {
            const auto one_based_row = offset + static_cast<std::uint64_t>(row) + 1;
            auto x_scalar = batch->column(static_cast<int>(x_index))->GetScalar(row);
            auto y_scalar = batch->column(static_cast<int>(y_index))->GetScalar(row);
            if (!x_scalar.ok()) throw std::runtime_error(x_scalar.status().ToString());
            if (!y_scalar.ok()) throw std::runtime_error(y_scalar.status().ToString());
            if (!(*x_scalar)->is_valid || !(*y_scalar)->is_valid) {
                if (policy == "fail") {
                    const auto &bad = !(*x_scalar)->is_valid ? x_name : y_name;
                    throw std::invalid_argument("column '" + bad + "' is null at one-based row " +
                                                std::to_string(one_based_row));
                }
                continue;
            }
            x_values.push_back(arrow_number_as_float64(*x_scalar, x_name, one_based_row));
            y_values.push_back(arrow_number_as_float64(*y_scalar, y_name, one_based_row));
            source_rows.push_back(one_based_row);
        }
        offset += count;
    }
    if (x_values.size() != y_values.size() || x_values.size() != source_rows.size())
        throw std::runtime_error("paired array row mapping produced inconsistent lengths");

    const auto operation = "streamfind.converters.table_xy_to_arrays";
    const auto provenance = source_row_provenance(source, result_id);
    const auto source_reference = publish_json_artifact(context, operation, instance,
        "source_rows", "source_rows", source_rows,
        array_artifact("int64", source_rows.size(), {{"id", "row"}}, "one-based source table row"), provenance);
    const auto source_row_id = source_reference.value("result_id", std::string{});
    if (source_row_id.empty()) throw std::runtime_error("source row array was published without a result ID");
    const auto axis = Json{{"id", "row"}, {"coordinates_result_id", source_row_id}};
    const auto x_reference = publish_json_artifact(context, operation, instance,
        "x_values", "x_values", x_values,
        array_artifact("float64", x_values.size(), axis, x_meaning), provenance);
    const auto y_reference = publish_json_artifact(context, operation, instance,
        "y_values", "y_values", y_values,
        array_artifact("float64", y_values.size(), axis, y_meaning), provenance);
    return {{"status", "finished"}, {"rows", x_values.size()},
            {"emitted_results", {{"x_values", x_reference}, {"y_values", y_reference},
                                  {"source_rows", source_reference}}}};
}

std::vector<std::string> conversion_names(const Json &parameters, const Json &columns,
                                          const Json &types) {
    if (!columns.is_array() || !types.is_array() || columns.empty() || columns.size() != types.size())
        throw std::invalid_argument("column_names and column_types must be non-empty arrays of equal length");
    if (columns.size() > 128)
        throw std::invalid_argument("column conversion supports at most 128 columns");
    std::set<std::string> seen;
    std::vector<std::string> names;
    names.reserve(columns.size());
    for (std::size_t index = 0; index < columns.size(); ++index) {
        if (!columns.at(index).is_string() || columns.at(index).get<std::string>().empty())
            throw std::invalid_argument("column_names[" + std::to_string(index) + "] must be a non-empty string");
        if (!types.at(index).is_string())
            throw std::invalid_argument("column_types[" + std::to_string(index) + "] must be a string");
        const auto name = columns.at(index).get<std::string>();
        if (!seen.insert(name).second)
            throw std::invalid_argument("column_names must be unique; duplicate name: " + name);
        const auto type = types.at(index).get<std::string>();
        if (type != "string" && type != "integer" && type != "real" && type != "boolean")
            throw std::invalid_argument("column_types[" + std::to_string(index) +
                                        "] must be string, integer, real, or boolean");
        names.push_back(name);
    }
    (void)parameters;
    return names;
}

void validate_json_table_value(const Json &value, const std::string &type,
                               const std::string &column, std::size_t row) {
    if (value.is_null()) return;
    const auto where = "column '" + column + "' at one-based row " + std::to_string(row + 1);
    if (type == "string" && !value.is_string())
        throw std::invalid_argument(where + " must be a string or null");
    if (type == "integer") static_cast<void>(json_number_as_int64(value, where));
    if (type == "real") static_cast<void>(json_number_as_float64(value, where));
    if (type == "boolean" && !value.is_boolean())
        throw std::invalid_argument(where + " must be a Boolean or null");
}

std::shared_ptr<arrow::Array> make_json_column_batch(const Json &values, const std::string &type,
                                                     std::size_t start, std::size_t count) {
    if (type == "string") {
        arrow::StringBuilder builder;
        for (std::size_t row = start; row < start + count; ++row) {
            const auto &value = values.at(row);
            if (value.is_null()) require_arrow_status(builder.AppendNull());
            else require_arrow_status(builder.Append(value.get<std::string>()));
        }
        std::shared_ptr<arrow::Array> output;
        require_arrow_status(builder.Finish(&output));
        return output;
    }
    if (type == "integer") {
        arrow::Int64Builder builder;
        for (std::size_t row = start; row < start + count; ++row) {
            const auto &value = values.at(row);
            if (value.is_null()) require_arrow_status(builder.AppendNull());
            else require_arrow_status(builder.Append(json_number_as_int64(value, "column value")));
        }
        std::shared_ptr<arrow::Array> output;
        require_arrow_status(builder.Finish(&output));
        return output;
    }
    if (type == "real") {
        arrow::DoubleBuilder builder;
        for (std::size_t row = start; row < start + count; ++row) {
            const auto &value = values.at(row);
            if (value.is_null()) require_arrow_status(builder.AppendNull());
            else require_arrow_status(builder.Append(json_number_as_float64(value, "column value")));
        }
        std::shared_ptr<arrow::Array> output;
        require_arrow_status(builder.Finish(&output));
        return output;
    }
    arrow::BooleanBuilder builder;
    for (std::size_t row = start; row < start + count; ++row) {
        const auto &value = values.at(row);
        if (value.is_null()) require_arrow_status(builder.AppendNull());
        else require_arrow_status(builder.Append(value.get<bool>()));
    }
    std::shared_ptr<arrow::Array> output;
    require_arrow_status(builder.Finish(&output));
    return output;
}

std::shared_ptr<arrow::DataType> arrow_type_for_conversion(const std::string &type) {
    if (type == "string") return arrow::utf8();
    if (type == "integer") return arrow::int64();
    if (type == "real") return arrow::float64();
    if (type == "boolean") return arrow::boolean();
    throw std::invalid_argument("unsupported conversion type: " + type);
}

Json publish_converted_table(OperationExecutionContext &context, const std::string &operation,
                             const std::string &instance, const std::vector<std::string> &names,
                             const Json &types, const std::vector<Json> &columns,
                             const Json &provenance) {
    if (names.size() != types.size() || names.size() != columns.size())
        throw std::invalid_argument("table conversion column declarations do not match their values");
    const std::size_t row_count = columns.empty() ? 0 : columns.front().size();
    if (row_count > 250000 || (names.size() != 0 && row_count > 1000000 / names.size()))
        throw std::invalid_argument("table conversion exceeds the bounded row or cell limit");
    Json schema = Json::array();
    std::vector<std::shared_ptr<arrow::Field>> fields;
    fields.reserve(names.size());
    for (std::size_t column = 0; column < names.size(); ++column) {
        if (!columns[column].is_array() || columns[column].size() != row_count)
            throw std::invalid_argument("column '" + names[column] + "' does not have the same row count as the other arrays");
        const auto type = types.at(column).get<std::string>();
        for (std::size_t row = 0; row < row_count; ++row)
            validate_json_table_value(columns[column].at(row), type, names[column], row);
        schema.push_back({{"name", names[column]}, {"type", type}, {"nullable", true}});
        fields.push_back(arrow::field(names[column], arrow_type_for_conversion(type), true));
    }
    const auto arrow_schema = arrow::schema(std::move(fields));
    Json descriptor{{"contract_id", "table"}, {"kind", "table"},
                    {"format", "arrow-ipc-file"}, {"schema", schema},
                    {"row_count", row_count}, {"producer_operation", operation},
                    {"producer_instance", instance}, {"workflow_revision", context.workflow_revision()}};
    if (!provenance.empty()) descriptor["provenance"] = provenance;
    const auto allocation = context.outputs().begin(descriptor);
    const auto handle = allocation.value("output_handle", std::string{});
    if (handle.empty()) throw std::runtime_error("runtime did not allocate converted table output");
    try {
        std::uint64_t sequence = 0;
        for (std::size_t start = 0; start < row_count; start += 4096) {
            if (context.cancellation_requested())
                throw Error(ErrorCode::Cancelled, "table conversion was cancelled");
            const auto count = std::min<std::size_t>(4096, row_count - start);
            std::vector<std::shared_ptr<arrow::Array>> arrays;
            arrays.reserve(columns.size());
            for (std::size_t column = 0; column < columns.size(); ++column)
                arrays.push_back(make_json_column_batch(columns[column], types.at(column).get<std::string>(), start, count));
            const auto batch = arrow::RecordBatch::Make(arrow_schema, static_cast<std::int64_t>(count), std::move(arrays));
            context.outputs().write_table_batch(handle, sequence++, batch);
        }
        return context.outputs().finish(handle);
    } catch (...) {
        context.outputs().abort(handle, "typed table conversion failed");
        throw;
    }
}

Json arrays_to_table(OperationExecutionContext &context, const Json &parameters,
                     const std::string &instance, const Json &inputs) {
    const auto &column_data = required_port_value(inputs, "columns");
    const auto names = conversion_names(parameters, parameters.at("column_names"), parameters.at("column_types"));
    if (!column_data.is_array())
        throw std::invalid_argument("columns must contain one connected array per table column");
    if (column_data.size() != names.size())
        throw std::invalid_argument("columns must contain exactly one array per declared column");
    std::vector<Json> columns;
    columns.reserve(names.size());
    for (std::size_t index = 0; index < column_data.size(); ++index) {
        const auto &column = input_payload(column_data.at(index));
        if (!column.is_array())
            throw std::invalid_argument("connected column " + std::to_string(index + 1) + " must be a JSON array");
        columns.push_back(column);
    }
    const auto row_count = columns.front().size();
    const auto max_rows = conversion_row_limit(parameters);
    if (row_count > max_rows)
        throw std::invalid_argument("arrays contain " + std::to_string(row_count) +
                                    " rows, exceeding max_rows=" + std::to_string(max_rows));
    const auto reference = publish_converted_table(context, "streamfind.converters.arrays_to_table",
        instance, names, parameters.at("column_types"), columns,
        {{"source_row_column", std::find(names.begin(), names.end(), "source_rows") != names.end()
            ? "source_rows" : std::find(names.begin(), names.end(), "source_row") != names.end()
                ? "source_row" : ""}});
    return {{"status", "finished"}, {"rows", row_count}, {"emitted_results", {{"table", reference}}}};
}

Json record_to_table(OperationExecutionContext &context, const Json &parameters,
                     const std::string &instance, const Json &inputs) {
    const auto &record = required_port_value(inputs, "record");
    if (!record.is_object()) throw std::invalid_argument("record must be a JSON object");
    const auto names = conversion_names(parameters, parameters.at("column_names"), parameters.at("column_types"));
    if (record.size() != names.size())
        throw std::invalid_argument("record must contain exactly the fields declared by column_names");
    std::vector<Json> columns;
    columns.reserve(names.size());
    for (std::size_t index = 0; index < names.size(); ++index) {
        if (!record.contains(names[index]))
            throw std::invalid_argument("record is missing declared field '" + names[index] + "'");
        columns.push_back(Json::array({record.at(names[index])}));
    }
    const auto reference = publish_converted_table(context, "streamfind.converters.record_to_table",
        instance, names, parameters.at("column_types"), columns, Json::object());
    return {{"status", "finished"}, {"rows", 1}, {"emitted_results", {{"table", reference}}}};
}

Json table_row_to_record(OperationExecutionContext &context, const Json &parameters,
                         const std::string &instance, const Json &inputs) {
    const auto &input = required_input(inputs, "table");
    const auto result_id = required_result_id(input, "table");
    const auto source = request_result_descriptor(context, instance, result_id, "table-row-record-schema");
    const auto row_index_value = parameters.at("row_index");
    if (!row_index_value.is_number_integer() && !row_index_value.is_number_unsigned())
        throw std::invalid_argument("row_index must be a non-negative integer");
    const auto row_index = json_number_as_int64(row_index_value, "row_index");
    if (row_index < 0) throw std::invalid_argument("row_index must be non-negative");
    const auto row_count = required_result_row_count(source, "table");
    if (static_cast<std::uint64_t>(row_index) >= row_count)
        throw std::invalid_argument("row_index " + std::to_string(row_index) +
                                    " is outside the input table with " + std::to_string(row_count) + " rows");
    const auto schema = source.value("schema", Json::array());
    if (!schema.is_array() || schema.empty() || schema.size() > 128)
        throw std::invalid_argument("source table must publish between 1 and 128 columns");
    Json record = Json::object();
    Json fields = Json::array();
    for (const auto &column : schema) {
        const auto name = column.value("name", std::string{});
        const auto type = artifact_element_type(column.value("type", std::string{}));
        fields.push_back({{"name", name}, {"element_type", type}, {"required", true},
                          {"nullable", column.value("nullable", true)}});
    }
    const auto input_schema = result_table_arrow_schema(schema);
    auto reader = open_result_reader(context, instance, result_id, "table-row-record-read");
    const auto batch = read_aligned_window(*reader, input_schema,
                                           static_cast<std::uint64_t>(row_index), 1);
    if (!batch || batch->num_rows() != 1 || static_cast<std::size_t>(batch->num_columns()) != schema.size())
        throw std::runtime_error("source table row count does not match its published descriptor");
    for (std::size_t index = 0; index < schema.size(); ++index) {
        const auto name = schema.at(index).at("name").get<std::string>();
        auto scalar = batch->column(static_cast<int>(index))->GetScalar(0);
        if (!scalar.ok()) throw std::runtime_error(scalar.status().ToString());
        record[name] = arrow_primitive_to_json(*scalar, schema.at(index).at("type").get<std::string>(),
                                               name, static_cast<std::uint64_t>(row_index) + 1);
    }
    const auto provenance = source_row_provenance(source, result_id);
    auto row_provenance = provenance;
    row_provenance["source_row"] = row_index + 1;
    const auto reference = publish_json_artifact(context, "streamfind.converters.table_row_to_record",
        instance, "record", "record", record,
        {{"schema_version", 1}, {"shape", "record"}, {"nullable", false}, {"fields", fields}},
        row_provenance);
    return {{"status", "finished"}, {"source_row", row_index + 1},
            {"emitted_results", {{"record", reference}}}};
}

Json table_row_count(OperationExecutionContext &context, const Json &,
                     const std::string &instance, const Json &inputs) {
    if (context.cancellation_requested())
        throw Error(ErrorCode::Cancelled, "table row count was cancelled");
    const auto &input = required_input(inputs, "table");
    const auto result_id = required_result_id(input, "table");
    const auto descriptor = request_result_descriptor(
        context, instance, result_id, "table-row-count-" + instance);
    return required_result_row_count(descriptor, "table input");
}

std::string upper_copy(std::string value) {
    std::transform(value.begin(), value.end(), value.begin(),
                   [](unsigned char character) { return static_cast<char>(std::toupper(character)); });
    return value;
}

std::shared_ptr<arrow::RecordBatch> read_aligned_window(
    data_proxy::ArrowFileBatchReader &reader, const std::shared_ptr<arrow::Schema> &schema,
    std::uint64_t offset, std::uint64_t limit) {
    std::vector<std::vector<std::shared_ptr<arrow::Array>>> columns(schema->num_fields());
    std::uint64_t rows_read = 0;
    while (rows_read < limit) {
        auto part = reader.read_typed(offset + rows_read, limit - rows_read);
        if (!part) break;
        if (part->schema()->num_fields() != schema->num_fields())
            throw std::runtime_error("Arrow input schema changed while binding columns");
        for (int index = 0; index < schema->num_fields(); ++index) {
            if (!part->schema()->field(index)->Equals(schema->field(index)))
                throw std::runtime_error("Arrow input schema does not match its published descriptor");
            columns.at(static_cast<std::size_t>(index)).push_back(part->column(index));
        }
        rows_read += static_cast<std::uint64_t>(part->num_rows());
    }
    if (rows_read == 0) return nullptr;
    std::vector<std::shared_ptr<arrow::Array>> aligned;
    aligned.reserve(columns.size());
    for (const auto &parts : columns) {
        if (parts.empty()) throw std::runtime_error("Arrow input batch omitted a declared column");
        if (parts.size() == 1) aligned.push_back(parts.front());
        else {
            auto combined = arrow::Concatenate(parts, arrow::default_memory_pool());
            if (!combined.ok()) throw std::runtime_error(combined.status().ToString());
            aligned.push_back(*combined);
        }
    }
    return arrow::RecordBatch::Make(schema, static_cast<std::int64_t>(rows_read), std::move(aligned));
}

Json bind_table_rows(OperationExecutionContext &context, const Json &, const std::string &instance,
                     const Json &inputs) {
    const auto &table_inputs = required_port_value(inputs, "tables");
    if (!table_inputs.is_array() || table_inputs.empty() || table_inputs.size() > 10000)
        throw std::invalid_argument("tables must contain between 1 and 10000 connected table results");

    std::uint64_t max_output_bytes = 0;
    if (const auto limit = inputs.find("$streamfind_max_output_bytes"); limit != inputs.end()) {
        if ((!limit->is_number_unsigned() && !limit->is_number_integer()) ||
            (limit->is_number_integer() && limit->get<std::int64_t>() <= 0))
            throw std::invalid_argument("internal table output byte limit must be a positive integer");
        max_output_bytes = limit->get<std::uint64_t>();
    }

    struct SourceTable {
        std::string result_id;
        std::uint64_t rows{0};
    };
    std::vector<SourceTable> sources;
    sources.reserve(table_inputs.size());
    Json schema;
    std::uint64_t source_bytes = 0;
    Json lineage = Json::array();

    for (std::size_t index = 0; index < table_inputs.size(); ++index) {
        if (context.cancellation_requested())
            throw Error(ErrorCode::Cancelled, "table row append was cancelled");
        const auto &table_input = table_inputs.at(index);
        const auto result_id = required_result_id(table_input, "tables");

        const auto descriptor = request_result_descriptor(
            context, instance, result_id, "append-table-schema-" + std::to_string(index));
        const auto current_schema = descriptor.value("schema", Json::array());
        if (!current_schema.is_array() || current_schema.empty())
            throw std::invalid_argument("table result " + result_id + " has no declared schema");
        if (schema.is_null()) schema = current_schema;
        else if (schema != current_schema)
            throw std::invalid_argument("tables must have identical column names, order, and types");

        if (max_output_bytes != 0) {
            if (!descriptor.contains("payload_size") ||
                (!descriptor.at("payload_size").is_number_unsigned() &&
                 !descriptor.at("payload_size").is_number_integer()))
                throw std::invalid_argument("table result " + result_id + " has no verified payload size");
            const auto payload_size = descriptor.value("logical_payload_size", descriptor.at("payload_size"));
            std::uint64_t bytes = 0;
            if (payload_size.is_number_unsigned()) {
                bytes = payload_size.get<std::uint64_t>();
            } else {
                const auto signed_bytes = payload_size.get<std::int64_t>();
                if (signed_bytes < 0)
                    throw std::invalid_argument("table result " + result_id + " has an invalid payload size");
                bytes = static_cast<std::uint64_t>(signed_bytes);
            }
            if (bytes > max_output_bytes - std::min(source_bytes, max_output_bytes))
                throw std::invalid_argument("table row append exceeds max_output_bytes=" +
                                            std::to_string(max_output_bytes));
            source_bytes += bytes;
        }

        sources.push_back({result_id, required_result_row_count(descriptor, "table result")});
        lineage.push_back({{"result_id", result_id},
                           {"source_port", source_output_port(table_input, "table")},
                           {"target_port", "tables"}});
    }

    Json segments = Json::array();
    std::uint64_t total_rows = 0;
    for (const auto &source : sources) {
        if (source.rows > std::numeric_limits<std::uint64_t>::max() - total_rows)
            throw std::invalid_argument("table row count overflow");
        total_rows += source.rows;
        segments.push_back(source.result_id);
    }
    const auto descriptor = Json{
        {"contract_id", "table"}, {"kind", "table"}, {"format", "table-segments"},
        {"segments", segments}, {"row_count", total_rows},
        {"schema", schema}, {"producer_operation", "streamfind.table_operations.bind_table_rows"},
        {"producer_instance", instance}, {"workflow_revision", context.workflow_revision()},
        {"provenance", {{"lineage_inputs", std::move(lineage)}}}};
    const auto allocation = context.outputs().begin(descriptor);
    const auto handle = allocation.value("output_handle", std::string{});
    if (handle.empty()) throw std::runtime_error("Runtime did not allocate table row append output.");

    try {
        const auto encoded = segments.dump();
        context.outputs().write(handle, 0, std::vector<unsigned char>(encoded.begin(), encoded.end()));
        return {{"status", "finished"}, {"source_table_count", sources.size()},
                {"emitted_results", {{"table", context.outputs().finish(handle)}}}};
    } catch (...) {
        context.outputs().abort(handle, "table row append failed");
        throw;
    }
}

Json append_arrays(OperationExecutionContext &context, const std::string &instance,
                   const Json &inputs, const std::string &element_type) {
    const auto &arrays = required_many_port_values(inputs, "arrays");
    const auto storage_type = element_type == "integer" ? "int64" :
                              element_type == "real" ? "float64" : element_type;
    Json segments = Json::array();
    std::uint64_t total = 0;
    Json lineage = Json::array();
    for (const auto &array : arrays) {
        if (context.cancellation_requested()) throw Error(ErrorCode::Cancelled, "array append was cancelled");
        const auto id = required_result_id(array, "arrays");
        const auto response = data_proxy::Envelope::from_json(context.request_data(data_proxy::request(
            "append-array-describe-" + id, context.data_proxy_session_id(), context.data_proxy_run_id(),
            {}, instance, {}, Json{{"method", "describe_result"}, {"result_id", id}})));
        if (!response.error_code.empty()) throw std::runtime_error(response.error_message);
        const auto artifact = response.payload.value("artifact", Json::object());
        if (artifact.value("shape", std::string{}) != "array" ||
            artifact.value("element_type", std::string{}) != storage_type ||
            artifact.value("element_nullable", true) ||
            !artifact.contains("dimensions") || artifact.at("dimensions").size() != 1)
            throw std::invalid_argument("array append requires non-null one-dimensional arrays of the declared type");
        const auto count = artifact.at("dimensions").at(0).get<std::uint64_t>();
        if (count > std::numeric_limits<std::uint64_t>::max() - total)
            throw std::invalid_argument("array length overflow");
        total += count;
        segments.push_back(id);
        lineage.push_back({{"result_id", id}, {"source_port", source_output_port(array, "values")},
                           {"target_port", "arrays"}});
    }
    const auto descriptor = Json{{"contract_id", element_type + "_array"}, {"output_port", "values"},
        {"kind", "json"}, {"format", "array-segments"}, {"media_type", "application/json"},
        {"segments", segments}, {"artifact", array_artifact(storage_type, total, {{"id", "row"}})},
        {"producer_instance", instance}, {"workflow_revision", context.workflow_revision()},
        {"provenance", {{"lineage_inputs", lineage}}}};
    const auto allocation = context.outputs().begin(descriptor);
    const auto handle = allocation.at("output_handle").get<std::string>();
    try {
        const auto bytes = segments.dump();
        context.outputs().write(handle, 0, std::vector<unsigned char>(bytes.begin(), bytes.end()));
        return {{"status", "finished"}, {"emitted_results", {{"values", context.outputs().finish(handle)}}}};
    } catch (...) {
        context.outputs().abort(handle, "array append failed");
        throw;
    }
}

Json append_string_arrays(OperationExecutionContext &c, const Json &, const std::string &i, const Json &v) {
    return append_arrays(c, i, v, "string");
}
Json append_integer_arrays(OperationExecutionContext &c, const Json &, const std::string &i, const Json &v) {
    return append_arrays(c, i, v, "integer");
}
Json append_real_arrays(OperationExecutionContext &c, const Json &, const std::string &i, const Json &v) {
    return append_arrays(c, i, v, "real");
}
Json append_boolean_arrays(OperationExecutionContext &c, const Json &, const std::string &i, const Json &v) {
    return append_arrays(c, i, v, "boolean");
}
static Json filter_table_regex(OperationExecutionContext &context, const Json &parameters,
                               const std::string &instance, const Json &inputs) {
    const auto &input = required_input(inputs, "table");
    const auto id = required_result_id(input, "table");
    const auto source = request_result_descriptor(context, instance, id, "regex-filter-schema");
    const auto schema = source.at("schema");
    const auto physical_schema = result_table_arrow_schema(schema);
    const auto column = parameters.at("column_name").get<std::string>();
    const auto index = physical_schema->GetFieldIndex(column);
    if (index < 0 ||
        physical_schema->field(index)->type()->id() != arrow::Type::STRING ||
        schema.at(index).value("type", "") != "string")
        throw std::invalid_argument("Regex filter requires a string column: " + column);
    auto options = std::regex_constants::ECMAScript | std::regex_constants::optimize;
    if (parameters.value("ignore_case", false)) options |= std::regex_constants::icase;
    const auto compile = [&](const char *name) {
        std::vector<std::regex> patterns;
        for (const auto &pattern : parameters.at(name)) {
            try {
                patterns.emplace_back(pattern.get<std::string>(), options);
            } catch (const std::regex_error &error) {
                throw std::invalid_argument(std::string("Invalid ") + name + " regular expression: " + error.what());
            }
        }
        return patterns;
    };
    const auto include = compile("include_patterns");
    const auto exclude = compile("exclude_patterns");
    const auto matches = [](std::string_view value, const auto &patterns) {
        return std::any_of(patterns.begin(), patterns.end(), [&](const std::regex &pattern) {
            return std::regex_search(value.begin(), value.end(), pattern);
        });
    };
    const Json descriptor{{"contract_id", "table"}, {"kind", "table"}, {"format", "arrow-ipc-file"},
                          {"schema", schema}, {"producer_operation", "streamfind.table_operations.filter_table_regex"},
                          {"producer_instance", instance}, {"workflow_revision", context.workflow_revision()},
                          {"provenance", {{"lineage_inputs", Json::array({
                              {{"result_id", id}, {"source_port", source_output_port(input, "table")},
                               {"target_port", "table"}}
                          })}}}};
    const auto handle = context.outputs().begin(descriptor).value("output_handle", std::string{});
    if (handle.empty()) throw std::runtime_error("Runtime did not allocate the filtered table.");
    try {
        auto reader = open_result_reader(context, instance, id, "regex-filter-read");
        std::uint64_t offset = 0;
        std::uint64_t sequence = 0;
        std::uint64_t kept = 0;
        for (;;) {
            if (context.cancellation_requested())
                throw Error(ErrorCode::Cancelled, "Regex filtering was cancelled.");
            const auto batch = reader->read_typed(offset, 4096);
            if (!batch || batch->num_rows() == 0) break;
            const auto &values = static_cast<const arrow::StringArray &>(*batch->column(index));
            std::int64_t start = -1;
            for (std::int64_t row = 0; row <= batch->num_rows(); ++row) {
                const bool valid = row < batch->num_rows() && !values.IsNull(row);
                const auto value = valid ? values.GetView(row) : std::string_view{};
                const bool keep = valid && (include.empty() || matches(value, include)) && !matches(value, exclude);
                if (keep && start < 0) start = row;
                if (!keep && start >= 0) {
                    context.outputs().write_table_batch(handle, sequence++, batch->Slice(start, row - start));
                    kept += static_cast<std::uint64_t>(row - start);
                    start = -1;
                }
            }
            offset += static_cast<std::uint64_t>(batch->num_rows());
        }
        return {{"status", "finished"}, {"rows", kept}, {"input_rows", offset},
                {"emitted_results", {{"table", context.outputs().finish(handle)}}}};
    } catch (...) {
        context.outputs().abort(handle, "Regex filtering failed.");
        throw;
    }
}

Json bind_table_columns(OperationExecutionContext &context, const Json &, const std::string &instance, const Json &inputs) {
    const auto &left_input = required_input(inputs, "left_table");
    const auto &right_input = required_input(inputs, "right_table");
    const auto left_id = required_result_id(left_input, "left_table");
    const auto right_id = required_result_id(right_input, "right_table");
    static std::atomic_uint64_t request_sequence{0};
    const auto request_id = "bind-columns-" + std::to_string(request_sequence.fetch_add(1));
    const auto left_descriptor = request_result_descriptor(context, instance, left_id, request_id + "-left-schema");
    const auto right_descriptor = request_result_descriptor(context, instance, right_id, request_id + "-right-schema");
    const auto left_schema = left_descriptor.value("schema", Json::array());
    const auto right_schema = right_descriptor.value("schema", Json::array());
    if (!left_schema.is_array() || left_schema.empty() || !right_schema.is_array() || right_schema.empty())
        throw std::invalid_argument("Both connected results must publish non-empty Arrow table schemas.");
    const auto left_rows = required_result_row_count(left_descriptor, "left_table");
    const auto right_rows = required_result_row_count(right_descriptor, "right_table");
    if (left_rows != right_rows)
        throw std::invalid_argument("Tables must have the same number of rows for horizontal column binding.");
    Json columns = left_schema;
    std::set<std::string> names;
    const auto append_validated_names = [&names](const Json &schema) {
        for (const auto &column : schema) {
            const auto name = column.value("name", std::string{});
            if (name.empty() || !names.insert(name).second)
                throw std::invalid_argument("Table column names must be non-empty and unique across both inputs: " + name);
        }
    };
    append_validated_names(left_schema);
    append_validated_names(right_schema);
    for (const auto &column : right_schema) columns.push_back(column);
    auto left_arrow_schema = result_table_arrow_schema(left_schema);
    const auto right_arrow_schema = result_table_arrow_schema(right_schema);
    std::vector<std::shared_ptr<arrow::Field>> fields = left_arrow_schema->fields();
    fields.insert(fields.end(), right_arrow_schema->fields().begin(), right_arrow_schema->fields().end());
    const auto output_schema = arrow::schema(std::move(fields));
    const auto descriptor = Json{{"contract_id", "table"}, {"kind", "table"}, {"format", "arrow-ipc-file"},
                                 {"schema", columns}, {"producer_operation", "streamfind.table_operations.bind_table_columns"},
                                 {"row_count", left_rows},
                                 {"producer_instance", instance}, {"workflow_revision", context.workflow_revision()},
                                 {"provenance", {{"lineage_inputs", Json::array({
                                     {{"result_id", left_id},
                                      {"source_port", source_output_port(left_input, "left_table")},
                                      {"target_port", "left_table"}},
                                     {{"result_id", right_id},
                                      {"source_port", source_output_port(right_input, "right_table")},
                                      {"target_port", "right_table"}}
                                 })}}}};
    const auto allocation = context.outputs().begin(descriptor);
    const auto handle = allocation.value("output_handle", std::string{});
    if (handle.empty()) throw std::runtime_error("Runtime did not allocate column-binding output.");
    try {
        auto left_reader = open_result_reader(context, instance, left_id, request_id + "-left-read");
        auto right_reader = open_result_reader(context, instance, right_id, request_id + "-right-read");
        std::uint64_t sequence = 0;
        for (std::uint64_t offset = 0; offset < left_rows;) {
            if (context.cancellation_requested())
                throw Error(ErrorCode::Cancelled, "column binding was cancelled");
            const auto window = std::min<std::uint64_t>(4096, left_rows - offset);
            auto left_batch = read_aligned_window(*left_reader, left_arrow_schema, offset, window);
            auto right_batch = read_aligned_window(*right_reader, right_arrow_schema, offset, window);
            if (!left_batch || !right_batch || left_batch->num_rows() != static_cast<std::int64_t>(window) ||
                right_batch->num_rows() != left_batch->num_rows())
                throw std::runtime_error("Arrow input row count does not match its published result descriptor");
            auto combined_columns = left_batch->columns();
            combined_columns.insert(combined_columns.end(), right_batch->columns().begin(), right_batch->columns().end());
            const auto batch = arrow::RecordBatch::Make(output_schema, left_batch->num_rows(), std::move(combined_columns));
            context.outputs().write_table_batch(handle, sequence++, batch);
            offset += window;
        }
        if (read_aligned_window(*left_reader, left_arrow_schema, left_rows, 1) ||
            read_aligned_window(*right_reader, right_arrow_schema, right_rows, 1))
            throw std::runtime_error("Arrow input contains more rows than its published result descriptor");
        return {{"status", "finished"}, {"emitted_results", {{"table", context.outputs().finish(handle)}}}};
    } catch (...) {
        context.outputs().abort(handle, "column binding failed");
        throw;
    }
}

}  // namespace detail

void register_operations(const Json &entries, OperationRegistry &operations) {
    for (const auto &entry : entries) {
        if (entry.value("kind", "") != "operation") continue;
        const auto canonical_id = entry.value("canonical_id", "");
        if (entry.value("operation_role", "") == "variable" && entry.value("plugin", "") == "core") {
            auto definition = catalogue::operation_definition(entry);
            const auto executor = definition.variable_action == "create"
                ? (canonical_id == "streamfind.variables.create_table" ? &detail::create_table_variable : &detail::constant_value)
                : &detail::workflow_variable;
            operations.register_operation(Operation(std::move(definition), executor));
        } else if (canonical_id == "streamfind.inputs.select_paths") {
            auto definition = catalogue::operation_definition(entry);
            operations.register_operation(
                Operation(std::move(definition), &detail::select_paths, &detail::validate_paths));
        } else if (canonical_id == "streamfind.inputs.constant_value") {
            auto definition = catalogue::operation_definition(entry);
            operations.register_operation(Operation(std::move(definition), &detail::constant_value));
        } else if (canonical_id == "streamfind.inputs.real_array_value") {
            auto definition = catalogue::operation_definition(entry);
            operations.register_operation(Operation(std::move(definition), &detail::constant_value));
        } else if (canonical_id == "streamfind.array_operations.paired_extremum" ||
                   canonical_id == "streamfind.array_operations.highest_peak" ||
                   canonical_id == "streamfind.operators.real_arithmetic" ||
                   canonical_id == "streamfind.array_operations.real_array_at" ||
                   canonical_id == "streamfind.converters.real_values_to_array" ||
                   canonical_id == "streamfind.array_operations.lookup_real_string" ||
                   canonical_id == "streamfind.array_operations.inverse_linear_fit") {
            const std::map<std::string, WorkflowOperationExecutor> executors{
                {"paired_extremum", &detail::paired_extremum}, {"highest_peak", &detail::highest_numeric_peak},
                {"real_arithmetic", &detail::numeric_arithmetic}, {"real_array_at", &detail::numeric_array_at},
                {"real_values_to_array", &detail::numeric_array_from_values}, {"inverse_linear_fit", &detail::inverse_linear_fit},
                {"lookup_real_string", &detail::lookup_real_string}};
            auto definition = catalogue::operation_definition(entry);
            operations.register_operation(Operation(std::move(definition), executors.at(canonical_id.substr(canonical_id.rfind('.') + 1))));
        } else if (canonical_id == "streamfind.inputs.string_value" ||
                   canonical_id == "streamfind.inputs.integer_value" ||
                   canonical_id == "streamfind.inputs.real_value" ||
                   canonical_id == "streamfind.inputs.boolean_value") {
            auto definition = catalogue::operation_definition(entry);
            operations.register_operation(Operation(std::move(definition), &detail::constant_value));
        } else if (canonical_id == "streamfind.inputs.list_files") {
            auto definition = catalogue::operation_definition(entry);
            operations.register_operation(
                Operation(std::move(definition), &detail::list_files, &detail::validate_list_files));
        } else if (canonical_id == "streamfind.outputs.write_table_csv") {
            auto definition = catalogue::operation_definition(entry);
            operations.register_operation(
                Operation(std::move(definition), &detail::write_table_csv, &detail::validate_csv_path));
        } else if (canonical_id == "streamfind.outputs.write_json") {
            auto definition = catalogue::operation_definition(entry);
            operations.register_operation(
                Operation(std::move(definition), &detail::write_json, &detail::validate_json_path));
        } else if (canonical_id == "streamfind.inputs.read_csv") {
            auto definition = catalogue::operation_definition(entry);
            operations.register_operation(
                Operation(std::move(definition), &detail::read_csv, &detail::validate_csv_options));
        } else if (canonical_id == "streamfind.table_operations.bind_table_rows") {
            auto definition = catalogue::operation_definition(entry);
            operations.register_operation(
                Operation(std::move(definition), &detail::bind_table_rows));
        } else if (canonical_id == "streamfind.array_operations.append_string_arrays" ||
                   canonical_id == "streamfind.array_operations.append_integer_arrays" ||
                   canonical_id == "streamfind.array_operations.append_real_arrays" ||
                   canonical_id == "streamfind.array_operations.append_boolean_arrays") {
            auto definition = catalogue::operation_definition(entry);
            const auto executor = canonical_id == "streamfind.array_operations.append_string_arrays" ? &detail::append_string_arrays :
                canonical_id == "streamfind.array_operations.append_integer_arrays" ? &detail::append_integer_arrays :
                canonical_id == "streamfind.array_operations.append_real_arrays" ? &detail::append_real_arrays : &detail::append_boolean_arrays;
            operations.register_operation(Operation(std::move(definition), executor));
        } else if (canonical_id.rfind("streamfind.array_operations.", 0) == 0 &&
                   (canonical_id == "streamfind.array_operations.prepare_pair" ||
                    canonical_id == "streamfind.array_operations.common_grid" ||
                    canonical_id == "streamfind.array_operations.interpolate" ||
                    canonical_id == "streamfind.array_operations.stack_rows" ||
                    canonical_id == "streamfind.array_operations.matrix_shape" ||
                    canonical_id == "streamfind.array_operations.subtract_reference" ||
                    canonical_id == "streamfind.array_operations.summarize_rows" ||
                    canonical_id == "streamfind.array_operations.robust_baseline" ||
                    canonical_id == "streamfind.array_operations.detect_peaks" ||
                    canonical_id == "streamfind.array_operations.match_peak" ||
                    canonical_id == "streamfind.array_operations.integrate_interval" ||
                    canonical_id == "streamfind.array_operations.summarize_measurements")) {
            const std::map<std::string, WorkflowOperationExecutor> executors{
                {"prepare_pair", &detail::prepare_numeric_pair},
                {"common_grid", &detail::numeric_common_grid},
                {"interpolate", &detail::interpolate_numeric},
                {"stack_rows", &detail::stack_numeric_rows},
                {"matrix_shape", &detail::numeric_matrix_shape},
                {"subtract_reference", &detail::subtract_numeric_reference},
                {"summarize_rows", &detail::summarize_numeric_rows},
                {"robust_baseline", &detail::estimate_numeric_baseline},
                {"detect_peaks", &detail::detect_numeric_peaks},
                {"match_peak", &detail::match_numeric_peak},
                {"integrate_interval", &detail::integrate_numeric_interval},
                {"summarize_measurements", &detail::summarize_numeric_measurements}};
            auto definition = catalogue::operation_definition(entry);
            operations.register_operation(Operation(std::move(definition),
                executors.at(canonical_id.substr(canonical_id.rfind('.') + 1))));
        } else if (canonical_id == "streamfind.table_operations.table_row_count") {
            auto definition = catalogue::operation_definition(entry);
            operations.register_operation(
                Operation(std::move(definition), &detail::table_row_count));
        } else if (canonical_id == "streamfind.table_operations.bind_table_columns") {
            auto definition = catalogue::operation_definition(entry);
            operations.register_operation(
                Operation(std::move(definition), &detail::bind_table_columns));
        } else if (canonical_id == "streamfind.table_operations.filter_table_regex") {
            auto definition = catalogue::operation_definition(entry);
            operations.register_operation(
                Operation(std::move(definition), &detail::filter_table_regex));
        } else if (canonical_id == "streamfind.converters.table_column_to_array") {
            auto definition = catalogue::operation_definition(entry);
            operations.register_operation(
                Operation(std::move(definition), &detail::table_column_to_array));
        } else if (canonical_id == "streamfind.converters.table_xy_to_arrays") {
            auto definition = catalogue::operation_definition(entry);
            operations.register_operation(
                Operation(std::move(definition), &detail::table_xy_to_arrays));
        } else if (canonical_id == "streamfind.converters.arrays_to_table") {
            auto definition = catalogue::operation_definition(entry);
            operations.register_operation(
                Operation(std::move(definition), &detail::arrays_to_table));
        } else if (canonical_id == "streamfind.converters.record_to_table") {
            auto definition = catalogue::operation_definition(entry);
            operations.register_operation(
                Operation(std::move(definition), &detail::record_to_table));
        } else if (canonical_id == "streamfind.converters.table_row_to_record") {
            auto definition = catalogue::operation_definition(entry);
            operations.register_operation(
                Operation(std::move(definition), &detail::table_row_to_record));
        } else if (canonical_id == "streamfind.converters.scalar_to_string") {
            auto definition = catalogue::operation_definition(entry);
            operations.register_operation(
                Operation(std::move(definition), &detail::scalar_to_string));
        } else if (canonical_id == "streamfind.converters.scalar_to_integer") {
            auto definition = catalogue::operation_definition(entry);
            operations.register_operation(
                Operation(std::move(definition), &detail::scalar_to_integer));
        } else if (canonical_id == "streamfind.converters.scalar_to_json") {
            auto definition = catalogue::operation_definition(entry);
            operations.register_operation(Operation(std::move(definition), &detail::scalar_to_json));
        } else if (canonical_id == "streamfind.converters.integer_to_real" ||
                   canonical_id == "streamfind.converters.json_to_real") {
            auto definition = catalogue::operation_definition(entry);
            operations.register_operation(
                Operation(std::move(definition), &detail::number_to_real));
        } else if (canonical_id == "streamfind.converters.scalar_to_boolean") {
            auto definition = catalogue::operation_definition(entry);
            operations.register_operation(
                Operation(std::move(definition), &detail::scalar_to_boolean));
        } else if (canonical_id == "streamfind.operators.boolean_and") {
            auto definition = catalogue::operation_definition(entry);
            operations.register_operation(Operation(std::move(definition), &detail::boolean_and));
        } else if (canonical_id == "streamfind.operators.boolean_or") {
            auto definition = catalogue::operation_definition(entry);
            operations.register_operation(Operation(std::move(definition), &detail::boolean_or));
        } else if (canonical_id == "streamfind.operators.boolean_not") {
            auto definition = catalogue::operation_definition(entry);
            operations.register_operation(Operation(std::move(definition), &detail::boolean_not));
        } else if (canonical_id == "streamfind.operators.equal") {
            auto definition = catalogue::operation_definition(entry);
            operations.register_operation(Operation(std::move(definition), &detail::equal));
        } else if (canonical_id == "streamfind.operators.greater_than") {
            auto definition = catalogue::operation_definition(entry);
            operations.register_operation(Operation(std::move(definition), &detail::greater_than));
        } else if (canonical_id == "streamfind.operators.less_than") {
            auto definition = catalogue::operation_definition(entry);
            operations.register_operation(Operation(std::move(definition), &detail::less_than));
        } else if (canonical_id == "streamfind.operators.approx_equal") {
            auto definition = catalogue::operation_definition(entry);
            operations.register_operation(Operation(std::move(definition), &detail::approximately_equal,
                                                    &detail::validate_approx_equal));
        } else if (canonical_id == "streamfind.operators.in_range") {
            auto definition = catalogue::operation_definition(entry);
            operations.register_operation(Operation(std::move(definition), &detail::in_range));
        } else if (canonical_id == "streamfind.operators.is_null") {
            auto definition = catalogue::operation_definition(entry);
            operations.register_operation(Operation(std::move(definition), &detail::is_null));
        } else if (canonical_id == "streamfind.operators.is_finite") {
            auto definition = catalogue::operation_definition(entry);
            operations.register_operation(Operation(std::move(definition), &detail::is_finite));
        } else if (canonical_id == "streamfind.operators.coalesce") {
            auto definition = catalogue::operation_definition(entry);
            operations.register_operation(Operation(std::move(definition), &detail::coalesce));
        } else if (canonical_id == "streamfind.operators.if_value") {
            auto definition = catalogue::operation_definition(entry);
            operations.register_operation(Operation(std::move(definition), &detail::if_value));
        } else if (canonical_id == "streamfind.controls.assert") {
            auto definition = catalogue::operation_definition(entry);
            operations.register_operation(Operation(std::move(definition), &detail::assert_condition));
        } else if (canonical_id == "streamfind.controls.fail") {
            auto definition = catalogue::operation_definition(entry);
            operations.register_operation(Operation(std::move(definition), &detail::fail_workflow));
        }
    }
    if (!operations.find("streamfind.inputs.select_paths"))
        throw std::invalid_argument("catalogue: core operation is missing streamfind.inputs.select_paths");
    for (const auto *id : {"streamfind.inputs.constant_value", "streamfind.inputs.string_value",
                           "streamfind.inputs.integer_value", "streamfind.inputs.real_value",
                           "streamfind.inputs.boolean_value"})
        if (!operations.find(id))
            throw std::invalid_argument("catalogue: core value input operation is missing " + std::string(id));
    if (!operations.find("streamfind.outputs.write_table_csv"))
        throw std::invalid_argument("catalogue: core operation is missing streamfind.outputs.write_table_csv");
    if (!operations.find("streamfind.outputs.write_json"))
        throw std::invalid_argument("catalogue: core operation is missing streamfind.outputs.write_json");
    if (!operations.find("streamfind.inputs.read_csv"))
        throw std::invalid_argument("catalogue: core operation is missing streamfind.inputs.read_csv");
    if (!operations.find("streamfind.inputs.list_files"))
        throw std::invalid_argument("catalogue: core operation is missing streamfind.inputs.list_files");
    if (!operations.find("streamfind.table_operations.bind_table_rows"))
        throw std::invalid_argument("catalogue: core operation is missing streamfind.table_operations.bind_table_rows");
    if (!operations.find("streamfind.table_operations.table_row_count"))
        throw std::invalid_argument("catalogue: core operation is missing streamfind.table_operations.table_row_count");
    if (!operations.find("streamfind.table_operations.bind_table_columns"))
        throw std::invalid_argument("catalogue: core operation is missing streamfind.table_operations.bind_table_columns");
    if (!operations.find("streamfind.table_operations.filter_table_regex"))
        throw std::invalid_argument("catalogue: core operation is missing streamfind.table_operations.filter_table_regex");
    for (const auto *id : {"streamfind.converters.table_column_to_array", "streamfind.converters.table_xy_to_arrays",
                           "streamfind.converters.arrays_to_table", "streamfind.converters.record_to_table",
                           "streamfind.converters.table_row_to_record", "streamfind.converters.scalar_to_string",
                           "streamfind.converters.scalar_to_integer",
                           "streamfind.converters.integer_to_real", "streamfind.converters.json_to_real",
                           "streamfind.converters.scalar_to_json",
                           "streamfind.converters.scalar_to_boolean"})
        if (!operations.find(id))
            throw std::invalid_argument("catalogue: core conversion operation is missing " + std::string(id));
    for (const auto *id : {"streamfind.operators.boolean_and", "streamfind.operators.boolean_or",
                           "streamfind.operators.boolean_not", "streamfind.operators.equal",
                           "streamfind.operators.greater_than", "streamfind.operators.less_than",
                           "streamfind.operators.approx_equal", "streamfind.operators.in_range",
                           "streamfind.operators.is_null", "streamfind.operators.is_finite",
                           "streamfind.operators.coalesce", "streamfind.operators.if_value",
                           "streamfind.controls.assert", "streamfind.controls.fail"})
        if (!operations.find(id))
            throw std::invalid_argument("catalogue: core logic operation is missing " + std::string(id));
}

}  // namespace streamfind::core_operations
