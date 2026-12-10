# Generic workflow logic capabilities

## Implementation progress

Check off an item when its exit criteria are met. Record the validating
command, fixture or run, and commit beside the item. These boxes track
implementation delivery. The current reader, operation graph, and result
store are starting points for the work below.

- [ ] **L0 — Contracts.** Publish typed values, axes, null and error rules,
  execution effects, and workflow annotation contracts. Validate catalogue
  and artifact descriptor round trips.
- [ ] **L1 — Ordinary graph operations.** Deliver strict logic, assertions,
  CSV options, table utilities, and paired arrays. Read one headerless UTF-16
  trace, inspect its x/y meaning, and rerun the existing UTF-8 demo.
- [ ] **L2a — Typed subgraphs.** Validate and run a reusable subgraph with
  typed entry and exit ports, isolated scope, and explicit captures.
- [ ] **L2b — Conditional branches.** Validate both arms and demonstrate
  that an unselected write has zero invocations.
- [ ] **L3a — Bounded iteration.** Collect a keyed manifest into one long
  table with stable ordering. Verify limits, cancellation, and partial
  output handling.
- [ ] **L3b — Generic numerical operations.** Process one trace, align six
  explicitly bound traces, then compare blank subtraction, baseline
  correction, and peak measurements with the reference script.
- [ ] **L4 — Reference workflows.** Run group `2`, then all seven groups
  and 42 files. Verify intermediate values, plots, exports, and semantic
  inspection through the UI, CLI, and MCP. Verify the OPC UA quality flow.
- [ ] **L5 — Advanced orchestration.** Evaluate integer ranges, carried
  loop state, bounded parallelism, typed expressions, and retry controls
  after the reference workflows pass. Each capability has a separate gate.

## Development worktree and service

Implement this plan in `.worktrees\extension_framework_development`.
Bring the current plan and its baseline into that worktree before
implementation begins. Build and package from the worktree root with
`sfdev package`. Keep test projects, results, and logs in the worktree's
own `tmp` directory.

For service-backed testing and demonstrations, use the package at
`.worktrees\extension_framework_development\tmp\packaged_build` on port
`8899`. Check that the port is free, then start the service from the
worktree root and confirm the reported endpoint and executable path.

```powershell
.\tmp\packaged_build\bin\streamfind.exe service start --port 8899
.\tmp\packaged_build\bin\streamfind.exe service status
```

Use `http://127.0.0.1:8899` for the testing and demo clients. Record the
endpoint and package path with the validation results. Stop the service
through the same packaged CLI when the session is finished.

Use only the in-app browser for UI inspection and interaction during
development, testing, and demos. Keep external desktop or screen control
out of this workflow. For direct interaction with the running service
during development, use the packaged CLI or MCP server connected to
port `8899`.

## Purpose

Expand the core workflow model with domain-neutral logic and control-flow
capabilities so users can express acquisition checks, branching, persistence,
analysis, and failure handling in the workflow itself.

This plan is independent of the service scheduler. A scheduler only decides
when to invoke a saved workflow. It must not interpret or modify the workflow
graph. These capabilities must work for sensors, mass spectrometry, ML, and
future domains without sensors-specific execution paths.

