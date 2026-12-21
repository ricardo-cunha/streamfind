# Generic workflow logic capabilities

## Implementation progress

Check off an item when its exit criteria are met. Record the validating
command, fixture or run, and commit beside the item. These boxes track
implementation delivery. The current reader, operation graph, and result
store are starting points for the work below.

- [x] **L0 — Contracts.** Publish typed values, axes, null and error rules,
  execution effects, and workflow annotation contracts. Validate catalogue
  and artifact descriptor round trips.
- [x] **L1 — Ordinary graph operations.** Deliver strict logic, assertions,
  CSV options, table utilities, and paired arrays. Read one headerless UTF-16
  trace, inspect its x/y meaning, and rerun the existing UTF-8 demo.
- [x] **L2a — Typed subgraphs.** Validate and run a reusable subgraph with
  typed entry and exit ports, isolated scope, and explicit captures.
- [x] **L2b — Conditional execution pins.** Route True and False execution
  outputs across the main canvas; skip inactive operation chains.
- [x] **L3a — Bounded iteration.** Iterate ordered typed arrays with explicit
  per-iteration scopes. Expose outputs from connected body results, starting
  with no outputs, and return only final-iteration values. Use explicit
  workflow variables to retain values across iterations without implicit merging.
- [x] **L3b — Generic numerical operations.** Process one trace, align six
  explicitly bound traces, then compare blank subtraction, baseline
  correction, and peak measurements with the reference script.
- [ ] **L3c — Reusable workflow functions.** Make typed, versioned subgraphs
  first-class callable nodes in the canvas, with shared authoring and validation
  across the app, CLI and MCP. Deliver the steps and acceptance checks below
  before using reusable functions in L4 reference workflows.
- [ ] **L4 — Reference workflows.** Run group `2`, then all seven groups
  and 42 files. Verify intermediate values, plots, exports, and semantic
  inspection through the UI, CLI, and MCP. Verify the OPC UA quality flow.
- [ ] **L5 — Advanced orchestration.** Evaluate integer ranges, stateful
  `while` loops, bounded parallelism, typed expressions, and retry controls
  after the reference workflows pass. Each capability has a separate gate.

Current checkpoint: L0, L1, L2a, L2b, L3a, and L3b are complete. L3a delivers the
bounded loop executor and dynamically exposed typed outputs. Every iteration
gets its own body scope; a loop output is the connected body's value from the
final iteration. The loop has no carry-state control and does not merge results
across iterations. Workflow-scoped variables now provide explicit state for
accumulating tables and arrays. See the variables checkpoint below.
Per-group grids and summaries move to L4, which wires the L3b numerical
operations into the reference workflow. L3c provides reusable workflow
functions for repeated processing.
### Current decisions and next checkpoint

Execution ports are declared in the ontology for core and native operations
and required by the semantic shapes. An unconnected Execute leaves an
operation eligible once its data is ready. Connect Next to Execute when
execution must depend on a preceding operation. A data connection alone
does not make the consumer conditional on an execution branch. If routes
True or False on the main canvas. Loop boundaries are present in the backend
graph contract and rendered as editor nodes. For each returns the final
iteration's connected values without implicit accumulation.

L3c is the next checkpoint, followed by L4. Use typed data ports and explicit conversions, with Execute and Next on
every executable operation. Validate the same contracts in the app, CLI and
MCP. Keep custom labels and definitions per generic output in the saved
workflow; native plugin outputs retain their predefined semantics.

L3b was implemented and validated in this order

  1. Extract coordinate and signal columns as paired real arrays. Connect
     already ordered, finite data directly. Use Prepare paired arrays only
     when filtering, sorting or duplicate resolution is needed.
  2. Compute the common interval and inclusive grid, interpolate without
     extrapolation, and stack equal-length real arrays into rectangular
     matrices. Validate row and column counts for subtraction and compute
     column-wise mean and sample SD. Publish matrices as typed two-dimensional
     arrays with row-major dimensions.
3. Implement robust Whittaker estimation with a banded or sparse solve,
   cancellation between iterations and diagnostics for the stopping rule.
4. Separate peak candidate detection, target matching, width measurement and
   signed interval integration. Represent undetected measurements as null.
   Summarize detected replicates with counts, mean, sample SD and RSD.
5. Compare one trace and then six explicitly bound traces for group 2
   against the reference script.

For L4, use workflow variables to retain and group results explicitly. For each
currently exposes only the final iteration's values. L3b validated a fixed
graph of six explicit branches. Validate variable-based accumulation for the
full 42-file workflow. Preserve group and replicate identities and compute grids and
summaries independently per group.

