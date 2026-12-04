#include <algorithm>
#include <array>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <string>

#include "streamfind/catalogue.hpp"
#include "streamfind/project.hpp"
#include "../support/tmp_projects.hpp"

namespace streamfind::test::workflow_result_tables {

const Json *find_resource(const Json &manifest, const std::string &local_name) {
    const auto found = std::find_if(manifest.begin(), manifest.end(), [&](const Json &table) {
        return table.value("resource_id", std::string{}).ends_with("#" + local_name);
    });
    return found == manifest.end() ? nullptr : &*found;
}

void run() {
    const std::array modules{"mass_spec.base", "mass_spec.chromatograms", "mass_spec.nta"};
    Json mass_spec_results = Json::array();
    for (const auto *module : modules) {
        const auto manifest = catalogue::table_manifest_json("mass_spec", module);
        if (!manifest) throw std::runtime_error("MassSpec workflow-result manifest unavailable");
        for (const auto &result : *manifest) mass_spec_results.push_back(result);
    }

    const auto *analyses = find_resource(mass_spec_results, "analyses_result");
    if (analyses == nullptr)
        throw std::runtime_error("analyses_result is missing from the MassSpec workflow-result contracts");
    if (analyses->value("asset_id", std::string{}) != "mass_spec.base.analyses_result")
        throw std::runtime_error("analyses_result lost its semantic asset identity");
    const auto &columns = analyses->at("columns");
    for (const auto *column : {"analysis", "file_path", "analysis_index"}) {
        const auto found = std::find_if(columns.begin(), columns.end(), [&](const Json &entry) {
            return entry.value("name", std::string{}) == column;
        });
        if (found == columns.end())
            throw std::runtime_error(std::string("analyses_result is missing declared column ") + column);
    }

    const auto project_db_manifest = catalogue::project_database_table_manifest_json("mass_spec", "");
    if (!project_db_manifest || !project_db_manifest->empty())
        throw std::runtime_error("MassSpec workflow results were declared as project DuckDB tables");

    const auto path = test::tmp_projects_dir() / "workflow-results-not-project-tables.duckdb";
    std::error_code error;
    std::filesystem::remove(path, error);
    auto project = Project::create({path, {}});
    const auto project_tables = project.list_tables();
    for (const auto &result : mass_spec_results) {
        const auto name = result.value("table_contract_name", std::string{});
        if (!name.empty() && std::find(project_tables.begin(), project_tables.end(), name) != project_tables.end())
            throw std::runtime_error("workflow result was materialized in project DuckDB: " + name);
    }
    project.close();
    std::filesystem::remove(path, error);
}

} // namespace streamfind::test::workflow_result_tables

int main() {
    try {
        streamfind::test::workflow_result_tables::run();
    } catch (const std::exception &error) {
        std::cerr << "failure: " << error.what() << '\n';
        return 1;
    }
    return 0;
}