The [Van Deemter implementation session](#implementation-session-van-deemter-xy-analysis)
applies the computations from
`E:/micro_lc_dad/analysis.py` to generic numeric data, with sample roles,
target times, units, and acquisition context supplied by the workflow.

## Design boundary

The current workflow is a directed acyclic graph of operations whose
dependencies determine execution order. Preserve that model for ordinary
one-shot operations and add control-flow semantics in stages:

1. Add value-producing logic operations that fit the existing DAG execution
   contract.
2. Introduce typed subgraph entry and exit ports, validation, and scoped
   execution for both branches and loops to reuse.
3. Add conditional dispatch and bounded iteration as separate consumers of
   the subgraph infrastructure. Develop the numerical operations in parallel
   with those executor changes once array contracts are ready.

A conditional-value node can select between already-produced values without
changing the executor. A conditional branch must prevent an expensive,
stateful, or side-effecting subgraph from running and therefore requires
executor support. A loop that repeats connected operations is not an ordinary
one-shot node and must have explicit bounds and cancellation.

## Initial domain-neutral operation families

| Family | Initial operations | Contract |
| --- | --- | --- |
| Boolean | `core.and`, `core.or`, `core.not` | Typed Boolean inputs and output |
| Comparison | `core.equal`, `core.greater_than`, `core.less_than`, `core.approx_equal`, `core.in_range` | Explicit numeric promotion, tolerances, and interval boundaries |
| Presence and validity | `core.is_null`, `core.is_finite`, `core.coalesce`; assess `core.is_valid` against declared contracts | Explicit predicates for data that reaches the node |
| Selection | `core.if`, `core.switch` | Select values; branch execution is later |
| Data and files | Extend `streamfind.base.read_csv`; reuse path selection and table binding; add discovery, keyed grouping, explicit column-to-array conversion, and table collection | Typed generic values and tables with declared schemas |
| Array processing | Pair masks, pair sorting, unique keys, range intersection, grids, interpolation, stack, arithmetic, and axis reductions | Explicit shapes and axes, preserved coordinate/value pairing, and bounded allocation |
| Signal processing | Robust Whittaker baseline, peak detection and width, and numerical integration | Reusable numeric methods with declared parameters and result schemas |
| Workflow annotations | Declare and inspect dataset, axis, column, and group meanings | User-authored context tied to stable workflow ports and fields, with provenance |
| Validation | `core.assert`, `core.fail` | Deterministic failure and diagnostics |
| Iteration | `core.for`, `core.for_each`, `core.while` | Bounded subgraph execution, later stage |

IDs beginning with `core.` in this plan are design names. Confirm canonical
IDs and exact ports against the catalogue and assign new operations to their
owning module. Keep workflow values, ingestion, and control flow in core.
Place reusable numerical methods in a domain-neutral module, with no mass
spectrometry inputs or dependency. Expose typed ports, explicit null and
missing-value behaviour, and deterministic diagnostics.

## Type, null, and error semantics

| State | Meaning and handling |
| --- | --- |
| Valid value | A payload satisfies its port contract. An empty array or table can be valid. |
| Null | An explicit absence allowed by a nullable contract. A Boolean condition and an ordered comparison require non-null operands. |
| Missing input | A binding or required field is absent. Reject statically when known and at resolution when discovered from dynamic data. An optional input uses its declared default, if any. |
| Failed or cancelled node | A terminal execution state. Outputs cannot satisfy required dependencies on the failed or cancelled result. |
| Skipped node | A terminal state with a reason, such as an unselected branch. It emits no placeholder payload. |

Use strict Boolean operands. Reject empty operand collections for variadic
`and` and `or` in the first version. Use explicit conversions for strings
and incompatible numbers. Keep integer comparisons exact. Permit mixed
numeric promotion only where the declared conversion preserves the values.
Define decimal scale and overflow rules before accepting decimal operands.
Start with ordinal, case-sensitive string equality and scalar equality.
Define schema, order, and key semantics before adding collection equality.
For finite reals, specify approximate equality by
`abs(a - b) <= atol + rtol * max(abs(a), abs(b))` with finite nonnegative
tolerances and overflow-safe evaluation. Use an explicit interval inclusivity
option for `in_range`. Keep invalid conversions as diagnostics with node,
port, and field location. Predicates such as `is_null` inspect data.
`coalesce` can replace an explicit null with a compatible value. Upstream
failures remain execution outcomes.

## Generic values and CSV ingestion

Add domain-neutral operations for turning user files and values into typed
workflow artifacts. CSV is the first concrete reader; the value and table
contracts must remain reusable for other delimited data and future formats.

### Typed values and tables

- Support scalar values, typed arrays, records/objects, and tables as distinct
  artifact shapes. Define their serialization, schema metadata, nullability,
  and validation rules in the semantic catalogue. Reuse the generic Arrow
  table and existing typed path array contracts. For numeric arrays declare
  element type, rank, shape, axis roles, and ordering. An aligned matrix uses
  a defined series axis and point axis. Carry its series IDs and coordinates
  through derivation and table conversion.
- Provide explicit conversions such as `core.to_array` and `core.to_table`.
  Conversions must declare column names and types when the source does not
  carry a schema; do not silently guess or discard data.
- Allow table schemas to be known during workflow validation when declared in
  parameters, and carry the resolved schema in published result metadata.
  Dynamic schemas must be explicit and validated when the operation runs.
- Preserve source-file and row provenance through conversions and table
  concatenation so a malformed value can be traced to a file and row.
- Use an explicit axis for a reduction, explicit coordinate ordering for
  interpolation and integration, and explicit axes for broadcasting. Fail
  on incompatible shapes or mismatched coordinates. For a common-point
  matrix operation, values line up by the declared point coordinate, and each
  row remains identifiable by its stable series ID.

Keep descriptors with the existing result references and store payloads
through the existing output sink. The following is an illustrative array
descriptor fragment. The dimensions are an example rather than a fixture.

```json
{
  "shape": "array",
  "element_type": "float64",
  "dimensions": [3, 120],
  "axes": [
    {"id": "series", "keys_result_id": "<series-keys-result>"},
    {"id": "point", "coordinates_result_id": "<grid-result>"}
  ]
}
```

Validate rank against dimensions, element count with checked multiplication,
and referenced key and coordinate lengths against the corresponding
dimensions. Declare element nullability and layout before allocation.
Use a shared point-coordinate reference where possible to avoid copying
grids into every matrix. When converting two columns to paired arrays, use
one row mapping for both columns and preserve the original source row
locations. Require equal lengths and compatible schemas when assembling
columns into a table.

### File discovery and CSV reading

- `core.list_files` returns a typed array of paths from an explicit directory
  and pattern. Its default order is deterministic, and its recursion, case
  sensitivity, duplicate handling, and empty-match behavior are specified.
- Extend `streamfind.base.read_csv`, which currently reads headered UTF-8
  files with inferred schema, to accept a connected path or its existing
  path parameter with unambiguous binding. Support explicit header presence,
  delimiter, encoding, quote/escape rules, null tokens, and column names and
  types in the same reader. Keep the existing default behavior for existing
  callers and use an explicit schema for the reference workflow. Headerless
  files require declared column names. Diagnose unresolved types when using
  schema inference.
- Numeric and other conversions use explicit failure/null policies. Errors
  identify the file, row, column, and offending value; fail-fast is the
  default, with any skip-row or skip-file policy selected explicitly.
- Reads are bounded by byte, row, and time/resource limits. Large inputs may
  be streamed into table batches rather than materialized as an unbounded
  in-memory array.
- Cache identity includes file content (or a validated content digest),
  reader options, and declared schema, not only the path string. A changed
  file must not reuse a stale table artifact.
- A CSV containing x/y data is just a table. The reader does not infer a
  chromatogram, unit, or detector wavelength from two numeric columns. Those
  meanings are supplied by column names, workflow parameters, or explicit
  metadata.

Use an explicit discovery root, glob, case matching mode, recursion option,
and empty-result policy. Start with symlink traversal disabled. Normalize
relative paths to a consistent separator and sort them ordinally. Bound
both directory traversal and the number of matched files. Report unreadable
paths and duplicates with their source location.

In the existing `read_csv` operation, resolve the selected source and its
content identity before cache lookup. Verify that parsing uses those same
bytes. A decoder can handle BOM detection and UTF-16 LE/BE before the
delimited parser. Assess the existing DuckDB and Arrow path for parsing
options and source row locations before adding a decoder or parser layer.
Parse into bounded batches, convert against the declared schema, and
publish only after validation. If the reader cannot establish a dependable
file fingerprint, execute without cache reuse. Use an explicit numeric
conversion or skip policy for the reference script's pair filtering and
keep malformed records and decode errors distinguishable.

### Table operations

Reuse `streamfind.base.bind_table_rows` for compatible row concatenation.
Add typed filter, select, rename, add column, stable sort, keyed join,
grouping, and aggregation through the existing table infrastructure. Add
pivot for the reference workflow's wide replicate export. Specify join
cardinality and duplicate and null key policies. Require deterministic
tie keys for consumers that depend on row order. Use validated column
references and bound predicate values inside the runtime's DuckDB query
path. For the Van Deemter case, join points to the manifest on `series_id`,
filter by `group_id` and `role`, and order each series by `source_row`.

### Multi-file x/y ingestion

Accept an editable manifest with a path, stable series ID, group ID, and
optional typed attributes for each trace. This is the preferred input when
sample identity or experimental conditions matter. Users may also discover
paths and supply a same-length string array of IDs. Validate the lengths,
bind by stable item index before reading anything, and expose the resulting
path-to-ID mapping for review. Once IDs have been assigned, persist the
mapping and report added or missing paths on rediscovery so a directory
change cannot relabel a trace. Require non-empty, unique series IDs.

Each iteration applies a declared CSV dialect and schema, adds the series
ID and source provenance, and emits rows with the same typed columns. Collect
them by appending rows in manifest order, preserving original file row
locations. Use a typed key to recover the x/y arrays for one series. When
grouping series for analysis, downstream selection and joins use explicit
manifest columns. File names and directory names stay available as provenance.

The loop result contract must define how empty input, an individual read
failure, cancellation, and partial iteration output are handled. The default
is fail-fast without publishing a misleading complete table. An explicit
continue-on-error policy may return successful rows only when it also emits a
per-file status/diagnostic table and clearly marks the aggregate as partial.

## User-authored workflow semantics

Support a versioned annotation contract saved with the workflow definition.
The operation catalogue describes what an operation accepts and emits.
Workflow annotations describe what those values represent in this experiment.
An author can attach a title, description, meaning or quantity kind,
unit, and source to a dataset, axis, or column. Support a workflow-local term
ID and label with an optional existing catalogue or vocabulary identifier.
Keep group and per-series attributes in the keyed manifest, with typed
column definitions, so the same fields can be used by filters and joins.

- Bind annotations to logical node ID, output port, and optional column or
  array axis. Reference per-series context by its manifest key. Save, reopen,
  and export the declarations with the workflow, and copy effective
  declarations and their revision into result descriptors. Validate selectors
  against known schemas before execution and dynamic schemas at publication.
  Surface stale or ambiguous selectors.
- Distinguish user declarations, file metadata, and derived facts. Carry their
  provenance and scope. Allow a per-series declaration to fill a missing
  shared default. Flag conflicting explicit values where groups are combined.
  Missing optional values stay unknown. A label or unit annotation never
  converts values. When an algorithm or report requires compatible units, use
  validated typed units and explicit conversions.
- Add propagation rules to the transforms. Selection and projection retain
  surviving field meanings, rename remaps the field binding, interpolation
  retains coordinate and value units and records the new grid and its inputs,
  and integration records its interval, method, and combined unit when the
  units are known. Where grouping would mix incompatible context, keep the
  values separate or report the incompatibility. Plot labels can use effective
  labels and units and omit units when unknown.
- Project the same structured metadata and provenance through the frontend,
  CLI, and MCP workflow and result inspections. Extend the existing workflow
  and result inventory contracts in the semantic catalogue and shared command
  layer. Agents should be able to inspect declared context before execution
  and effective context afterward, including missing values and which
  declarations the workflow actually uses. Treat user-authored text as data,
  with no execution authority.
- Descriptive text can change without invalidating reusable numeric results.
  Resolve it against the current workflow revision while retaining the
  producing revision on historical results. Typed metadata used in grouping,
  conversion, or another computation contributes to the relevant cache key.

Use the existing workflow `metadata` object for the versioned declarations.
This illustrative fragment selects a field on a published table by logical
node ID and port. The same selector can name an array axis using `axis`
instead of `column`.

```json
{
  "workflow_annotations": {
    "version": 1,
    "bindings": [
      {
        "selector": {"node_id": 12, "port": "points", "column": "x"},
        "meaning": {"id": "local:retention_time", "label": "Retention time"},
        "unit": {"system": "UCUM", "code": "min"},
        "source": "workflow_author",
        "usage": "descriptive"
      }
    ]
  }
}
```

Resolve selectors within the workflow scope. For nested scopes, record the
logical node path separately from a particular iteration key. Preserve field
identity through a rename with an explicit input-to-output field map. Validate
computational metadata against requirements declared by the consumer.
For example, reducing across replicates retains the signal unit for mean and
SD, while RSD uses percent. Keep a derived area unit unknown if either source
unit is unknown. Use `get_workflow` for declarations and
`get_result_inventory` or `request_result` for effective result metadata,
including unit status, origin, producing revision, and derivation.

## Conditional execution

### Stage A: value selection

Implement `core.if` and `core.switch` as ordinary operations that select among
values already available to the executor. This is compatible with the current
DAG and is useful for choosing thresholds, labels, paths, and downstream
parameters.

Validate candidate values against one output contract. Use an explicit default
or fail on an unmatched `switch` key. Return a selected result reference
through the current result mechanism when the contract and provenance allow it.
Both inputs to `if` are ordinary dependencies. An upstream failure follows
the graph's dependency rules even if the value would have been unselected.

An assertion that protects a side effect must be on its dependency path.
Give `assert` a typed pass-through port so the write consumes the checked
artifact. For example, connect `capture.table` to `assert.value`,
`quality_check.result` to `assert.condition`, and `assert.result` to
`persist.table`. On false, return a structured failure with the declared
code and message, and publish no pass-through value.

```cpp
ArtifactRef checked_value(bool condition, const ArtifactRef& value) {
    if (!condition) {
        throw ValidationError("QUALITY_CHECK_FAILED", "Acquisition rejected");
    }
    return value;
}
```

### Stage B: branch subgraphs

Use two typed subgraphs with a shared external output contract. Validate
both arms before execution. Each arm binds its own inputs and maps internal
results to the declared outputs. An arm declared to terminate with failure
may omit the success outputs. Resolve one strict Boolean condition,
record the other arm as skipped with a reason, then run only the selected
arm in its child scope. Publish only mapped outputs on success. A failure
or cancellation in the selected arm propagates to the parent without
executing the other arm or exporting a successful value.

```cpp
NodeOutcome execute(const ConditionalNode& node, RunScope& scope) {
    scope.check_cancelled();
    const bool take_then = scope.require_bool(node.condition);
    const auto& selected = take_then ? node.then_graph : node.else_graph;
    const auto& skipped = take_then ? node.else_graph : node.then_graph;
    scope.record_skipped(skipped, "condition_not_selected");
    return run_subgraph(selected, scope.child(node.id, take_then ? "then" : "else"));
}
```

Here `run_subgraph` supplies the common validation, cancellation,
and publication boundary. Count dispatches as well as result writes
in the branch contract test. An unselected write must have zero of both.

## Bounded iteration

Loops are a later executor extension, not a scheduler feature. The first loop
contract must require an explicit maximum iteration count or an equivalent
resource budget. It must also support cancellation, progress, per-iteration
diagnostics, and a deterministic terminal result.

Start with sequential `for_each` over a bounded array or ordered table.
Snapshot the input ordering before dispatch. Bind a typed item, a zero-based
index, and a stable key to each iteration's child scope. An explicit key
must be unique within the collection. Use the index for order and companion
array binding. Use the key for diagnostics and provenance. Nested bodies
consume the parent budget for total expanded work, wall time, and output
bytes alongside any local limits. Check known cardinality before work and
check cancellation and shared limits before and during child runs.

For table collection, declare the schema and empty-input policy up front.
Stream compatible batches into a staged collector in input order. For an
allowed empty input, publish a typed zero-row table. On fail-fast failure
or cancellation, abort unpublished aggregate output. An explicit
continue-on-error policy can publish an aggregate marked partial and a
status table keyed by item, ordinal, and attempt. Expose diagnostics for
the parent and each child. Successful results retain source provenance.
An abort cannot undo effects from completed child calls. Apply the
operation's effect and retry rules in every scope.

```text
for_each manifest in declared order -> child bindings {item, index, key}
    run read-and-annotate subgraph
    stage exported points by index
    record outcome and report progress
publish typed points only under the declared collection policy
```

Defer integer range and carried state loops to L5. Define range bounds,
step sign, and overflow and reuse the bounded collection executor.
For `while`, declare typed initial and next state, evaluate the condition
before each body run, and report condition false, iteration limit, timeout,
cancellation, and failure separately. Keep numerical solver iterations
inside their operations. Future parallel bodies must have compatible effect
and resource contracts and assemble outputs in input order.

## Data and persistence operations

Generic logic should enable user-defined persistence workflows, for example:

```text
sensors.base.capture_opcua_timeseries
        |
    core.if / core.assert
        |
  sensors.base.normalize_sensor_table
        |
  user-selected persistence operation
```

Persistence is the responsibility of the operation that owns the external
resource. A future `core.append_table_to_parquet` is illustrative only; it
must define locking, retries, file replacement/segment strategy, idempotence,
and duplicate handling itself. The workflow engine and scheduler must not
silently impose those semantics.

Generic file-to-analysis workflows can publish Arrow tables and reusable
numeric artifacts, then connect selected tables to
`streamfind.base.write_table_csv`. Plots use explicit coordinates, uncertainty
bands, and annotation data. Keep export paths and overwrite policies explicit
at the output nodes. In the reference workflow, retention time and wavelength
are experiment metadata, while interpolation, baseline estimation, peak
detection, and integration are reusable numeric operations.

Side-effecting operations need generic cacheability and idempotence metadata.
The executor must not reuse a cached result solely because parameters are
unchanged when the operation declares that each invocation has an external
effect or requires a fresh acquisition.

Extend the existing `OperationDefinition::cacheable` contract with effect
and retry declarations. Add cancellation and concurrency claims only where
the implementation can honor them. Pure deterministic work can reuse
content-addressed results. External reads need a validated source identity.
Live acquisition requires a fresh run. Writes or external actions need
explicit effect handling and must not use a computation cache to claim they
occurred. For a future Parquet sink, consider immutable segments with a
validated schema, a destination-scoped idempotency key and atomic visibility
point. Resolve an uncertain outcome with the owning sink before retrying.

Extend the existing computation fingerprint and result store. Include the
versioned operation implementation identity, canonical parameters, ordered
input port bindings with content and schema digests, and computational
metadata the operation consumes. Include external file identity for the
reader. Keep run, scope, attempt IDs, and display-only edits in provenance.
Audit current instance identity in the fingerprint before changing cache
reuse across scopes. Reuse an existing entry only when its output set is
complete, integrity checked, and compatible with the current output contract.

Extend the existing execution records to address a node by run ID, scoped
node path, iteration key, and attempt. Record terminal status, exported
result references, and a sanitized error when present. Record a side effect's
separate idempotency key and commit state where the sink supports it.
An uncertain result must surface for reconciliation. The executor cannot
guarantee exactly-once behavior for an arbitrary external system.

## Workflow model and validation changes

The [current portable schema](../../docs/workflow-definition.schema.json)
uses schema version 3 with integer operation IDs, `operations`, and
explicit `connections`. Preserve the existing format and behavior for
ordinary graphs. Expose a versioned structural representation when its
schema and round-trip behavior are ready. Keep one execution path for
operation dispatch, with the nested graph evaluator reusing it for core
and plugin operations. Structural nodes belong to the workflow engine.
The C++20 and JSON snippets in this plan illustrate proposed interfaces
and field shapes. Implementations should use the existing runtime types.

```cpp
using NodeDefinition = std::variant<OperationNode, SubgraphCallNode,
                                    ConditionalNode, ForEachNode>;

struct WorkflowNode {
    NodeId id;
    NodeDefinition definition;
};

NodeOutcome execute_node(const WorkflowNode& node, RunScope& scope) {
    return std::visit([&](const auto& definition) {
        return execute(definition, scope, node.id);
    }, node.definition);
}
```

In this sketch each overload receives the logical node ID for child
scope paths and execution records. Check the existing graph ordering,
input resolution, worker dispatch and retry paths in
[project.cpp](../../cpp/core/src/project.cpp) and
[project_runtime_manager.cpp](../../cpp/service/src/project_runtime_manager.cpp)
before choosing the executor boundary. Keep
[OperationExecutionContext](../../cpp/core/include/streamfind/operation_execution_context.hpp)
as the worker-facing interface. Reuse scoped result references and
[result store](../../cpp/service/include/streamfind/service/result_store.hpp)
staging and publication. Start with descriptor metadata and brokered
artifacts rather than a new storage system or ABI break.

### Typed subgraphs

Define a reusable subgraph by stable ID and pinned version, typed
parameters, typed entry and exit ports, internal nodes and connections,
and explicit entry and exit mappings. Every external dependency enters
through a declared port. Internal references resolve in the child scope.
Reject dangling dependencies, incompatible ports, cycles within a
subgraph, and recursive call chains before dispatch. Preserve dynamic
schema checks at resolution and publication. Bound depth and total work.
Keep intermediate results scoped, with only declared exports visible as
connections in the parent and provenance available for inspection.

For the reference workflow, plan a pinned `process_xy_group` subgraph
with points, manifest rows, a target array, and numerical settings as
inputs. Export curves, peak measurements, and statistics, with explicitly
selected intermediate arrays available for parity checks. Validate it as
a direct call using one group before invoking it from the group loop.
Persist call references together with the definition revision or a
resolvable pinned dependency so a saved workflow cannot silently pick
up a changed method.

### Frontend and command surfaces

Use the shared normalized graph in the React canvas, CLI, and MCP.
On the canvas present structural nodes as expandable containers with
typed external ports, explicit scope and budget settings, and visible
run status. Use the existing canvas and workflow model as integration
points. Project nested execution state, diagnostics, and result references
through existing command contracts where possible. Define any changes in
the owning semantic catalogue and shared command layer and verify CLI and
MCP names, argument schemas, and outputs together. The frontend edits
and inspects the definition. The executor interprets the graph.

If multiple named workflows per project become necessary for scheduled
acquisition and analysis, extend project workflow persistence separately. Do
not make control-flow nodes depend on a scheduler or silently select another
workflow definition.

## Implementation stages

### L0 — Catalogue and semantic contracts

- Define operation IDs, typed ports, null/error semantics, and result
  diagnostics for Boolean, comparison, selection, assertion, and failure
  operations.
- Define generic scalar, array, record, and table artifact contracts, including
  explicit/dynamic schemas, CSV reader options, file-list ordering, conversion
  rules, shapes, axes, and provenance. Define workflow annotation bindings,
  propagation, result metadata, and shared CLI/MCP projections.
- Add generic cacheability/idempotence metadata to operation contracts.
- Add validator and catalogue tests before executor changes.

**Exit:** contracts are discoverable. Invalid statically known input types
fail validation before a worker starts. Dynamic schemas are checked when
their inputs resolve.

### L1 — Ordinary DAG logic operations

- Implement Boolean, comparison, conditional-value selection, assertions, and
  deterministic failure using the existing execution contract.
- Implement deterministic file listing and single-file CSV-to-table reading
  with explicit schema, tab delimiter, headerless UTF-16 support, bounded
  resource use, and actionable row/column errors.
- Implement explicit array/table/record conversions and table utilities only
  with declared schemas and bounded inputs.
- Publish one two-column trace as paired arrays with declared x/y meanings,
  then reopen the workflow and inspect the same declarations through CLI
  and MCP. Confirm the current headered UTF-8 demo still loads.
- Test scalar, structured, missing, null, invalid, and mixed numeric inputs.

**Exit:** existing DAG workflows can make decisions and fail clearly without
changes to plugin ABI or scheduler behaviour; a single CSV can be published as
a typed table and consumed by generic operations.

### L2a — Typed subgraphs

- Define versioned subgraph definitions and calls with explicit entry and
  exit mapping and bounded execution scopes.
- Implement recursive validation, normalized definitions, and shared
  dispatch while preserving existing operation graph serialization and
  behavior.
- Validate a direct reusable body invocation, scope isolation, and a
  save/export/reopen round trip.

**Exit:** one typed body can run as a direct call with repeatable results
and an inspectable scoped node path.

### L2b — True conditional branches

- Add a conditional structure over L2a scopes. Validate both arms and
  their mapped result contracts.
- Extend the executor to skip unselected subgraphs.
- Propagate cancellation and terminal states through branches.
- Verify that skipped side-effecting operations do not invoke plugins or emit
  artifacts.

**Exit:** an expensive or side-effecting branch is never run when its condition
is false, while selected outputs and diagnostics remain inspectable.

### L3a — Bounded loop subgraphs

- Add sequential `for_each` over L2a scopes. Use the same typed subgraph
  executor as branches. This stage does not depend on L2b.
- Define iteration input/output and artifact scoping.
- Define stable item indices, positional companion-array binding, and
  deterministic table collection across iterations.
- Build the multi-file CSV chromatogram flow: list paths, validate the
  user-provided same-length ID array or an explicit keyed manifest, read and
  type each CSV, attach `series_id` and source provenance, and collect a long
  table. Support bounded processing by group with independent grids and
  summaries. The reference graph needs iteration but does not depend on true
  conditional branches.
- Enforce maximum iterations, resource budgets, cancellation, and progress.
- Add deterministic tests for zero iterations, early failure, cancellation,
  repeated values, and side effects.

**Exit:** a validated bounded subgraph can repeat without runaway execution,
implicit concurrency, or duplicate publication.

### L3b — Generic numerical operations

Start after L0/L1 array contracts and conversion, independently of L2
and L3a. Implement the preparation, interpolation, stacking, reductions,
baseline, peak and integration kernels described in the
[Van Deemter session](#implementation-session-van-deemter-xy-analysis).
Use one file to verify pair preparation and peak detection, then wire
six traces with explicit bindings in the ordinary graph. Compare the
common grid, interpolated values, corrected matrices, baseline, and peak
bounds and areas with the reference script before wiring the loops.

**Exit:** generic nodes produce the expected per-group results on a
fixed input graph without requiring conditional or loop execution.

### L4 — Reference workflows and domain integrations

- Integrate generic tables with `SENSOR_TIMESERIES` validation, filtering,
  resampling, and alignment without protocol-specific logic.
- Wire the L3b operations into one L2a group subgraph and invoke it with
  the L3a collection executor. Run one group first, then all seven groups
  and publish arrays, tables, diagnostics, and plots. Compare intermediate
  and final outputs with the reference script on identical inputs.
- Publish the validated reference as a packaged workflow demo once its
  operations and graph serialization are supported. Keep external data paths
  configurable. Use a redistributable fixture or the shared example-data
  checkout for automated integration checks.
- Validate an OPC UA acquisition → logic → persistence workflow in a packaged
  `.sf` project.

**Exit:** sensor and non-sensor workflows can reuse the same logic operations
and published artifacts.

### L5 — Advanced orchestration

This is follow-up scope after L4. Use separate checkpoints for bounded
integer ranges, typed stateful loops, concurrency, and retries. Require
the serial loop contract, nested budget enforcement, and ordered
collection before adding concurrency. Require sink-specific idempotency
or reconciliation before enabling automatic external retries. Reuse
scoped subgraphs in a second workflow before expanding the editing model.

If elementary arithmetic becomes cumbersome in the canvas, evaluate a
bounded typed expression tree with literals, named inputs, and a fixed
set of pure operators. For example, an RSD calculation can represent
`100 * sd / abs(mean)` after checking N and a nonzero mean against its
declared tolerance. Validate references, types, nulls, numeric limits,
and maximum tree depth and size in the shared evaluator. Expressions
have no workflow dispatch, external effects, arbitrary code execution,
or dynamic name resolution.

## ABI and runtime constraints

Reuse the current plugin ABI wherever possible. Logic operations that are
implemented in core should not require a sensors-plugin ABI change. If a
workflow executor extension requires a new host capability, prefer an
additive, size/version-checked ABI extension only after a concrete use case
and compatibility test exist.

The workflow executor owns branch and loop lifecycle. The service scheduler
only invokes the workflow and observes its terminal state. Neither component
should introduce ML-specific stages, acquisition checkpoints, or protocol
knowledge.

## Validation matrix

| Area | Required checks |
| --- | --- |
| Catalogue | Operation discovery, typed ports, semantic validation |
| Values | Boolean, comparison, null, missing, numeric, string, object, and table cases |
| CSV and generic data | Existing headered UTF-8 input; headerless UTF-16 tabs; explicit types, nulls, malformed rows, content changes, size limits, array/table conversion |
| Array and signal processing | Paired masks, duplicate coordinates, shape agreement, common range, interpolation, reductions and broadcast, baseline convergence, peak signs and widths, signed integration |
| Workflow semantics | Save/export/reopen, stable selectors and manifest keys, units and unknown values, provenance and propagation, and identical metadata from CLI and MCP |
| Subgraphs | Pinned references, typed captures and outputs, invalid maps and recursion rejected, isolated scopes, portable round trips |
| Branches | Both arms validate, unselected dispatch count is zero, selected output contract, cancellation and terminal reasons |
| Loops | Typed empty result or declared failure, stable keys and ordered collection, nested budgets and unique scopes, no complete aggregate on cancellation or fail-fast error |
| Cache and effects | Changed CSV bytes or computational metadata trigger recomputation, display-only edits reuse numeric artifacts, fresh acquisition, uncertain writes require reconciliation |
| Compatibility | Existing DAG workflows and existing plugin operations |
| Integration | Intermediate and final Van Deemter parity with `analysis.py`, followed by runs across all groups. OPC UA acquisition with conditional quality handling in a `.sf` project. |
| Scheduler isolation | Manual and scheduled runs produce identical workflow semantics |

Use small local fixtures for native catalogue, type, execution, and result
contract tests. Use fault injection to verify cancellation, fail-fast
publication, and uncertain external writes. Exercise the full Van Deemter
dataset in a packaged integration run with the shared example-data
provisioning or a configured data root. Compare intermediate arrays and
peak tables with the script before comparing exports, and record tolerances
per field. Run each stage's narrow checks through `sfdev`.

## Implementation session: Van Deemter x/y analysis

This reference graph applies the processing in `E:/micro_lc_dad/analysis.py`
to paired numeric traces. Its nodes operate on paths, tables, arrays, and
plot data. The workflow supplies the chromatography vocabulary and settings.
This session is the concrete implementation target for the generic
capabilities described in this plan. The graph requires the planned reader,
array, signal, and iteration capabilities before it can run in streamfind.

### Input data and manifest

The script loads three `Sample_*.CSV` and three `Blank_*.CSV` files from
`Raw_Data` beside the script. The Van Deemter data uses seven folders named
`2`, `4`, `6`, `8`, `10`, `15`, and `20`, each with three samples and three
blanks. Inspection found 42 headerless UTF-16 traces with two tab-separated
numeric fields and between 1,497 and 3,751 rows per file. Folder `10` spells
its sample prefix `10Sample_`. Keep actual relative paths in the manifest.

Set `data_root` at run time, such as `E:/micro_lc_dad/VanDeemter`. The user
supplies the manifest below as a typed table. The first six rows show the
complete group for a first run.

| source_path (string) | series_id (string) | group_id (string) | role (enum) | replicate (integer) |
| --- | --- | --- | --- | ---: |
| `2/2SAMPLE_1.CSV` | `g2-s1` | `2` | sample | 1 |
| `2/2SAMPLE_2.CSV` | `g2-s2` | `2` | sample | 2 |
| `2/2SAMPLE_3.CSV` | `g2-s3` | `2` | sample | 3 |
| `2/2BLANK_1.CSV` | `g2-b1` | `2` | blank | 1 |
| `2/2BLANK_2.CSV` | `g2-b2` | `2` | blank | 2 |
| `2/2BLANK_3.CSV` | `g2-b3` | `2` | blank | 3 |

The complete example manifest expands the following entries in the given
group order, with samples first, blanks second, and replicates `1, 2, 3`
within each role. Expand `{i}` to the replicate number and `{g}` to the
group ID. Assign IDs `g{g}-s{i}` to samples and `g{g}-b{i}` to blanks.
This is the input configuration for this dataset. A workflow user can
edit the expanded manifest directly for any other file naming scheme.

| Group IDs | Sample path | Blank path |
| --- | --- | --- |
| `2`, `4`, `6`, `8`, `15`, `20` | `{g}/{g}SAMPLE_{i}.CSV` | `{g}/{g}BLANK_{i}.CSV` |
| `10` | `10/10Sample_{i}.CSV` | `10/10BLANK_{i}.CSV` |

Use the overall group order `[2, 4, 6, 8, 10, 15, 20]`. For a single input
set laid out like the script, supply the six `Raw_Data` paths as one group.
For every run, check that paths resolve to distinct files, IDs are unique,
and `(group_id, role, replicate)` is unique. The reference configuration
expects three positive replicate IDs per role. Preserve manifest order
for publication and order matrix rows by replicate within each role.
Group IDs are labels. A physical setting such as flow rate can be supplied
separately as a quantity and unit.

Use the CSV reader with `header=false`, a tab delimiter, and declared real
columns `x` and `y`. Select UTF-16 with BOM for these files. The script also
supports UTF-8 with an optional BOM after a UTF-16 decoding error. Expose that
fallback as an explicit reader profile when the source format can vary.
Use pairwise numeric filtering for parity, with a diagnostic count and row
locations. A malformed record or decode failure should identify its source.
Publish one long `points` table with columns
`(series_id, source_path, source_row, x, y)`, where `source_row` is the
one-based input row. Keep the manifest as a separate keyed table.

For the first integration, configure a sequential structural node along
these lines. This fragment assumes a declared `read_and_annotate_trace`
subgraph. The caller supplies the manifest through an explicit port
connection, and the body resolves each path against the connected data root.

```json
{
  "id": 12,
  "kind": "for_each",
  "collection_port": "manifest",
  "key_column": "series_id",
  "limits": {"max_iterations": 42, "max_output_rows": 160000},
  "body": {
    "subgraph_id": "read_and_annotate_trace",
    "version": 1,
    "entry_map": {"file_row": "item", "data_root": "input.data_root"}
  },
  "collect": {"points": {"body_port": "points", "strategy": "concat_rows"}},
  "failure_policy": "fail_fast"
}
```

Attach shared time and byte limits to the parent run. Reference settings
for the subgraph's CSV step are `encoding=utf-16`, a literal tab delimiter,
and `header=false`, with explicit `float64` fields. Distinguish invalid
numeric values, whose pairs are dropped for parity, from broken row
structure or decoding. Record the chosen policy and retained source rows
with the result. The proposed limit values apply to this fixture profile.

### Workflow graph

```text
data_root + manifest -> Validate manifest
  -> For each source -> Read CSV -> Add key and source row -> Collect points

manifest + points -> Group by group_id -> For each group
  -> For each series -> Extract x, y -> Mask, sort and deduplicate paired arrays
  -> Calculate common x grid -> Interpolate each pair onto grid
  -> Stack by role -> sample matrix, blank matrix
  -> Reduce each matrix -> sample and blank mean and SD vectors
  -> Subtract blank mean from sample matrix -> corrected matrix
  -> Reduce corrected matrix -> corrected mean and SD vectors
  -> Estimate robust Whittaker baseline from corrected mean
  -> Subtract baseline from corrected matrix -> final matrix
  -> Reduce final matrix -> final mean and SD vectors
  -> Measure targets on final mean and each final replicate -> peak tables
  -> Summarize replicate measurements -> statistics table
  -> Build curve tables and plot data -> publish results
  -> Optional exports to the selected output directory
```

#### Prepare and align arrays

| Step | Reusable nodes and settings | Output and checks |
| --- | --- | --- |
| Prepare a series | Extract paired `float64[N]` arrays. Keep rows where both values are finite, sort by ascending x, and keep the first value for each x after sorting. Use source row order as the explicit tie rule. | Strictly increasing x, matching y and at least 10 points. Record dropped rows. The supplied files have no duplicate x values. The reference script uses the first occurrence after NumPy sorting, whose default sort does not guarantee source order for ties. |
| Compute the grid | Take the maximum first x and the minimum last x across the entire group, including blanks. Generate an inclusive linear grid between those endpoints with the smallest cleaned trace length in the group. | Fail if the common range has zero or negative width. All series in the group share this grid. This interval intersection is the processing trim. |
| Align | Interpolate each y linearly onto the common grid using its corresponding x. Stack by manifest role and replicate order, with arrays shaped `[replicate, point]`. | All points are within each input range. Require matching point coordinates and preserve the series key for every matrix row. |
| Summarize and correct | Reduce each matrix along its replicate axis using mean and sample SD (`ddof=1`). Broadcast the blank mean along the sample matrix's replicate axis. Compute corrected replicate statistics on the resulting matrix. | Keep sample, blank, and corrected mean and SD vectors. Validate the broadcast against the common point grid. |
| Estimate and remove baseline | Apply robust Whittaker estimation to the corrected mean as described below. Broadcast the resulting vector across corrected replicates and subtract. | Keep the baseline vector, final replicate matrix, and final mean and sample SD vectors. |

Implement these steps as generic numeric kernels behind typed operation
ports. A paired preparation kernel can apply one index mask, stable sort by
x, and compact duplicates within the same row mapping. Parameterize the
minimum valid length and duplicate policy. Start with `first` and `fail`.
When adding `last` or `mean`, define the source-row provenance for the
retained or combined value.

Separate common range calculation, grid creation, and interpolation.
For the reference grid use the interval intersection and shortest cleaned
series length. A later fixed-step option should specify its endpoint rule.
Use a monotone scan for linear interpolation on sorted data. Reject
extrapolation for the reference run. For reductions, explicitly use the
replicate axis and `ddof=1`. Subtraction broadcasts only on the declared
replicate axis and verifies that the matrix and reference use the same
point coordinates.

```cpp
// Inputs have passed finite, ordered, length and interval checks.
std::vector<double> interpolate_sorted(std::span<const double> x,
                                       std::span<const double> y,
                                       std::span<const double> grid) {
    std::vector<double> values;
    values.reserve(grid.size());
    std::size_t left = 0;
    for (double coordinate : grid) {
        while (left + 2 < x.size() && x[left + 1] < coordinate) {
            ++left;
        }
        const auto right = left + 1;
        const auto fraction = (coordinate - x[left]) / (x[right] - x[left]);
        values.push_back(std::lerp(y[left], y[right], fraction));
    }
    return values;
}
```

The kernel sketch assumes at least two strictly increasing x values of
bounded magnitude, equal x/y lengths, and an ascending grid contained
inside the input range. The operation layer handles those checks,
allocation limits, failures, and cancellation between batches.

For robust Whittaker, use a second difference matrix `D` with stencil
`[1, -2, 1]`, `lambda=1e6`, 30 iterations maximum, and robust cutoff 2.5.
Initialize all weights to one and solve
`(diag(w) + lambda * DᵀD) b = w * y` at each iteration. For residual
`r = y - b`, compute `s = 1.4826 * median(abs(r - median(r)))`. Stop when
`s < 1e-12`; otherwise set
`w = min(1, 2.5 / max(abs(r - median(r)) / s, 1e-12))` elementwise.
Use one baseline vector for all replicates of a group. The node accepts
generic numeric arrays and reports invalid inputs or solve failures.
Build the second-difference penalty once per grid length and parameter
set within the operation. Use a banded or sparse solve and avoid allocating
a dense point-by-point matrix. Check cancellation between solves. Publish
iteration count, final residual scale, and stop reason. Distinguish the
reference script's normal iteration cap from a failed solve. Independently
validate the weighting update and stopping rule against reference
intermediates.

#### Measure targets and summarize replicates

Use `targets=[1.712]`, `target_tolerance=0.05`, `prominence_factor=5`,
`minimum_peak_distance=3` points, `relative_height=0.5`, and
`plot_zoom_half_width=0.35` in the reference configuration. Target
coordinates and tolerances use the same unit as x. Expose the target array
as an editable input for each group that needs different settings.

1. Estimate noise per signal. Take successive differences and compute their
   median absolute deviation about the median, multiplied by
   `1.4826 / sqrt(2)`. If the estimate is nonfinite or nonpositive, use the
   population SD of the differences divided by `sqrt(2)`. Floor valid
   estimates at `1e-12`.
2. Detect local maxima in both the final signal and its negation using the
   configured peak distance and `prominence_factor * noise`. Filter each
   set to peaks no farther than the tolerance from the target. Choose the
   nearest. For equal distances, the script encounters positive peaks first
   and then candidates in ascending index order within each sign. Preserve
   those ties in the selection step.
3. Measure width at half prominence on the detection signal. Map the
   fractional left and right indices back to x by linear interpolation and
   subtract these coordinates for the width. Integrate the original signed
   signal by trapezoids over those bounds using interpolated endpoint
   values and all interior points. Peak height comes from the signed
   signal. Retain the script's `FWHM_min` export label for compatibility and
   annotate its actual width definition.
4. Emit one row per target for the final mean and for each final replicate.
   A missing peak is an explicit `not_detected` row with null measurements.
   For each target and measurement, reduce detected replicate values to N,
   mean, sample SD, and `100 * SD / abs(mean)`. SD is null when N is below
   two. RSD is null when SD is unavailable or `abs(mean) <= 1e-12`.

The statistics cover peak x (retention time), signed height, prominence,
width, and signed area. Reuse paired-array, reduction, and interpolation
nodes for these computations. A generic peak node owns candidate detection
and width calculation; target matching is a separate workflow step.
Use a candidate schema with point index, x, sign, signed height,
prominence and base indices. Measure widths from the detection signal and
integrate the original y values with a generic interval integrator.
Include a typed result status for each target, with optional peak
measurements, so an absent peak cannot appear as zero. In the native
summary show expected and detected replicate counts and detection rate
alongside the statistics. Keep the original CSV columns for parity.

#### Publish tables and plots

Publish typed tables and plot data scoped by `group_id`. Optional CSV
and image exports use a separate output directory per group so runs cannot
overwrite another group's files. The script's exports map as follows.

| CSV | Contents |
| --- | --- |
| `mean_chromatogram.csv` | common x, sample mean and SD, blank mean and SD, blank-subtracted mean and SD, baseline, final mean and SD |
| `all_replicates.csv` | common x and final replicate curves, pivoted by replicate ID for the script's wide format |
| `target_peak_parameters.csv` | target x, detection status and sign, peak x, signed height, prominence, width, signed area, and left/right x |
| `replicate_peak_parameters.csv` | the same peak fields with the stable series ID and replicate number |
| `reproducibility_statistics.csv` | target x, measurement name, N, mean, SD, and RSD percent |

Declare line layers, uncertainty bands, and measurement annotations using
generic plot inputs. Publish raw sample and raw blank views (replicates
plus mean ± SD), blank subtraction (sample and blank mean ± SD and corrected
mean), baseline estimation (corrected mean and baseline), and final mean ±
SD with a zero guide, detected apex and width markers, and the peak table.
Also publish the final mean ± SD cropped around each target and all final
replicate curves with their mean ± SD. The target zoom changes only the
view, while the shared-grid intersection determines which x values are used
in the computations.

Use an ordinary result collection keyed by group ID and containing
references to the exported tables, plot specifications, and selected
intermediate arrays. For a final-signal plot, bind a line to the final mean
and a band to mean ± SD from the curve table. Add the zero rule and apex
points using the detected target rows. Verify that every layer's field
exists and has compatible coordinates. Use the same specification for
frontend rendering and MCP inspection, with optional rendered images.

### Workflow-specific meaning for agents and users

Use typed manifest role, replicate, and group values to control the numeric
graph. Separately, attach declarations to the result port and its fields so a
viewer or agent can interpret those values. An illustrative declaration set
for the `points` output is:

| Selector | Meaning | Unit or source |
| --- | --- | --- |
| `points` | LC chromatogram points for the Van Deemter experiment | Workflow author |
| `points.x` | Retention time, serving as the independent coordinate | `min`, following the reference script |
| `points.y` | Detector signal | Signal unit unknown in the CSV |
| manifest `role` | Sample or blank. Blank signals provide the group reference for subtraction. | User assignment |
| manifest `group_id` | Series are analyzed together within the same acquisition condition | User assignment |
| derived area column | Signed detector signal integrated over the measured peak interval | Signal unit × time unit when known |

Record detector type, wavelength with unit, and acquisition settings as
optional shared or per-series declarations when the experiment provides
them. Keep them unknown where the only source is the two numeric columns.
Expose the semantic declarations and their provenance through workflow and
result inspection so an agent can distinguish the measured values, computed
values, and author-provided context. Agents should be able to identify
which columns control grouping and which annotations only aid interpretation.

### Acceptance runs

1. Run group `2` through the reference graph and compare it with
   `analysis.py` configured with the exact same six paths and settings.
   Compare cleaned points, common grid, aligned arrays, baseline, final
   arrays, peak bounds and signed areas, and replicate statistics. Require
   exact agreement for IDs, counts, and detection statuses and document
   numeric tolerances. Validate plot data and layers independently of
   renderer pixels.
2. Run all seven groups, each with its own grid, baseline, and results.
   Check that the input mapping accounts for all 42 files and that no
   replicate or blank crosses groups. A target may be undetected in any
   group. Apply the script's per-group processing without adding a fit
   across conditions.
3. Exercise missing files and IDs, malformed data, duplicate x, absent
   overlap, null peak results, negative peaks, cancellation, and a response
   whose wavelength and signal unit are unknown. Verify that errors identify
   their source and that failed groups are clearly distinguishable from
   completed ones.
4. Reopen the workflow and inspect the same declared and effective metadata
   through the UI, CLI, and MCP. Change a display label and verify that the
   numeric result remains reusable. Change the group membership or a unit
   conversion used in computation and verify that it is recomputed.

## Definition of done

The core logic expansion is complete when generic workflows can express typed
conditions, comparisons, assertions, conditional values, and bounded
conditional subgraphs without domain-specific code; read CSV files into typed
tables; convert between declared arrays, records, and tables; and use bounded
iteration to build deterministic long tables from multiple files with
user-defined IDs. Existing DAG workflows remain compatible; side effects are
not incorrectly cached or executed in skipped branches; and the scheduler can
trigger these workflows without understanding their graph or operation
semantics.

The x/y use case is complete when the reference workflow can apply its full
analysis to each selected group using generic nodes. Users can inspect the
input manifest, intermediate arrays, final tables and plots, and supply
experiment semantics that are visible through the frontend, CLI, and MCP.

L0 through L4 deliver this scope. L5 is a separately tracked follow-up.