L1's packaged-service run
read a three-row headerless UTF-16 tab trace into paired arrays with declared
meanings and source-row coordinates. CLI and MCP inspection returned the
same descriptors and values. The existing UTF-8 statistics demo CSV loaded
six rows and its PCA, PLS, and fold-change nodes completed. The demo's
`demo-resource:` path token is not resolved when its JSON is installed
directly into a project, so validation used the same packaged CSV with its
absolute path inside this worktree's package. The operation catalogue and runtime
definition carry execution-effect and retry-safety declarations. Core file
reads are non-cacheable until source identity is validated, and file writes
require reconciliation if an outcome is uncertain. Version 1 workflow
annotations have a documented JSON Schema and runtime validation for
selectors, meanings, units, provenance source, usage, and static or dynamic
output columns. Array contracts declare named index, key, or coordinate axes;
the catalogue projects those declarations and dynamic-table markers. The
version 1 artifact descriptor schema and result store validate scalar,
record, array, and Arrow table payloads, including array dimensions, axes,
layout, and referenced key or coordinate lengths. Output publication applies
effective workflow annotations from the execution's saved definition
snapshot. Comparison operands are typed workflow input ports for equality,
ordering, approximate equality, and range checks; only tolerances and endpoint
inclusion remain parameters. The refreshed packaged build passed all 62 CTest
checks, including the comparison contract. The packaged CLI comparison review
project at `tmp/projects/l1-review/comparison-inputs-review.sf` completed all
16 nodes and returned the expected values (`true`, `false`, `true`, `false`,
`true`). The packaged L3a integration script also passed after wiring its loop
index and key into comparison input ports. Workflow JSON round-trip and
generated-catalogue assertions are in
`streamfind_project_lifecycle_contract`.

After the operation input/output contract refresh, the two persistent review
workflows that used `if_value` as a constant source were updated to use the
native `streamfind.inputs.constant_value` operation. CLI and MCP reopened and
validated all five persistent review projects. The comparison project again
completed all 16 nodes with the values above, and the bounded review completed
with the expected four rows. The refreshed Windows package passed all 62 CTest
checks.

Validation so far: `sfdev build backend --target
streamfind_aggregate_catalogue` completed with `Conforms`; `sfdev test backend
--filter '^streamfind_project_lifecycle_contract$'` passed (1/1), covering
annotations, dynamic columns, axes, and generated catalogue projection;
`sfdev test backend --filter
'^streamfind_dynamic_plugin_package_contract$'` passed (1/1), covering
execution-effect/retry metadata projection and invalid classifications; and
`sfdev test backend --filter '^streamfind_result_store_arrow_contract$'`
passed (1/1), covering artifact descriptor validation and round trips, output
annotations, and deferred result deletion. L2a is complete: reusable versioned
definitions and pinned calls are saved in workflow JSON, validated recursively,
expanded to a bounded typed DAG with deterministic isolated node identities,
and dispatched through the ordinary runner. `streamfind_workflow_subgraph_contract`
passed two independent calls, schema and recursion rejection, execution,
export/reopen, and scope-path assertions via
`sfdev test backend --filter
'^(streamfind_workflow_subgraph_contract|streamfind_workflow_logic_contract|streamfind_project_lifecycle_contract)$'`.
`sfdev build backend --target streamfind_service` compiled the service and
worker with scoped result metadata propagation.

L2b validates both typed arms, forwards only the selected arm's output, and
records skipped nodes with `condition_not_selected`. Its contract counts write
dispatches separately from committed writes: an unselected write has zero of
both; a selected failing write is dispatched once but is not recorded as
committed. It also checks selected-arm failure propagation and cancellation
from a running execution through terminal `cancelled` state. Validation:
`sfdev test backend --filter
'^(streamfind_mcp_schema_contract|streamfind_workflow_conditional_branch_contract|streamfind_workflow_subgraph_contract)$'`
(3/3 passed; changes remain uncommitted in this worktree).

### L3a review checkpoint

L3a delivers sequential bounded `for_each` execution over ordered typed
arrays. A loop can take unique positional `key_values` or read a unique key
from each object using `key_field`; keys identify child scopes and are
available to the loop body, but are not added as table columns. Iteration index
and key contribute to stable child scope identities. The runner checks
iteration and total-work limits, observes cancellation, and reports
per-iteration progress. Body operations enforce their own output limits. The
native contract covers scalar and keyed manifests, repeated paths with
distinct IDs, ID-count and duplicate-ID rejection, stable order and scopes,
one side-effect dispatch per item, empty input rejection, iteration/work
limits, cancellation, and early failure. A prior packaged-service run on port
`8890` used the then-current implicit table collection behavior to read two
worktree-local headerless UTF-16 tab-separated fixtures and produced four rows.
That collection behavior was replaced by last-iteration outputs; the later
carried-state experiment has since been removed from the loop contract.
Keys remain in loop diagnostics and scope identity. Evidence from the earlier
run is in
`tmp/logs/workflow-bounded-iteration-workflow_bounded_iteration_4019ca1464.json`.
The service executable was verified under this worktree's
`tmp/packaged_build/bin/`; the service is currently available at
`http://127.0.0.1:8890` for user review.

Validation: `sfdev test backend --filter
'^streamfind_workflow_bounded_iteration_contract$'` passed (1/1), and the
refreshed `sfdev package` run passed all 62 CTest cases and staged the package.
`sfdev script run cpp/test-workflow-bounded-iteration.ps1 -- -ServiceUrl
http://127.0.0.1:8890` passed the packaged CSV flow. It produced four rows
with only `x` and `y`, and lineage from each `table` output into the appender's
`tables` input. Changes remain uncommitted. Per-group grids and summaries are
part of L4 after L3b provides the numerical kernels.
Nested control structures inside a loop body were unsupported at this checkpoint.
L3c includes shared editing and validation for nested functions and loop bodies.
The persistent CLI review project is
`tmp/projects/l3a-review/bounded-iteration-append-review.sf`. The package CLI
saved and validated its workflow, ran it, and read the appended rows. It
contains two explicit UTF-16 traces and a four-row table with only `x` and
`y`.

