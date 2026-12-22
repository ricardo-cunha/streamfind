#include "streamfind/service/result_store.hpp"
#include "streamfind/execution_timing.hpp"
#include "streamfind/result_table_schema.hpp"
#include "streamfind/data_proxy_protocol.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <limits>
#include <map>
#ifdef _WIN32
#include <windows.h>
#else
#include <fcntl.h>
#include <unistd.h>
#endif
#include <iomanip>
#include <random>
#include <set>
#include <sstream>
#include <stdexcept>
#include <system_error>
#include <mutex>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include <deque>
#include <arrow/buffer.h>
#include <arrow/array.h>
#include <arrow/scalar.h>
#include <arrow/io/file.h>
#include <arrow/ipc/api.h>

namespace streamfind::service {

ResultStagingHandle::~ResultStagingHandle() { close(); }

void ResultStagingHandle::close() noexcept {
    if (native_handle_ == -1) return;
#ifdef _WIN32
    CloseHandle(reinterpret_cast<HANDLE>(native_handle_));
#else
    ::close(static_cast<int>(native_handle_));
#endif
    native_handle_ = -1;
}

namespace detail {

#ifdef _WIN32
std::filesystem::path windows_extended_path(const std::filesystem::path &path) {
    auto value = path.wstring();
    std::replace(value.begin(), value.end(), L'/', L'\\');
    if (value.rfind(L"\\\\?\\", 0) == 0) return path;
    if (value.rfind(L"\\\\", 0) == 0)
        return std::filesystem::path(L"\\\\?\\UNC\\" + value.substr(2));
    return std::filesystem::path(L"\\\\?\\" + value);
}
#endif

std::filesystem::path storage_path(const std::filesystem::path &path) {
#ifdef _WIN32
    // MinGW's filesystem implementation handles ordinary paths more
    // consistently than the extended prefix for short paths.  Switch only
    // before the path approaches the Win32 MAX_PATH boundary.
    return path.wstring().size() >= 240 ? windows_extended_path(path) : path;
#else
    return path;
#endif
}

std::filesystem::path enumeration_path(const std::filesystem::path &path) {
#ifdef _WIN32
    // The parent may be short while its result entries are long.  Starting
    // an iterator from an ordinary parent makes MinGW emit ordinary child
    // paths, which then fail once a published result crosses MAX_PATH.
    return windows_extended_path(path);
#else
    return path;
#endif
}

Json arrow_record_batch_rows(const std::shared_ptr<arrow::RecordBatch> &batch,
                             const std::vector<std::string> &columns) {
    const auto value_at = [](const std::shared_ptr<arrow::Array> &array,
                             const std::int64_t row, const auto &self) -> Json {
        if (array->IsNull(row)) return nullptr;
        switch (array->type_id()) {
        case arrow::Type::BOOL:
            return std::static_pointer_cast<arrow::BooleanArray>(array)->Value(row);
        case arrow::Type::INT8:
            return std::static_pointer_cast<arrow::Int8Array>(array)->Value(row);
        case arrow::Type::INT16:
            return std::static_pointer_cast<arrow::Int16Array>(array)->Value(row);
        case arrow::Type::INT32:
            return std::static_pointer_cast<arrow::Int32Array>(array)->Value(row);
        case arrow::Type::INT64:
            return std::static_pointer_cast<arrow::Int64Array>(array)->Value(row);
        case arrow::Type::UINT8:
            return std::static_pointer_cast<arrow::UInt8Array>(array)->Value(row);
        case arrow::Type::UINT16:
            return std::static_pointer_cast<arrow::UInt16Array>(array)->Value(row);
        case arrow::Type::UINT32:
            return std::static_pointer_cast<arrow::UInt32Array>(array)->Value(row);
        case arrow::Type::UINT64:
            return std::static_pointer_cast<arrow::UInt64Array>(array)->Value(row);
        case arrow::Type::FLOAT:
            return std::static_pointer_cast<arrow::FloatArray>(array)->Value(row);
        case arrow::Type::DOUBLE:
            return std::static_pointer_cast<arrow::DoubleArray>(array)->Value(row);
        case arrow::Type::STRING:
            return std::static_pointer_cast<arrow::StringArray>(array)->GetString(row);
        case arrow::Type::LARGE_STRING:
            return std::static_pointer_cast<arrow::LargeStringArray>(array)->GetString(row);
        case arrow::Type::LIST: {
            const auto list = std::static_pointer_cast<arrow::ListArray>(array);
            const auto begin = list->value_offset(row);
            const auto end = begin + list->value_length(row);
            Json values = Json::array();
            for (auto index = begin; index < end; ++index) {
                if (list->values()->type_id() == arrow::Type::STRING)
                    values.push_back(std::static_pointer_cast<arrow::StringArray>(list->values())->GetString(index));
                else values.push_back(self(list->values(), index, self));
            }
            return values;
        }
        case arrow::Type::LARGE_LIST: {
            const auto list = std::static_pointer_cast<arrow::LargeListArray>(array);
            const auto begin = list->value_offset(row);
            const auto end = begin + list->value_length(row);
            Json values = Json::array();
            for (auto index = begin; index < end; ++index) {
                if (list->values()->type_id() == arrow::Type::STRING)
                    values.push_back(std::static_pointer_cast<arrow::StringArray>(list->values())->GetString(index));
                else values.push_back(self(list->values(), index, self));
            }
            return values;
        }
        default: {
            auto scalar = array->GetScalar(row);
            if (!scalar.ok()) throw std::runtime_error(scalar.status().ToString());
            return (*scalar)->ToString();
        }
        }
    };
    Json rows = Json::array();
    rows.get_ref<Json::array_t &>().reserve(static_cast<std::size_t>(batch->num_rows()));
    std::vector<int> selected;
    selected.reserve(columns.empty() ? static_cast<std::size_t>(batch->num_columns()) : columns.size());
    if (columns.empty()) {
        for (int index = 0; index < batch->num_columns(); ++index) selected.push_back(index);
    } else {
        for (const auto &name : columns) {
            const auto index = batch->schema()->GetFieldIndex(name);
            if (index >= 0) selected.push_back(index);
        }
    }
    for (std::int64_t row_index = 0; row_index < batch->num_rows(); ++row_index) {
        Json row = Json::object();
        for (const auto column_index : selected) {
            const auto &field = batch->schema()->field(column_index);
            row[field->name()] = value_at(batch->column(column_index), row_index, value_at);
        }
        rows.push_back(std::move(row));
    }
    return rows;
}

std::string payload_digest(const std::filesystem::path &path, std::uintmax_t &size) {
    std::ifstream input(storage_path(path), std::ios::binary);
    if (!input) throw std::runtime_error("cannot read result payload: " + path.string());

    // Keep the first implementation dependency-free and deterministic across
    // the native Windows and Linux builds. The manifest records the algorithm
    // so cache validation never mistakes this for a cryptographic signature.
    std::uint64_t hash = 14695981039346656037ULL;
    constexpr std::size_t buffer_size = 64 * 1024;
    std::array<char, buffer_size> buffer{};
    size = 0;
    while (input) {
        input.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
        const auto count = input.gcount();
        if (count <= 0) break;
        size += static_cast<std::uintmax_t>(count);
        for (std::streamsize index = 0; index < count; ++index) {
            hash ^= static_cast<unsigned char>(buffer[static_cast<std::size_t>(index)]);
            hash *= 1099511628211ULL;
        }
    }
    if (!input.eof()) throw std::runtime_error("cannot read result payload: " + path.string());

    std::ostringstream output;
    output << "fnv1a64:" << std::hex << std::setw(16) << std::setfill('0') << hash;
    return output.str();
}

std::uintmax_t payload_size(const std::filesystem::path &path) {
    std::error_code error;
    const auto fast_size = std::filesystem::file_size(storage_path(path), error);
    if (!error) return fast_size;

    // Keep a stream fallback for runtimes that cannot query a long path's
    // metadata directly.  The separator-normalized extended path makes this
    // fallback safe on Windows and remains correct for zero-length payloads.
    std::ifstream input(storage_path(path), std::ios::binary);
    if (!input) throw std::runtime_error("cannot inspect result payload: " + path.string());
    constexpr std::size_t buffer_size = 64 * 1024;
    std::array<char, buffer_size> buffer{};
    std::uintmax_t size = 0;
    while (input) {
        input.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
        const auto count = input.gcount();
        if (count <= 0) break;
        size += static_cast<std::uintmax_t>(count);
    }
    if (!input.eof()) throw std::runtime_error("cannot inspect result payload: " + path.string());
    return size;
}

std::string result_store_status_name(ResultStoreStatus status) {
    switch (status) {
    case ResultStoreStatus::missing: return "missing";
    case ResultStoreStatus::ready: return "ready";
    case ResultStoreStatus::invalid: return "invalid";
    }
    return "invalid";
}

std::string base64_encode(const std::vector<unsigned char> &bytes) {
    static constexpr char alphabet[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string output;
    output.reserve(((bytes.size() + 2) / 3) * 4);
    for (std::size_t index = 0; index < bytes.size(); index += 3) {
        const auto first = bytes[index];
        const auto second = index + 1 < bytes.size() ? bytes[index + 1] : 0;
        const auto third = index + 2 < bytes.size() ? bytes[index + 2] : 0;
        output.push_back(alphabet[first >> 2]);
        output.push_back(alphabet[((first & 0x03) << 4) | (second >> 4)]);
        output.push_back(index + 1 < bytes.size() ? alphabet[((second & 0x0f) << 2) | (third >> 6)] : '=');
        output.push_back(index + 2 < bytes.size() ? alphabet[third & 0x3f] : '=');
    }
    return output;
}

std::uint64_t artifact_dimension(const Json &value) {
    if (value.is_number_unsigned()) return value.get<std::uint64_t>();
    if (!value.is_number_integer())
        throw std::invalid_argument("array artifact dimensions must be non-negative integers");
    const auto signed_value = value.get<std::int64_t>();
    if (signed_value < 0)
        throw std::invalid_argument("array artifact dimensions must be non-negative integers");
    return static_cast<std::uint64_t>(signed_value);
}

bool numeric_artifact_type(const std::string &type) {
    return type == "int8" || type == "int16" || type == "int32" || type == "int64" ||
           type == "uint8" || type == "uint16" || type == "uint32" || type == "uint64" ||
           type == "float32" || type == "float64";
}

void validate_array_item(const Json &item, const std::string &type, bool nullable) {
    if (item.is_null()) {
        if (nullable) return;
        throw std::invalid_argument("array artifact contains null but element_nullable is false");
    }
    if (type == "string") {
        if (item.is_string()) return;
    } else if (type == "boolean") {
        if (item.is_boolean()) return;
    } else if (type == "float32" || type == "float64") {
        if (item.is_number() && std::isfinite(item.get<double>())) {
            if (type == "float32" && std::abs(item.get<double>()) <= std::numeric_limits<float>::max()) return;
            if (type == "float64") return;
        }
    } else if (type == "int8" || type == "int16" || type == "int32" || type == "int64" ||
               type == "uint8" || type == "uint16" || type == "uint32" || type == "uint64") {
        const bool unsigned_type = type.rfind("uint", 0) == 0;
        const unsigned int bits = static_cast<unsigned int>(std::stoul(type.substr(unsigned_type ? 4 : 3)));
        if (item.is_number_unsigned()) {
            const auto value = item.get<std::uint64_t>();
            const auto max_value = unsigned_type
                ? (bits == 64 ? std::numeric_limits<std::uint64_t>::max()
                              : (std::uint64_t{1} << bits) - 1)
                : (bits == 64 ? static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max())
                              : (std::uint64_t{1} << (bits - 1)) - 1);
            if (value <= max_value) return;
        } else if (item.is_number_integer()) {
            const auto value = item.get<std::int64_t>();
            if (unsigned_type) {
                if (value >= 0) return;
            } else {
                const auto max_value = bits == 64
                    ? std::numeric_limits<std::int64_t>::max()
                    : (std::int64_t{1} << (bits - 1)) - 1;
                const auto min_value = bits == 64
                    ? std::numeric_limits<std::int64_t>::min()
                    : -(std::int64_t{1} << (bits - 1));
                if (value >= min_value && value <= max_value) return;
            }
        }
    }
    throw std::invalid_argument("artifact value does not match element_type " + type);
}

Json read_typed_json_payload(const std::filesystem::path &payload_path, std::uintmax_t payload_size) {
    constexpr std::uintmax_t max_typed_json_payload = 16 * 1024 * 1024;
    if (payload_size > max_typed_json_payload)
        throw std::invalid_argument("typed JSON artifact payload exceeds the 16 MiB validation limit");
    std::ifstream input(storage_path(payload_path), std::ios::binary);
    if (!input) throw std::runtime_error("cannot read typed JSON artifact payload");
    std::string encoded(static_cast<std::size_t>(payload_size), '\0');
    if (payload_size != 0) input.read(encoded.data(), static_cast<std::streamsize>(payload_size));
    if (!input && !input.eof()) throw std::runtime_error("cannot read typed JSON artifact payload");
    const auto payload = Json::parse(encoded, nullptr, false);
    if (payload.is_discarded()) throw std::invalid_argument("typed JSON artifact payload is invalid JSON");
    return payload;
}

std::uint64_t validate_array_artifact_structure(const Json &artifact) {
    if (!artifact.is_object() || artifact.value("schema_version", 0) != 1 ||
        artifact.value("shape", std::string{}) != "array" ||
        !artifact.contains("element_type") || !artifact.at("element_type").is_string() ||
        !artifact.contains("dimensions") || !artifact.at("dimensions").is_array() ||
        artifact.at("dimensions").empty() || !artifact.contains("axes") ||
        !artifact.at("axes").is_array() || !artifact.contains("element_nullable") ||
        !artifact.at("element_nullable").is_boolean() || !artifact.contains("layout") ||
        !artifact.at("layout").is_string())
        throw std::invalid_argument("array artifact requires element_type, dimensions, axes, element_nullable, and layout");
    for (auto item = artifact.begin(); item != artifact.end(); ++item)
        if (item.key() != "schema_version" && item.key() != "shape" && item.key() != "element_type" && item.key() != "dimensions" &&
            item.key() != "axes" && item.key() != "element_nullable" && item.key() != "layout" && item.key() != "meaning")
            throw std::invalid_argument("unknown array artifact field: " + item.key());

    if (artifact.contains("meaning") && (!artifact.at("meaning").is_string() ||
        artifact.at("meaning").get<std::string>().empty() || artifact.at("meaning").get<std::string>().size() > 256))
        throw std::invalid_argument("array artifact meaning must be a non-empty string of at most 256 bytes");

    const auto element_type = artifact.at("element_type").get<std::string>();
    if (element_type != "string" && element_type != "boolean" && !numeric_artifact_type(element_type))
        throw std::invalid_argument("unsupported array artifact element_type: " + element_type);
    const auto layout = artifact.at("layout").get<std::string>();
    if (layout != "row_major" && layout != "column_major")
        throw std::invalid_argument("array artifact layout must be row_major or column_major");
    if (artifact.at("dimensions").size() > 16 ||
        artifact.at("axes").size() != artifact.at("dimensions").size())
        throw std::invalid_argument("array artifact axes must match its rank, up to 16 dimensions");

    std::uint64_t element_count = 1;
    for (const auto &dimension_value : artifact.at("dimensions")) {
        const auto dimension = artifact_dimension(dimension_value);
        if (dimension != 0 && element_count > std::numeric_limits<std::uint64_t>::max() / dimension)
            throw std::invalid_argument("array artifact element count overflows uint64");
        element_count *= dimension;
    }

    std::set<std::string> axis_ids;
    for (const auto &axis : artifact.at("axes")) {
        if (!axis.is_object() || !axis.contains("id") || !axis.at("id").is_string() ||
            axis.at("id").get<std::string>().empty())
            throw std::invalid_argument("each array axis requires a non-empty id");
        const auto id = axis.at("id").get<std::string>();
        if (!axis_ids.insert(id).second)
            throw std::invalid_argument("array artifact axis identifiers must be unique");
        const bool has_keys = axis.contains("keys_result_id");
        const bool has_coordinates = axis.contains("coordinates_result_id");
        if (has_keys && has_coordinates)
            throw std::invalid_argument("an array axis cannot reference both keys and coordinates");
        for (auto item = axis.begin(); item != axis.end(); ++item)
            if (item.key() != "id" && item.key() != "keys_result_id" &&
                item.key() != "coordinates_result_id")
                throw std::invalid_argument("unknown array axis field: " + item.key());
        if (has_keys && (!axis.at("keys_result_id").is_string() ||
                         axis.at("keys_result_id").get<std::string>().empty()))
            throw std::invalid_argument("array axis keys_result_id must be a non-empty string");
        if (has_coordinates && (!axis.at("coordinates_result_id").is_string() ||
                                 axis.at("coordinates_result_id").get<std::string>().empty()))
            throw std::invalid_argument("array axis coordinates_result_id must be a non-empty string");
    }
    return element_count;
}

void validate_array_artifact_payload(const Json &artifact, const std::filesystem::path &payload_path,
                                     std::uintmax_t payload_size, const std::string &format) {
    const auto element_count = validate_array_artifact_structure(artifact);
    if (format != "json")
        throw std::invalid_argument("array artifact payloads must use the JSON format");
    const auto payload = read_typed_json_payload(payload_path, payload_size);
    if (!payload.is_array() || payload.size() != element_count)
        throw std::invalid_argument("typed array payload must be a flat JSON array matching dimensions");
    const auto type = artifact.at("element_type").get<std::string>();
    const auto nullable = artifact.at("element_nullable").get<bool>();
    for (const auto &item : payload) validate_array_item(item, type, nullable);
}

void validate_record_artifact_structure(const Json &artifact) {
    if (!artifact.is_object() || artifact.value("schema_version", 0) != 1 ||
        artifact.value("shape", std::string{}) != "record" ||
        !artifact.contains("nullable") || !artifact.at("nullable").is_boolean() ||
        !artifact.contains("fields") || !artifact.at("fields").is_array())
        throw std::invalid_argument("record artifact requires schema_version 1, nullable, and fields");
    for (auto item = artifact.begin(); item != artifact.end(); ++item)
        if (item.key() != "schema_version" && item.key() != "shape" &&
            item.key() != "nullable" && item.key() != "fields")
            throw std::invalid_argument("unknown record artifact field: " + item.key());

    std::set<std::string> names;
    for (const auto &field : artifact.at("fields")) {
        if (!field.is_object() || !field.contains("name") || !field.at("name").is_string() ||
            field.at("name").get<std::string>().empty() ||
            !field.contains("element_type") || !field.at("element_type").is_string() ||
            !field.contains("required") || !field.at("required").is_boolean() ||
            !field.contains("nullable") || !field.at("nullable").is_boolean())
            throw std::invalid_argument("each record field requires name, element_type, required, and nullable");
        for (auto item = field.begin(); item != field.end(); ++item)
            if (item.key() != "name" && item.key() != "element_type" &&
                item.key() != "required" && item.key() != "nullable")
                throw std::invalid_argument("unknown record field contract property: " + item.key());
        const auto name = field.at("name").get<std::string>();
        if (!names.insert(name).second)
            throw std::invalid_argument("record artifact field names must be unique");
        const auto type = field.at("element_type").get<std::string>();
        if (type != "string" && type != "boolean" && !numeric_artifact_type(type))
            throw std::invalid_argument("unsupported record artifact element_type: " + type);
    }
}

void validate_artifact_payload(const Json &artifact, const std::filesystem::path &payload_path,
                               std::uintmax_t payload_size, const std::string &format,
                               const Json &result_schema) {
    if (!artifact.is_object() || artifact.value("schema_version", 0) != 1 ||
        !artifact.contains("shape") || !artifact.at("shape").is_string())
        throw std::invalid_argument("artifact descriptor requires schema_version 1 and a shape");
    const auto shape = artifact.at("shape").get<std::string>();
    if (shape == "array") {
        validate_array_artifact_payload(artifact, payload_path, payload_size, format);
        return;
    }
    if (shape == "table") {
        if (artifact.size() != 3 || !artifact.contains("schema") || !artifact.at("schema").is_array())
            throw std::invalid_argument("table artifact descriptor requires only schema_version, shape, and schema");
        if (format != "arrow-ipc-file")
            throw std::invalid_argument("table artifact payloads must use Arrow IPC file format");
        if (!result_schema.is_array() || result_schema != artifact.at("schema"))
            throw std::invalid_argument("table artifact schema does not match the published result schema");
        std::set<std::string> names;
        for (const auto &column : artifact.at("schema")) {
            if (!column.is_object() || !column.contains("name") || !column.at("name").is_string() ||
                column.at("name").get<std::string>().empty() || !column.contains("type") ||
                !column.at("type").is_string() || column.at("type").get<std::string>().empty())
                throw std::invalid_argument("table artifact schema columns require non-empty name and type");
            if (!names.insert(column.at("name").get<std::string>()).second)
                throw std::invalid_argument("table artifact schema column names must be unique");
        }
        return;
    }
    if (shape != "scalar" && shape != "record")
        throw std::invalid_argument("unsupported artifact shape: " + shape);
    if (format != "json")
        throw std::invalid_argument("scalar and record artifact payloads must use JSON format");

    const auto payload = read_typed_json_payload(payload_path, payload_size);
    if (shape == "scalar") {
        if (artifact.size() != 4 || !artifact.contains("element_type") ||
            !artifact.at("element_type").is_string() || !artifact.contains("nullable") ||
            !artifact.at("nullable").is_boolean())
            throw std::invalid_argument("scalar artifact requires only schema_version, shape, element_type, and nullable");
        const auto type = artifact.at("element_type").get<std::string>();
        if (type != "string" && type != "boolean" && !numeric_artifact_type(type))
            throw std::invalid_argument("unsupported scalar artifact element_type: " + type);
        validate_array_item(payload, type, artifact.at("nullable").get<bool>());
        return;
    }

    validate_record_artifact_structure(artifact);
    if (payload.is_null()) {
        if (!artifact.at("nullable").get<bool>())
            throw std::invalid_argument("record artifact is null but nullable is false");
        return;
    }
    if (!payload.is_object()) throw std::invalid_argument("record artifact payload must be an object or null");
    std::set<std::string> allowed;
    for (const auto &field : artifact.at("fields")) {
        const auto name = field.at("name").get<std::string>();
        allowed.insert(name);
        if (!payload.contains(name)) {
            if (field.at("required").get<bool>())
                throw std::invalid_argument("record artifact is missing required field: " + name);
            continue;
        }
        validate_array_item(payload.at(name), field.at("element_type").get<std::string>(),
                            field.at("nullable").get<bool>());
    }
    for (auto item = payload.begin(); item != payload.end(); ++item)
        if (!allowed.contains(item.key()))
            throw std::invalid_argument("record artifact contains undeclared field: " + item.key());
}

bool result_deletion_pending(const std::filesystem::path &directory) {
    std::error_code error;
    const bool pending = std::filesystem::exists(storage_path(directory / ".delete-pending"), error);
    if (error == std::errc::no_such_file_or_directory) return false;
    if (error) throw std::runtime_error("cannot inspect result deletion state: " + error.message());
    return pending;
}

Json validated_manifest(const std::filesystem::path &root,
                        const std::string &result_id,
                        bool validate_payload_contents = true) {
    if (result_id.empty() || result_id == "." || result_id == ".." ||
        result_id.find('/') != std::string::npos || result_id.find('\\') != std::string::npos ||
        result_id.find(':') != std::string::npos)
        throw std::invalid_argument("result_id must be a single safe path component");
    const auto directory = root / "results" / result_id;
    if (result_deletion_pending(directory))
        throw std::runtime_error("result is pending deletion: " + result_id);
    std::ifstream input(storage_path(directory / "manifest.json"), std::ios::binary);
    if (!input) throw std::runtime_error("cannot read result manifest: " + result_id);
    Json manifest;
    input >> manifest;
    const auto payload_value = manifest.value("payload", std::string{});
    const auto payload_path = root / std::filesystem::path(payload_value);
    std::error_code error;
    // This is a containment check, not a canonicalization request.  The
    // filesystem-based relative() implementation touches both paths and can
    // fail at the Windows MAX_PATH boundary even when the payload exists.
    const auto relative = payload_path.lexically_relative(root);
    const auto native_payload_path = storage_path(payload_path);
    if (error || relative.empty() || relative.begin()->string() == "..")
        throw std::runtime_error("result payload is unavailable: " + result_id);
    std::uintmax_t size = 0;
    try {
        size = payload_size(native_payload_path);
    } catch (...) {
        throw std::runtime_error("result payload is unavailable: " + result_id);
    }
    if (manifest.value("state", std::string{}) != "published" ||
        manifest.value("payload_size", std::uintmax_t{0}) != size ||
        manifest.value("payload_digest", std::string{}).empty())
        throw std::runtime_error("result payload metadata failed validation: " + result_id);
    if (manifest.value("format", std::string{}) == "arrow-ipc-file") {
        const auto row_batches = manifest.value("batch_row_counts", Json{});
        if (manifest.value("row_batch_directory_version", 0) != 1 || !row_batches.is_array())
            throw std::runtime_error("Arrow result is missing its row-batch directory; regenerate this result");
        std::uint64_t indexed_rows = 0;
        for (const auto &count : row_batches) {
            if (!count.is_number_unsigned() && !count.is_number_integer())
                throw std::runtime_error("Arrow result row-batch directory is invalid; regenerate this result");
            const auto batch_rows = count.get<std::uint64_t>();
            if (batch_rows > std::numeric_limits<std::uint64_t>::max() - indexed_rows)
                throw std::runtime_error("Arrow result row-batch directory exceeds its supported range");
            indexed_rows += batch_rows;
        }
        if (indexed_rows != manifest.value("row_count", std::uint64_t{0}))
            throw std::runtime_error("Arrow result row-batch directory does not match its manifest");
    }
    if (validate_payload_contents && manifest.contains("artifact") &&
        manifest.value("format", std::string{}) != "array-segments")
        validate_artifact_payload(manifest.at("artifact"), native_payload_path, size,
                                  manifest.value("format", std::string{}),
                                  manifest.value("schema", Json::object()));
    return manifest;
}

void validate_array_artifact_references(const std::filesystem::path &root,
                                       const std::string &result_id,
                                       const Json &artifact) {
    if (!artifact.is_object() || artifact.value("shape", std::string{}) != "array") return;
    const auto &dimensions = artifact.at("dimensions");
    const auto &axes = artifact.at("axes");
    for (std::size_t index = 0; index < axes.size(); ++index) {
        const auto &axis = axes.at(index);
        const bool keys_axis = axis.contains("keys_result_id");
        const bool coordinates_axis = axis.contains("coordinates_result_id");
        if (!keys_axis && !coordinates_axis) continue;
        const auto reference_id = axis.at(keys_axis ? "keys_result_id" : "coordinates_result_id")
                                      .get<std::string>();
        if (reference_id == result_id)
            throw std::invalid_argument("array artifact axes cannot reference their own result");
        const auto reference = validated_manifest(root, reference_id);
        const auto referenced_artifact = reference.value("artifact", Json::object());
        if (referenced_artifact.value("shape", std::string{}) != "array" ||
            !referenced_artifact.contains("dimensions") ||
            referenced_artifact.at("dimensions").size() != 1 ||
            artifact_dimension(referenced_artifact.at("dimensions").at(0)) != artifact_dimension(dimensions.at(index)))
            throw std::invalid_argument("array axis reference length does not match its dimension: " +
                                        axis.at("id").get<std::string>());
        const auto referenced_type = referenced_artifact.value("element_type", std::string{});
        if ((keys_axis && referenced_type != "string") ||
            (coordinates_axis && !numeric_artifact_type(referenced_type)))
            throw std::invalid_argument("array axis reference has an incompatible element type: " +
                                        axis.at("id").get<std::string>());
        if (referenced_artifact.value("element_nullable", true))
            throw std::invalid_argument("array axis references must not contain nullable values: " +
                                        axis.at("id").get<std::string>());
    }
}

// Segment manifests form an immutable DAG. Traverse iteratively so long
// accumulator chains do not consume the C++ call stack.
std::vector<std::pair<std::string, std::uint64_t>> result_segments(
    const std::filesystem::path &root, const std::string &result_id,
    const std::string &segment_format, const char *count_field) {
    std::vector<std::pair<std::string, std::uint64_t>> leaves;
    std::vector<std::string> pending{result_id};
    while (!pending.empty()) {
        auto id = std::move(pending.back());
        pending.pop_back();
        const auto manifest = validated_manifest(root, id, false);
        if (manifest.value("format", std::string{}) == segment_format) {
            const auto &segments = manifest.at("segments");
            if (!segments.is_array() || segments.empty())
                throw std::runtime_error("invalid result segments: " + id);
            for (auto it = segments.rbegin(); it != segments.rend(); ++it)
                pending.push_back(it->get<std::string>());
        } else {
            const auto count = segment_format == "array-segments"
                ? manifest.at("artifact").at("dimensions").at(0).get<std::uint64_t>()
                : manifest.at(count_field).get<std::uint64_t>();
            leaves.emplace_back(std::move(id), count);
        }
    }
    return leaves;
}

}  // namespace detail

Json ResultStoreInspection::to_json() const {
    Json result{{"status", detail::result_store_status_name(status)},
                {"root", root.string()},
                {"published_count", published_count},
                {"invalid_count", invalid_count},
                {"staging_run_count", staging_run_count},
                {"size_bytes", size_bytes}};
    if (!store_id.empty()) result["store_id"] = store_id;
    if (!error.empty()) result["error"] = error;
    return result;
}

ResultStore::ResultStore(std::filesystem::path database_path)
    : database_path_(std::filesystem::weakly_canonical(database_path)),
      root_(database_path_.parent_path() / "data") {}

std::filesystem::path ResultStore::data_path_for_database(const std::filesystem::path &database_path) {
    auto canonical = database_path;
    std::error_code error;
    canonical = std::filesystem::weakly_canonical(canonical, error);
    if (error) canonical = std::filesystem::absolute(database_path, error).lexically_normal();
    return (canonical.parent_path() / "data").lexically_normal();
}

void ResultStore::require_component(const std::string &value, const char *name) {
    if (value.empty() || value == "." || value == ".." || value.find('/') != std::string::npos ||
        value.find('\\') != std::string::npos || value.find(':') != std::string::npos)
        throw std::invalid_argument(std::string(name) + " must be a single safe path component");
}

std::string ResultStore::create_store_id() {
    std::random_device device;
    std::mt19937_64 generator(device());
    const auto now = std::chrono::steady_clock::now().time_since_epoch().count();
    std::ostringstream output;
    output << "store-" << std::hex << now << '-' << generator();
    return output.str();
}

std::string ResultStore::normalize_extension(const std::string &extension) {
    if (extension.empty()) return "bin";
    const auto first = extension.front() == '.' ? extension.substr(1) : extension;
    require_component(first, "extension");
    return first;
}

void ResultStore::write_json_file(const std::filesystem::path &path, const Json &value) {
    std::ofstream output(detail::storage_path(path), std::ios::binary | std::ios::trunc);
    if (!output) throw std::runtime_error("cannot create result store metadata: " + path.string());
    output << value.dump(2) << '\n';
    if (!output) throw std::runtime_error("cannot write result store metadata: " + path.string());
}

Json ResultStore::read_json_file(const std::filesystem::path &path) {
    std::ifstream input(detail::storage_path(path), std::ios::binary);
    if (!input) throw std::runtime_error("cannot read result store metadata: " + path.string());
    Json value;
    input >> value;
    return value;
}

ResultStoreInspection ResultStore::inspect(bool verify_payloads, bool calculate_size) const {
    ResultStoreInspection result;
    result.root = root_;
    const auto manifest = root_ / "store.json";
    std::error_code error;
    const bool root_exists = std::filesystem::exists(detail::storage_path(root_), error);
    if (error) {
        result.status = ResultStoreStatus::invalid;
        result.error = "cannot inspect result-store path " + root_.string() + ": " + error.message();
        return result;
    }
    if (!root_exists) {
        result.status = ResultStoreStatus::missing;
        return result;
    }
    if (!std::filesystem::is_directory(detail::storage_path(root_), error) || error) {
        result.status = ResultStoreStatus::invalid;
        result.error = error ? "cannot inspect result-store directory " + root_.string() + ": " + error.message()
                             : "result-store path is not a directory: " + root_.string();
        return result;
    }
    error.clear();
    const bool manifest_exists = std::filesystem::exists(detail::storage_path(manifest), error);
    if (error) {
        result.status = ResultStoreStatus::invalid;
        result.error = "cannot inspect result-store manifest " + manifest.string() + ": " + error.message();
        return result;
    }
    if (!manifest_exists) {
        result.status = ResultStoreStatus::missing;
        return result;
    }
    if (!std::filesystem::is_regular_file(detail::storage_path(manifest), error) || error) {
        result.status = ResultStoreStatus::invalid;
        result.error = error ? "cannot inspect result-store manifest " + manifest.string() + ": " + error.message()
                             : "result-store manifest path is not a file: " + manifest.string();
        return result;
    }
    try {
        if (calculate_size) {
            // Results are immutable, but cleanup may remove a result directory
            // while an inventory/allocate path is inspecting the store. Use the
            // error-code iterator overloads and treat a vanished entry as a normal
            // concurrent delete instead of turning a healthy store into invalid.
            error.clear();
            for (std::filesystem::recursive_directory_iterator iterator(
                     detail::enumeration_path(root_), std::filesystem::directory_options::none, error), end;
                 iterator != end;) {
                if (error) {
                    if (error == std::errc::no_such_file_or_directory ||
                        error == std::errc::not_a_directory) {
                        error.clear();
                        continue;
                    }
                    break;
                }
                const auto path = iterator->path();
                error.clear();
                if (std::filesystem::is_regular_file(path, error) && !error) {
                    try {
                        result.size_bytes += detail::payload_size(path);
                    } catch (...) {
                        // Size accounting is advisory; a transiently removed or
                        // inaccessible entry must not invalidate the store.
                    }
                }
                error.clear();
                iterator.increment(error);
            }
            if (error && error != std::errc::no_such_file_or_directory &&
                error != std::errc::not_a_directory)
                throw std::runtime_error("cannot enumerate result-store files: " + error.message());
        }
        const auto value = read_json_file(manifest);
        if (value.value("layout_version", std::string{}) != kLayoutVersion ||
            value.value("store_id", std::string{}).empty()) {
            result.status = ResultStoreStatus::invalid;
            result.error = "result store identity or layout version does not match the project";
            return result;
        }
        result.store_id = value.at("store_id").get<std::string>();
        // Enumerate through the same native path representation used for
        // payload access.  A result directory can be valid even when its
        // ordinary Win32 spelling is already beyond MAX_PATH; asking the
        // filesystem iterator/status APIs to inspect that spelling makes a
        // healthy store look invalid during project attach.
        const auto results = detail::enumeration_path(root_ / "results");
        std::vector<std::string> invalid_result_ids;
        error.clear();
        const bool results_exist = std::filesystem::exists(results, error);
        if (error) throw std::runtime_error("cannot inspect result directory: " + error.message());
        if (results_exist) {
            for (std::filesystem::directory_iterator iterator(
                     results, std::filesystem::directory_options::none, error), end;
                 iterator != end;) {
                if (error) {
                    if (error == std::errc::no_such_file_or_directory ||
                        error == std::errc::not_a_directory) {
                        error.clear();
                        continue;
                    }
                    break;
                }
                const auto result_directory = iterator->path();
                error.clear();
                const bool is_directory = std::filesystem::is_directory(result_directory, error);
                if (error && error != std::errc::no_such_file_or_directory)
                    throw std::runtime_error("cannot inspect result entry " + result_directory.string() +
                                             ": " + error.message());
                error.clear();
                iterator.increment(error);
                if (!is_directory || error == std::errc::no_such_file_or_directory) {
                    error.clear();
                    continue;
                }
                if (detail::result_deletion_pending(result_directory)) continue;
                const auto manifest_path = result_directory / "manifest.json";
                try {
                    const auto manifest = read_json_file(manifest_path);
                    const auto payload_value = manifest.value("payload", std::string{});
                    const auto payload_path = root_ / std::filesystem::path(payload_value);
                    const auto relative = payload_path.lexically_relative(root_);
                    const bool outside_root = relative.empty() || relative.begin()->string() == "..";
                    const auto native_payload_path = detail::storage_path(payload_path);
                    bool payload_exists = !outside_root;
                    const auto declared_size = manifest.value("payload_size", std::uintmax_t{0});
                    std::uintmax_t actual_size = 0;
                    std::string payload_error;
                    if (payload_exists) {
                        try {
                            if (verify_payloads || calculate_size) {
                                actual_size = detail::payload_size(native_payload_path);
                            } else if (!std::filesystem::is_regular_file(native_payload_path)) {
                                payload_exists = false;
                                payload_error = "payload is not a regular file";
                            }
                        } catch (const std::exception &exception) {
                            payload_exists = false;
                            payload_error = exception.what();
                        }
                    }
                    const auto digest = verify_payloads && payload_exists
                        ? detail::payload_digest(native_payload_path, actual_size) : std::string{};
                    const auto valid = manifest.value("state", std::string{}) == "published" && payload_exists &&
                        (verify_payloads
                            ? (declared_size == actual_size && manifest.value("payload_digest", std::string{}) == digest)
                            : (!calculate_size || declared_size == 0 || declared_size == actual_size));
                    if (!valid) {
                        ++result.invalid_count;
                        if (invalid_result_ids.size() < 3) {
                            std::string reason;
                            if (manifest.value("state", std::string{}) != "published") reason = "state";
                            else if (outside_root) reason = "outside-root";
                            else if (!payload_exists) reason = "payload-open:" + payload_error;
                            else if (declared_size != actual_size) reason = "size";
                            else if (verify_payloads && manifest.value("payload_digest", std::string{}) != digest)
                                reason = "digest";
                            invalid_result_ids.push_back(result_directory.filename().string() + "[" + reason + "]");
                        }
                    } else {
                        ++result.published_count;
                    }
                } catch (...) {
                    error.clear();
                    if (std::filesystem::exists(result_directory, error) && !error)
                        ++result.invalid_count;
                    if (invalid_result_ids.size() < 3)
                        invalid_result_ids.push_back(result_directory.filename().string());
                    error.clear();
                }
            }
            if (error && error != std::errc::no_such_file_or_directory &&
                error != std::errc::not_a_directory)
                throw std::runtime_error("cannot enumerate result directory: " + error.message());
        }
        const auto runs = detail::enumeration_path(root_ / "runs");
        error.clear();
        const bool runs_exist = std::filesystem::exists(runs, error);
        if (error) throw std::runtime_error("cannot inspect result runs directory: " + error.message());
        if (runs_exist) {
            for (std::filesystem::directory_iterator iterator(
                     runs, std::filesystem::directory_options::none, error), end;
                 iterator != end;) {
                if (error) {
                    if (error == std::errc::no_such_file_or_directory ||
                        error == std::errc::not_a_directory) {
                        error.clear();
                        continue;
                    }
                    break;
                }
                error.clear();
                const bool is_directory = iterator->is_directory(error);
                if (error && error != std::errc::no_such_file_or_directory)
                    throw std::runtime_error("cannot inspect result run entry: " + error.message());
                if (is_directory && !error) ++result.staging_run_count;
                error.clear();
                iterator.increment(error);
            }
            if (error && error != std::errc::no_such_file_or_directory &&
                error != std::errc::not_a_directory)
                throw std::runtime_error("cannot enumerate result runs directory: " + error.message());
        }
        result.status = result.invalid_count == 0 ? ResultStoreStatus::ready : ResultStoreStatus::invalid;
        if (result.invalid_count != 0) {
            result.error = "one or more published result payloads failed manifest validation";
            if (!invalid_result_ids.empty()) {
                result.error += ": ";
                for (std::size_t index = 0; index < invalid_result_ids.size(); ++index) {
                    if (index != 0) result.error += ", ";
                    result.error += invalid_result_ids[index];
                }
            }
        }
        return result;
    } catch (const std::exception &exception) {
        result.status = ResultStoreStatus::invalid;
        result.error = exception.what();
        return result;
    }
}

ResultStoreInspection ResultStore::initialize(bool verify_payloads) {
    cleanup_empty_runs();
    std::error_code error;
    const auto existing = inspect(verify_payloads);
    if (existing.status == ResultStoreStatus::ready) return existing;
    if (existing.status == ResultStoreStatus::invalid)
        throw std::runtime_error(existing.error);

    std::filesystem::create_directories(detail::storage_path(root_ / "results"), error);
    if (error) throw std::runtime_error("cannot create result store: " + error.message());
    std::filesystem::create_directories(detail::storage_path(root_ / "runs"), error);
    if (error) throw std::runtime_error("cannot create result run store: " + error.message());
    const Json manifest{{"layout_version", kLayoutVersion},
                        {"store_id", create_store_id()}};
    write_json_file(root_ / "store.json", manifest);
    return inspect(verify_payloads);
}

void ResultStore::cleanup_empty_runs() const {
    const auto runs = root_ / "runs";
    std::error_code error;
    const auto native_runs = detail::enumeration_path(runs);
    if (std::filesystem::is_directory(native_runs, error) && !error) {
        std::vector<std::filesystem::path> directories;
        for (std::filesystem::recursive_directory_iterator iterator(native_runs, error), end;
             iterator != end && !error; iterator.increment(error)) {
            if (iterator->is_directory(error) && !error) directories.push_back(iterator->path());
        }
        std::sort(directories.rbegin(), directories.rend());
        for (const auto &directory : directories) {
            error.clear();
            if (std::filesystem::is_empty(directory, error) && !error)
                std::filesystem::remove(directory, error);
        }
    }

    const auto results = detail::enumeration_path(root_ / "results");
    error.clear();
    if (!std::filesystem::is_directory(results, error) || error) return;
    std::vector<std::filesystem::path> pending_deletions;
    for (std::filesystem::directory_iterator iterator(results, error), end;
         iterator != end && !error; iterator.increment(error)) {
        if (!iterator->is_directory(error) || error) continue;
        error.clear();
        if (std::filesystem::exists(iterator->path() / ".delete-pending", error) && !error)
            pending_deletions.push_back(iterator->path());
    }
    for (const auto &pending : pending_deletions) {
        error.clear();
        std::vector<std::filesystem::path> files;
        {
            std::filesystem::directory_iterator iterator(pending, error), end;
            if (error == std::errc::no_such_file_or_directory) continue;
            if (error) continue;
            for (const auto &entry : iterator) {
                const auto status = entry.symlink_status(error);
                if (error == std::errc::no_such_file_or_directory) {
                    error.clear();
                    continue;
                }
                if (error || std::filesystem::is_directory(status)) {
                    files.clear();
                    break;
                }
                if (entry.path().filename() != ".delete-pending")
                    files.push_back(entry.path());
            }
        }
        bool pending_handle = false;
        for (const auto &file : files) {
            error.clear();
            std::filesystem::remove(file, error);
            if (error == std::errc::no_such_file_or_directory) error.clear();
            if (error) {
                pending_handle = true;
                break;
            }
        }
        if (pending_handle) continue;
        error.clear();
        std::filesystem::remove(pending / ".delete-pending", error);
        if (error) continue;
        error.clear();
        std::filesystem::remove(pending, error);
        if (error) {
            try {
                write_json_file(pending / ".delete-pending", {{"state", "pending"}});
            } catch (...) {
                throw std::runtime_error("cannot restore pending result deletion marker: " + pending.string());
            }
        }
    }
}

Json ResultStore::published_results() const {
    Json results = Json::array();
    std::error_code error;
    const auto directory = detail::enumeration_path(root_ / "results");
    if (!std::filesystem::exists(directory, error)) return results;
    for (const auto &entry : std::filesystem::directory_iterator(directory, error)) {
        if (error || !entry.is_directory()) continue;
        try {
            const auto result_id = entry.path().filename().string();
            results.push_back(describe_result_metadata(result_id));
        } catch (...) {
            // Invalid or incomplete results are excluded from the published inventory.
        }
    }
    std::sort(results.begin(), results.end(), [](const Json &left, const Json &right) {
        return left.value("result_id", std::string{}) < right.value("result_id", std::string{});
    });
    return results;
}

Json ResultStore::find_cached_result(const std::string &computation_key) const {
    const auto results = find_cached_results(computation_key);
    return results.empty() ? Json(nullptr) : results.front();
}

Json ResultStore::find_cached_results(const std::string &computation_key) const {
    if (computation_key.empty()) throw std::invalid_argument("computation_key must not be empty");
    // Cache lookup validates only the candidate payloads below. A full store
    // inspection with payload verification would hash every published result
    // here, then hash each matching candidate a second time.
    const auto inspection = inspect(false, false);
    if (inspection.status != ResultStoreStatus::ready) return Json::array();

    Json matches = Json::array();
    std::error_code error;
    const auto results_directory = detail::enumeration_path(root_ / "results");
    if (!std::filesystem::exists(results_directory, error)) return Json::array();
    for (const auto &entry : std::filesystem::directory_iterator(results_directory, error)) {
        if (error || !entry.is_directory()) continue;
        try {
            if (detail::result_deletion_pending(entry.path())) continue;
            const auto manifest = read_json_file(entry.path() / "manifest.json");
            if (!manifest.value("cacheable", false) ||
                manifest.value("computation_key", std::string{}) != computation_key)
                continue;
            const auto payload_value = manifest.value("payload", std::string{});
            const auto payload_path = root_ / std::filesystem::path(payload_value);
            const auto relative = payload_path.lexically_relative(root_);
            if (error || relative.empty() || relative.begin()->string() == "..") continue;
            std::uintmax_t payload_size = 0;
            const auto digest = detail::payload_digest(payload_path, payload_size);
            if (manifest.value("payload_size", std::uintmax_t{0}) != payload_size ||
                manifest.value("payload_digest", std::string{}) != digest) continue;
            Json result = manifest;
            result["cache_hit"] = true;
            result.erase("payload");
            result["payload_ref"] = "result:" + result.value("result_id", std::string{});
            matches.push_back(std::move(result));
        } catch (...) {
            // A malformed or incomplete result is a cache miss, never a hit.
        }
    }
    std::sort(matches.begin(), matches.end(), [](const Json &left, const Json &right) {
        return left.value("result_id", std::string{}) < right.value("result_id", std::string{});
    });
    return matches;
}

std::size_t ResultStore::clear_cache() const {
    const auto inspection = inspect(false, false);
    if (inspection.status != ResultStoreStatus::ready)
        throw std::runtime_error("cannot clear result cache: result store is not ready");

    std::size_t invalidated = 0;
    std::error_code error;
    const auto results_directory = detail::enumeration_path(root_ / "results");
    if (!std::filesystem::exists(results_directory, error)) {
        if (error) throw std::runtime_error("cannot inspect result cache: " + error.message());
        return invalidated;
    }
    for (const auto &entry : std::filesystem::directory_iterator(results_directory, error)) {
        if (error) throw std::runtime_error("cannot enumerate result cache: " + error.message());
        if (!entry.is_directory(error) || error) {
            if (error) throw std::runtime_error("cannot inspect result cache entry: " + error.message());
            continue;
        }
        if (detail::result_deletion_pending(entry.path())) continue;
        const auto manifest_path = entry.path() / "manifest.json";
        try {
            auto manifest = read_json_file(manifest_path);
            if (!manifest.value("cacheable", false)) continue;
            manifest["cacheable"] = false;
            write_json_file(manifest_path, manifest);
            ++invalidated;
        } catch (const std::exception &exception) {
            throw std::runtime_error("cannot invalidate result cache entry " +
                                     entry.path().filename().string() + ": " + exception.what());
        }
    }
    return invalidated;
}

void ResultStore::remove_published_results(const std::vector<std::string> &result_ids) const {
    validate_result_deletion(result_ids);
    for (const auto &result_id : result_ids) {
        require_component(result_id, "result_id");
        const auto directory = root_ / "results" / result_id;
        std::error_code error;
        const auto native_directory = detail::storage_path(directory);
        if (!std::filesystem::exists(native_directory, error) && !error) continue;
        if (error == std::errc::no_such_file_or_directory) continue;
        if (error) throw std::runtime_error("cannot inspect result payload: " + error.message());
        write_json_file(directory / ".delete-pending", {{"result_id", result_id}});
    }
    cleanup_empty_runs();
}

void ResultStore::validate_result_deletion(const std::vector<std::string> &result_ids) const {
    const std::unordered_set<std::string> removing(result_ids.begin(), result_ids.end());
    if (removing.empty()) return;
    for (const auto &manifest : published_results()) {
        const auto format = manifest.value("format", std::string{});
        if (format != "table-segments" && format != "array-segments") continue;
        const auto id = manifest.at("result_id").get<std::string>();
        if (removing.contains(id)) continue;
        for (const auto &segment : manifest.at("segments"))
            if (removing.contains(segment.get<std::string>()))
                throw std::invalid_argument("result " + segment.get<std::string>() +
                    " is referenced by retained result " + id + "; clear the dependent result first");
    }
}

std::size_t ResultStore::remove_published_results_for_run(const std::string &run_id) const {
    require_component(run_id, "run_id");
    std::vector<std::string> result_ids;
    for (const auto &manifest : published_results()) {
        if (manifest.value("run_id", std::string{}) == run_id)
            result_ids.push_back(manifest.value("result_id", std::string{}));
    }
    remove_published_results(result_ids);
    return result_ids.size();
}

Json ResultStore::describe_result(const std::string &result_id) const {
    const auto manifest = detail::validated_manifest(root_, result_id);
    detail::validate_array_artifact_references(root_, result_id,
                                               manifest.value("artifact", Json::object()));
    if (manifest.value("kind", std::string{}) == "table" &&
        manifest.value("format", std::string{}) != "arrow-ipc-file" &&
        manifest.value("format", std::string{}) != "table-segments")
        throw std::runtime_error("table result uses an unsupported format; clear and regenerate this result");
    Json descriptor = manifest;
    descriptor.erase("payload");
    descriptor["payload_ref"] = "result:" + result_id;
    descriptor["capabilities"] = {"describe", "read_range"};
    if (descriptor.value("kind", std::string{}) == "table" &&
        (descriptor.value("format", std::string{}) == "arrow-ipc-file" ||
         descriptor.value("format", std::string{}) == "table-segments"))
        descriptor["capabilities"].push_back("read_batches");
    return descriptor;
}

Json ResultStore::describe_result_metadata(const std::string &result_id) const {
    const auto manifest = detail::validated_manifest(root_, result_id, false);
    if (manifest.value("kind", std::string{}) == "table" &&
        manifest.value("format", std::string{}) != "arrow-ipc-file" &&
        manifest.value("format", std::string{}) != "table-segments")
        throw std::runtime_error("table result uses an unsupported format; clear and regenerate this result");
    Json descriptor = manifest;
    descriptor.erase("payload");
    descriptor["payload_ref"] = "result:" + result_id;
    descriptor["capabilities"] = {"describe", "read_range"};
    if (descriptor.value("kind", std::string{}) == "table" &&
        (descriptor.value("format", std::string{}) == "arrow-ipc-file" ||
         descriptor.value("format", std::string{}) == "table-segments"))
        descriptor["capabilities"].push_back("read_batches");
    return descriptor;
}

Json ResultStore::read_range_statistics(const std::string &result_id, const std::string &column) const {
    require_component(result_id, "result_id");
    Json manifest;
    try {
        manifest = detail::validated_manifest(root_, result_id);
    } catch (...) {
        return nullptr;
    }
    const auto declared = manifest.value("navigation_columns", Json::array());
    if (!declared.is_array() ||
        std::none_of(declared.begin(), declared.end(), [&](const Json &value) {
            return value.is_string() && value.get<std::string>() == column;
        })) return nullptr;
    std::string encoded_column;
    static constexpr char hex[] = "0123456789abcdef";
    for (const auto ch : column) {
        const auto byte = static_cast<unsigned char>(ch);
        encoded_column.push_back(hex[byte >> 4]);
        encoded_column.push_back(hex[byte & 0x0f]);
    }
    const auto path = root_ / "results" / result_id / ("range-" + encoded_column + ".json");
    constexpr std::uintmax_t max_range_index_bytes = 8 * 1024 * 1024;
    try {
        std::ifstream input(detail::storage_path(path), std::ios::binary);
        if (!input) return nullptr;
        input.seekg(0, std::ios::end);
        const auto size = input.tellg();
        if (size < 0 || static_cast<std::uintmax_t>(size) > max_range_index_bytes) return nullptr;
        input.seekg(0, std::ios::beg);
        Json index;
        input >> index;
        if (index.value("result_id", std::string{}) != result_id ||
            index.value("column", std::string{}) != column ||
            index.value("payload_digest", std::string{}) != manifest.value("payload_digest", std::string{}) ||
            index.value("navigation_columns", Json::array()) != declared ||
            !index.value("batches", Json{}).is_array() ||
            index.at("batches").size() != manifest.value("batch_row_counts", Json::array()).size()) return nullptr;
        return index.at("batches");
    } catch (...) {
        return nullptr;
    }
}

void ResultStore::write_range_statistics(const std::string &result_id,
                                         const std::string &column,
                                         const Json &batches) const {
    require_component(result_id, "result_id");
    if (!batches.is_array()) throw std::invalid_argument("range statistics batches must be an array");
    const auto manifest = detail::validated_manifest(root_, result_id);
    const auto declared = manifest.value("navigation_columns", Json::array());
    if (!declared.is_array() ||
        std::none_of(declared.begin(), declared.end(), [&](const Json &value) {
            return value.is_string() && value.get<std::string>() == column;
        })) return;
    if (batches.size() != manifest.value("batch_row_counts", Json::array()).size())
        throw std::invalid_argument("range statistics batch count does not match the Arrow result");
    Json index{{"result_id", result_id}, {"column", column},
               {"payload_digest", manifest.value("payload_digest", std::string{})},
               {"navigation_columns", declared}, {"batches", batches}};
    constexpr std::size_t max_range_index_bytes = 8 * 1024 * 1024;
    const auto serialized = index.dump();
    if (serialized.size() > max_range_index_bytes) return;
    std::string encoded_column;
    static constexpr char hex[] = "0123456789abcdef";
    for (const auto ch : column) {
        const auto byte = static_cast<unsigned char>(ch);
        encoded_column.push_back(hex[byte >> 4]);
        encoded_column.push_back(hex[byte & 0x0f]);
    }
    const auto directory = root_ / "results" / result_id;
    std::error_code error;
    if (!std::filesystem::is_directory(directory, error) || error)
        throw std::runtime_error("cannot locate published result directory for range index");
    const auto path = directory / ("range-" + encoded_column + ".json");
    // Range statistics are a rebuildable derived cache. Write the validated
    // index directly so MinGW's Windows filesystem layer does not block on the
    // rename of a sidecar next to an Arrow payload.
    write_json_file(path, index);
}

Json ResultStore::read_result_range(const std::string &result_id,
                                    std::uintmax_t offset,
                                    std::uintmax_t length) const {
    constexpr std::uintmax_t max_range = 1024 * 1024;
    if (length > max_range) throw std::invalid_argument("result range is too large");
    const auto manifest = detail::validated_manifest(root_, result_id);
    const auto payload_path = root_ / std::filesystem::path(manifest.at("payload").get<std::string>());
    const auto size = manifest.at("payload_size").get<std::uintmax_t>();
    if (offset > size) throw std::invalid_argument("result range offset is outside the payload");
    const auto available = size - offset;
    const auto actual_length = std::min(length, available);
    std::ifstream input(detail::storage_path(payload_path), std::ios::binary);
    input.seekg(static_cast<std::streamoff>(offset));
    std::vector<unsigned char> bytes(static_cast<std::size_t>(actual_length));
    if (actual_length != 0)
        input.read(reinterpret_cast<char *>(bytes.data()), static_cast<std::streamsize>(actual_length));
    if (!input && !input.eof()) throw std::runtime_error("cannot read result payload range");
    return Json{{"result_id", result_id}, {"payload_ref", "result:" + result_id},
                {"offset", offset}, {"length", actual_length}, {"total_size", size},
                {"encoding", "base64"}, {"data", detail::base64_encode(bytes)}};
}

Json ResultStore::read_json_payload(const std::string &result_id) const {
    // Visualization specifications can legitimately contain many sampled
    // traces (for example a TIC across many analyses). Keep JSON bounded, but
    // do not reject valid canvas payloads just above the table chunk limit.
    constexpr std::uintmax_t max_json_payload = 16 * 1024 * 1024;
    const auto manifest = detail::validated_manifest(root_, result_id);
    if (manifest.value("format", std::string{}) == "array-segments") {
        Json result = Json::array();
        const auto leaves = detail::result_segments(root_, result_id, "array-segments", "row_count");
        for (const auto &[id, count] : leaves) {
            const auto part = read_json_payload(id);
            if (!part.is_array()) throw std::runtime_error("array segment is not an array");
            for (const auto &value : part) result.push_back(value);
        }
        return result;
    }
    if (manifest.value("format", std::string{}) != "json")
        throw std::invalid_argument("result is not a JSON payload: " + result_id);
    const auto size = manifest.at("payload_size").get<std::uintmax_t>();
    if (size > max_json_payload)
        throw std::invalid_argument("JSON result payload is too large for inline reuse");
    const auto payload_path = root_ / std::filesystem::path(manifest.at("payload").get<std::string>());
    std::ifstream input(detail::storage_path(payload_path), std::ios::binary);
    if (!input) throw std::runtime_error("cannot read JSON result payload");
    std::string text(static_cast<std::size_t>(size), '\0');
    if (size != 0) input.read(text.data(), static_cast<std::streamsize>(size));
    if (!input && !input.eof()) throw std::runtime_error("cannot read JSON result payload");
    const auto payload = Json::parse(text, nullptr, false);
    if (payload.is_discarded()) throw std::runtime_error("JSON result payload is invalid");
    return payload;
}

Json ResultStore::read_arrow_ipc_batch(const std::string &result_id,
                                       std::uintmax_t offset,
                                       std::uintmax_t limit,
                                       const std::vector<std::string> &columns) const {
    if (limit == 0 || limit > 65536) throw std::invalid_argument("result batch limit is invalid");
    const auto manifest = detail::validated_manifest(root_, result_id);
    if (manifest.value("format", std::string{}) == "table-segments") {
        Json rows = Json::array();
        std::uint64_t start = 0;
        for (const auto &[id, count] : detail::result_segments(root_, result_id, "table-segments", "row_count")) {
            if (offset >= start + count) { start += count; continue; }
            if (rows.size() == limit) break;
            const auto part = read_arrow_ipc_batch(id, offset > start ? offset - start : 0,
                                                   limit - rows.size(), columns);
            for (const auto &row : part.at("rows")) rows.push_back(row);
            start += count;
        }
        return {{"rows", rows}, {"offset", offset}, {"limit", limit},
                {"has_more", offset + rows.size() < manifest.at("row_count").get<std::uint64_t>()}};
    }
    if (manifest.value("format", std::string{}) != "arrow-ipc-file")
        throw std::invalid_argument("result is not an Arrow IPC table result: " + result_id);
    const auto batch_row_counts = manifest.value("batch_row_counts", Json::array());
    if (!batch_row_counts.is_array())
        throw std::runtime_error("Arrow result is missing its row-batch directory; regenerate this result");
    std::vector<std::uint64_t> batch_offsets;
    batch_offsets.reserve(batch_row_counts.size() + 1);
    std::uint64_t indexed_rows = 0;
    batch_offsets.push_back(0);
    for (const auto &count : batch_row_counts) {
        if (!count.is_number_unsigned() && !count.is_number_integer())
            throw std::runtime_error("Arrow result row-batch directory is invalid; regenerate this result");
        const auto batch_count = count.get<std::uint64_t>();
        if (batch_count > std::numeric_limits<std::uint64_t>::max() - indexed_rows)
            throw std::runtime_error("Arrow result row-batch directory overflows its row count");
        indexed_rows += batch_count;
        batch_offsets.push_back(indexed_rows);
    }
    if (indexed_rows != manifest.value("row_count", std::uint64_t{0}) ||
        batch_row_counts.size() > static_cast<std::size_t>(std::numeric_limits<int>::max()))
        throw std::runtime_error("Arrow result row-batch directory does not match its manifest; regenerate this result");
    const auto payload_path = root_ / std::filesystem::path(manifest.at("payload").get<std::string>());
    auto file_result = arrow::io::ReadableFile::Open(detail::storage_path(payload_path).string());
    if (!file_result.ok()) throw std::runtime_error(file_result.status().ToString());
    const auto file = *file_result;
    auto reader_result = arrow::ipc::RecordBatchFileReader::Open(file);
    if (!reader_result.ok()) throw std::runtime_error(reader_result.status().ToString());
    auto reader = *reader_result;
    if (!columns.empty()) {
        auto read_options = arrow::ipc::IpcReadOptions::Defaults();
        const auto schema = reader->schema();
        for (const auto &name : columns) {
            const auto field_index = schema->GetFieldIndex(name);
            // row_key is a virtual query key added by ProjectRuntimeManager,
            // so it has no physical Arrow field to include here.
            if (field_index >= 0 &&
                std::find(read_options.included_fields.begin(), read_options.included_fields.end(), field_index) ==
                    read_options.included_fields.end())
                read_options.included_fields.push_back(field_index);
        }
        if (!read_options.included_fields.empty()) {
            auto projected_reader_result = arrow::ipc::RecordBatchFileReader::Open(file, read_options);
            if (!projected_reader_result.ok())
                throw std::runtime_error(projected_reader_result.status().ToString());
            reader = *projected_reader_result;
        }
    }
    Json rows = Json::array();
    if (reader->num_record_batches() != static_cast<int>(batch_row_counts.size()))
        throw std::runtime_error("Arrow result footer does not match its row-batch directory");
    const auto requested_end = offset > std::numeric_limits<std::uint64_t>::max() - limit
        ? std::numeric_limits<std::uint64_t>::max() : offset + limit;
    for (int batch_index = 0; batch_index < reader->num_record_batches(); ++batch_index) {
        const auto row_offset = batch_offsets[static_cast<std::size_t>(batch_index)];
        const auto batch_end = batch_offsets[static_cast<std::size_t>(batch_index) + 1];
        if (batch_end <= offset) continue;
        if (row_offset >= requested_end) break;
        auto batch_result = reader->ReadRecordBatch(batch_index);
        if (!batch_result.ok()) throw std::runtime_error(batch_result.status().ToString());
        const auto record_batch = *batch_result;
        if (static_cast<std::uint64_t>(record_batch->num_rows()) !=
            batch_offsets[static_cast<std::size_t>(batch_index) + 1] - row_offset)
            throw std::runtime_error("Arrow result record batch does not match its row-batch directory");
        const auto batch = detail::arrow_record_batch_rows(record_batch, columns);
        for (std::size_t row_index = 0; row_index < batch.size(); ++row_index) {
            const auto &row = batch.at(row_index);
            const auto absolute_offset = row_offset + row_index;
            if (absolute_offset < offset) continue;
            if (rows.size() >= limit)
                return Json{{"rows", rows}, {"offset", offset}, {"limit", limit}, {"has_more", true}};
            rows.push_back(row);
        }
    }
    return Json{{"rows", rows}, {"offset", offset}, {"limit", limit},
                {"has_more", offset + rows.size() < manifest.value("row_count", std::uint64_t{0})}};
}

Json ResultStore::read_arrow_ipc_rows(const std::string &result_id,
                                      const std::vector<std::uintmax_t> &offsets,
                                      const std::vector<std::string> &columns) const {
    if (offsets.empty()) return Json::array();
    const auto manifest = detail::validated_manifest(root_, result_id);
    if (manifest.value("format", std::string{}) == "table-segments") {
        Json rows = Json::array();
        rows.get_ref<Json::array_t &>().resize(offsets.size());
        const auto leaves = detail::result_segments(root_, result_id, "table-segments", "row_count");
        std::vector<std::vector<std::pair<std::uintmax_t, std::size_t>>> selected(leaves.size());
        std::uint64_t start = 0;
        std::size_t leaf = 0;
        std::vector<std::pair<std::uintmax_t, std::size_t>> ordered;
        for (std::size_t index = 0; index < offsets.size(); ++index)
            ordered.emplace_back(offsets[index], index);
        std::sort(ordered.begin(), ordered.end());
        for (const auto &[offset, index] : ordered) {
            while (leaf < leaves.size() && offset - start >= leaves[leaf].second) {
                start += leaves[leaf].second;
                ++leaf;
            }
            if (leaf == leaves.size()) throw std::out_of_range("selected table row is outside the result");
            selected[leaf].emplace_back(offset - start, index);
        }
        for (std::size_t index = 0; index < leaves.size(); ++index) {
            if (selected[index].empty()) continue;
            std::vector<std::uintmax_t> local;
            for (const auto &[offset, _] : selected[index]) local.push_back(offset);
            const auto part = read_arrow_ipc_rows(leaves[index].first, local, columns);
            for (std::size_t row = 0; row < selected[index].size(); ++row)
                rows[selected[index][row].second] = part.at(row);
        }
        return rows;
    }
    if (manifest.value("format", std::string{}) != "arrow-ipc-file")
        throw std::invalid_argument("selected row read requires an Arrow IPC table result");
    const auto counts = manifest.value("batch_row_counts", Json::array());
    if (!counts.is_array()) throw std::runtime_error("Arrow result has no row-batch directory");
    std::vector<std::uint64_t> starts;
    starts.reserve(counts.size() + 1);
    starts.push_back(0);
    for (const auto &count : counts) starts.push_back(starts.back() + count.get<std::uint64_t>());
    const auto row_count = manifest.value("row_count", std::uint64_t{0});
    for (const auto offset : offsets)
        if (offset >= row_count) throw std::out_of_range("selected Arrow row offset is outside the result");
    const auto payload_path = root_ / std::filesystem::path(manifest.at("payload").get<std::string>());
    auto file_result = arrow::io::ReadableFile::Open(detail::storage_path(payload_path).string());
    if (!file_result.ok()) throw std::runtime_error(file_result.status().ToString());
    const auto file = *file_result;
    auto base_result = arrow::ipc::RecordBatchFileReader::Open(file);
    if (!base_result.ok()) throw std::runtime_error(base_result.status().ToString());
    auto reader = *base_result;
    if (!columns.empty()) {
        auto options = arrow::ipc::IpcReadOptions::Defaults();
        for (const auto &name : columns) {
            const auto index = reader->schema()->GetFieldIndex(name);
            if (index < 0) throw std::invalid_argument("selected Arrow column not found: " + name);
            options.included_fields.push_back(index);
        }
        auto projected = arrow::ipc::RecordBatchFileReader::Open(file, options);
        if (!projected.ok()) throw std::runtime_error(projected.status().ToString());
        reader = *projected;
    }
    std::vector<std::pair<std::uint64_t, std::size_t>> ordered;
    ordered.reserve(offsets.size());
    for (std::size_t index = 0; index < offsets.size(); ++index)
        ordered.emplace_back(offsets[index], index);
    std::stable_sort(ordered.begin(), ordered.end());
    Json result = Json::array();
    result.get_ref<Json::array_t &>().resize(offsets.size());
    std::size_t selected = 0;
    for (int batch_index = 0; batch_index < reader->num_record_batches() && selected < ordered.size(); ++batch_index) {
        const auto batch_start = starts.at(static_cast<std::size_t>(batch_index));
        const auto batch_end = starts.at(static_cast<std::size_t>(batch_index) + 1);
        if (ordered[selected].first >= batch_end) continue;
        auto batch_result = reader->ReadRecordBatch(batch_index);
        if (!batch_result.ok()) throw std::runtime_error(batch_result.status().ToString());
        const auto batch = *batch_result;
        while (selected < ordered.size() && ordered[selected].first < batch_end) {
            const auto first = ordered[selected].first - batch_start;
            auto last = selected + 1;
            while (last < ordered.size() && ordered[last].first == ordered[last - 1].first + 1 &&
                   ordered[last].first < batch_end) ++last;
            auto rows = detail::arrow_record_batch_rows(
                batch->Slice(static_cast<std::int64_t>(first), static_cast<std::int64_t>(last - selected)), columns);
            for (std::size_t row = 0; row < rows.size(); ++row)
                result[ordered[selected + row].second] = std::move(rows[row]);
            selected = last;
        }
    }
    if (selected != ordered.size()) throw std::runtime_error("could not read all selected Arrow row offsets");
    return result;
}

Json ResultStore::distinct_arrow_values(const std::string &result_id,
                                        const std::vector<std::string> &columns) const {
    if (columns.empty()) throw std::invalid_argument("distinct Arrow scan requires columns");
    const auto manifest = detail::validated_manifest(root_, result_id);
    if (manifest.value("format", std::string{}) == "table-segments") {
        std::map<std::string, std::map<std::string, Json>> unique;
        for (const auto &name : columns) unique[name];
        for (const auto &[id, count] : detail::result_segments(root_, result_id, "table-segments", "row_count")) {
            const auto values = distinct_arrow_values(id, columns);
            for (const auto &name : columns)
                for (const auto &value : values.at(name)) unique[name].emplace(value.dump(), value);
        }
        Json result = Json::object();
        for (const auto &[name, values] : unique) {
            result[name] = Json::array();
            for (const auto &[key, value] : values) result[name].push_back(value);
        }
        return result;
    }
    if (manifest.value("format", std::string{}) != "arrow-ipc-file")
        throw std::invalid_argument("distinct Arrow scan requires an Arrow IPC table result");
    auto index_descriptor = manifest.value("navigation_index", Json{});
    Json navigation_index;
    if (index_descriptor.is_object() && index_descriptor.value("version", 0) == 1 &&
        index_descriptor.value("path", std::string{}) == "navigation-index.json" &&
        index_descriptor.value("entry_count", Json{}).is_number()) {
        try {
            const auto payload = std::filesystem::path(manifest.at("payload").get<std::string>());
            navigation_index = read_json_file(detail::storage_path(root_ / payload.parent_path() /
                                                                      "navigation-index.json"));
            if (navigation_index.value("result_id", std::string{}) != result_id ||
                navigation_index.value("payload_digest", std::string{}) !=
                    manifest.value("payload_digest", std::string{}) ||
                !navigation_index.value("entries", Json{}).is_array() ||
                navigation_index.at("entries").size() != index_descriptor.at("entry_count").get<std::size_t>())
                navigation_index = nullptr;
        } catch (...) { navigation_index = nullptr; }
    }
    if (navigation_index.is_object() && navigation_index.value("version", 0) == 1 &&
        navigation_index.value("entries", Json{}).is_array()) {
        const auto &entries = navigation_index.at("entries");
        const bool all_columns_indexed = std::all_of(columns.begin(), columns.end(), [&](const auto &name) {
            return entries.empty() || (entries.front().is_object() && entries.front().contains(name));
        });
        if (all_columns_indexed) {
            Json values = Json::object();
            for (const auto &name : columns) {
                std::map<std::string, Json> ordered;
                for (const auto &entry : entries) {
                    if (!entry.is_object() || !entry.contains(name) || entry.at(name).is_null()) continue;
                    ordered.emplace(entry.at(name).dump(), entry.at(name));
                }
                values[name] = Json::array();
                for (const auto &[key, value] : ordered) values[name].push_back(value);
            }
            return values;
        }
    }
    const auto payload_path = root_ / std::filesystem::path(manifest.at("payload").get<std::string>());
    auto file_result = arrow::io::ReadableFile::Open(detail::storage_path(payload_path).string());
    if (!file_result.ok()) throw std::runtime_error(file_result.status().ToString());
    const auto file = *file_result;
    auto reader_result = arrow::ipc::RecordBatchFileReader::Open(file);
    if (!reader_result.ok()) throw std::runtime_error(reader_result.status().ToString());
    auto reader = *reader_result;
    auto options = arrow::ipc::IpcReadOptions::Defaults();
    for (const auto &name : columns) {
        const auto index = reader->schema()->GetFieldIndex(name);
        if (index < 0) throw std::invalid_argument("distinct Arrow column not found: " + name);
        if (std::find(options.included_fields.begin(), options.included_fields.end(), index) ==
            options.included_fields.end()) options.included_fields.push_back(index);
    }
    auto projected_result = arrow::ipc::RecordBatchFileReader::Open(file, options);
    if (!projected_result.ok()) throw std::runtime_error(projected_result.status().ToString());
    reader = *projected_result;

    std::unordered_map<std::string, std::unordered_set<std::string>> seen;
    std::unordered_map<std::string, std::map<std::string, Json>> distinct;
    for (const auto &name : columns) {
        seen.try_emplace(name);
        distinct.try_emplace(name);
    }
    for (int batch_index = 0; batch_index < reader->num_record_batches(); ++batch_index) {
        auto batch_result = reader->ReadRecordBatch(batch_index);
        if (!batch_result.ok()) throw std::runtime_error(batch_result.status().ToString());
        const auto batch = *batch_result;
        for (const auto &name : columns) {
            const auto column_index = batch->schema()->GetFieldIndex(name);
            if (column_index < 0) throw std::runtime_error("projected Arrow schema lost column: " + name);
            const auto &array = batch->column(column_index);
            auto &keys = seen.at(name);
            for (std::int64_t row = 0; row < batch->num_rows(); ++row) {
                if (array->IsNull(row)) continue;
                auto scalar = array->GetScalar(row);
                if (!scalar.ok()) throw std::runtime_error(scalar.status().ToString());
                const auto key = (*scalar)->ToString();
                if (!keys.insert(key).second) continue;
                const auto projected_row = detail::arrow_record_batch_rows(batch->Slice(row, 1), {name});
                if (!projected_row.is_array() || projected_row.empty() || !projected_row.front().contains(name))
                    throw std::runtime_error("could not materialize distinct Arrow scalar for column: " + name);
                const auto value = projected_row.front().at(name);
                distinct.at(name).emplace(value.dump(), value);
            }
        }
    }
    Json values = Json::object();
    for (const auto &name : columns) {
        auto &column_values = values[name] = Json::array();
        for (const auto &[key, value] : distinct.at(name)) column_values.push_back(value);
    }
    return values;
}

Json ResultStore::scan_arrow_scalar_filters(const std::string &result_id,
                                            const Json &filters,
                                            std::uintmax_t offset,
                                            std::uintmax_t limit,
                                            const std::string &search,
                                            const std::string &sort_column,
                                            bool descending) const {
    if (!filters.is_array() || (filters.empty() && search.empty() && sort_column.empty()) || limit == 0) return nullptr;
    const auto manifest = detail::validated_manifest(root_, result_id);
    if (manifest.value("format", std::string{}) == "table-segments") {
        struct Match { std::uint64_t offset; Json key; };
        std::vector<Match> matches;
        std::uint64_t start = 0, scanned = 0;
        for (const auto &[id, count] : detail::result_segments(root_, result_id, "table-segments", "row_count")) {
            if (count) {
                const auto scan = scan_arrow_scalar_filters(id, filters, 0, count, search, sort_column, descending);
                if (!scan.is_object()) return nullptr;
                const auto offsets = scan.at("offsets").get<std::vector<std::uintmax_t>>();
                Json keys;
                if (!sort_column.empty()) keys = read_arrow_ipc_rows(id, offsets, {sort_column});
                for (std::size_t index = 0; index < offsets.size(); ++index)
                    matches.push_back({start + offsets[index],
                        sort_column.empty() ? Json{} : keys.at(index).at(sort_column)});
                scanned += scan.value("batches_scanned", std::uint64_t{0});
            }
            start += count;
        }
        if (!sort_column.empty())
            std::stable_sort(matches.begin(), matches.end(), [descending](const Match &a, const Match &b) {
                if (a.key.is_null() != b.key.is_null()) return !a.key.is_null();
                if (a.key == b.key) return a.offset < b.offset;
                return descending ? a.key > b.key : a.key < b.key;
            });
        Json selected = Json::array();
        for (std::uint64_t index = offset; index < matches.size() && selected.size() < limit; ++index)
            selected.push_back(matches[index].offset);
        return {{"total_rows", matches.size()}, {"offsets", selected},
                {"batches_scanned", scanned}, {"batches_skipped", 0}, {"indexed", true}};
    }
    if (manifest.value("format", std::string{}) != "arrow-ipc-file") return nullptr;
    auto index_descriptor = manifest.value("navigation_index", Json{});
    Json navigation_index;
    if (index_descriptor.is_object() && index_descriptor.value("version", 0) == 1 &&
        index_descriptor.value("path", std::string{}) == "navigation-index.json" &&
        index_descriptor.value("entry_count", Json{}).is_number()) {
        try {
            const auto payload = std::filesystem::path(manifest.at("payload").get<std::string>());
            navigation_index = read_json_file(detail::storage_path(root_ / payload.parent_path() /
                                                                      "navigation-index.json"));
            if (navigation_index.value("result_id", std::string{}) != result_id ||
                navigation_index.value("payload_digest", std::string{}) !=
                    manifest.value("payload_digest", std::string{}) ||
                !navigation_index.value("entries", Json{}).is_array() ||
                navigation_index.at("entries").size() != index_descriptor.at("entry_count").get<std::size_t>())
                navigation_index = nullptr;
        } catch (...) { navigation_index = nullptr; }
    }
    if (search.empty() && sort_column.empty() && navigation_index.is_object() &&
        navigation_index.value("version", 0) == 1 &&
        navigation_index.value("entries", Json{}).is_array() &&
        std::all_of(filters.begin(), filters.end(), [&](const Json &filter) {
            if (!filter.is_object() || !filter.value("column", Json{}).is_string()) return false;
            const auto column = filter.at("column").get<std::string>();
            return std::any_of(navigation_index.at("entries").begin(), navigation_index.at("entries").end(),
                               [&](const Json &entry) { return entry.is_object() && entry.contains(column); });
        })) {
        std::unordered_set<std::string> indexed_columns;
        for (const auto &entry : navigation_index.at("entries"))
            if (entry.is_object()) for (auto it = entry.begin(); it != entry.end(); ++it)
                if (it.key() != "ranges") indexed_columns.insert(it.key());
        for (const auto &filter : filters) {
            if (!filter.is_object() || !filter.value("column", Json{}).is_string()) return nullptr;
            const auto operation = filter.value("operator", std::string{"eq"});
            if (operation != "eq" && operation != "neq" && operation != "in" &&
                operation != "gt" && operation != "gte" && operation != "lt" &&
                operation != "lte" && operation != "between" &&
                operation != "is_null" && operation != "is_not_null") return nullptr;
            if (!indexed_columns.contains(filter.at("column").get<std::string>())) return nullptr;
            if (operation == "in" && !filter.value("values", Json{}).is_array()) return nullptr;
        }
        const auto matches = [](const Json &entry, const Json &filter) {
            const auto &actual = entry.at(filter.at("column").get<std::string>());
            const auto op = filter.value("operator", std::string{"eq"});
            if (op == "is_null") return actual.is_null();
            if (op == "is_not_null") return !actual.is_null();
            if (actual.is_null()) return false;
            const auto equal = [&](const Json &expected) {
                if (actual.is_number() && expected.is_number())
                    return actual.get<double>() == expected.get<double>();
                return actual == expected;
            };
            if (op == "eq") return filter.contains("value") && equal(filter.at("value"));
            if (op == "neq") return filter.contains("value") && !equal(filter.at("value"));
            if (op == "in") {
                for (const auto &value : filter.at("values")) if (equal(value)) return true;
                return false;
            }
            if (!actual.is_number()) return false;
            const auto value = actual.get<double>();
            if (op == "between")
                return filter.value("min", Json{}).is_number() && filter.value("max", Json{}).is_number() &&
                    value >= filter.at("min").get<double>() && value <= filter.at("max").get<double>();
            if (!filter.value("value", Json{}).is_number()) return false;
            const auto target = filter.at("value").get<double>();
            if (op == "gt") return value > target;
            if (op == "gte") return value >= target;
            if (op == "lt") return value < target;
            if (op == "lte") return value <= target;
            return false;
        };
        Json selected_offsets = Json::array();
        std::uintmax_t match_count = 0;
        const auto batch_counts = manifest.value("batch_row_counts", Json::array());
        std::vector<std::uint64_t> batch_starts{0};
        for (const auto &count : batch_counts)
            batch_starts.push_back(batch_starts.back() + count.get<std::uint64_t>());
        std::vector<bool> batches_with_matches(batch_counts.size(), false);
        const auto end = offset > std::numeric_limits<std::uintmax_t>::max() - limit
            ? std::numeric_limits<std::uintmax_t>::max() : offset + limit;
        for (const auto &entry : navigation_index.at("entries")) {
            if (!entry.is_object() || !entry.value("ranges", Json{}).is_array()) continue;
            bool accepted = true;
            for (const auto &filter : filters)
                if (!matches(entry, filter)) { accepted = false; break; }
            if (!accepted) continue;
            for (const auto &range : entry.at("ranges")) {
                const auto range_offset = range.at("offset").get<std::uint64_t>();
                const auto range_count = range.at("count").get<std::uint64_t>();
                const auto range_end = match_count + range_count;
                const auto absolute_range_end = range_offset + range_count;
                const auto batch_boundary = std::upper_bound(batch_starts.begin(), batch_starts.end(), range_offset);
                auto batch_index = static_cast<std::size_t>(batch_boundary - batch_starts.begin());
                if (batch_index > 0) --batch_index;
                while (batch_index < batch_counts.size() && batch_starts[batch_index] < absolute_range_end) {
                    batches_with_matches[batch_index] = true;
                    ++batch_index;
                }
                const auto selected_begin = std::max<std::uintmax_t>(match_count, offset);
                const auto selected_end = std::min<std::uintmax_t>(range_end, end);
                for (auto row = selected_begin; row < selected_end; ++row)
                    selected_offsets.push_back(range_offset + (row - match_count));
                match_count = range_end;
            }
        }
        const auto matching_batches = static_cast<std::uintmax_t>(std::count(
            batches_with_matches.begin(), batches_with_matches.end(), true));
        return Json{{"total_rows", match_count}, {"offsets", std::move(selected_offsets)},
                    {"batches_skipped", batch_counts.size() - matching_batches},
                    {"batches_scanned", 0}, {"indexed", true}};
    }
    const auto batch_counts = manifest.value("batch_row_counts", Json::array());
    if (!batch_counts.is_array()) throw std::runtime_error("Arrow result has no row-batch directory");
    std::vector<std::string> filter_columns;
    for (const auto &filter : filters) {
        if (!filter.is_object() || !filter.value("column", Json{}).is_string()) return nullptr;
        const auto operation = filter.value("operator", std::string{"eq"});
        if (operation != "eq" && operation != "neq" && operation != "in" &&
            operation != "gt" && operation != "gte" && operation != "lt" &&
            operation != "lte" && operation != "between" &&
            operation != "is_null" && operation != "is_not_null") return nullptr;
        if (operation == "in" && !filter.value("values", Json{}).is_array()) return nullptr;
        if ((operation == "eq" || operation == "neq" || operation == "gt" || operation == "gte" ||
             operation == "lt" || operation == "lte") && !filter.contains("value")) return nullptr;
        const auto name = filter.at("column").get<std::string>();
        if (std::find(filter_columns.begin(), filter_columns.end(), name) == filter_columns.end())
            filter_columns.push_back(name);
    }
    const auto payload_path = root_ / std::filesystem::path(manifest.at("payload").get<std::string>());
    auto file_result = arrow::io::ReadableFile::Open(detail::storage_path(payload_path).string());
    if (!file_result.ok()) throw std::runtime_error(file_result.status().ToString());
    auto file = *file_result;
    auto reader_result = arrow::ipc::RecordBatchFileReader::Open(file);
    if (!reader_result.ok()) throw std::runtime_error(reader_result.status().ToString());
    auto reader = *reader_result;
    int sort_field_index = -1;
    if (!sort_column.empty()) {
        sort_field_index = reader->schema()->GetFieldIndex(sort_column);
        if (sort_field_index < 0) throw std::invalid_argument("result sort column not found: " + sort_column);
    }
    auto options = arrow::ipc::IpcReadOptions::Defaults();
    std::unordered_map<std::string, int> field_indexes;
    if (!search.empty()) {
        for (int index = 0; index < reader->schema()->num_fields(); ++index)
            options.included_fields.push_back(index);
    }
    for (const auto &name : filter_columns) {
        const auto index = reader->schema()->GetFieldIndex(name);
        if (index < 0) return nullptr;
        const auto type = reader->schema()->field(index)->type()->id();
        if (type != arrow::Type::STRING && type != arrow::Type::BOOL &&
            type != arrow::Type::INT8 && type != arrow::Type::INT16 && type != arrow::Type::INT32 &&
            type != arrow::Type::INT64 && type != arrow::Type::UINT8 && type != arrow::Type::UINT16 &&
            type != arrow::Type::UINT32 && type != arrow::Type::UINT64 &&
            type != arrow::Type::FLOAT && type != arrow::Type::DOUBLE) return nullptr;
        if (std::find(options.included_fields.begin(), options.included_fields.end(), index) ==
            options.included_fields.end()) options.included_fields.push_back(index);
    }
    if (sort_field_index >= 0 &&
        std::find(options.included_fields.begin(), options.included_fields.end(), sort_field_index) ==
            options.included_fields.end()) options.included_fields.push_back(sort_field_index);
    auto projected_result = arrow::ipc::RecordBatchFileReader::Open(file, options);
    if (!projected_result.ok()) throw std::runtime_error(projected_result.status().ToString());
    reader = *projected_result;
    // Arrow keeps projected fields in source-schema order. Resolve each
    // predicate column by name in that projected schema instead of assuming
    // the projection follows request order; otherwise mixed filters such as
    // filtered, rt, mz can inspect the wrong arrays and silently match zero
    // rows.
    for (const auto &name : filter_columns) {
        const auto index = reader->schema()->GetFieldIndex(name);
        if (index < 0) return nullptr;
        field_indexes.emplace(name, index);
    }
    std::vector<int> search_field_indexes;
    if (!search.empty()) {
        search_field_indexes.reserve(static_cast<std::size_t>(reader->schema()->num_fields()));
        for (int index = 0; index < reader->schema()->num_fields(); ++index)
            search_field_indexes.push_back(index);
    }
    if (reader->num_record_batches() != static_cast<int>(batch_counts.size()))
        throw std::runtime_error("Arrow result footer does not match its row-batch directory");

    const auto numeric_value = [](const std::shared_ptr<arrow::Array> &array, std::int64_t row) -> long double {
        const auto scalar = array->GetScalar(row);
        if (!scalar.ok()) throw std::runtime_error(scalar.status().ToString());
        return std::stold((*scalar)->ToString());
    };
    const auto is_numeric = [](arrow::Type::type type) {
        return type == arrow::Type::INT8 || type == arrow::Type::INT16 || type == arrow::Type::INT32 ||
               type == arrow::Type::INT64 || type == arrow::Type::UINT8 || type == arrow::Type::UINT16 ||
               type == arrow::Type::UINT32 || type == arrow::Type::UINT64 ||
               type == arrow::Type::FLOAT || type == arrow::Type::DOUBLE;
    };
    if (sort_field_index >= 0) {
        sort_field_index = reader->schema()->GetFieldIndex(sort_column);
        if (sort_field_index < 0) throw std::runtime_error("projected Arrow schema lost sort column");
        const auto type = reader->schema()->field(sort_field_index)->type()->id();
        if (type != arrow::Type::STRING && type != arrow::Type::BOOL && !is_numeric(type))
            throw std::invalid_argument("result sort column must be a scalar string, boolean, or number");
    }
    const auto navigation_columns = manifest.value("navigation_columns", Json::array());
    std::unordered_map<std::string, Json> range_batches;
    std::unordered_map<std::string, bool> collect_ranges;
    for (const auto &name : filter_columns) {
        const auto column_index = field_indexes.at(name);
        const auto type = reader->schema()->field(column_index)->type()->id();
        const bool declared_navigation = navigation_columns.is_array() &&
            std::any_of(navigation_columns.begin(), navigation_columns.end(), [&](const Json &value) {
                return value.is_string() && value.get<std::string>() == name;
            });
        if (!declared_navigation || !is_numeric(type)) continue;
        auto persisted = read_range_statistics(result_id, name);
        if (persisted.is_array()) {
            range_batches.emplace(name, std::move(persisted));
            collect_ranges.emplace(name, false);
        } else {
            range_batches.emplace(name, Json::array());
            collect_ranges.emplace(name, true);
        }
    }
    const auto batch_may_match = [&](int batch_index) {
        if (std::any_of(collect_ranges.begin(), collect_ranges.end(),
                        [](const auto &entry) { return entry.second; })) return true;
        for (const auto &filter : filters) {
            const auto name = filter.at("column").get<std::string>();
            const auto statistics = range_batches.find(name);
            if (statistics == range_batches.end() || collect_ranges.at(name) ||
                static_cast<std::size_t>(batch_index) >= statistics->second.size()) continue;
            const auto &range = statistics->second.at(static_cast<std::size_t>(batch_index));
            if (!range.is_object() || !range.value("min", Json{}).is_number() ||
                !range.value("max", Json{}).is_number()) continue;
            const auto minimum = range.at("min").get<long double>();
            const auto maximum = range.at("max").get<long double>();
            const auto operation = filter.value("operator", std::string{"eq"});
            bool possible = true;
            if (operation == "eq" && filter.value("value", Json{}).is_number()) {
                const auto value = filter.at("value").get<long double>();
                possible = value >= minimum && value <= maximum;
            } else if (operation == "in") {
                possible = false;
                for (const auto &value : filter.at("values"))
                    if (value.is_number() && value.get<long double>() >= minimum && value.get<long double>() <= maximum) {
                        possible = true;
                        break;
                    }
            } else if (operation == "between" && filter.value("min", Json{}).is_number() &&
                       filter.value("max", Json{}).is_number()) {
                possible = maximum >= filter.at("min").get<long double>() &&
                           minimum <= filter.at("max").get<long double>();
            } else if (operation == "gt" && filter.value("value", Json{}).is_number())
                possible = maximum > filter.at("value").get<long double>();
            else if (operation == "gte" && filter.value("value", Json{}).is_number())
                possible = maximum >= filter.at("value").get<long double>();
            else if (operation == "lt" && filter.value("value", Json{}).is_number())
                possible = minimum < filter.at("value").get<long double>();
            else if (operation == "lte" && filter.value("value", Json{}).is_number())
                possible = minimum <= filter.at("value").get<long double>();
            else if (operation == "neq" && filter.value("value", Json{}).is_number()) {
                const auto value = filter.at("value").get<long double>();
                possible = !(minimum == maximum && minimum == value);
            }
            if (!possible) return false;
        }
        return true;
    };
    const auto scalar_matches = [&](const std::shared_ptr<arrow::Array> &array, std::int64_t row,
                                    const Json &filter) {
        const auto operation = filter.value("operator", std::string{"eq"});
        const auto type = array->type_id();
        const bool null_value = array->IsNull(row);
        if (operation == "is_null") return null_value;
        if (operation == "is_not_null") return !null_value;
        if (null_value) return false;
        const auto equals = [&](const Json &expected) {
            if (type == arrow::Type::STRING)
                return expected.is_string() &&
                       std::static_pointer_cast<arrow::StringArray>(array)->GetView(row) == expected.get<std::string>();
            if (type == arrow::Type::BOOL)
                return expected.is_boolean() && std::static_pointer_cast<arrow::BooleanArray>(array)->Value(row) == expected.get<bool>();
            return is_numeric(type) && expected.is_number() && numeric_value(array, row) == expected.get<long double>();
        };
        if (operation == "eq") return equals(filter.at("value"));
        if (operation == "neq") return !equals(filter.at("value"));
        if (operation == "in") {
            for (const auto &value : filter.at("values")) if (equals(value)) return true;
            return false;
        }
        if (!is_numeric(type)) return false;
        const auto actual = numeric_value(array, row);
        if (operation == "between") {
            const auto minimum = filter.value("min", Json{});
            const auto maximum = filter.value("max", Json{});
            return minimum.is_number() && maximum.is_number() &&
                   actual >= minimum.get<long double>() && actual <= maximum.get<long double>();
        }
        const auto expected = filter.at("value");
        if (!expected.is_number()) return false;
        const auto target = expected.get<long double>();
        if (operation == "gt") return actual > target;
        if (operation == "gte") return actual >= target;
        if (operation == "lt") return actual < target;
        if (operation == "lte") return actual <= target;
        return false;
    };

    Json selected_offsets = Json::array();
    std::uintmax_t match_count = 0;
    std::uintmax_t batch_offset = 0;
    std::uintmax_t skipped_batches = 0;
    struct SortKey {
        std::uintmax_t row_offset;
        std::shared_ptr<arrow::Scalar> value;
    };
    std::vector<SortKey> sorted_matches;
    const auto end = offset > std::numeric_limits<std::uintmax_t>::max() - limit
        ? std::numeric_limits<std::uintmax_t>::max() : offset + limit;
    for (int batch_index = 0; batch_index < reader->num_record_batches(); ++batch_index) {
        auto batch_result = reader->ReadRecordBatch(batch_index);
        if (!batch_result.ok()) throw std::runtime_error(batch_result.status().ToString());
        const auto batch = *batch_result;
        const auto expected_rows = batch_counts.at(static_cast<std::size_t>(batch_index)).get<std::uint64_t>();
        if (static_cast<std::uint64_t>(batch->num_rows()) != expected_rows)
            throw std::runtime_error("Arrow result record batch does not match its row-batch directory");
        if (!batch_may_match(batch_index)) {
            ++skipped_batches;
            batch_offset += static_cast<std::uint64_t>(batch->num_rows());
            continue;
        }
        for (auto &[name, should_collect] : collect_ranges) {
            if (!should_collect) continue;
            const auto column_index = field_indexes.at(name);
            const auto array = batch->column(column_index);
            Json minimum = nullptr;
            Json maximum = nullptr;
            long double min_value = std::numeric_limits<long double>::infinity();
            long double max_value = -std::numeric_limits<long double>::infinity();
            for (std::int64_t row = 0; row < batch->num_rows(); ++row) {
                if (array->IsNull(row)) continue;
                const auto value = numeric_value(array, row);
                min_value = std::min(min_value, value);
                max_value = std::max(max_value, value);
            }
            if (min_value <= max_value) {
                minimum = static_cast<double>(min_value);
                maximum = static_cast<double>(max_value);
            }
            range_batches[name].push_back({{"min", minimum}, {"max", maximum}});
        }
        for (std::int64_t row = 0; row < batch->num_rows(); ++row) {
            bool matches = true;
            for (const auto &filter : filters) {
                const auto column = field_indexes.at(filter.at("column").get<std::string>());
                if (!scalar_matches(batch->column(column), row, filter)) { matches = false; break; }
            }
            if (matches && !search.empty()) {
                matches = false;
                for (const auto column : search_field_indexes) {
                    const auto array = batch->column(column);
                    if (array->IsNull(row)) continue;
                    const auto scalar = array->GetScalar(row);
                    if (!scalar.ok()) throw std::runtime_error(scalar.status().ToString());
                    if ((*scalar)->ToString().find(search) != std::string::npos) {
                        matches = true;
                        break;
                    }
                }
            }
            if (!matches) continue;
            if (sort_field_index >= 0) {
                auto value = batch->column(sort_field_index)->GetScalar(row);
                if (!value.ok()) throw std::runtime_error(value.status().ToString());
                sorted_matches.push_back({batch_offset + static_cast<std::uint64_t>(row), *value});
            } else if (match_count >= offset && match_count < end) {
                selected_offsets.push_back(batch_offset + row);
            }
            ++match_count;
        }
        batch_offset += static_cast<std::uint64_t>(batch->num_rows());
    }
    if (sort_field_index >= 0) {
        const auto type = reader->schema()->field(sort_field_index)->type()->id();
        const auto compare = [&](const SortKey &left, const SortKey &right) {
            if (left.value->is_valid != right.value->is_valid) return left.value->is_valid;
            if (!left.value->is_valid) return left.row_offset < right.row_offset;
            int order = 0;
            if (type == arrow::Type::STRING) {
                const auto lhs = static_cast<const arrow::StringScalar &>(*left.value).view();
                const auto rhs = static_cast<const arrow::StringScalar &>(*right.value).view();
                order = lhs < rhs ? -1 : lhs > rhs ? 1 : 0;
            } else if (type == arrow::Type::BOOL) {
                const auto lhs = static_cast<const arrow::BooleanScalar &>(*left.value).value;
                const auto rhs = static_cast<const arrow::BooleanScalar &>(*right.value).value;
                order = lhs == rhs ? 0 : lhs ? 1 : -1;
            } else {
                const auto lhs = std::stold(left.value->ToString());
                const auto rhs = std::stold(right.value->ToString());
                order = lhs < rhs ? -1 : lhs > rhs ? 1 : 0;
            }
            if (order == 0) return left.row_offset < right.row_offset;
            return descending ? order > 0 : order < 0;
        };
        std::stable_sort(sorted_matches.begin(), sorted_matches.end(), compare);
        for (auto index = offset; index < sorted_matches.size() && index < end; ++index)
            selected_offsets.push_back(sorted_matches[static_cast<std::size_t>(index)].row_offset);
    }
    // Release Arrow's payload handles before creating the sidecar. On Windows,
    // the MinGW filesystem layer can otherwise block while publishing a file
    // beside an open Arrow payload.
    reader.reset();
    file.reset();
    for (const auto &[name, should_collect] : collect_ranges)
        if (should_collect && range_batches.at(name).size() == batch_counts.size())
            write_range_statistics(result_id, name, range_batches.at(name));
    return Json{{"total_rows", match_count}, {"offsets", std::move(selected_offsets)},
                {"batches_skipped", skipped_batches}, {"batches_scanned", batch_counts.size() - skipped_batches}};
}

std::shared_ptr<ResultStagingHandle> ResultStore::open_published_result(
    const std::string &result_id) const {
    const auto manifest = detail::validated_manifest(root_, result_id);
    if (manifest.value("kind", std::string{}) != "table" ||
        manifest.value("format", std::string{}) != "arrow-ipc-file")
        throw std::invalid_argument("worker input must reference a published Arrow table result");
    const auto payload = root_ / std::filesystem::path(manifest.at("payload").get<std::string>());
#ifdef _WIN32
    const auto handle = CreateFileW(detail::storage_path(payload).c_str(), GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (handle == INVALID_HANDLE_VALUE)
        throw std::runtime_error("cannot open published result for worker read");
    return std::make_shared<ResultStagingHandle>(reinterpret_cast<std::intptr_t>(handle));
#else
    const auto descriptor = ::open(payload.c_str(), O_RDONLY | O_CLOEXEC);
    if (descriptor < 0) throw std::runtime_error("cannot open published result for worker read");
    return std::make_shared<ResultStagingHandle>(descriptor);
#endif
}

ResultLease ResultStore::allocate(const std::string &run_id,
                                      const std::string &result_id,
                                      const std::string &format,
                                      const std::string &extension) {
    require_component(run_id, "run_id");
    require_component(result_id, "result_id");
    require_component(format, "format");
    if (format == "arrow-ipc-file" && extension != "arrow")
        throw std::invalid_argument("Arrow IPC table results must use the .arrow payload extension");
    // Publication validates the referenced results. Checking every unrelated
    // manifest here makes repeated append allocations quadratic in result count.
    const auto store_manifest = read_json_file(root_ / "store.json");
    if (store_manifest.value("layout_version", std::string{}) != kLayoutVersion ||
        store_manifest.value("store_id", std::string{}).empty())
        throw std::runtime_error("result store identity or layout version is invalid");

    const auto staging_directory = root_ / "runs" / run_id / "staging" / result_id;
    const auto published_directory = root_ / "results" / result_id;
    std::error_code error;
    if (std::filesystem::exists(staging_directory, error) ||
        std::filesystem::exists(published_directory, error))
        throw std::runtime_error("result allocation already exists: " + result_id);
    if (!std::filesystem::create_directories(
#ifdef _WIN32
            detail::windows_extended_path(staging_directory), error
#else
            staging_directory, error
#endif
        ) && error)
        throw std::runtime_error("cannot create result staging directory: " + error.message());
    const auto normalized_extension = normalize_extension(extension);
    const auto staging_payload = staging_directory / ("payload." + normalized_extension);
#ifdef _WIN32
    const auto native = CreateFileW(detail::windows_extended_path(staging_payload).c_str(), GENERIC_WRITE,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, CREATE_NEW,
        FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (native == INVALID_HANDLE_VALUE) {
        const auto native_error = GetLastError();
        std::error_code cleanup_error;
        std::filesystem::remove_all(detail::windows_extended_path(staging_directory), cleanup_error);
        cleanup_empty_runs();
        const auto message = std::system_category().message(static_cast<int>(native_error));
        throw std::runtime_error("cannot create result staging payload at " +
            staging_payload.string() + ": " + message + " (Win32 error " +
            std::to_string(native_error) + ")");
    }
    const auto writer = std::make_shared<ResultStagingHandle>(reinterpret_cast<std::intptr_t>(native));
#else
    const auto native = ::open(staging_payload.c_str(), O_WRONLY | O_CREAT | O_EXCL, 0600);
    if (native < 0) throw std::runtime_error("cannot create result staging payload");
    const auto writer = std::make_shared<ResultStagingHandle>(native);
#endif
    ResultLease lease;
    lease.result_id = result_id;
    lease.run_id = run_id;
    lease.format = format;
    lease.staging_directory = staging_directory;
    lease.staging_payload = staging_payload;
    lease.published_directory = published_directory;
    lease.published_payload = published_directory / ("payload." + normalized_extension);
    lease.writer = writer;
    return lease;
}

Json ResultStore::publish(const ResultLease &lease, const Json &metadata) {
    std::lock_guard<std::mutex> lock(lifecycle_mutex_);
    if (lease.writer) lease.writer->close();
    const auto native_staging_payload = detail::storage_path(lease.staging_payload);
    std::error_code payload_error;
    const auto payload_is_file = std::filesystem::is_regular_file(native_staging_payload, payload_error);
    if (!payload_is_file) {
        const auto payload_exists = std::filesystem::exists(native_staging_payload, payload_error);
        throw std::runtime_error("result payload is missing or is not a regular file: " +
            lease.staging_payload.string() + " (exists=" + (payload_exists ? "true" : "false") +
            ", error=" + payload_error.message() + ")");
    }
    Json batch_row_counts = Json::array();
    Json navigation_index = Json::object();
    {
    timing::Scope validation_timing("store_validate_payload");
    if (lease.format == "arrow-ipc-file") {
        if (metadata.value("kind", std::string{}) != "table")
            throw std::invalid_argument("Arrow IPC file publication requires a table result");
        auto file_result = arrow::io::ReadableFile::Open(native_staging_payload.string());
        if (!file_result.ok()) throw std::runtime_error("cannot validate Arrow result: " + file_result.status().ToString());
        auto reader_result = arrow::ipc::RecordBatchFileReader::Open(*file_result);
        if (!reader_result.ok()) throw std::runtime_error("Arrow result has no valid IPC file footer: " + reader_result.status().ToString());
        const auto reader = *reader_result;
        std::uint64_t rows = 0;
        std::vector<std::string> index_columns;
        std::unordered_map<std::string, std::size_t> indexed_groups;
        const auto declared_navigation = metadata.value("navigation_columns", Json::array());
        if (declared_navigation.is_array() && !declared_navigation.empty()) {
            for (const auto &column : declared_navigation) {
                if (!column.is_string()) continue;
                const auto name = column.get<std::string>();
                const auto field = reader->schema()->GetFieldIndex(name);
                if (field < 0) continue;
                const auto type = reader->schema()->field(field)->type()->id();
                const bool scalar = type == arrow::Type::STRING || type == arrow::Type::LARGE_STRING ||
                    type == arrow::Type::BOOL || type == arrow::Type::INT8 || type == arrow::Type::INT16 ||
                    type == arrow::Type::INT32 || type == arrow::Type::INT64 || type == arrow::Type::UINT8 ||
                    type == arrow::Type::UINT16 || type == arrow::Type::UINT32 || type == arrow::Type::UINT64 ||
                    type == arrow::Type::FLOAT || type == arrow::Type::DOUBLE;
                if (!scalar) continue;
                if (std::find(index_columns.begin(), index_columns.end(), name) == index_columns.end())
                    index_columns.push_back(name);
            }
        }
        if (!index_columns.empty()) navigation_index["entries"] = Json::array();
        constexpr std::size_t max_navigation_groups = 100000;
        for (int index = 0; index < reader->num_record_batches(); ++index) {
            auto batch = reader->ReadRecordBatch(index);
            if (!batch.ok()) throw std::runtime_error("Arrow result batch is invalid: " + batch.status().ToString());
            const auto &record_batch = *batch;
            const auto batch_rows = static_cast<std::uint64_t>(record_batch->num_rows());
            if (batch_rows > std::numeric_limits<std::uint64_t>::max() - rows)
                throw std::runtime_error("Arrow result row count exceeds the supported range");
            if (!index_columns.empty()) {
                std::unordered_map<std::string, int> fields;
                for (const auto &name : index_columns) fields.emplace(name, record_batch->schema()->GetFieldIndex(name));
                for (std::int64_t row = 0; row < record_batch->num_rows(); ++row) {
                    Json group_values = Json::array();
                    for (const auto &name : index_columns) {
                        const auto scalar = record_batch->column(fields.at(name))->GetScalar(row);
                        if (!scalar.ok()) throw std::runtime_error(scalar.status().ToString());
                        if (!(*scalar)->is_valid) {
                            group_values.push_back(nullptr);
                            continue;
                        }
                        const auto type = record_batch->schema()->field(fields.at(name))->type()->id();
                        const auto value = (*scalar)->ToString();
                        Json parsed_value;
                        if (type == arrow::Type::STRING || type == arrow::Type::LARGE_STRING)
                            parsed_value = value;
                        else if (type == arrow::Type::BOOL)
                            parsed_value = value == "true";
                        else parsed_value = std::stold(value);
                        group_values.push_back(std::move(parsed_value));
                    }
                    const auto key = group_values.dump();
                    auto found = indexed_groups.find(key);
                    std::size_t entry_index = 0;
                    if (found == indexed_groups.end()) {
                        if (indexed_groups.size() >= max_navigation_groups) {
                            navigation_index = Json::object();
                            indexed_groups.clear();
                            index_columns.clear();
                            break;
                        }
                        Json entry = Json::object();
                        for (std::size_t column_index = 0; column_index < index_columns.size(); ++column_index)
                            entry[index_columns[column_index]] = group_values.at(column_index);
                        entry["ranges"] = Json::array({Json{{"offset", rows + static_cast<std::uint64_t>(row)},
                                                             {"count", 1}}});
                        entry_index = navigation_index["entries"].size();
                        navigation_index["entries"].push_back(std::move(entry));
                        indexed_groups.emplace(key, entry_index);
                    } else {
                        entry_index = found->second;
                        auto &ranges = navigation_index["entries"][entry_index]["ranges"];
                        auto &last = ranges.back();
                        const auto absolute_row = rows + static_cast<std::uint64_t>(row);
                        if (last.at("offset").get<std::uint64_t>() + last.at("count").get<std::uint64_t>() == absolute_row)
                            last["count"] = last.at("count").get<std::uint64_t>() + 1;
                        else ranges.push_back({{"offset", absolute_row}, {"count", 1}});
                    }
                }
            }
            rows += batch_rows;
            batch_row_counts.push_back(batch_rows);
        }
        if (metadata.value("row_count", std::uint64_t{0}) != rows)
            throw std::runtime_error("Arrow result row count does not match its publication metadata");
        const auto declared_schema = metadata.value("schema", Json::array());
        std::shared_ptr<arrow::Schema> expected_schema;
        try {
            expected_schema = result_table_arrow_schema(declared_schema);
        } catch (const std::exception &error) {
            throw std::runtime_error(std::string("Arrow result has an invalid declared schema: ") + error.what());
        }
        if (!reader->schema()->Equals(*expected_schema, false))
            throw std::runtime_error("Arrow result physical schema does not match its declared column order and types");
        if (!index_columns.empty()) {
            navigation_index["version"] = 1;
            navigation_index["columns"] = index_columns;
            navigation_index["entry_count"] = navigation_index["entries"].size();
        }
    }
    }
    std::uintmax_t payload_size = 0;
    std::string payload_digest_value;
    {
    timing::Scope digest_timing("store_digest");
    payload_digest_value = detail::payload_digest(native_staging_payload, payload_size);
    }
    std::uint64_t logical_payload_size = payload_size;
    {
    timing::Scope artifact_timing("store_validate_artifact");
    if (lease.format == "table-segments" || lease.format == "array-segments") {
        logical_payload_size = 0;
        const bool table = lease.format == "table-segments";
        const auto segments = metadata.value("segments", Json::array());
        if (!segments.is_array() || segments.empty() ||
            metadata.value("kind", std::string{}) != (table ? "table" : "json"))
            throw std::invalid_argument("segmented result requires compatible input segments");
        if (payload_size > 16 * 1024 * 1024)
            throw std::invalid_argument("segmented result manifest payload is too large");
        {
            std::ifstream input(native_staging_payload, std::ios::binary);
            Json payload;
            input >> payload;
            if (payload != segments)
                throw std::invalid_argument("segmented result payload does not match its references");
        }
        std::uint64_t total = 0;
        const auto artifact = metadata.value("artifact", Json::object());
        if (!table) {
            detail::validate_array_artifact_structure(artifact);
            detail::validate_array_artifact_references(root_, lease.result_id, artifact);
        }
        for (const auto &segment : segments) {
            const auto id = segment.get<std::string>();
            if (id == lease.result_id) throw std::invalid_argument("result cannot reference itself");
            const auto child = detail::validated_manifest(root_, id, false);
            const auto format = child.value("format", std::string{});
            const auto bytes = child.value("logical_payload_size", child.value("payload_size", std::uint64_t{0}));
            if (bytes > std::numeric_limits<std::uint64_t>::max() - logical_payload_size)
                throw std::invalid_argument("segmented result byte count overflow");
            logical_payload_size += bytes;
            std::uint64_t count;
            if (table) {
                if ((format != "arrow-ipc-file" && format != "table-segments") ||
                    child.value("schema", Json::array()) != metadata.at("schema"))
                    throw std::invalid_argument("table segment schema mismatch");
                count = child.at("row_count").get<std::uint64_t>();
            } else {
                const auto child_artifact = child.value("artifact", Json::object());
                if ((format != "json" && format != "array-segments") ||
                    child_artifact.value("shape", std::string{}) != "array" ||
                    child_artifact.at("element_type") != artifact.at("element_type") ||
                    child_artifact.at("element_nullable") != artifact.at("element_nullable") ||
                    child_artifact.at("dimensions").size() != 1)
                    throw std::invalid_argument("array segment type mismatch");
                count = child_artifact.at("dimensions").at(0).get<std::uint64_t>();
            }
            if (count > std::numeric_limits<std::uint64_t>::max() - total)
                throw std::invalid_argument("segmented result length overflow");
            total += count;
        }
        const auto declared = table ? metadata.at("row_count").get<std::uint64_t>()
            : artifact.at("dimensions").at(0).get<std::uint64_t>();
        if (total != declared) throw std::invalid_argument("segmented result length mismatch");
    } else if (metadata.contains("artifact")) {
        detail::validate_artifact_payload(metadata.at("artifact"), native_staging_payload,
                                          payload_size, lease.format,
                                          metadata.value("schema", Json::object()));
        detail::validate_array_artifact_references(root_, lease.result_id, metadata.at("artifact"));
    }
    }
    bool publish_navigation_index = navigation_index.contains("entries");
    Json navigation_index_payload;
    if (publish_navigation_index) {
        navigation_index_payload = navigation_index;
        navigation_index_payload["result_id"] = lease.result_id;
        navigation_index_payload["payload_digest"] = payload_digest_value;
        if (navigation_index_payload.dump().size() > 32 * 1024 * 1024) {
            publish_navigation_index = false;
            navigation_index_payload = Json::object();
        }
    }
    std::error_code error;
    const auto native_published_directory = detail::storage_path(lease.published_directory);
    if (std::filesystem::exists(native_published_directory, error))
        throw std::runtime_error("result has already been published: " + lease.result_id);
    Json manifest = metadata;
    if (lease.format == "table-segments" || lease.format == "array-segments")
        manifest["logical_payload_size"] = logical_payload_size;
    if (lease.format == "arrow-ipc-file") {
        manifest["batch_row_counts"] = std::move(batch_row_counts);
        manifest["row_batch_directory_version"] = 1;
        if (publish_navigation_index)
            manifest["navigation_index"] = {{"version", 1},
                                             {"entry_count", navigation_index.at("entry_count")},
                                             {"path", "navigation-index.json"}};
    }
    manifest["result_id"] = lease.result_id;
    manifest["run_id"] = lease.run_id;
    manifest["format"] = lease.format;
    manifest["state"] = "published";
    manifest["payload"] = lease.published_payload.lexically_relative(root_).generic_string();
    manifest["payload_size"] = payload_size;
    manifest["payload_digest"] = payload_digest_value;
    manifest["digest_algorithm"] = "fnv1a64";
    if (!manifest.contains("kind")) manifest["kind"] = "binary";
    if (!manifest.contains("media_type")) manifest["media_type"] = "application/octet-stream";
    if (!manifest.contains("schema")) manifest["schema"] = Json::object();
    if (!manifest.contains("metadata")) manifest["metadata"] = Json::object();
    manifest["cacheable"] = metadata.value("cacheable", false);
    if (!manifest.contains("computation_key")) manifest["computation_key"] = nullptr;
    if (!manifest.contains("provenance")) manifest["provenance"] = Json::object();
    {
    timing::Scope commit_timing("store_commit");
    if (publish_navigation_index)
        write_json_file(detail::storage_path(lease.staging_directory / "navigation-index.json"),
                        navigation_index_payload);
    // Prepare the complete publication unit while it is still private. A
    // process crash must never expose a promoted payload directory without its
    // manifest; the directory rename is the single visibility boundary.
    write_json_file(detail::storage_path(lease.staging_directory / "manifest.json"), manifest);
    std::filesystem::rename(detail::storage_path(lease.staging_directory), native_published_directory, error);
    if (error) throw std::runtime_error("cannot publish result payload: " + error.message());
    // Remove only this completed lease's empty staging directories. A global
    // cleanup walks all published results and is reserved for lifecycle cleanup.
    std::filesystem::remove(detail::storage_path(lease.staging_directory.parent_path()), error);
    error.clear();
    std::filesystem::remove(detail::storage_path(lease.staging_directory.parent_path().parent_path()), error);
    }
    return manifest;
}

void ResultStore::abort(const ResultLease &lease) const {
    std::lock_guard<std::mutex> lock(lifecycle_mutex_);
    if (lease.writer) lease.writer->close();
    std::error_code error;
    // A staging result has a fixed, shallow layout (payload plus optional
    // manifest).  Do not use recursive remove_all here: on Windows a failed
    // output can leave a leased handle or a transient filesystem entry and
    // remove_all may spend an unbounded time walking the directory.  Cleanup
    // the known files explicitly and fail fast if an unexpected entry remains.
    for (const auto &path : {detail::storage_path(lease.staging_payload),
                             detail::storage_path(lease.staging_directory / "navigation-index.json"),
                             detail::storage_path(lease.staging_directory / "manifest.json")}) {
        error.clear();
        static_cast<void>(std::filesystem::remove(path, error));
        if (error)
            throw std::runtime_error("cannot remove aborted result staging payload: " + error.message());
    }
    error.clear();
    static_cast<void>(std::filesystem::remove(detail::storage_path(lease.staging_directory), error));
    if (error)
        throw std::runtime_error("cannot remove aborted result staging directory: " + error.message());
    cleanup_empty_runs();
}

}  // namespace streamfind::service
