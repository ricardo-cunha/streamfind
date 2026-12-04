#include <algorithm>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <string>

#include "streamfind/catalogue.hpp"
#include "streamfind/project.hpp"
#include "../../../../core/tests/support/tmp_projects.hpp"

namespace streamfind::multiproject {

const Json *find_resource(const Json &manifest, const std::string &local_name) {
    const auto found = std::find_if(manifest.begin(), manifest.end(), [&](const Json &table) {
        return table.value("resource_id", std::string{}).ends_with("#" + local_name);
    });
    return found == manifest.end() ? nullptr : &*found;
}

void require_no_mass_spec_project_tables(const Project &project) {
    for (const auto &name : project.list_tables())
        if (name.starts_with("MASS_SPEC_"))
            throw std::runtime_error("MassSpec workflow result was stored in project DuckDB: " + name);
}

void run() {
    const auto root = test::tmp_projects_dir();
    const auto first_path = root / "streamfind-cpp-project-a.duckdb";
    const auto second_path = root / "streamfind-cpp-project-b.duckdb";
    std::error_code error;
    std::filesystem::remove(first_path, error);
    std::filesystem::remove(second_path, error);

    ProjectOptions first_options{first_path, {}};
    ProjectOptions second_options{second_path, {}};
    auto first = Project::create(first_options);
    auto second = Project::create(second_options);

    Json results = Json::array();
    for (const auto *module : {"mass_spec.base", "mass_spec.chromatograms", "mass_spec.nta"}) {
        const auto manifest = catalogue::table_manifest_json("mass_spec", module);
        if (!manifest) throw std::runtime_error("MassSpec workflow-result manifest unavailable");
        for (const auto &result : *manifest) results.push_back(result);
    }
    const auto *analyses = find_resource(results, "analyses_result");
    if (analyses == nullptr || analyses->at("columns").empty())
        throw std::runtime_error("analyses_result is missing its declared result columns");

    const auto database_tables = catalogue::project_database_table_manifest_json("mass_spec", "");
    if (!database_tables || !database_tables->empty())
        throw std::runtime_error("MassSpec result contracts are incorrectly declared as project database tables");
    require_no_mass_spec_project_tables(first);
    require_no_mass_spec_project_tables(second);

    bool same_file_rejected = false;
    try {
        Project::create({first_path, {}});
    } catch (const Error &error) {
        same_file_rejected = error.code() == ErrorCode::ProjectAlreadyExists;
    }
    if (!same_file_rejected) throw std::runtime_error("second project was accepted in one DuckDB file");

    first.close();
    second.close();
    auto reopened_first = Project::open(first_options);
    auto reopened_second = Project::open(second_options);
    if (!reopened_first.get_plugins().empty() || !reopened_second.get_plugins().empty())
        throw std::runtime_error("separate project files did not reopen");
    require_no_mass_spec_project_tables(reopened_first);
    require_no_mass_spec_project_tables(reopened_second);
    reopened_first.close();
    reopened_second.close();
    std::filesystem::remove(first_path, error);
    std::filesystem::remove(second_path, error);
}

} // namespace streamfind::multiproject

int main() {
    try {
        streamfind::multiproject::run();
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
    return 0;
}