```powershell
bin\streamfind.exe workflow get --project-path tmp\projects\l3a-review\bounded-iteration-append-review.sf
bin\streamfind.exe workflow run --project-path tmp\projects\l3a-review\bounded-iteration-append-review.sf
bin\streamfind.exe result list --project-path tmp\projects\l3a-review\bounded-iteration-append-review.sf
```

#### L3a visual loop interface extension

`For each` is a structural workflow node in the editor and in the same
serialized workflow contract used by CLI and MCP. Its parent-canvas `Items`
input accepts a typed array. Each non-reserved body input is exposed as a
typed capture input on the loop node and is injected into every iteration.
The body editor shows explicit input and output boundary nodes; a body output
connected to the output boundary becomes a matching loop output. New loops
start with no exposed outputs, and removing a body output connection removes
that output from the parent node. Each output preserves its declared base type
and returns the value from the final iteration. Captured inputs are constant
bindings for every iteration; they are not mutable loop state. The loop neither
concatenates tables nor collects scalar values into arrays. The editor persists
loop positions, body operation positions, typed boundaries, and connections in
`subgraphs` and `for_each_calls`. Adding loops inside loop
bodies remains unsupported. The loop has no aggregate output-byte setting;
each body operation enforces its own worker output limits.

The initial implementation collected each iteration's table rows and wrapped
scalar outputs in arrays. A later carried-state experiment was also removed:
For each now exposes only connected outputs from the last iteration. Earlier
historical validation for the superseded carry-state contract: `sfdev test backend --filter
'^streamfind_workflow_bounded_iteration_contract$'` passed (1/1), including a
typed capture, last-iteration table and scalar
references, and a loop with no exposed outputs. The frontend build passed and
`sfdev test frontend --
src/application/workflow/workflowModel.test.ts
src/application/workflow/portModel.test.ts` passed (21/21), covering visual
workflow round-trip and typed port compatibility. At the then-current
carry-state revision, `sfdev package` passed all 62 CTest cases and staged the
Windows package. The following carry-state workflow evidence is historical and
no longer describes current behavior. `sfdev script run cpp/create-workflow-for-each-visual-demo.ps1
-- -ServiceUrl http://127.0.0.1:8890 -ProjectName for-each-carry-state-review`
created and ran the review workflow successfully: the explicit carried table
has four ordered rows (A, B, C, D), and the uncarried `first_record` is sample
C from the final iteration. `streamfind project open` and `workflow get`
  confirmed the then-persisted table output mapped back to `table_state`, while
`first_record` has no carried state. The packaged app displayed the two
dynamically exposed outputs on the parent For each node and their typed
connections in the body editor. The existing CLI visual review project and its
worktree-local fixtures are under
`tmp/projects/for-each-visual-loop-demo/`; the generator is
`scripts/dev/cpp/create-workflow-for-each-visual-demo.ps1`. The project stores
parent and body node positions, typed capture and output boundaries, and all
connections, so the app can render and edit the same graph serialized through
CLI/MCP. At the earlier collection checkpoint, the package CLI validated and
executed it with automatic table and scalar collection. That expected output
was superseded by final-iteration-only output behavior.

That packaged run also exposed and fixed result resolution for worker-produced
JSON: the loop body resolves result-store payloads into JSON values instead of
passing payload file paths to body operations. The packaged service used for
the example is running at `http://127.0.0.1:8890`, and its health response
reported the executable under this worktree's `tmp/packaged_build/bin/`.

Browser review found that synthetic loop nodes were rendered through the
catalogue-only capability lookup, hiding their typed port anchors. It also
found that the UI used bare loop port IDs while the serialized graph uses
`input:<name>` and `output:<name>`, which caused the browser to discard all
saved loop connections. Rendering, connection filtering, and the node picker
now use the dynamic capability and serialized port IDs. The packaged browser
smoke passed on the example project: it found all three parent wires, all five
loop-body wires, and type-specific anchor classes/icons on the loop node,
boundary nodes, and body operations.

