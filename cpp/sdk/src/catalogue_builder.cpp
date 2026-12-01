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
                if (value.find("sf:conditionalRead") == std::string::npos) break;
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
        if (path.filename() == "vocabulary.ttl" || path.filename() == "shapes.ttl") continue;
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

std::string resource_name(const std::string &resource) {
    auto name = local(resource); if (name.ends_with("Parameter")) name.resize(name.size() - 9); return name;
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
    Json result = {{"type", value(graph, resource, std::string(sf) + "type")}};
    const auto definition = value(graph, resource, std::string(skos) + "definition"); if (!definition.empty()) result["description"] = definition;
    const auto label = value(graph, resource, std::string(skos) + "prefLabel"); if (!label.empty()) result["title"] = label;
    const auto units = value(graph, resource, std::string(sf) + "units"); if (!units.empty()) result["x-streamfind-units"] = units;
    const auto nullable = value(graph, resource, std::string(sf) + "nullable"); if (!nullable.empty()) result["x-streamfind-nullable"] = nullable == "true";
    const auto constant = value(graph, resource, std::string(sf) + "const");
    if (!constant.empty()) result["const"] = literal_json(constant);
    const auto resource_extensions = extensions(graph, resource); if (!resource_extensions.empty()) result["extensions"] = resource_extensions;
    const auto path_kind = value(graph, resource, std::string(sf) + "pathKind"); if (!path_kind.empty()) result["path_kind"] = path_kind;
    const auto directory_extensions = extension_values(graph, resource, std::string(sf) + "directoryExtensions"); if (!directory_extensions.empty()) result["directory_extensions"] = directory_extensions;
    apply_constraints(result, value(graph, resource, std::string(sf) + "constraints"),
                      result.value("type", std::string{}));
    const auto example = value(graph, resource, std::string(sf) + "example"); if (!example.empty()) result["examples"] = Json::array({literal_json(example)});
    const auto item = value(graph, resource, std::string(sf) + "items"); if (!item.empty()) result["items"] = parameter_schema(graph, item);
    const auto table_contract = value(graph, resource, std::string(sf) + "tableContract");
    if (!table_contract.empty()) {
        result["x-streamfind-semantic-contract"] = local(table_contract);
        const auto contract_schema = result_schema(graph, table_contract);
        if (contract_schema.contains("properties")) result["properties"] = contract_schema["properties"];
        if (contract_schema.contains("x-streamfind-property-order"))
            result["x-streamfind-property-order"] = contract_schema["x-streamfind-property-order"];
        if (contract_schema.contains("required")) result["required"] = contract_schema["required"];
        result["additionalProperties"] = false;
    }
    Json properties = Json::object(); Json required = Json::array(); Json property_order = Json::array();
    for (const auto &property : values(graph, resource, std::string(sf) + "hasProperty")) {
        const auto name = value(graph, property, std::string(sf) + "propertyName").empty() ? value(graph, property, std::string(sf) + "columnName") : value(graph, property, std::string(sf) + "propertyName");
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
    if (schema_value.value("type", "") == "json") schema_value.erase("type");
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
    Json result = {{"type", value(graph, resource, std::string(sf) + "type")}};
    const auto label = value(graph, resource, std::string(skos) + "prefLabel");
    const auto definition = value(graph, resource, std::string(skos) + "definition");
    const auto storage_type = value(graph, resource, std::string(sf) + "storageType");
    if (!label.empty()) result["title"] = label;
    if (!definition.empty()) result["description"] = definition;
    if (!storage_type.empty()) result["duckdb_type"] = storage_type;
    const auto item = value(graph, resource, std::string(sf) + "items"); if (!item.empty()) result["items"] = column_schema(graph, item);
    Json properties = Json::object(); for (const auto &property : values(graph, resource, std::string(sf) + "hasProperty")) {
        const auto name = value(graph, property, std::string(sf) + "propertyName").empty() ? value(graph, property, std::string(sf) + "columnName") : value(graph, property, std::string(sf) + "propertyName");
        if (!name.empty()) properties[name] = column_schema(graph, property);
    }
    if (!properties.empty()) result["properties"] = properties;
    apply_constraints(result, value(graph, resource, std::string(sf) + "constraints"),
                      result.value("type", std::string{}));
    return result;
}
Json result_schema(const Graph &graph, const std::string &resource) {
    if (resource.empty()) return {{"type", "object"}};
    const auto declared_type = value(graph, resource, std::string(sf) + "type");
    const auto table_contract_name = value(graph, resource, std::string(sf) + "tableContractName");
    Json result = {{"type", declared_type.empty() && !table_contract_name.empty() ? "table" : declared_type}};
    if (!table_contract_name.empty()) {
        Json navigation_columns = Json::array();
        for (const auto &column : values(graph, resource, std::string(sf) + "navigationColumn")) {
            const auto name = value(graph, column, std::string(sf) + "columnName").empty()
                ? value(graph, column, std::string(sf) + "propertyName")
                : value(graph, column, std::string(sf) + "columnName");
            if (!name.empty()) navigation_columns.push_back(name);
        }
        if (!navigation_columns.empty()) result["navigation_columns"] = std::move(navigation_columns);
    }
    const auto label = value(graph, resource, std::string(skos) + "prefLabel"); if (!label.empty()) result["title"] = label;
    const auto definition = value(graph, resource, std::string(skos) + "definition"); if (!definition.empty()) result["description"] = definition;
    const auto item = value(graph, resource, std::string(sf) + "items"); if (!item.empty()) result["items"] = result_schema(graph, item);
    Json properties = Json::object();
    if (value(graph, resource, std::string(sf) + "dynamicSchema") == "true")
        return result;
    auto property_resources = values(graph, resource, std::string(sf) + "hasProperty");
    const auto columns = values(graph, resource, std::string(sf) + "hasColumn");
    property_resources.insert(property_resources.end(), columns.begin(), columns.end());
    for (const auto &property : property_resources) {
        const auto name = value(graph, property, std::string(sf) + "propertyName").empty() ? value(graph, property, std::string(sf) + "columnName") : value(graph, property, std::string(sf) + "propertyName");
        if (!name.empty()) properties[name] = value(graph, resource, std::string(sf) + "type") == "table" ? Json{{"type", "array"}, {"items", column_schema(graph, property)}} : column_schema(graph, property);
    }
    if (!properties.empty()) result["properties"] = properties;
    return result;
}
std::string module_id(const Graph &graph, const std::string &resource, const std::string &, const std::string &plugin, const std::string &) {
    const auto declared = value(graph, resource, std::string(sf) + "providedByModule");
    if (!declared.empty()) {
        const auto name = local(declared);
        if (name == "baseModule") return plugin + ".base";
        if (name.ends_with("Module")) return plugin + "." + name.substr(0, name.size() - 6);
        return name;
    }
    return plugin + ".base";
}

Json project(const Graph &graph, const std::string &plugin) {
    Json output = {{"version", 2}, {"entries", Json::array()}, {"tables", Json::array()}};
    for (const auto &[subject, predicates] : graph) {
        const auto operation = value(graph, subject, std::string(sf) + "operationId");
        const auto command = value(graph, subject, std::string(sf) + "commandId");
        const auto method = value(graph, subject, std::string(sf) + "methodId");
        if (operation.empty() && command.empty() && method.empty()) continue;
        const auto canonical = method.empty() ? (command.empty() ? operation : command) : method;
        const auto kind = method.empty() ? (command.empty() ? "operation" : "command") : "method";
        const auto resource_plugin = local(value(graph, subject, std::string(sf) + "availableInPlugin"));
        if (!plugin.empty() && resource_plugin != plugin) continue;
        const auto effective_plugin = resource_plugin.empty() ? "streamfind" : resource_plugin;
        Json entry = {{"kind", kind}, {"canonical_id", canonical}, {"plugin", effective_plugin},
                      {"module_id", module_id(graph, subject, kind, effective_plugin, canonical)},
                      {"label", value(graph, subject, std::string(skos) + "prefLabel")},
                      {"definition", value(graph, subject, std::string(skos) + "definition")}, {"executable", true}, {"exposed", true}};
        const auto category = value(graph, subject, std::string(sf) + "category");
        const auto guidance = value(graph, subject, std::string(sf) + "guidance");
        Json next = Json::array(); for (const auto &item : values(graph, subject, std::string(sf) + "nextOperation")) next.push_back(value(graph, item, std::string(sf) + "operationId").empty() ? item : value(graph, item, std::string(sf) + "operationId"));
        entry["interface"] = {{"category", category.empty() ? (kind == std::string("method") ? "workflow-method" : "plugin-operation") : category}, {"guidance", guidance}, {"next_operations", next}};
        const auto cli_syntax = value(graph, subject, std::string(sf) + "cliSyntax");
        if (!cli_syntax.empty()) entry["interface"]["cli_syntax"] = cli_syntax;
        const auto plugin_resource = value(graph, subject, std::string(sf) + "availableInPlugin"); entry["interface_guidance"] = value(graph, plugin_resource, std::string(sf) + "guidance");
        Json parameters = Json::array(); for (const auto &parameter : values(graph, subject, std::string(sf) + "hasParameter")) { const auto parameter_extensions = extensions(graph, parameter); const auto directory_extensions = extension_values(graph, parameter, std::string(sf) + "directoryExtensions"); const auto declared_name = value(graph, parameter, std::string(sf) + "parameterName"); Json item = {{"name", declared_name.empty() ? wire_name(resource_name(parameter)) : declared_name}, {"label", value(graph, parameter, std::string(skos) + "prefLabel")}, {"type", value(graph, parameter, std::string(sf) + "type")}, {"required", boolean(graph, parameter, std::string(sf) + "required")}, {"constraints", Json::object()}, {"items", nullptr}, {"extensions", parameter_extensions}, {"schema", parameter_schema(graph, parameter)}, {"example", nullptr}, {"description", value(graph, parameter, std::string(skos) + "definition")}, {"default", nullptr}}; const auto declared_default = value(graph, parameter, std::string(sf) + "default"); if (!declared_default.empty()) { item["default"] = literal_json(declared_default); item["schema"]["default"] = literal_json(declared_default); } const auto path_kind = value(graph, parameter, std::string(sf) + "pathKind"); if (!path_kind.empty()) item["path_kind"] = path_kind; if (!parameter_extensions.empty()) item["schema"]["x-streamfind-file-extensions"] = parameter_extensions; if (!path_kind.empty()) item["schema"]["x-streamfind-path-kind"] = path_kind; if (!directory_extensions.empty()) item["directory_extensions"] = directory_extensions; const auto constraint = value(graph, parameter, std::string(sf) + "constraints"); if (!constraint.empty()) item["constraints"] = constraint; const auto item_ref = value(graph, parameter, std::string(sf) + "items"); if (!item_ref.empty()) item["items"] = resource_name(item_ref); const auto example = value(graph, parameter, std::string(sf) + "example"); if (!example.empty()) item["example"] = literal_json(example); parameters.push_back(item); }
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
            reads.push_back(value(graph, table, std::string(sf) + "tableContractName"));
        Json writes = Json::array();
        const auto write_contracts = std::string(kind) == "operation"
            ? values(graph, subject, std::string(sf) + "hasOutputPort")
            : values(graph, subject, std::string(sf) + "writes");
        for (const auto &table : write_contracts) {
            const auto table_contract_name = value(graph, table, std::string(sf) + "tableContractName");
            if (!table_contract_name.empty())
                writes.push_back(table_contract_name);
        }
        if (std::string(kind) == "command") {
            entry["effects"] = {{"mutates_project", boolean(graph, subject, std::string(sf) + "mutatesProject")}, {"reads", reads}, {"writes", writes}};
        } else {
            entry["effects"] = {{"reads", reads}, {"writes", writes}};
        }
        const auto result = value(graph, subject, std::string(sf) + "returns"); entry["result"] = {{"id", result}, {"schema", result_schema(graph, result)}};
        entry["project_entry"] = boolean(graph, subject, std::string(sf) + "projectEntry", false);
        entry["operation_version"] = value(graph, subject, std::string(sf) + "operationVersion");
        if (entry["operation_version"].get<std::string>().empty()) entry["operation_version"] = "1";
        entry["input_ports"] = Json::array();
        const auto optional_input_ports = values(graph, subject, std::string(sf) + "optionalInputPort");
        auto input_ports = values(graph, subject, std::string(sf) + "hasInputPort");
        for (const auto &port : optional_input_ports) {
            const auto contract = local(port);
            const auto already_present = std::any_of(input_ports.begin(), input_ports.end(), [&](const auto &candidate) { return local(candidate) == contract; });
            if (!already_present)
                input_ports.push_back(port);
        }
        for (const auto &port : input_ports) {
            const auto contract = local(port);
            const bool optional = std::any_of(optional_input_ports.begin(), optional_input_ports.end(), [&](const auto &candidate) { return local(candidate) == contract; });
            const auto table_contract_name = value(graph, port, std::string(sf) + "tableContractName");
            const auto value_type = value(graph, port, std::string(sf) + "type");
            if (value_type == "table" && table_contract_name.empty())
                throw std::runtime_error("table input port lacks a logical table contract: " + contract);
            const auto data_kind = !table_contract_name.empty() ? "table" : (value_type == "boolean" ? "boolean" : "structured_value");
            const auto port_id = value(graph, port, std::string(sf) + "portId");
            const auto semantic_contract = value(graph, port, std::string(sf) + "semanticContract");
            entry["input_ports"].push_back({{"id", port_id.empty() ? contract : port_id},
                                                {"semantic_contract", semantic_contract.empty() ? contract : semantic_contract},
                                                {"data_kind", data_kind},
                                                {"schema", result_schema(graph, port)},
                                                {"cardinality", "one"},
                                                {"representations", Json::array({table_contract_name.empty() ? (value_type.empty() ? "json" : value_type) : "table"})},
                                                {"optional", optional}});
        }
        entry["output_ports"] = Json::array();
        bool has_success_signal = false;
        const auto optional_output_ports = values(graph, subject, std::string(sf) + "optionalOutputPort");
        auto output_ports = values(graph, subject, std::string(sf) + "hasOutputPort");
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
            const auto table_contract_name = value(graph, port, std::string(sf) + "tableContractName");
            const auto value_type = value(graph, port, std::string(sf) + "type");
            if (value_type == "table" && table_contract_name.empty())
                throw std::runtime_error("table output port lacks a logical table contract: " + contract);
            const auto data_kind = !table_contract_name.empty() ? "table" : (value_type == "boolean" ? "boolean" : "structured_value");
            has_success_signal = has_success_signal || contract == "operationSuccessSignal";
            const bool optional = std::any_of(optional_output_ports.begin(), optional_output_ports.end(), [&](const auto &candidate) {
                return local(candidate) == contract;
            });
            entry["output_ports"].push_back({{"id", contract},
                                             {"semantic_contract", contract},
                                             {"data_kind", data_kind},
                                             {"schema", result_schema(graph, port)},
                                             {"cardinality", "one"},
                                             {"representations", Json::array({table_contract_name.empty() ? (value_type.empty() ? "json" : value_type) : "table"})},
                                             {"optional", optional}});
        }
        if (kind == std::string("operation") && !has_success_signal) {
            entry["output_ports"].push_back({{"id", "operationSuccessSignal"},
                                             {"semantic_contract", "operationSuccessSignal"},
                                             {"cardinality", "one"},
                                             {"data_kind", "boolean"},
                                             {"representations", Json::array({"boolean"})},
                                             {"optional", false}});
        }
        if (kind == std::string("method")) {
            entry["single_occurrence"] = boolean(graph, subject, std::string(sf) + "singleOccurrence");
            entry["conditional_reads"] = Json::array();
            for (const auto &dependency : values(graph, subject, std::string(sf) + "conditionalRead")) {
                const auto table = value(graph, dependency, std::string(sf) + "table");
                const auto condition = value(graph, dependency, std::string(sf) + "when");
                const auto parameter = value(graph, condition, std::string(sf) + "parameter").empty()
                    ? resource_name(condition) : resource_name(value(graph, condition, std::string(sf) + "parameter"));
                const auto equals = value(graph, dependency, std::string(sf) + "equals");
                if (!table.empty() && !parameter.empty()) {
                    Json condition = {{"table", value(graph, table, std::string(sf) + "tableContractName")}, {"parameter", wire_name(parameter)}};
                    if (!equals.empty()) condition["equals"] = equals;
                    entry["conditional_reads"].push_back(std::move(condition));
                }
            }
        }
        output["entries"].push_back(entry);
    }
    for (const auto &[subject, predicates] : graph) {
        const auto table_contract_name = value(graph, subject, std::string(sf) + "tableContractName");
        if (table_contract_name.empty()) continue;
        const auto plugin_resource = value(graph, subject, std::string(sf) + "availableInPlugin"); const auto table_plugin = plugin_resource.empty() ? "streamfind" : local(plugin_resource);
        if (!plugin.empty() && table_plugin != plugin) continue;
        Json columns = Json::array();
        for (const auto &column : values(graph, subject, std::string(sf) + "hasColumn")) {
            const auto column_name = value(graph, column, std::string(sf) + "columnName").empty() ? value(graph, column, std::string(sf) + "propertyName") : value(graph, column, std::string(sf) + "columnName");
            if (!column_name.empty()) {
                Json projected = {{"name", column_name}, {"type", value(graph, column, std::string(sf) + "type")}};
                const auto item = value(graph, column, std::string(sf) + "items");
                if (!item.empty()) projected["items"] = column_schema(graph, item);
                const auto definition = value(graph, column, std::string(skos) + "definition");
                const auto storage_type = value(graph, column, std::string(sf) + "storageType");
                if (!definition.empty()) projected["description"] = definition;
                if (!storage_type.empty()) projected["duckdb_type"] = storage_type;
                columns.push_back(std::move(projected));
            }
        }
        Json navigation_columns = Json::array();
        for (const auto &column : values(graph, subject, std::string(sf) + "navigationColumn")) {
            const auto name = value(graph, column, std::string(sf) + "columnName").empty()
                ? value(graph, column, std::string(sf) + "propertyName")
                : value(graph, column, std::string(sf) + "columnName");
            if (!name.empty()) navigation_columns.push_back(name);
        }
        output["tables"].push_back({{"resource_id", local(subject)}, {"table_contract_name", table_contract_name}, {"plugin", table_plugin}, {"module_id", module_id(graph, subject, "table", table_plugin, table_contract_name)}, {"columns", columns}, {"navigation_columns", navigation_columns}});
    }
    std::sort(output["entries"].begin(), output["entries"].end(), [](const Json &a, const Json &b) { return a["canonical_id"] < b["canonical_id"]; });
    std::sort(output["tables"].begin(), output["tables"].end(), [](const Json &a, const Json &b) { return a["table_contract_name"] < b["table_contract_name"]; });
    return output;
}

