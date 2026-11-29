#pragma once

#include <duckdb.h>

namespace streamfind::detail {

inline constexpr int kCurrentProjectSchemaVersion = 6;
void validate_project_schema(duckdb_connection connection, bool require_scheduler_tables = true);

} // namespace streamfind::detail