Follow-up type-safety review made connector compatibility strict at the base
type: integer and real values, array item types, and concrete values versus
generic JSON require matching schemas. 
umber` and `real` remain schema aliases;
conversions use explicit scalar conversion operations. Parent-canvas captures
are now created by dropping a typed output onto the For each node. The exact
source schema is added as an input on the loop node and exposed on the body
boundary. Deleting that parent connection also removes the capture from the
body interface. Body outputs continue to be exposed by dropping an inner
operation output on the Loop outputs node. The packaged browser smoke exercised
the rejected JSON-to-string connection, explicit converter output exposure,
capture creation, and capture removal. The updated visual review workflow is
`tmp/projects/for-each-typed-loop-review/for-each-visual-demo.sf`. Its earlier
packaged CLI run used implicit collection and is historical evidence only.
The refreshed visual demo connects the body `Read CSV` table directly to Loop
outputs, so the parent receives the final iteration's table. Its
`first_record` result is also from the final iteration.

Earlier ForEach refinement: the base node exposes only `items`; users add
captures by connecting any typed parent output, including typed value nodes.
Capture IDs default to `value`, then `value_2`, and so on. Optional
`pref_label` and `definition` metadata from value and scalar-conversion nodes
are carried into the body boundary so the input's meaning is visible there.
The edit-body control sits just outside the node at its bottom-left corner.
The JSON value input explicitly accepts any JSON value while ordinary JSON
parameters remain object-typed. At that checkpoint, the visual example's Table
output appended rows and its scalar outputs were collected into arrays. The
package run and UI review passed then; that implicit collection behavior is
superseded by the final-iteration-only behavior. The removed carry-state
experiment allowed a captured table to be selected in a “Carry state from”
control; that control and runtime mapping are no longer part of the workflow
contract. To show a value from a loop, connect its body output to Loop outputs;
the parent receives the value produced on the final iteration. The connected
source operation's output `pref_label` and `definition` are authoritative in
the body boundary, parent loop node, and runtime result reference. Stored
subgraph output metadata is a synchronized schema/display snapshot and cannot
replace source output context. Core generic operations with one output use
`pref_label` and `definition`; operations with several outputs declare a
separate `<port_id>_pref_label` and `<port_id>_definition` pair for every port.
Outputless operations do not declare output context parameters. SHACL shapes
enforce these catalogue rules.

### L3a follow-up — Workflow variables and explicit accumulation

The Variables module provides typed Get and Set operations for tables,
strings, integers, reals, Booleans and arrays of those scalar types. Variable
names are scoped to one workflow run and shared with its sequential loop
bodies. Set initializes or replaces a value. Get reads the value at execution
time and fails for an unset name or a conflicting type. Variables do not
persist across runs. Use execution connections to order reads and writes where
data dependencies do not establish the order.

For each still starts with no data outputs and exposes only connected final
iteration values. To accumulate, initialize a variable before the loop,
Get it in the body, append the current table or array, and Set the variable
to the new result. Connect Next to Execute to order initialization and
the loop. Get the variable after the loop's Next to consume the final value.
Loop outputs remain optional for this pattern. The review project is
`tmp/projects/for-each-output-label-review/for-each-visual-demo.sf`.

Append operations publish immutable segment references for tables and typed
arrays. They leave earlier results available for inspection and avoid
rewriting accumulated row or element data on each append. The result store
protects referenced segments from deletion. Variable values hold references
for the run. The frontend maps output anchors to the results used by each
node, including nodes inside the loop.

Review and remaining checks

- The native bounded-iteration contract covers variable initialization,
  updates and per-node result events. Result-store contracts cover segmented
  tables and arrays. The packaged example previously produced 0, 2 and 4 rows.
- Variable ordering is explicit. Independent Get and Set nodes have no
  automatic dependency, so authors must wire execution when needed. Test
  unset names, conflicting types, repeated runs and skipped branches.
- Segmented storage avoids copying data during append. Reading a table still
  traverses its segment manifests, and general array consumers can materialize
  the entire array. Measure long chains and large arrays, including repeated
  reads, before claiming linear end-to-end cost.
- Test large typed-array accumulation through the worker and plugin data
  interfaces, plus cancellation, cleanup and referenced-result deletion.
  Keep the existing immutable result history available for inspection.
- Variable operations require the workflow executor. Standalone operation
  dispatch cannot retain workflow state; make that limitation explicit at
  the standalone boundary and test its error response.

Verification on 2026-12-17 used
`sfdev build backend --target streamfind_aggregate_catalogue` and
`sfdev package`. The catalogue conformed, all 62 CTest cases passed, and the
Windows package was staged. The package service started successfully on
port 8890 from this worktree. The focused bounded-iteration test also checks
result IDs for ordinary body nodes alongside variable nodes. Large-array
worker integration and performance checks remain open as listed above.

### Core operation discovery groups

The core operation picker now groups operations into Inputs, Converters,
Operators, Table operations, Array operations, Variables, Controls, and Outputs.
These are semantic
modules used for discovery and filtering. Existing operation asset IDs remain
owned by their semantic module and follow the
`<plugin>.<module>.<operation>` form. For example, CSV input operations use
`streamfind.inputs.*`, converters use `streamfind.converters.*`, and workflow
constructs use `streamfind.controls.*`.

`Append table rows` is the single operation for vertical table concatenation.
It accepts one or more tables available in the same workflow scope, requires
identical schemas, and preserves input columns and row order. It does not
collect tables across `for_each` iterations because only the final iteration's
connected output is returned. The loop does not synthesize
columns from loop keys, source paths, or row positions. When a workflow needs
such values as data, it must construct them explicitly as table columns before
appending.

Operations with outputs expose optional semantic labels and definitions so
workflow authors can annotate what each output represents, including units such
as retention time. Single-output nodes use one label/definition pair;
multi-output converters provide a separate pair for every output. Outputless
operations have neither parameter. The chosen label is displayed at its output
and carried with the result reference to connected inputs and For each captures.
This context does not change the declared data type or connection compatibility.

Validation: `sfdev build backend --target streamfind_aggregate_catalogue`
completed with `Conforms`; the refreshed `sfdev package` run passed 62/62 CTest
checks and staged the package.

L1 packaged-service validation used port `8890` and the executable under
`tmp/packaged_build/bin/`. The UTF-16 fixture and project were under this
worktree's `tmp/projects/`; CLI and MCP returned x values `[0, 0.5, 1]`, y
values `[1.25, 2.5, 3.75]`, x meaning `retention time (min)`, y meaning
`detector response (unknown unit)`, and source rows `[1, 2, 3]`. The packaged
statistics example read its 207-byte UTF-8 CSV into six rows and completed
all four workflow nodes. Its project and any rewritten workflow JSON were
also confined to this worktree's `tmp/`.

## Development worktree and service

Implement this plan in `.worktrees\extension_framework_development`.
Bring the current plan and its baseline into that worktree before
implementation begins. Build and package from the worktree root with
`sfdev package`. Keep test projects, results, and logs in the worktree's
own `tmp` directory.

For service-backed testing and demonstrations, use the package at
`.worktrees\extension_framework_development\tmp\packaged_build` on port
`8890`, the highest worktree test port allowed by `AGENTS.md`. Check that the
port is free, then start the service from the
worktree root and confirm the reported endpoint and executable path.

```powershell
.\tmp\packaged_build\bin\streamfind.exe service start --port 8890
.\tmp\packaged_build\bin\streamfind.exe service status
```

Use `http://127.0.0.1:8890` for the testing and demo clients. Record the
endpoint and package path with the validation results. Stop the service
through the same packaged CLI when the session is finished.

