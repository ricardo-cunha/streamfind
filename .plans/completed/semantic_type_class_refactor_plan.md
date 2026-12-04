# Semantic type and class refactor

Status: complete

The catalogue uses one role class per asset and a separate RDF value type. Asset identifiers and resource names use snake case. Operations declare their plugin and module, and reusable assets declare their plugin and module when applicable.

## Completed work

- [x] Define value classes in `cpp/core/semantic/vocabulary.ttl`. Use `sf:type sf:string`, `sf:type sf:table`, `sf:type sf:json`, and the other declared value class IRIs. Use `sf:items` for array element definitions.
- [x] Use role classes such as `sf:operation`, `sf:parameter`, `sf:result`, `sf:column`, and `sf:field`. Use `sf:data_contract` to reference a reusable table or JSON result.
- [x] Define workflow results in plugin and core `results.ttl` files. Keep table columns in `columns.ttl` and JSON fields in `fields.ttl`. Define public API commands and results in `api_commands.ttl` and `api_command_results.ttl`.
- [x] Describe the 13 internal DuckDB tables in `cpp/core/semantic/project_database_tables.ttl`, using `a sf:project_database_table`, `sf:type sf:database_table`, and explicit engine and physical names. The catalogue exposes these schemas separately from the workflow result contracts. Regular workflow tables are stored as Arrow results.
- [x] Project semantic labels, asset IDs, ordered properties, array element types, and constraints to the catalogue, frontend, CLI, and MCP. Follow the same conventions in generated plugin scaffolds.
- [x] Enforce resource names, suffixes, origins, and type declarations with SHACL. Use the current workflow metadata and port names in demos and development tools. Retire the schema-5 project upgrader and open-time schedule schema repair.

## Verification

The semantic catalogue generation reported SHACL conformance for core and all four bundled plugins. Native catalogue and project checks cover the distinction between internal project persistence and workflow result tables. Frontend contract checks cover semantic labels, parameter editing, and table connections. The automated LC–MS/MS plan tracks separate assay validation and unattended workflow work.

## Examples

```turtle
sfms:mrm_quantification_method_parameter
    a sf:parameter ;
    sf:asset_id "mass_spec.mrm_quantification_method_parameter" ;
    sf:from_plugin sfms:mass_spec ;
    sf:parameter_name "mrm_quantification_method" ;
    sf:type sf:table ;
    sf:data_contract sfms:mrm_quantification_method_result .

sfms:analyses_result
    a sf:result ;
    sf:asset_id "mass_spec.base.analyses_result" ;
    sf:from_plugin sfms:mass_spec ;
    sf:from_module sfms:base ;
    sf:type sf:table .

sfcore:project_table
    a sf:project_database_table ;
    sf:asset_id "streamfind.project_table" ;
    sf:from_plugin sfcore:streamfind ;
    sf:type sf:database_table ;
    sf:database_engine "duckdb" ;
    sf:database_table_name "PROJECT" .
```
