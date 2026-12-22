#include "streamfind/sdk/catalogue_builder.hpp"

#include <fstream>
#include <functional>



#include <algorithm>
#include <cctype>
#include <map>
#include <nlohmann/json.hpp>
#include <set>
#include <regex>
#include <sstream>
#include <stdexcept>
#include <string_view>
#include <unordered_map>

#include <duckdb.h>

namespace streamfind::sdk::detail {

using Json = nlohmann::json;
using Values = std::vector<std::string>;
using Graph = std::map<std::string, std::map<std::string, Values>>;

constexpr std::string_view sf = "https://streamfind.dev/vocabulary#";
constexpr std::string_view sfcore = "https://streamfind.dev/catalogue/core#";
constexpr std::string_view skos = "http://www.w3.org/2004/02/skos/core#";
constexpr std::string_view rdf_type = "http://www.w3.org/1999/02/22-rdf-syntax-ns#type";

std::string unquote(std::string value) {
    if (value.size() >= 2 && value.front() == '"') {
        std::size_t end = 0;
        bool escaped = false;
        for (std::size_t index = 1; index < value.size(); ++index) {
            if (value[index] == '"' && !escaped) end = index;
            escaped = value[index] == '\\' && !escaped;
            if (value[index] != '\\') escaped = false;
        }
        if (end == 0) return value;
        value = value.substr(1, end - 1);
        std::string out;
        for (std::size_t i = 0; i < value.size(); ++i) {
            if (value[i] == '\\' && i + 1 < value.size()) {
                const char next = value[++i];
                out += next == 'n' ? '\n' : next == 'r' ? '\r' : next == 't' ? '\t' : next;
            } else out += value[i];
        }
        return out;
    }
    return value;
}

std::string expand(std::string_view token, const std::map<std::string, std::string> &prefixes) {
    if (token == "a") return std::string(rdf_type);
    if (token.size() >= 2 && token.front() == '<' && token.back() == '>')
        return std::string(token.substr(1, token.size() - 2));
    const auto split = token.find(':');
    if (split != std::string_view::npos) {
        const auto it = prefixes.find(std::string(token.substr(0, split)));
        if (it != prefixes.end()) return it->second + std::string(token.substr(split + 1));
    }
    return std::string(token);
}

std::vector<std::string> tokens(std::string_view statement) {
    std::vector<std::string> result;
    for (std::size_t i = 0; i < statement.size();) {
        while (i < statement.size() && std::isspace(static_cast<unsigned char>(statement[i]))) ++i;
        if (i == statement.size()) break;
        const char c = statement[i];
        if (c == ';' || c == ',') { result.emplace_back(1, c); ++i; continue; }
        if (c == '(') {
            std::size_t start = i++, depth = 1;
            while (i < statement.size() && depth) { if (statement[i] == '(') ++depth; if (statement[i] == ')') --depth; ++i; }
            result.emplace_back(statement.substr(start, i - start)); continue;
        }
        if (c == '<') {
            const auto end = statement.find('>', i);
            if (end == std::string_view::npos) { ++i; continue; }
            result.emplace_back(statement.substr(i, end - i + 1)); i = end + 1; continue;
        }
        if (c == '"') {
            std::size_t start = i++; bool escaped = false;
            while (i < statement.size()) { if (!escaped && statement[i] == '"') { ++i; break; } escaped = !escaped && statement[i] == '\\'; if (statement[i] != '\\') escaped = false; ++i; }
            while (i < statement.size() && (statement[i] == '@' || std::isalnum(static_cast<unsigned char>(statement[i])) || statement[i] == '-' || statement[i] == ':')) ++i;
            result.emplace_back(statement.substr(start, i - start)); continue;
        }
        const auto start = i++;
        while (i < statement.size() && !std::isspace(static_cast<unsigned char>(statement[i])) && statement[i] != ';' && statement[i] != ',') ++i;
        result.emplace_back(statement.substr(start, i - start));
    }
    return result;
}

Graph parse(const SemanticResourceSet &resources) {
    Graph graph; std::map<std::string, std::string> prefixes;
    prefixes["sf"] = std::string(sf); prefixes["skos"] = std::string(skos);
    const auto parse_file = [&](const std::filesystem::path &path) {
        std::ifstream input(path); if (!input) throw std::runtime_error("cannot read semantic file: " + path.string());
        std::string source((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
        constexpr std::size_t max_source_bytes = 8U * 1024U * 1024U;
        constexpr std::size_t max_statement_bytes = 1U * 1024U * 1024U;
        if (source.size() > max_source_bytes) throw std::runtime_error("semantic file exceeds parser input limit: " + path.string());
        std::string statement;
        bool quoted = false, escaped = false, angle = false, comment = false;
        std::function<void(const std::string &)> parse_statement;
        parse_statement = [&](const std::string &raw) {
            const auto begin = raw.find_first_not_of(" \t\r\n");
            if (begin == std::string::npos) return;
            auto value = raw.substr(begin);
            for (;;) {
                if (value.find("sf:conditional_read") == std::string::npos) break;
                const auto open = value.find('[');
                if (open == std::string::npos) break;
                const auto close = value.find(']', open + 1);
                if (close == std::string::npos) throw std::runtime_error("unterminated semantic blank node: " + path.string());
                static std::size_t blank_counter = 0;
                const auto blank = "_:blank_" + std::to_string(++blank_counter);
                parse_statement(blank + " " + value.substr(open + 1, close - open - 1) + " .");
                value.replace(open, close - open + 1, blank);
            }
            auto words = tokens(value);
            if (words.size() >= 3 && words[0] == "@prefix") {
                prefixes[words[1].substr(0, words[1].size() - 1)] = expand(words[2], prefixes); return;
            }
            if (words.size() < 3) return;
            const auto subject = expand(words[0], prefixes); std::string predicate;
            for (std::size_t i = 1; i < words.size();) {
                if (words[i] == ";") { ++i; continue; }
                predicate = expand(words[i++], prefixes); if (i == words.size()) break;
                while (i < words.size() && words[i] != ";") {
                    if (words[i] != ",") {
                        if (graph.size() >= 100000U && !graph.contains(subject)) throw std::runtime_error("semantic graph exceeds subject limit: " + path.string());
                        if (graph[subject][predicate].size() >= 100000U) throw std::runtime_error("semantic predicate exceeds value limit: " + path.string());
                        if (words[i].size() >= 2 && words[i].front() == '(' && words[i].back() == ')') {
                            const auto members = tokens(std::string_view(words[i]).substr(1, words[i].size() - 2));
                            for (const auto &member : members) graph[subject][predicate].push_back(expand(member, prefixes));
                        } else graph[subject][predicate].push_back(expand(words[i], prefixes));
                    }
                    ++i;
                }
            }
        };
        for (std::size_t index = 0; index < source.size(); ++index) {
            const char c = source[index];
            if (comment) { if (c == '\n') comment = false; continue; }
            if (!quoted && !angle && c == '#') { comment = true; continue; }
            statement += c;
            if (statement.size() > max_statement_bytes) throw std::runtime_error("semantic statement exceeds parser limit: " + path.string());
            if (c == '"' && !angle && !escaped) quoted = !quoted;
            if (c == '<' && !quoted) angle = true;
            if (c == '>' && !quoted) angle = false;
            escaped = c == '\\' && !escaped;
            if (c != '\\') escaped = false;
            const bool decimal_point = c == '.' && index > 0 && index + 1 < source.size() &&
                                       std::isdigit(static_cast<unsigned char>(source[index - 1])) &&
                                       std::isdigit(static_cast<unsigned char>(source[index + 1]));
            if (c == '.' && !quoted && !angle && !decimal_point) {
                statement.pop_back(); parse_statement(statement); statement.clear();
            }
        }
        parse_statement(statement);
    };
    for (const auto &path : semantic_files(resources.core_directory)) {
        if (path.filename() == "shapes.ttl") continue;
        parse_file(path);
    }
    for (const auto &directory : resources.plugin_directories)
        for (const auto &path : semantic_files(directory)) parse_file(path);
    return graph;
}

std::string value(const Graph &graph, const std::string &subject, const std::string &predicate) {
    const auto s = graph.find(subject); if (s == graph.end()) return {};
    const auto p = s->second.find(predicate); if (p == s->second.end() || p->second.empty()) return {};
    return unquote(p->second.front());
}

std::vector<std::string> values(const Graph &graph, const std::string &subject, const std::string &predicate) {
    std::vector<std::string> result; const auto s = graph.find(subject); if (s == graph.end()) return result;
    const auto p = s->second.find(predicate); if (p == s->second.end()) return result;
    for (const auto &item : p->second) result.push_back(unquote(item)); return result;
}
std::string value(const Graph &graph, const std::string &subject, const std::string &predicate);
std::vector<std::string> rdf_list(const Graph &graph, const std::string &head) {
    std::vector<std::string> result; std::string node = head; std::set<std::string> seen;
    while (!node.empty() && node != "http://www.w3.org/1999/02/22-rdf-syntax-ns#nil" && seen.insert(node).second) {
        const auto first = value(graph, node, "http://www.w3.org/1999/02/22-rdf-syntax-ns#first"); if (first.empty()) break; result.push_back(first);
        node = value(graph, node, "http://www.w3.org/1999/02/22-rdf-syntax-ns#rest");
    }
    return result;
}

bool boolean(const Graph &graph, const std::string &subject, const std::string &predicate, bool fallback = false) {
    const auto item = value(graph, subject, predicate); return item.empty() ? fallback : item == "true";
}

std::string local(std::string value) { const auto hash = value.rfind('#'); return hash == std::string::npos ? value : value.substr(hash + 1); }
std::string json_text(const Json &value) { return value.dump(); }
std::string sql_quote(const std::string &value) { std::string out = "'"; for (char c : value) { if (c == '\'') out += "''"; else out += c; } return out + "'"; }
bool has_type(const Graph &graph, const std::string &resource, std::string_view type) {
    const auto expected = std::string(sf) + std::string(type);
    const auto declared = values(graph, resource, std::string(rdf_type));
    return std::find(declared.begin(), declared.end(), expected) != declared.end();
}

bool is_subclass_of(const Graph &graph, const std::string &resource, const std::string &base) {
    std::set<std::string> visited;
    std::vector<std::string> pending{resource};
    while (!pending.empty()) {
        const auto current = pending.back();
        pending.pop_back();
        if (current == base) return true;
        if (!visited.insert(current).second) continue;
        for (const auto &parent : values(graph, current, "http://www.w3.org/2000/01/rdf-schema#subClassOf"))
            pending.push_back(parent);
    }
    return false;
}

std::string operation_class(const Graph &graph, const std::string &resource) {
    const auto base = std::string(sf) + "operation";
    for (const auto &type : values(graph, resource, std::string(rdf_type)))
        if (type != base && is_subclass_of(graph, type, base)) return type;
    return has_type(graph, resource, "operation") ? base : std::string{};
}

std::string operation_role(const Graph &graph, const std::string &type) {
    for (const auto *role : {"input", "output", "variable", "control", "conversion", "validation"})
        if (is_subclass_of(graph, type, std::string(sf) + role)) return role;
    return "operation";
}
std::string value_type(const Graph &graph, const std::string &resource) {
    static const std::map<std::string, std::string> wire_types{
        {"string", "string"}, {"integer", "integer"}, {"real", "real"},
        {"boolean", "boolean"}, {"array", "array"}, {"json", "json"},
        {"value", "json"},
        {"timestamp", "timestamp"}, {"path", "path"}, {"binary", "binary"},
          {"table", "table"}, {"database_table", "database_table"},
          {"execution", "execution"}};
    auto declared = value(graph, resource, std::string(sf) + "type");
    if (declared.empty() && resource.starts_with(sf))
        declared = resource;
    if (!declared.empty()) {
        const auto found = wire_types.find(local(declared));
        if (found != wire_types.end()) return found->second;
    }
    return {};
}

std::string resource_name(const std::string &resource) {
    auto name = local(resource); if (name.ends_with("parameter")) name.resize(name.size() - 9); return name;
}
std::string wire_name(std::string name) {
    std::string result; for (char c : name) { if (std::isupper(static_cast<unsigned char>(c)) && !result.empty()) result += '_'; result += static_cast<char>(std::tolower(static_cast<unsigned char>(c))); } return result;
}
std::string local(std::string value);
Json literal_json(const std::string &raw) {
    const auto datatype_marker = raw.find("^^"); const auto lexical = unquote(raw);
    if (datatype_marker != std::string::npos) {
        const auto datatype = local(raw.substr(datatype_marker + 2));
        try { if (datatype == "integer" || datatype == "int") return std::stoll(lexical); if (datatype == "real" || datatype == "double" || datatype == "decimal") return std::stod(lexical); if (datatype == "boolean") return lexical == "true"; } catch (...) { return lexical; }
    }
    try { return Json::parse(lexical); } catch (...) { return lexical; }
}
Json extension_values(const Graph &graph, const std::string &resource, const std::string &predicate);
Json extensions(const Graph &graph, const std::string &resource);
Json result_schema(const Graph &graph, const std::string &resource);
void apply_constraints(Json &schema, const std::string &constraint,
                       const std::string &declared_type) {
    if (constraint.empty()) return;
    if (constraint.front() == '{') {
        schema.update(literal_json(constraint));
        return;
    }
    if (declared_type == "boolean" &&
        (constraint == "true" || constraint == "false")) {
        schema["const"] = constraint == "true";
        return;
    }
    static const std::regex minimum_pattern(R"((?:integer\s*>=\s*|minimum\s*:\s*)(-?\d+))");
    static const std::regex maximum_pattern(R"((?:integer\s*<=\s*|<=\s*)(-?\d+))");
    std::smatch match;
    bool numeric_constraint = false;
    if (std::regex_search(constraint, match, minimum_pattern)) {
        schema["minimum"] = std::stoll(match[1].str());
        numeric_constraint = true;
    }
    if (std::regex_search(constraint, match, maximum_pattern)) {
        schema["maximum"] = std::stoll(match[1].str());
        numeric_constraint = true;
    }
    if (numeric_constraint) return;
    if (constraint.find('|') != std::string::npos) {
        schema["enum"] = Json::array();
        std::stringstream stream(constraint);
        std::string item;
        while (std::getline(stream, item, '|')) schema["enum"].push_back(item);
        return;
    }
    schema["x-streamfind-constraints"] = constraint;
}

Json parameter_schema(const Graph &graph, const std::string &resource) {
    Json result = {{"type", value_type(graph, resource)}};
    const auto declared_type = local(value(graph, resource, std::string(sf) + "type"));
    if (declared_type == "value" ||
        boolean(graph, resource, std::string(sf) + "allow_any_json_value"))
        result["x-streamfind-json-value"] = true;
    const auto definition = value(graph, resource, std::string(skos) + "definition"); if (!definition.empty()) result["description"] = definition;
    const auto label = value(graph, resource, std::string(skos) + "prefLabel"); if (!label.empty()) result["title"] = label;
    const auto units = value(graph, resource, std::string(sf) + "units"); if (!units.empty()) result["x-streamfind-units"] = units;
    const auto nullable = value(graph, resource, std::string(sf) + "nullable"); if (!nullable.empty()) result["x-streamfind-nullable"] = nullable == "true";
    const auto constant = value(graph, resource, std::string(sf) + "const");
    if (!constant.empty()) result["const"] = literal_json(constant);
    const auto resource_extensions = extensions(graph, resource); if (!resource_extensions.empty()) result["extensions"] = resource_extensions;
    const auto path_kind = value(graph, resource, std::string(sf) + "path_kind"); if (!path_kind.empty()) result["path_kind"] = path_kind;
    const auto directory_extensions = extension_values(graph, resource, std::string(sf) + "directory_extensions"); if (!directory_extensions.empty()) result["directory_extensions"] = directory_extensions;
    apply_constraints(result, value(graph, resource, std::string(sf) + "constraints"),
                      result.value("type", std::string{}));
    const auto example = value(graph, resource, std::string(sf) + "example"); if (!example.empty()) result["examples"] = Json::array({literal_json(example)});
    const auto item = value(graph, resource, std::string(sf) + "items"); if (!item.empty()) result["items"] = parameter_schema(graph, item);
    const auto data_contract = value(graph, resource, std::string(sf) + "data_contract");
    if (!data_contract.empty()) {
        result["x-streamfind-semantic-contract"] = local(data_contract);
        const auto contract_schema = result_schema(graph, data_contract);
        if (contract_schema.contains("properties")) result["properties"] = contract_schema["properties"];
        if (contract_schema.contains("x-streamfind-property-order"))
            result["x-streamfind-property-order"] = contract_schema["x-streamfind-property-order"];
        if (contract_schema.contains("required")) result["required"] = contract_schema["required"];
        result["additionalProperties"] = false;
    }
    Json properties = Json::object(); Json required = Json::array(); Json property_order = Json::array();
    for (const auto &property : values(graph, resource, std::string(sf) + "has_property")) {
        const auto name = value(graph, property, std::string(sf) + "property_name").empty() ? value(graph, property, std::string(sf) + "column_name") : value(graph, property, std::string(sf) + "property_name");
        const auto key = name.empty() ? wire_name(local(property)) : name; properties[key] = parameter_schema(graph, property); property_order.push_back(key);
        if (boolean(graph, property, std::string(sf) + "required")) required.push_back(key);
    }
    if (!properties.empty()) { result["properties"] = properties; result["x-streamfind-property-order"] = property_order; if (!required.empty()) result["required"] = required; result["additionalProperties"] = false; }
    return result;
}
Json extension_values(const Graph &graph, const std::string &resource, const std::string &predicate) {
    Json result = Json::array();
    const auto declared = value(graph, resource, predicate);
    std::stringstream stream(declared); std::string extension;
    while (std::getline(stream, extension, ',')) {
        const auto first = extension.find_first_not_of(" \t");
        const auto last = extension.find_last_not_of(" \t");
        if (first != std::string::npos) result.push_back(extension.substr(first, last - first + 1));
    }
    return result;
}
Json extensions(const Graph &graph, const std::string &resource) {
    return extension_values(graph, resource, std::string(sf) + "extensions");
}
Json mcp_schema(Json schema_value) {
    if (schema_value.value("type", "") == "real") schema_value["type"] = "number";
    if (schema_value.value("type", "") == "path") schema_value["type"] = "string";
    if (schema_value.value("type", "") == "json" &&
        schema_value.value("x-streamfind-json-value", false)) {
        schema_value.erase("type");
        schema_value.erase("x-streamfind-json-value");
    } else if (schema_value.value("type", "") == "json") {
        schema_value["type"] = "object";
    }
    if (schema_value.value("type", "") == "table") {
        schema_value["type"] = "object";
        if (schema_value.contains("properties") && schema_value["properties"].is_object()) {
            Json row = {{"type", "object"}, {"properties", Json::object()}, {"additionalProperties", false}};
            for (const auto &[name, property] : schema_value["properties"].items()) {
                if (property.is_object() && property.value("type", "") == "array" && property.contains("items"))
                    row["properties"][name] = property["items"];
                else
                    row["properties"][name] = property;
            }
            schema_value = {{"oneOf", Json::array({schema_value, Json{{"type", "array"}, {"items", row}}})}};
        }
    }
    if (schema_value.contains("items")) schema_value["items"] = mcp_schema(schema_value["items"]);
    if (schema_value.contains("properties")) for (auto &[name, item] : schema_value["properties"].items()) item = mcp_schema(item);
    if (schema_value.contains("oneOf")) for (auto &alternative : schema_value["oneOf"]) alternative = mcp_schema(alternative);
    return schema_value;
}
Json column_schema(const Graph &graph, const std::string &resource) {
    Json result = {{"type", value_type(graph, resource)}};
    const auto asset_id = value(graph, resource, std::string(sf) + "asset_id");
    if (!asset_id.empty()) result["x-streamfind-asset-id"] = asset_id;
    const auto label = value(graph, resource, std::string(skos) + "prefLabel");
    const auto definition = value(graph, resource, std::string(skos) + "definition");
    const auto storage_type = value(graph, resource, std::string(sf) + "storage_type");
    if (!label.empty()) result["title"] = label;
    if (!definition.empty()) result["description"] = definition;
    if (!storage_type.empty()) result["duckdb_type"] = storage_type;
    const auto required = value(graph, resource, std::string(sf) + "required");
    if (!required.empty()) result["x-streamfind-required"] = required == "true";
    const auto nullable = value(graph, resource, std::string(sf) + "nullable");
    if (!nullable.empty()) result["x-streamfind-nullable"] = nullable == "true";
    const auto item = value(graph, resource, std::string(sf) + "items"); if (!item.empty()) result["items"] = column_schema(graph, item);
    Json properties = Json::object(); for (const auto &property : values(graph, resource, std::string(sf) + "has_property")) {
        const auto name = value(graph, property, std::string(sf) + "property_name").empty() ? value(graph, property, std::string(sf) + "column_name") : value(graph, property, std::string(sf) + "property_name");
        if (!name.empty()) properties[name] = column_schema(graph, property);
    }
    if (!properties.empty()) result["properties"] = properties;
    apply_constraints(result, value(graph, resource, std::string(sf) + "constraints"),
                      result.value("type", std::string{}));
    return result;
}
Json result_schema(const Graph &graph, const std::string &resource) {
    if (resource.empty()) return {{"type", "object"}};
    const auto declared_type = value_type(graph, resource);
    Json result = {{"type", declared_type}};
    const auto semantic_type = local(value(graph, resource, std::string(sf) + "type"));
    if (semantic_type == "value" ||
        boolean(graph, resource, std::string(sf) + "allow_structured_value"))
        result["x-streamfind-json-value"] = true;
    if (boolean(graph, resource, std::string(sf) + "accept_scalar_conversion"))
        result["x-streamfind-accept-scalar-conversion"] = true;
    const auto nullable = value(graph, resource, std::string(sf) + "nullable");
    if (!nullable.empty()) result["x-streamfind-nullable"] = nullable == "true";
    const auto allow_structured = value(graph, resource, std::string(sf) + "allow_structured_value");
    if (!allow_structured.empty()) result["x-streamfind-allow-structured-value"] = allow_structured == "true";
    const auto allow_any_array = value(graph, resource, std::string(sf) + "allow_any_array");
    if (!allow_any_array.empty()) result["x-streamfind-allow-any-array"] = allow_any_array == "true";
    const auto asset_id = value(graph, resource, std::string(sf) + "asset_id");
    if (!asset_id.empty()) result["x-streamfind-asset-id"] = asset_id;
    if (declared_type == "table") {
        Json navigation_columns = Json::array();
        for (const auto &column : values(graph, resource, std::string(sf) + "navigation_column")) {
            const auto name = value(graph, column, std::string(sf) + "column_name").empty()
                ? value(graph, column, std::string(sf) + "property_name")
                : value(graph, column, std::string(sf) + "column_name");
            if (!name.empty()) navigation_columns.push_back(name);
        }
        if (!navigation_columns.empty()) result["navigation_columns"] = std::move(navigation_columns);
    }
    const auto label = value(graph, resource, std::string(skos) + "prefLabel"); if (!label.empty()) result["title"] = label;
    const auto definition = value(graph, resource, std::string(skos) + "definition"); if (!definition.empty()) result["description"] = definition;
    const auto item = value(graph, resource, std::string(sf) + "items"); if (!item.empty()) result["items"] = result_schema(graph, item);
    if (declared_type == "array") {
        const auto element_nullable = value(graph, item, std::string(sf) + "nullable");
        if (!element_nullable.empty()) result["x-streamfind-element-nullable"] = element_nullable == "true";
        const auto layout = value(graph, resource, std::string(sf) + "array_layout");
        if (!layout.empty()) result["x-streamfind-array-layout"] = layout;
    }
    Json axes = Json::array();
    for (const auto &axis : values(graph, resource, std::string(sf) + "has_axis")) {
        const auto id = value(graph, axis, std::string(sf) + "axis_id");
        const auto kind = value(graph, axis, std::string(sf) + "axis_kind");
        if (!id.empty() && !kind.empty()) {
            Json descriptor = {{"id", id}, {"kind", kind}};
            const auto axis_label = value(graph, axis, std::string(skos) + "prefLabel");
            const auto axis_description = value(graph, axis, std::string(skos) + "definition");
            if (!axis_label.empty()) descriptor["title"] = axis_label;
            if (!axis_description.empty()) descriptor["description"] = axis_description;
            axes.push_back(std::move(descriptor));
        }
    }
    if (!axes.empty()) result["x-streamfind-axes"] = std::move(axes);
    Json properties = Json::object();
    if (value(graph, resource, std::string(sf) + "dynamic_schema") == "true") {
        result["x-streamfind-dynamic-schema"] = true;
        return result;
    }
    auto property_resources = values(graph, resource, std::string(sf) + "has_property");
    const auto columns = values(graph, resource, std::string(sf) + "has_column");
    property_resources.insert(property_resources.end(), columns.begin(), columns.end());
    Json property_order = Json::array();
    for (const auto &property : property_resources) {
        const auto name = value(graph, property, std::string(sf) + "property_name").empty() ? value(graph, property, std::string(sf) + "column_name") : value(graph, property, std::string(sf) + "property_name");
        if (!name.empty()) {
            properties[name] = declared_type == "table" ? Json{{"type", "array"}, {"items", column_schema(graph, property)}} : column_schema(graph, property);
            property_order.push_back(name);
        }
    }
    if (!properties.empty()) {
        result["properties"] = properties;
        result["x-streamfind-property-order"] = std::move(property_order);
    }
    return result;
}
std::string module_id(const Graph &graph, const std::string &resource, const std::string &, const std::string &plugin, const std::string &) {
    const auto declared = value(graph, resource, std::string(sf) + "from_module");
    if (!declared.empty()) {
        const auto name = local(declared);
        return plugin + "." + name;
    }
    return plugin + ".base";
}

std::string table_contract_name(const std::string &plugin, const std::string &resource_name) {
    const auto to_snake = [](const std::string &text) {
        std::string output;
        for (std::size_t index = 0; index < text.size(); ++index) {
            const auto character = static_cast<unsigned char>(text[index]);
            if (std::isupper(character) && index > 0 &&
                (std::islower(static_cast<unsigned char>(text[index - 1])) ||
                 std::isdigit(static_cast<unsigned char>(text[index - 1]))))
                output.push_back('_');
            output.push_back(static_cast<char>(std::toupper(character)));
        }
        return output;
    };
    auto suffix = to_snake(resource_name);
    constexpr std::string_view table_suffix = "_TABLE";
    if (suffix.ends_with(table_suffix)) suffix.resize(suffix.size() - table_suffix.size());
    return to_snake(plugin) + "_" + suffix;
}

Json project(const Graph &graph, const std::string &plugin, const std::string &ontology_namespace) {
    Json output = {{"version", 3}, {"entries", Json::array()}, {"tables", Json::array()},
                   {"project_database_tables", Json::array()}, {"ontology_terms", Json::array()}};
    // Keep the declared vocabulary available even for terms not used by an operation.
    for (const auto &[subject, predicates] : graph) {
        const bool core = plugin == "core" || plugin.empty();
        const bool owned = core ? (subject.starts_with(sf) || subject.starts_with(sfcore))
                                : false;
        const bool plugin_owned = !ontology_namespace.empty() && subject.starts_with(ontology_namespace);
        const std::string plugin_prefix = "https://streamfind.dev/catalogue/plugins/";
        const bool aggregate_owned = plugin.empty() && subject.starts_with(plugin_prefix);
        if ((!owned && !plugin_owned && !aggregate_owned) || value(graph, subject, std::string(skos) + "prefLabel").empty()) continue;
        const auto types = values(graph, subject, std::string(rdf_type));
        const auto parents = values(graph, subject, "http://www.w3.org/2000/01/rdf-schema#subClassOf");
        const bool is_class = std::find(types.begin(), types.end(), "http://www.w3.org/2000/01/rdf-schema#Class") != types.end();
        const bool is_property = std::find(types.begin(), types.end(), "http://www.w3.org/1999/02/22-rdf-syntax-ns#Property") != types.end();
        const auto has = [&](const char *name) { return has_type(graph, subject, name); };
        const std::string kind = is_class ? "class" : is_property ? "property" :
            has("parameter") ? "parameter" : has("result") ? "result" :
            has("column") || has("field") ? "field" : "";
        if (kind.empty()) continue;
        const auto owner = aggregate_owned ? subject.substr(plugin_prefix.size(), subject.find('#') - plugin_prefix.size()) :
                           (owned ? "core" : plugin);
        Json term = {{"resource_id", subject}, {"plugin", owner}, {"asset_id", value(graph, subject, std::string(sf) + "asset_id")},
                     {"kind", kind}, {"label", value(graph, subject, std::string(skos) + "prefLabel")},
                     {"definition", value(graph, subject, std::string(skos) + "definition")},
                     {"types", types}, {"parents", parents},
                     {"domains", values(graph, subject, "http://www.w3.org/2000/01/rdf-schema#domain")},
                     {"ranges", values(graph, subject, "http://www.w3.org/2000/01/rdf-schema#range")}};
        if (kind == "parameter") term["schema"] = parameter_schema(graph, subject);
        if (kind == "result") term["schema"] = result_schema(graph, subject);
        if (kind == "field") term["schema"] = column_schema(graph, subject);
        output["ontology_terms"].push_back(std::move(term));
    }
    for (const auto &[subject, predicates] : graph) {
        const auto operation_type = operation_class(graph, subject);
        const bool is_operation = !operation_type.empty();
        const bool is_command = has_type(graph, subject, "api_command");
        const bool is_method = has_type(graph, subject, "method");
        if (!is_operation && !is_command && !is_method) continue;
        const auto operation = is_operation ? value(graph, subject, std::string(sf) + "operation_id") : std::string{};
        const auto command = is_command ? value(graph, subject, std::string(sf) + "command_id") : std::string{};
        const auto method = is_method ? value(graph, subject, std::string(sf) + "method_id") : std::string{};
        const auto canonical = method.empty() ? (command.empty() ? operation : command) : method;
        const auto kind = is_method ? "method" : (is_command ? "command" : "operation");
        const auto plugin_resource = value(graph, subject, std::string(sf) + "from_plugin");
        const auto resource_plugin = local(plugin_resource);
        if (!plugin.empty() && resource_plugin != plugin) continue;
        const auto effective_plugin = resource_plugin.empty() ? "core" : resource_plugin;
        const auto module_resource = value(graph, subject, std::string(sf) + "from_module");
        const auto invocation_model = value(graph, subject, std::string(sf) + "invocation_model");
        const bool workflow_construct = invocation_model == "workflow_construct";
        const bool workflow_boundary = invocation_model == "workflow_boundary";
        Json entry = {{"kind", kind}, {"canonical_id", canonical},
                      {"asset_id", value(graph, subject, std::string(sf) + "asset_id")}, {"plugin", effective_plugin},
                      {"module_id", module_id(graph, subject, kind, effective_plugin, canonical)},
                      {"plugin_label", value(graph, plugin_resource, std::string(skos) + "prefLabel")},
                      {"module_label", value(graph, module_resource, std::string(skos) + "prefLabel")},
                      {"plugin_short_label", value(graph, plugin_resource, std::string(skos) + "altLabel")},
                      {"module_short_label", value(graph, module_resource, std::string(skos) + "altLabel")},
                      {"label", value(graph, subject, std::string(skos) + "prefLabel")},
                      {"definition", value(graph, subject, std::string(skos) + "definition")},
                      {"executable", !workflow_construct && !workflow_boundary},
                      {"exposed", boolean(graph, subject, std::string(sf) + "exposed", true)}};
        const auto category = value(graph, subject, std::string(sf) + "category");
        const auto guidance = value(graph, subject, std::string(sf) + "guidance");
        Json next = Json::array(); for (const auto &item : values(graph, subject, std::string(sf) + "next_operation")) next.push_back(value(graph, item, std::string(sf) + "asset_id").empty() ? item : value(graph, item, std::string(sf) + "asset_id"));
        entry["interface"] = {{"category", category}, {"guidance", guidance}, {"next_operations", next}};
        if (!invocation_model.empty()) entry["interface"]["invocation_model"] = invocation_model;
        const auto cli_syntax = value(graph, subject, std::string(sf) + "cli_syntax");
        if (!cli_syntax.empty()) entry["interface"]["cli_syntax"] = cli_syntax;
        entry["interface_guidance"] = value(graph, plugin_resource, std::string(sf) + "guidance");
        Json parameters = Json::array(); for (const auto &parameter : values(graph, subject, std::string(sf) + "has_parameter")) { const auto parameter_extensions = extensions(graph, parameter); const auto directory_extensions = extension_values(graph, parameter, std::string(sf) + "directory_extensions"); const auto declared_name = value(graph, parameter, std::string(sf) + "parameter_name"); Json item = {{"asset_id", value(graph, parameter, std::string(sf) + "asset_id")}, {"name", declared_name.empty() ? wire_name(resource_name(parameter)) : declared_name}, {"label", value(graph, parameter, std::string(skos) + "prefLabel")}, {"type", value_type(graph, parameter)}, {"required", boolean(graph, parameter, std::string(sf) + "required")}, {"constraints", Json::object()}, {"items", nullptr}, {"extensions", parameter_extensions}, {"schema", parameter_schema(graph, parameter)}, {"example", nullptr}, {"description", value(graph, parameter, std::string(skos) + "definition")}, {"default", nullptr}}; const auto declared_default = value(graph, parameter, std::string(sf) + "default"); if (!declared_default.empty()) { item["default"] = literal_json(declared_default); item["schema"]["default"] = literal_json(declared_default); } const auto path_kind = value(graph, parameter, std::string(sf) + "path_kind"); if (!path_kind.empty()) item["path_kind"] = path_kind; if (!parameter_extensions.empty()) item["schema"]["x-streamfind-file-extensions"] = parameter_extensions; if (!path_kind.empty()) item["schema"]["x-streamfind-path-kind"] = path_kind; if (!directory_extensions.empty()) item["directory_extensions"] = directory_extensions; const auto constraint = value(graph, parameter, std::string(sf) + "constraints"); if (!constraint.empty()) item["constraints"] = constraint; const auto item_ref = value(graph, parameter, std::string(sf) + "items"); if (!item_ref.empty()) item["items"] = resource_name(item_ref); const auto example = value(graph, parameter, std::string(sf) + "example"); if (!example.empty()) item["example"] = literal_json(example); parameters.push_back(item); }
        const auto parameter_resources = values(graph, subject, std::string(sf) + "has_parameter");
        for (std::size_t index = 0; index < parameter_resources.size(); ++index) {
            const auto &resource = parameter_resources[index];
            const auto context_kind = value(graph, resource, std::string(sf) + "output_context_kind");
            const auto context_port = value(graph, resource, std::string(sf) + "output_context_port");
            if (!context_kind.empty()) parameters[index]["output_context_kind"] = context_kind;
            if (!context_port.empty()) parameters[index]["output_context_port"] = context_port;
        }
        entry["parameters"] = parameters;
        Json input = {{"type", "object"}, {"title", entry["label"]},
                      {"description", entry["definition"]},
                      {"properties", Json::object()}, {"required", Json::array()}};
        for (const auto &parameter : parameters) {
            const auto name = parameter.at("name").get<std::string>();
            input["properties"][name] = mcp_schema(parameter.at("schema"));
            if (parameter.at("required")) input["required"].push_back(name);
        }
        if (kind == "command")
            entry["mcp"] = {{"name", canonical}, {"input_schema", input}};
        Json reads = Json::array();
        for (const auto &table : values(graph, subject, std::string(sf) + "reads"))
            reads.push_back(table);
        Json writes = Json::array();
        const auto write_contracts = std::string(kind) == "operation"
            ? values(graph, subject, std::string(sf) + "has_output_port")
            : values(graph, subject, std::string(sf) + "writes");
        for (const auto &table : write_contracts) {
            if (has_type(graph, table, "project_database_table"))
                writes.push_back(value(graph, table, std::string(sf) + "database_table_name"));
            else if (value_type(graph, table) == "table")
                writes.push_back(table);
        }
        if (std::string(kind) == "command") {
            entry["effects"] = {{"mutates_project", boolean(graph, subject, std::string(sf) + "mutates_project")}, {"reads", reads}, {"writes", writes}};
        } else {
            entry["effects"] = {{"reads", reads}, {"writes", writes}};
        }
        const auto result = value(graph, subject, std::string(sf) + "returns"); entry["result"] = {{"id", result}, {"asset_id", value(graph, result, std::string(sf) + "asset_id")}, {"schema", result_schema(graph, result)}};
        entry["operation_class"] = operation_type;
        if (is_operation) entry["inherit_input_context"] = boolean(graph, subject, std::string(sf) + "inherit_input_context");
        entry["operation_role"] = is_operation ? operation_role(graph, operation_type) : std::string{};
        entry["project_entry"] = boolean(graph, subject, std::string(sf) + "project_entry", false);
        entry["variable_action"] = value(graph, subject, std::string(sf) + "variable_action");
        entry["cacheable"] = boolean(graph, subject, std::string(sf) + "cacheable", true);
        entry["execution_effect"] = value(graph, subject, std::string(sf) + "execution_effect");
        if (entry["execution_effect"].get<std::string>().empty())
            entry["execution_effect"] = "unspecified";
        entry["retry_safety"] = value(graph, subject, std::string(sf) + "retry_safety");
        if (entry["retry_safety"].get<std::string>().empty())
            entry["retry_safety"] = "unspecified";
        entry["operation_version"] = value(graph, subject, std::string(sf) + "operation_version");
        if (entry["operation_version"].get<std::string>().empty()) entry["operation_version"] = "1";
        entry["input_ports"] = Json::array();
        const auto optional_input_ports = values(graph, subject, std::string(sf) + "optional_input_port");
        const auto many_input_ports = values(graph, subject, std::string(sf) + "many_input_port");
        auto input_ports = values(graph, subject, std::string(sf) + "has_input_port");
        for (const auto &port : values(graph, subject, std::string(sf) + "execution_input"))
            input_ports.push_back(port);
        for (const auto &port : optional_input_ports) {
            const auto contract = local(port);
            const auto already_present = std::any_of(input_ports.begin(), input_ports.end(), [&](const auto &candidate) { return local(candidate) == contract; });
            if (!already_present)
                input_ports.push_back(port);
        }
        for (const auto &port : many_input_ports) {
            const auto contract = local(port);
            const auto already_present = std::any_of(input_ports.begin(), input_ports.end(), [&](const auto &candidate) { return local(candidate) == contract; });
            if (!already_present)
                input_ports.push_back(port);
        }
        for (const auto &port : input_ports) {
            const auto contract = local(port);
            const bool optional = std::any_of(optional_input_ports.begin(), optional_input_ports.end(), [&](const auto &candidate) { return local(candidate) == contract; });
            const bool many = std::any_of(many_input_ports.begin(), many_input_ports.end(), [&](const auto &candidate) { return local(candidate) == contract; });
            const auto value_kind = value_type(graph, port);
            if (value_kind == "table" && !has_type(graph, port, "result"))
                throw std::runtime_error("table input port lacks a logical table contract: " + contract);
            const auto port_id = value(graph, port, std::string(sf) + "port_id");
            const auto semantic_contract = value(graph, port, std::string(sf) + "semantic_contract");
            entry["input_ports"].push_back({{"id", port_id.empty() ? contract : port_id},
                                                {"label", value(graph, port, std::string(skos) + "prefLabel")},
                                                {"asset_id", value(graph, port, std::string(sf) + "asset_id")},
                                                {"resource_id", port},
                                                {"description", value(graph, port, std::string(skos) + "definition")},
                                                {"semantic_contract", semantic_contract.empty() ? contract : semantic_contract},
                                                {"schema", result_schema(graph, port)},
                                                {"cardinality", many ? "many" : "one"},
                                                {"representations", Json::array({value_kind.empty() ? "json" : value_kind})},
                                                {"optional", optional}});
        }
        entry["output_ports"] = Json::array();
        const auto optional_output_ports = values(graph, subject, std::string(sf) + "optional_output_port");
        auto output_ports = values(graph, subject, std::string(sf) + "has_output_port");
        for (const auto &port : values(graph, subject, std::string(sf) + "execution_output"))
            output_ports.push_back(port);
        for (const auto &port : optional_output_ports) {
            const auto contract = local(port);
            const auto already_present = std::any_of(output_ports.begin(), output_ports.end(), [&](const auto &candidate) {
                return local(candidate) == contract;
            });
            if (!already_present)
                output_ports.push_back(port);
        }
        for (const auto &port : output_ports) {
            const auto contract = local(port);
            const auto value_kind = value_type(graph, port);
            const auto port_id = value(graph, port, std::string(sf) + "port_id");
            const auto semantic_contract = value(graph, port, std::string(sf) + "semantic_contract");
            if (value_kind == "table" && !has_type(graph, port, "result"))
                throw std::runtime_error("table output port lacks a logical table contract: " + contract);
            const bool optional = std::any_of(optional_output_ports.begin(), optional_output_ports.end(), [&](const auto &candidate) {
                return local(candidate) == contract;
            });
            entry["output_ports"].push_back({{"id", port_id.empty() ? contract : port_id},
                                             {"label", value(graph, port, std::string(skos) + "prefLabel")},
                                             {"asset_id", value(graph, port, std::string(sf) + "asset_id")},
                                             {"resource_id", port},
                                             {"description", value(graph, port, std::string(skos) + "definition")},
                                             {"semantic_contract", semantic_contract.empty() ? contract : semantic_contract},
                                             {"schema", result_schema(graph, port)},
                                             {"cardinality", "one"},
                                             {"representations", Json::array({value_kind.empty() ? "json" : value_kind})},
                                             {"optional", optional}});
        }
        if (kind == std::string("method")) {
            entry["single_occurrence"] = boolean(graph, subject, std::string(sf) + "single_occurrence");
            entry["conditional_reads"] = Json::array();
            for (const auto &dependency : values(graph, subject, std::string(sf) + "conditional_read")) {
                const auto table = value(graph, dependency, std::string(sf) + "dependency_table");
                const auto condition = value(graph, dependency, std::string(sf) + "when");
                const auto parameter = value(graph, condition, std::string(sf) + "parameter").empty()
                    ? resource_name(condition) : resource_name(value(graph, condition, std::string(sf) + "parameter"));
                const auto equals = value(graph, dependency, std::string(sf) + "equals");
                if (!table.empty() && !parameter.empty()) {
                    Json condition = {{"table", table}, {"parameter", wire_name(parameter)}};
                    if (!equals.empty()) condition["equals"] = equals;
                    entry["conditional_reads"].push_back(std::move(condition));
                }
            }
        }
        output["entries"].push_back(entry);
    }
    for (const auto &[subject, predicates] : graph) {
        if (!has_type(graph, subject, "result") ||
            value_type(graph, subject) != "table") continue;
        const auto plugin_resource = value(graph, subject, std::string(sf) + "from_plugin"); const auto table_plugin = plugin_resource.empty() ? "core" : local(plugin_resource);
        if (!plugin.empty() && table_plugin != plugin) continue;
        const auto contract_name = table_contract_name(table_plugin, local(subject));
        Json columns = Json::array();
        for (const auto &column : values(graph, subject, std::string(sf) + "has_column")) {
            const auto column_name = value(graph, column, std::string(sf) + "column_name").empty() ? value(graph, column, std::string(sf) + "property_name") : value(graph, column, std::string(sf) + "column_name");
            if (!column_name.empty()) {
                Json projected = {{"asset_id", value(graph, column, std::string(sf) + "asset_id")},
                                  {"name", column_name}, {"type", value_type(graph, column)},
                                  {"label", value(graph, column, std::string(skos) + "prefLabel")}};
                const auto item = value(graph, column, std::string(sf) + "items");
                if (!item.empty()) projected["items"] = column_schema(graph, item);
                const auto definition = value(graph, column, std::string(skos) + "definition");
                const auto storage_type = value(graph, column, std::string(sf) + "storage_type");
                if (!definition.empty()) projected["description"] = definition;
                if (!storage_type.empty()) projected["duckdb_type"] = storage_type;
                columns.push_back(std::move(projected));
            }
        }
        Json navigation_columns = Json::array();
        for (const auto &column : values(graph, subject, std::string(sf) + "navigation_column")) {
            const auto name = value(graph, column, std::string(sf) + "column_name").empty()
                ? value(graph, column, std::string(sf) + "property_name")
                : value(graph, column, std::string(sf) + "column_name");
            if (!name.empty()) navigation_columns.push_back(name);
        }
        output["tables"].push_back({{"resource_id", subject},
                                     {"asset_id", value(graph, subject, std::string(sf) + "asset_id")},
                                     {"label", value(graph, subject, std::string(skos) + "prefLabel")},
                                     {"description", value(graph, subject, std::string(skos) + "definition")},
                                     {"table_contract_name", contract_name}, {"plugin", table_plugin},
                                     {"module_id", module_id(graph, subject, "table", table_plugin, local(subject))},
                                     {"columns", columns}, {"navigation_columns", navigation_columns}});
    }
    for (const auto &[subject, predicates] : graph) {
        if (!has_type(graph, subject, "project_database_table") ||
            value_type(graph, subject) != "database_table") continue;
        const auto plugin_resource = value(graph, subject, std::string(sf) + "from_plugin");
        const auto table_plugin = plugin_resource.empty() ? "core" : local(plugin_resource);
        if (!plugin.empty() && table_plugin != plugin) continue;
        Json columns = Json::array();
        for (const auto &column : values(graph, subject, std::string(sf) + "has_column")) {
            const auto column_name = value(graph, column, std::string(sf) + "column_name");
            if (column_name.empty()) continue;
            Json projected = {{"asset_id", value(graph, column, std::string(sf) + "asset_id")},
                              {"name", column_name}, {"type", value_type(graph, column)}};
            const auto definition = value(graph, column, std::string(skos) + "definition");
            const auto storage_type = value(graph, column, std::string(sf) + "storage_type");
            if (!definition.empty()) projected["description"] = definition;
            if (!storage_type.empty()) projected["database_type"] = storage_type;
            columns.push_back(std::move(projected));
        }
        output["project_database_tables"].push_back({
            {"resource_id", subject}, {"asset_id", value(graph, subject, std::string(sf) + "asset_id")},
            {"plugin", table_plugin},
            {"module_id", module_id(graph, subject, "project_database_table", table_plugin, subject)},
            {"engine", value(graph, subject, std::string(sf) + "database_engine")},
            {"name", value(graph, subject, std::string(sf) + "database_table_name")},
            {"columns", std::move(columns)}});
    }
    std::sort(output["entries"].begin(), output["entries"].end(), [](const Json &a, const Json &b) { return a["canonical_id"] < b["canonical_id"]; });
    std::sort(output["tables"].begin(), output["tables"].end(), [](const Json &a, const Json &b) { return a["table_contract_name"] < b["table_contract_name"]; });
    std::sort(output["project_database_tables"].begin(), output["project_database_tables"].end(), [](const Json &a, const Json &b) { return a["name"] < b["name"]; });
    return output;
}

void validate_operation_contracts(const Json &catalogue) {
    std::set<std::string> operation_ids;
    for (const auto &entry : catalogue.at("entries")) {
        if (entry.at("kind") != "operation") continue;
        const auto id = entry.value("canonical_id", std::string{});
        const auto fail = [&](const std::string &message) {
            throw std::runtime_error("operation " + (id.empty() ? std::string("<unnamed>") : id) + ": " + message);
        };
        if (id.empty() || !operation_ids.insert(id).second) fail("missing or duplicate identifier");
        for (const auto *field : {"asset_id", "label", "definition", "module_id", "plugin"})
            if (entry.value(field, std::string{}).empty()) fail(std::string("missing ") + field);
        const auto role = entry.value("operation_role", std::string{});
        const std::set<std::string> roles{"operation", "input", "output", "variable", "control", "conversion", "validation"};
        if (!roles.contains(role) || entry.value("operation_class", std::string{}).empty())
            fail("invalid semantic operation class " + role);
        const auto effect = entry.value("execution_effect", std::string{});
        const bool state_effect = effect == "workflow_state_read" || effect == "workflow_state_write";
        if ((role == "variable") != state_effect)
            fail("variable operations must declare a workflow state effect");
        const auto action = entry.value("variable_action", std::string{});
        if (role == "variable" ? (action != "create" && action != "get" && action != "set") : !action.empty())
            fail("invalid variable action");
        if (role == "variable" && effect != (action == "get" ? "workflow_state_read" : "workflow_state_write"))
            fail("variable action and effect disagree");
        std::set<std::string> data_outputs;
        for (const auto &port : entry.at("output_ports"))
            if (port.at("schema").value("type", "") != "execution")
                data_outputs.insert(port.at("id").get<std::string>());
        std::set<std::pair<std::string, std::string>> contexts;
        for (const auto &parameter : entry.at("parameters")) {
            const auto kind = parameter.value("output_context_kind", "");
            auto port = parameter.value("output_context_port", "");
            if (kind.empty()) {
                if (!port.empty()) fail("output context port requires a kind");
                continue;
            }
            if (kind != "label" && kind != "definition") fail("invalid output context kind");
            if (parameter.at("schema").value("type", "") != "string") fail("output context must be a string");
            if (port.empty() && data_outputs.size() == 1) port = *data_outputs.begin();
            if (!data_outputs.contains(port) || !contexts.emplace(port, kind).second)
                fail("invalid or duplicate output context port " + port);
        }
        for (const auto *side : {"input_ports", "output_ports"}) {
            std::set<std::string> port_ids;
            std::size_t execution_ports = 0;
            for (const auto &port : entry.at(side)) {
                const auto port_id = port.value("id", std::string{});
                if (port_id.empty() || !port_ids.insert(port_id).second) fail(std::string(side) + " has a missing or duplicate port id");
                const auto &schema = port.at("schema");
                if (port.value("label", std::string{}).empty() ||
                    port.value("semantic_contract", std::string{}).empty() ||
                    !schema.is_object() || schema.value("type", std::string{}).empty() ||
                    schema.value("description", std::string{}).empty())
                    fail(std::string(side) + " has an incomplete port " + port_id);
                if (schema.value("type", std::string{}) == "execution") ++execution_ports;
            }
            if (entry.value("executable", true) && execution_ports != 1)
                fail(std::string(side) + " must declare exactly one execution port");
        }
    }
}

void write_catalogue(const Json &catalogue, const CatalogueBuildRequest &request) {
    std::filesystem::create_directories(request.output_database.parent_path());
    std::error_code remove_error;
    std::filesystem::remove(request.output_database, remove_error);
    if (remove_error) throw std::runtime_error("cannot replace catalogue database: " + remove_error.message());
    duckdb_database database; duckdb_connection connection; duckdb_result result;
    if (duckdb_open(request.output_database.string().c_str(), &database) != DuckDBSuccess || duckdb_connect(database, &connection) != DuckDBSuccess) throw std::runtime_error("cannot open catalogue database");
    const auto exec = [&](const std::string &sql) { if (duckdb_query(connection, sql.c_str(), &result) != DuckDBSuccess) { const std::string error = duckdb_result_error(&result); duckdb_destroy_result(&result); throw std::runtime_error(error); } duckdb_destroy_result(&result); };
    exec("CREATE TABLE catalogue_entries (canonical_id VARCHAR PRIMARY KEY, kind VARCHAR, plugin VARCHAR, label VARCHAR, definition VARCHAR, category VARCHAR, invocation_model VARCHAR, requires_connection BOOLEAN, guidance VARCHAR, next_operations JSON, interface_guidance VARCHAR, executable BOOLEAN, exposed BOOLEAN, mcp_name VARCHAR, input_schema JSON, parameters JSON, result_schema JSON, reads_tables JSON, writes_tables JSON, single_occurrence BOOLEAN, mutates_project BOOLEAN, module_id VARCHAR, conditional_reads JSON, result_id VARCHAR, project_entry BOOLEAN, input_ports JSON, output_ports JSON, cli_syntax VARCHAR, plugin_label VARCHAR, module_label VARCHAR, asset_id VARCHAR, operation_version VARCHAR, cacheable BOOLEAN, execution_effect VARCHAR, retry_safety VARCHAR, operation_role VARCHAR, operation_class VARCHAR, inherit_input_context BOOLEAN, variable_action VARCHAR, plugin_short_label VARCHAR, module_short_label VARCHAR)");
    exec("CREATE TABLE catalogue_tables (table_contract_name VARCHAR PRIMARY KEY, plugin VARCHAR, module_id VARCHAR, resource_id VARCHAR, columns JSON, navigation_columns JSON, asset_id VARCHAR, label VARCHAR, description VARCHAR)");
    exec("CREATE TABLE catalogue_project_database_tables (resource_id VARCHAR PRIMARY KEY, plugin VARCHAR, module_id VARCHAR, engine VARCHAR, table_name VARCHAR, columns JSON, asset_id VARCHAR)");
    exec("CREATE TABLE catalogue_metadata (key VARCHAR PRIMARY KEY, value VARCHAR NOT NULL)");
    exec("CREATE TABLE catalogue_ontology_terms (resource_id VARCHAR PRIMARY KEY, term JSON NOT NULL)");
    for (const auto &term : catalogue.at("ontology_terms"))
        exec("INSERT INTO catalogue_ontology_terms VALUES (" + sql_quote(term.at("resource_id")) + "," + sql_quote(term.dump()) + ")");
    for (const auto &entry : catalogue["entries"]) {
        const auto &iface = entry["interface"]; const auto &effects = entry["effects"];
        const bool mutates_project = effects.contains("mutates_project") && effects["mutates_project"].is_boolean()
            ? effects["mutates_project"].get<bool>() : false;
        const bool project_entry = entry.contains("project_entry") && entry["project_entry"].is_boolean()
            ? entry["project_entry"].get<bool>() : false;
        const auto mcp_name = entry["kind"] == "command"
            ? (entry["mcp"]["name"] == "None"
                ? entry["canonical_id"].get<std::string>()
                : entry["mcp"]["name"].get<std::string>())
            : "";
        const auto input_schema = entry.contains("mcp") ? sql_quote(entry["mcp"]["input_schema"].dump()) : "NULL";
        const auto result_id = entry["result"].contains("id") && entry["result"]["id"].is_string()
            ? sql_quote(entry["result"]["id"].get<std::string>())
            : "NULL";
        const auto invocation_model = iface.value("invocation_model", std::string{});
        const auto sql = "INSERT INTO catalogue_entries VALUES (" + sql_quote(entry["canonical_id"]) + "," + sql_quote(entry["kind"]) + "," + sql_quote(entry["plugin"]) + "," + sql_quote(entry["label"]) + "," + sql_quote(entry["definition"]) + "," + sql_quote(iface["category"]) + "," + (invocation_model.empty() ? "NULL" : sql_quote(invocation_model)) + ",NULL," + sql_quote(iface["guidance"]) + "," + sql_quote(iface["next_operations"].dump()) + "," + sql_quote(entry["interface_guidance"]) + "," + (entry.value("executable", true) ? "true" : "false") + "," + (entry.value("exposed", true) ? "true" : "false") + "," + (mcp_name.empty() ? "NULL" : sql_quote(mcp_name)) + "," + input_schema + "," + sql_quote(entry["parameters"].dump()) + "," + sql_quote(json_text(entry["result"]["schema"])) + "," + sql_quote(effects["reads"].dump()) + "," + sql_quote(effects["writes"].dump()) + "," + ((entry.contains("single_occurrence") && entry["single_occurrence"].is_boolean()) ? (entry["single_occurrence"] ? "true" : "false") : "NULL") + "," + (mutates_project ? "true" : "false") + "," + sql_quote(entry["module_id"]) + "," + sql_quote(entry.value("conditional_reads", Json::array()).dump()) + "," + result_id + "," + (project_entry ? "true" : "false") + "," + sql_quote(entry.value("input_ports", Json::array()).dump()) + "," + sql_quote(entry.value("output_ports", Json::array()).dump()) + "," + sql_quote(iface.value("cli_syntax", std::string{})) + "," + sql_quote(entry.value("plugin_label", std::string{})) + "," + sql_quote(entry.value("module_label", std::string{})) + "," + sql_quote(entry.value("asset_id", std::string{})) + "," + sql_quote(entry.value("operation_version", std::string{"1"})) + "," + (entry.value("cacheable", true) ? "true" : "false") + "," + sql_quote(entry.value("execution_effect", std::string{"unspecified"})) + "," + sql_quote(entry.value("retry_safety", std::string{"unspecified"})) + "," + sql_quote(entry.value("operation_role", std::string{})) + "," + sql_quote(entry.value("operation_class", std::string{})) + "," + (entry.value("inherit_input_context", false) ? "true" : "false") + "," + sql_quote(entry.value("variable_action", std::string{})) + "," + sql_quote(entry.value("plugin_short_label", std::string{})) + "," + sql_quote(entry.value("module_short_label", std::string{})) + ")";
        exec(sql);
    }
    for (const auto &table : catalogue["tables"]) {
        const auto sql = "INSERT INTO catalogue_tables VALUES (" +
            sql_quote(table["table_contract_name"]) + "," +
            sql_quote(table["plugin"]) + "," +
            sql_quote(table["module_id"]) + "," +
            sql_quote(table["resource_id"]) + "," +
            sql_quote(table["columns"].dump()) + "," +
            sql_quote(table.value("navigation_columns", Json::array()).dump()) + "," +
            sql_quote(table.value("asset_id", std::string{})) + "," +
            sql_quote(table.value("label", std::string{})) + "," +
            sql_quote(table.value("description", std::string{})) + ")";
        exec(sql);
    }
    for (const auto &table : catalogue.value("project_database_tables", Json::array())) {
        const auto sql = "INSERT INTO catalogue_project_database_tables VALUES (" +
            sql_quote(table["resource_id"]) + "," + sql_quote(table["plugin"]) + "," +
            sql_quote(table["module_id"]) + "," + sql_quote(table["engine"]) + "," +
            sql_quote(table["name"]) + "," + sql_quote(table["columns"].dump()) + "," + sql_quote(table.value("asset_id", std::string{})) + ")";
        exec(sql);
    }
    exec("INSERT INTO catalogue_metadata VALUES ('schema_version','3'),('catalogue_kind'," + sql_quote(request.catalogue_kind) + "),('plugin_id'," + sql_quote(request.resources.plugin_id) + "),('ontology_namespace'," + sql_quote(request.ontology_namespace) + "),('named_graph'," + sql_quote(request.ontology_namespace) + "),('generator_version','native-cpp-sdk')");
    duckdb_disconnect(&connection); duckdb_close(&database);
}

}  // namespace streamfind::sdk::detail

namespace streamfind::sdk {
CatalogueBuildResult build_plugin_catalogue(const CatalogueBuildRequest &request) {
    CatalogueBuildResult result; result.validation = validate_semantics_with_jena(request.resources, jena_home());
    if (!result.validation.valid) { result.diagnostics = result.validation.diagnostics; return result; }
    try {
        const auto graph = detail::parse(request.resources);
        auto catalogue = detail::project(graph, request.resources.plugin_id, request.ontology_namespace);
        detail::validate_operation_contracts(catalogue);
        if (request.catalogue_kind == "plugin") {
            catalogue["metadata"] = {{"plugin_id", request.resources.plugin_id},
                                      {"ontology_namespace", request.ontology_namespace},
                                      {"named_graph", request.ontology_namespace}};
        }
        detail::write_catalogue(catalogue, request);
        if (!request.output_json.empty()) {
            std::ofstream file(request.output_json);
            file << catalogue.dump(2) << '\n';
        }
        if (!request.output_matrix.empty()) {
            std::ofstream file(request.output_matrix);
            file << "{\"entries\":[";
            bool first = true;
            for (const auto &entry : catalogue["entries"]) {
                if (!first) file << ',';
                first = false;
                file << "{\"canonical_id\":" << nlohmann::json(entry["canonical_id"]).dump()
                     << ",\"kind\":" << nlohmann::json(entry["kind"]).dump()
                     << ",\"plugin_id\":" << nlohmann::json(entry["plugin"]).dump()
                     << ",\"module_id\":" << nlohmann::json(entry["module_id"]).dump() << "}";
            }
            file << "]}\n";
        }
        result.success = true;
    } catch (const std::exception &error) {
        result.diagnostics = error.what();
    }
    return result;
}
}  // namespace streamfind::sdk