Use only the in-app browser for UI inspection and interaction during
development, testing, and demos. Keep external desktop or screen control
out of this workflow. For direct interaction with the running service
during development, use the packaged CLI or MCP server connected to
port `8890`.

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
| Data and files | Extend `streamfind.inputs.read_csv`; reuse path selection and table binding; add discovery, keyed grouping, explicit column-to-array conversion, and explicit append operations | Typed generic values and tables with declared schemas |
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
- Extend `streamfind.inputs.read_csv`, which currently reads headered UTF-8
  files with inferred schema, while keeping `csv_input_path` as a required
  string parameter. Do not expose the path as an input port. Support explicit
  header presence, delimiter, encoding, quote/escape rules, null tokens, and
  column names and types in the same reader. Keep the existing default
  behavior for existing callers and use an explicit schema for the reference
  workflow. Headerless files require declared column names. Diagnose
  unresolved types when using schema inference.
- Numeric and other conversions use explicit failure/null policies. CSV
  parsing is strict and fail-fast, with file, row, column, and value
  diagnostics; skip-row and skip-file policies are not exposed.
- CSV reads have no operation-level file-size or time limit. The isolated
  worker parses through Arrow's streaming CSV reader, sizes its parser block to
  the input line length, and streams batches directly to the leased Arrow
  output. Parser and batch memory are therefore inside the worker process and
  subject to its configured process memory limit. `max_rows` remains the
  explicit output row limit. Arrow infers types from the first input block;
  declare `column_types` when later rows may need a wider type.
- Before enabling result caching for this external-file operation, include
  file content (or a validated content digest), reader options, and declared
  schema in cache identity, and verify parsing uses those same bytes. A
  changed file must not reuse a stale table artifact.
- A CSV containing x/y data is just a table. The reader does not infer a
  chromatogram, unit, or detector wavelength from two numeric columns. Those
  meanings are supplied by column names, workflow parameters, or explicit
  metadata.

Use an explicit discovery root, glob, case matching mode, recursion option,
and empty-result policy. Start with symlink traversal disabled. Normalize
relative paths to a consistent separator and sort them ordinally. Bound
both directory traversal and the number of matched files. Report unreadable
paths and duplicates with their source location.

Before enabling `read_csv` caching, resolve the selected source and its
content identity before cache lookup, and verify that parsing uses those same
bytes. A decoder can handle BOM detection and UTF-16 LE/BE before the
delimited parser. Parse in the isolated operation worker with Arrow's
streaming CSV reader; do not delegate CSV parsing to the service's DuckDB
connection. Stream parsed batches to the leased Arrow output, convert against
the declared schema, and publish only after validation. The worker's configured
process memory limit governs parser and batch memory; `max_rows` remains the
explicit output row limit. Until cache validation includes reliable file
identity, keep this operation uncached. Use an explicit numeric conversion or
skip policy for the reference script's pair filtering and keep malformed
records and decode errors distinguishable.

### Table operations

Reuse `streamfind.table_operations.bind_table_rows` for compatible row concatenation.
Add typed filter, select, rename, add column, stable sort, keyed join,
grouping, and aggregation through the existing table infrastructure. Add
pivot for the reference workflow's wide replicate export. Specify join
cardinality and duplicate and null key policies. Require deterministic
tie keys for consumers that depend on row order. Use validated column
references and bound predicate values inside the runtime's DuckDB query
path. For the Van Deemter case, join points to the manifest on `series_id`,
filter by `group_id` and `role`, and preserve each source's original row order
as the tie rule for equal x values.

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

### Stage B: branch execution

The current implementation uses If with True and False execution outputs on
the main canvas. Connect each branch to the Execute input of its first
operation, then chain Next to Execute as needed. Operations without an
incoming execution connection remain independently eligible when their data
is ready. Data wires alone do not gate execution. This supersedes the
two-subgraph design below, which is retained as historical design context.

### Historical alternative: branch subgraphs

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