void write_catalogue(const Json &catalogue, const CatalogueBuildRequest &request) {
    std::filesystem::create_directories(request.output_database.parent_path());
    std::error_code remove_error;
    std::filesystem::remove(request.output_database, remove_error);
    if (remove_error) throw std::runtime_error("cannot replace catalogue database: " + remove_error.message());
    duckdb_database database; duckdb_connection connection; duckdb_result result;
    if (duckdb_open(request.output_database.string().c_str(), &database) != DuckDBSuccess || duckdb_connect(database, &connection) != DuckDBSuccess) throw std::runtime_error("cannot open catalogue database");
    const auto exec = [&](const std::string &sql) { if (duckdb_query(connection, sql.c_str(), &result) != DuckDBSuccess) { const std::string error = duckdb_result_error(&result); duckdb_destroy_result(&result); throw std::runtime_error(error); } duckdb_destroy_result(&result); };
    exec("CREATE TABLE catalogue_entries (canonical_id VARCHAR PRIMARY KEY, kind VARCHAR, plugin VARCHAR, label VARCHAR, definition VARCHAR, category VARCHAR, invocation_model VARCHAR, requires_connection BOOLEAN, guidance VARCHAR, next_operations JSON, interface_guidance VARCHAR, executable BOOLEAN, exposed BOOLEAN, mcp_name VARCHAR, input_schema JSON, parameters JSON, result_schema JSON, reads_tables JSON, writes_tables JSON, single_occurrence BOOLEAN, mutates_project BOOLEAN, module_id VARCHAR, conditional_reads JSON, result_id VARCHAR, project_entry BOOLEAN, input_ports JSON, output_ports JSON, cli_syntax VARCHAR)");
    exec("CREATE TABLE catalogue_tables (table_contract_name VARCHAR PRIMARY KEY, plugin VARCHAR, module_id VARCHAR, resource_id VARCHAR, columns JSON, navigation_columns JSON)");
    exec("CREATE TABLE catalogue_metadata (key VARCHAR PRIMARY KEY, value VARCHAR NOT NULL)");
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
        const auto sql = "INSERT INTO catalogue_entries VALUES (" + sql_quote(entry["canonical_id"]) + "," + sql_quote(entry["kind"]) + "," + sql_quote(entry["plugin"]) + "," + sql_quote(entry["label"]) + "," + sql_quote(entry["definition"]) + "," + sql_quote(iface["category"]) + ",NULL,NULL," + sql_quote(iface["guidance"]) + "," + sql_quote(iface["next_operations"].dump()) + "," + sql_quote(entry["interface_guidance"]) + ",true,true," + (mcp_name.empty() ? "NULL" : sql_quote(mcp_name)) + "," + input_schema + "," + sql_quote(entry["parameters"].dump()) + "," + sql_quote(json_text(entry["result"]["schema"])) + "," + sql_quote(effects["reads"].dump()) + "," + sql_quote(effects["writes"].dump()) + "," + ((entry.contains("single_occurrence") && entry["single_occurrence"].is_boolean()) ? (entry["single_occurrence"] ? "true" : "false") : "NULL") + "," + (mutates_project ? "true" : "false") + "," + sql_quote(entry["module_id"]) + "," + sql_quote(entry.value("conditional_reads", Json::array()).dump()) + "," + result_id + "," + (project_entry ? "true" : "false") + "," + sql_quote(entry.value("input_ports", Json::array()).dump()) + "," + sql_quote(entry.value("output_ports", Json::array()).dump()) + "," + sql_quote(iface.value("cli_syntax", std::string{})) + ")";
        exec(sql);
    }
    for (const auto &table : catalogue["tables"]) {
        const auto sql = "INSERT INTO catalogue_tables VALUES (" +
            sql_quote(table["table_contract_name"]) + "," +
            sql_quote(table["plugin"]) + "," +
            sql_quote(table["module_id"]) + "," +
            sql_quote(table["resource_id"]) + "," +
            sql_quote(table["columns"].dump()) + "," +
            sql_quote(table.value("navigation_columns", Json::array()).dump()) + ")";
        exec(sql);
    }
    exec("INSERT INTO catalogue_metadata VALUES ('schema_version','2'),('catalogue_kind'," + sql_quote(request.catalogue_kind) + "),('plugin_id'," + sql_quote(request.resources.plugin_id) + "),('ontology_namespace'," + sql_quote(request.ontology_namespace) + "),('named_graph'," + sql_quote(request.ontology_namespace) + "),('generator_version','native-cpp-sdk')");
    duckdb_disconnect(&connection); duckdb_close(&database);
}

}  // namespace streamfind::sdk::detail

namespace streamfind::sdk {
CatalogueBuildResult build_plugin_catalogue(const CatalogueBuildRequest &request) {
    CatalogueBuildResult result; result.validation = validate_semantics_with_jena(request.resources, jena_home());
    if (!result.validation.valid) { result.diagnostics = result.validation.diagnostics; return result; }
    try {
        const auto graph = detail::parse(request.resources);
        auto catalogue = detail::project(graph, request.resources.plugin_id);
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
