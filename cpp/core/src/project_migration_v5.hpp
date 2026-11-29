#pragma once

#include <duckdb.h>

namespace streamfind::detail {

/** Upgrade one schema-5 project to schema 6. Retire with schema-5 open support. */
void migrate_project_schema_v5_to_v6(duckdb_connection connection);

} // namespace streamfind::detail