Each iteration runs the body as a fresh child graph. Body results belong to
that iteration's scope. A connected Loop output exposes the corresponding body
result and returns the final iteration's value; it does not concatenate tables
or arrays. Captured values are supplied unchanged to each iteration and cannot
be written back as loop state. On
fail-fast failure or cancellation, the loop has no successful final output;
effects from completed child calls cannot be undone. Apply the operation's
effect and retry rules in every scope.

```text
for_each item in declared order -> child bindings {item, index, key}
    inject captured values
    run the body in the item's child scope
    retain connected outputs from the final successful iteration
    record outcome and report progress
publish only the explicitly declared final outputs
```

Defer integer range and stateful `while` loops to L5. Define range bounds,
step sign, and overflow and reuse the bounded loop executor. For `while`,
declare typed initial and next state, evaluate the condition before each body
run, and report condition false, iteration limit, timeout, cancellation, and
failure separately. Keep numerical solver iterations inside their operations.
Future parallel bodies must have compatible effect and resource contracts and
preserve declared output order.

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
`streamfind.outputs.write_table_csv`. Plots use explicit coordinates, uncertainty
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

The [current portable schema](../docs/workflow-definition.schema.json)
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
[project.cpp](../cpp/core/src/project.cpp) and
[project_runtime_manager.cpp](../cpp/service/src/project_runtime_manager.cpp)
before choosing the executor boundary. Keep
[OperationExecutionContext](../cpp/core/include/streamfind/operation_execution_context.hpp)
as the worker-facing interface. Reuse scoped result references and
[result store](../cpp/service/include/streamfind/service/result_store.hpp)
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
- Model comparison operands as typed workflow input ports; keep tolerances and
  interval-boundary choices as parameters.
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

### L2b — If execution pins

- Represent If as a Boolean condition node with ontology-defined True and False
  execution outputs on the current canvas.
- Add explicit Execute inputs and Next outputs to executable operation nodes.
- Persist execution wires in `control_connections`; keep data dependencies
  separate from execution flow.
- Run only nodes reached by the selected execution route, and verify that
  inactive side effects are not dispatched.

**Exit:** a user can build and inspect conditional chains in one canvas, with
typed data wires and explicit Blueprint-style execution wires.

L2b uses Blueprint-style execution flow on the main canvas. If has a typed
Boolean Condition input and ontology-defined True and False execution outputs.
Operations have ontology-declared Execute and Next pins; explicit execution wires
gate the operation and its side effects, while ordinary data wires carry values
independently. The saved workflow stores If condition references in
`conditional_calls` and execution routes in `control_connections`; it has no
nested true/false workflow bodies or implicit value forwarding. The control
contract verifies both selected routes, skips all operations on the other
route, rejects incompatible or duplicate execution connections, and propagates
failure from a selected operation. Validation: focused frontend workflow tests
passed (34/34), the frontend production build passed, and
`sfdev test backend --filter '^streamfind_workflow_conditional_branch_contract$'`
passed (1/1). The refreshed package passed all 62 CTest cases. The packaged CLI
validated and ran
`tmp/projects/for-each-output-label-review/for-each-visual-demo.sf`: the true
route wrote all four rows from the two CSV iterations, and a temporary
false-route check reached the configured `Fail workflow` action without
changing the CSV. The saved threshold was restored to zero, and the project
was validated and run again. The final workflow definition was refreshed from
the service. The package service runs from this worktree at
`http://127.0.0.1:8890`.

### L3a — Bounded loop subgraphs

- Add sequential `for_each` over L2a scopes. Use typed per-iteration graph scopes; loop bodies do not nest control
  constructs in this phase.
- Define iteration input/output and artifact scoping.
- Define stable item indices, positional companion-array binding, per-iteration
  scopes, and typed boundary ports. Body outputs are exposed only when the user
  connects them to Loop outputs; new For each nodes start with no outputs.
- Return only the final iteration's connected outputs. Captured inputs remain
  constant within the loop. Use workflow variables for explicitly updated state.
  The loop does not combine results across iterations.
- Build the multi-file CSV chromatogram flow: list paths, validate the
  user-provided same-length ID array or an explicit keyed manifest, read and
  type each CSV, and attach `series_id` and source provenance where needed.
  Retain all per-iteration tables with an initialized variable, Get, Append
  table rows, and Set in the body. The loop does not accumulate them. Per-group
  independent grids and summaries are handled in L4 after
  L3b provides the generic numerical operations. The reference graph needs
  iteration but does not depend on true conditional branches.
- Enforce maximum iterations, resource budgets, cancellation, and progress.
- Add deterministic tests for zero iterations, early failure, cancellation,
  repeated values, and side effects.

**Exit:** a validated bounded subgraph can repeat without runaway execution,
implicit concurrency, implicit result merging, or duplicate publication;
connected body outputs appear as typed parent outputs and represent the final
iteration only.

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

Use explicit typed connections and the existing execution pins. The fixed
six-trace graph is the first acceptance target. Check the actual coordinate
alignment as well as array lengths before accepting subtraction or reduction.
The generic `streamfind.array_operations` module provides pair preparation,
common grids, interpolation, row stacking, reference subtraction, row
statistics, robust baseline estimation, peak detection and matching, interval
integration, and measurement summaries. Algorithms live in separate files
under `cpp/core/src/numeric/`. Operations use typed ports and per-output
semantics. Baseline estimation uses a banded Cholesky solve and reports its
stopping reason. Missing peak matches and unavailable statistics are nullable.

Validation passed 65/65 native tests and the packaged six-trace graph
`tmp/projects/l3b-numeric-review-final.sf` (38 nodes, 78 published results).
The single-trace kernel comparison and six-trace kernel and published-workflow
comparisons passed against the SciPy reference at relative tolerance `1e-5`
and absolute tolerance `1e-7`. The six-trace checks cover the grid, aligned
arrays, sample and blank statistics, corrected matrices and statistics,
baseline, final matrices and statistics, and peak match. The group 2 reference
has no match within the configured target window, and the workflow agrees.
The native contract also exercises positive and negative synthetic peaks,
widths, signed integration and missing matches.

Reproduce with `scripts/dev/cpp/compare_numeric_series.py`,
`scripts/dev/cpp/test-numeric-workflow.ps1` and
`scripts/dev/cpp/compare_numeric_workflow.py` through `sfdev script run`.
Package and test logs are under `tmp/logs/l3b-package-retry.log` and
`tmp/logs/l3b-workflow-verified.log`. The next checkpoint is L4.

### L3c — Reusable workflow functions

Status: in progress. Represent a workflow function as a typed, versioned subgraph
with explicit input and output boundaries. A call appears as one node on the
parent canvas and opens its body for editing. A definition can be called more
than once, including from another function or a For each body. For each remains
a specialized caller of the same subgraph model, with its own iteration rules.

L2a persists `subgraphs` and version-pinned `subgraph_calls`, resolves typed
boundary bindings, checks recursion and expansion limits, and assigns scoped
result identities. L3c adds canvas round trips, nested body navigation,
selection conversion, function interface editing, portable function bundles,
and explicit Execute/Next boundaries. A new version can be forked for a
selected call while other calls retain their pins. The van Deemter generator
calls a preparation function which itself calls a CSV reader function.

Function definitions and calls are authored through the existing shared
`get_workflow`, `validate_workflow`, and `set_workflow` commands. Dedicated
function commands remain a possible follow-up. Selection conversion supports
one incoming execution edge and rejects multiple entries. Conditional and loop
constructs inside a For each body remain restricted by the bounded runner.

The packaged van Deemter example was created as
`tmp/projects/dev-vandeemter-l3c-final.sf` in this worktree. Its loop calls
`prepare_trace`, which calls `read_trace`. The packaged CLI completed all seven
flow conditions and returned a seven-row fit table from node 25. MCP retrieved
and validated the same saved graph. The packaged canvas showed the preparation
and reader calls and the reader's typed boundaries. The fit remains provisional
because the minimum-signal time is a provisional dead time. The service was
stopped after verification. During the run, repeated CLI status polling sometimes
timed out while the service was busy; execution subsequently completed.

The refreshed package passed 65 native tests and the frontend passed 181 tests.
Selection conversion also preserves existing function calls inside the new
function. The frontend package was refreshed after this change.
The shared workflow commands support creation, inspection, versioning and
invocation by editing the complete graph. Dedicated function commands and
packaged UI tests for selection conversion and import/export remain open before
the full L3c exit criteria are met.

#### Implementation order and exit criteria

1. **Render generic calls.** Read and write `subgraph_calls` alongside ordinary
   operations. Derive typed anchors, labels and descriptions from the pinned
   definition. Preserve data connections and independent call identities.
   Verify graph round trips with repeated calls and nested definitions.
2. **Share the subgraph editor.** Generalize the For each body editor to
   navigate function bodies and loop bodies with breadcrumbs. Render Workflow
   inputs and Workflow outputs using the same semantic headers and typed ports.
   Support editing interface labels, descriptions and schemas, and updating
   callers when an interface changes. Preserve local numbering and result
   paths such as `12.3.2` across nested calls.
3. **Integrate execution boundaries.** Expose Execute and Next on function
   calls and define explicit entry and completion semantics for their bodies.
   A call reached through Execute runs its body; Next becomes eligible after
   successful completion. Propagate failure, cancellation and skipped branches.
   Specify and test completion for multiple branches and functions with no
   data outputs. Keep existing unconnected Execute behavior consistent with
   ordinary operations. Validate control edges at every scope.
4. **Convert selection to a function.** Identify incoming and outgoing data
   and execution edges across the selection. Create typed interface ports,
   keep internal connections and positions, replace the selection with one
   call, and reconnect external edges. Allow users to name and describe the
   interface. Reject selections with unsupported boundary patterns or cycles
   with an actionable diagnostic. Make the edit undoable as one action.
5. **Create and import definitions.** Offer an empty function editor and
   import a workflow JSON file as a versioned definition. Map explicit
   interface ports, validate types and dependencies, and resolve identifier
   conflicts before insertion. Export portable definitions with all referenced
   nested definitions. Start with project-local reuse and support explicit
   export/import across projects.
6. **Expose shared authoring and verify.** Publish semantic commands and
   schemas for definition creation, inspection, versioning and invocation.
   Use the same handlers and validation in CLI and MCP. Test nested calls,
   repeated calls, strict type mismatches, recursion, execution gating, failed
   bodies, cancellation, and result provenance. Verify selection conversion
   and JSON import/export in the packaged app, CLI and MCP.

Version definitions explicitly and pin each call to a version. Editing a
shared definition must make the impact on its callers visible. Provide an
explicit version update path and validate affected connections. Retain the
existing bounded expansion and scoped result storage so large artifacts can
be referenced without copying their payloads at each boundary.

L3c is complete when a user can build, encapsulate, import, edit and reuse a
function from the main canvas or a loop body, and the same saved graph runs
through the app, CLI and MCP with matching results and scoped provenance.

### L4 — Reference workflows and domain integrations

- Integrate generic tables with `SENSOR_TIMESERIES` validation, filtering,
  resampling, and alignment without protocol-specific logic.
- Use typed workflow variables to retain results across iterations. Verify
  ordering, schema agreement and storage costs. For each returns only the
  final iteration's connected outputs.
- After the all-results design is agreed, wire the L3b operations into one L2a
  group subgraph and invoke it inside `for_each`. Run one group first, then all
  seven groups and publish arrays,
  tables, diagnostics, and plots. Compute each group's
  grid and summaries independently. Compare intermediate and final outputs
  with the reference script on identical inputs.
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
integer ranges, stateful `while` loops, concurrency, and retries. Require
the serial loop contract, nested budget enforcement, and explicit output
semantics before adding concurrency. Require sink-specific idempotency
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
| CSV and generic data | Existing headered UTF-8 input; headerless UTF-16 tabs; explicit types, nulls, malformed rows, content changes, row limits and large inputs, array/table conversion |
| Array and signal processing | Paired masks, duplicate coordinates, shape agreement, common range, interpolation, reductions and broadcast, baseline convergence, peak signs and widths, signed integration |
| Workflow semantics | Save/export/reopen, stable selectors and manifest keys, units and unknown values, provenance and propagation, and identical metadata from CLI and MCP |
| Subgraphs | Pinned references, typed captures and outputs, invalid maps and recursion rejected, isolated scopes, portable round trips |
| Branches | Both arms validate, unselected dispatch count is zero, selected output contract, cancellation and terminal reasons |
| Loops | Typed inputs and outputs, initially empty output set, stable keys and iteration scopes, final-iteration outputs, no implicit aggregation or carried state, nested budgets, cancellation and fail-fast behavior |
| Variables | Initialize, update, read, unset and conflicting types, execution ordering, run isolation, typed arrays and tables, segment retention and deletion, large-chain read costs |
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

### Van Deemter workflow checkpoint

`sfdev workflows vandeemter` creates an editable seven-condition example from
the shared data checkout. The loop reads three samples and three blanks per
condition and accumulates velocity and plate height in typed variables. The
final table includes flow, velocity, measured and fitted height, and residuals.
Column length is 3 mm and diameter is 0.35 mm. The user selected the time of
minimum raw sample intensity as provisional t₀, averaged across samples, and
the highest positive corrected peak for retention time and half-prominence width.
The unconstrained fit uses H = A + B/u + C·u and u = L/t₀. Confirm the marker
and peak identity experimentally before interpreting coefficients. The example
does not yet validate the provisional marker as an unretained compound.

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
Use pairwise numeric filtering for parity, with a diagnostic count. A
malformed record or decode failure should identify its source in the operation
diagnostic. Keep the manifest as a separate keyed table. If downstream
analysis requires `series_id` as data, add it explicitly in the loop body.
The generic appender adds no loop key, source path, or row-number columns; it
preserves row order and ordinary result lineage.

For each output exposure is explicit: connect a body operation output to Loop
outputs. A newly created For each has no outputs until a body result is
connected. Each output represents that operation's result from the final
iteration. There is no `collect` policy, cross-iteration accumulator, or
automatic concatenation in the loop contract. Use typed workflow variables
to retain tables across iterations.

Attach shared time and byte limits to the parent run. Reference settings
for the subgraph's CSV step are `encoding=utf-16`, a literal tab delimiter,
and `header=false`, with explicit `float64` fields. Distinguish invalid
numeric values, whose pairs are dropped for parity, from broken row
structure or decoding. Report the chosen policy and retained/dropped row
counts with the result; do not add generated row-number columns. The proposed
limit values apply to this fixture profile.

### Workflow graph

```text
data_root + manifest -> Validate manifest
  -> For each source -> Read CSV -> Add series ID if required -> final-item output

[Initialize a table variable, Get / Append table rows / Set in the body
 then Get the final table after For each.Next]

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
When adding `last` or `mean`, define which source values contribute to the
retained or combined value. Generic table operations do not synthesize row
number columns.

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
   A missing peak is an explicit 
ot_detected` row with null measurements.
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
conditional execution routes without domain-specific code, read CSV files into
typed tables, convert between declared arrays, JSON and tables, and use bounded
iteration with explicit outputs and variables for explicit accumulation. L4 must
validate the full reference workflow and storage costs. Existing DAG workflows remain
supported; side effects are
not incorrectly cached or executed in skipped branches; and the scheduler can
trigger these workflows without understanding their graph or operation
semantics.

The x/y use case is complete when the reference workflow can apply its full
analysis to each selected group using generic nodes. Users can inspect the
input manifest, intermediate arrays, final tables and plots, and supply
experiment semantics that are visible through the frontend, CLI, and MCP.

L0 through L4, including L3c, deliver this scope. L5 is a separately tracked follow-up.
