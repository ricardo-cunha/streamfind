# Automated LC–MS/MS quantification

Status: stale

Superseded as the active plan on 2026-12-06 at the user's direction by [Reopen loaded packaged projects](../reopen_loaded_packaged_projects.md). The quantification plan content is retained here for later rescoping.

Baseline: `mass_spec_expansion` at `9c5cdd77`. This plan builds on the
[completed quantification plan](completed/quantification_framework_design.md)
and the [project workflow scheduler](completed/workflow_scheduler_plan.md).

Develop and validate this plan in the `.worktrees\mass-spec-expansion`
worktree.

## Outcome

An operator configures a method, a source of completed acquisition batches, and
a calibration selection policy. StreamFind accepts each complete batch, resolves
its sample assignments, extracts responses, applies the selected calibration,
and publishes results and a report without requiring the app to stay open.
Every reported concentration can be traced to its sample, selected peaks,
method revision, calibration run, and QC decisions.

The same sample quantification branch accepts separate calibration observation
and fitted-model tables from a side branch of the same acquisition, stored
results, a disk bundle, or a separate project. The branch inherits the
configured MRM method and fitted models from those tables and can process QC,
blanks, and unknowns in a new acquisition. The existing quantification
operations and their workflow remain available.
Compound records add structures and descriptors for analytes and internal
standards to results and reports.

## Starting point in this checkout

- The [combined MRM validation workflow](../scripts/dev/workflows/resources/quantification-sciex-mix1.workflow.json)
  reads acquisition files, loads chromatograms, finds peaks, and connects
  `mass_spec.chromatograms.set_mrm_quantification_method` to `mass_spec.chromatograms.mrm_calibration_and_quantification`. The method
  node publishes only the reusable `mrm_quantification_method_result`; calibration
  and quantification receive their own `quant_sample_assignments` parameter.
- `mass_spec.chromatograms.mrm_calibration_and_quantification` already has internal response-extraction, fitting, and
  model-application stages, but the operation runs all three. It publishes
  `quantification_result` and `quantification_calibration_models_result`; calibration
  points are assembled internally and their diagnostics are attached to results.
  The MRM calibration operation consumes the connected
  `mrm_quantification_method_result` and publishes `calibration_result` observations
  plus a separate `calibration_models_result` with one fitted model per target.
  The method table is produced once by the plan node or loaded independently;
  it is not duplicated as a calibration output.
- The current response extraction iterates the analysis-and-target assignment
  rows and selects peaks by analysis name. Assignments already determine which
  analyses receive results, even though the operation reads the peak table
  before applying them.
- The current catalogue supports linear, linear-through-zero, mean response
  factor, quadratic, power, Wagner, and Hill. Preserve each supported
  model/weight/intercept combination through the split. Treat the current
  implementation and catalogue as the baseline for numerical behavior.
- The project scheduler supports interval and after-completion recurrence,
  with run history, retry, and project-level execution exclusion. It does not
  determine file readiness or drain an inbox. The result store already exposes
  published artifacts by result ID through shared CLI/MCP commands. Workflow
  inputs currently resolve from graph edges and their producers' results.
- Open Babel already sits behind the shared native adapter. Suspect-target
  import uses it for structure normalization and the app already renders SVG
  structures through the chemistry endpoint.
- The editor and graph validator accept table ports and table parameters by
  their projected table type. At execution, the receiving contract checks the
  actual Arrow schema, including required columns, nested types, and declared
  nullability. The regex filter preserves the source table schema.

## 1. Proposed canvas for one WIFF file

Read the WIFF and its companion files once for metadata. **Load chromatograms**
uses the analyses and chromatogram headers to publish `chromatograms_result`.
**Find chromatogram peaks** consumes it and publishes `chromatogram_peaks_result`.
Connect that table directly to both MRM nodes for the simplest canvas. Each
node's `analysesAssignment` table parameter selects the named analyses and
targets it processes. Keep **Regex filter table rows** as an optional node on
either branch and as a separate generic table operation.

```mermaid
flowchart TD
    Read["Read mass spec files"] -->|Analyses and chromatogram headers| Load["Load chromatograms"]
    Load -->|chromatograms_result| Peaks["Find chromatogram peaks"]
    Peaks -->|chromatogram_peaks_result| Fit["MRM calibration"]
    Peaks -->|chromatogram_peaks_result| Quantify["MRM quantification"]
    Fit -->|calibration_result| Quantify
    Fit -->|calibration_models_result| Quantify
    Plan["Set MRM quantification method"] -->|mrm_quantification_method_result| Fit
    Plan -->|mrm_quantification_method_result| Quantify
    Quantify --> Results["quantification_result"]
```

For a batch of new sample chromatograms, the same read → load → find peaks
chain feeds **MRM quantification**. **Load calibration** supplies the
observation, model, and method table inputs. Include a sample filter when the
input contains injections that should be omitted.

| Canvas node | Editable parameters | Connected data and published results |
| --- | --- | --- |
| Read mass spec files → Load chromatograms → Find chromatogram peaks | Source paths, chromatogram selection, and peak finding settings on their existing nodes | Reads metadata, loads points, and detects and integrates peaks once before the split. Publishes one shared `chromatogram_peaks_result`. |
| Regex filter table rows (optional) | String column, inclusion and exclusion regex rules, case option | Takes a generic table and returns a generic table with the selected rows and the same column schema. Set the column to `analysis` when filtering peak rows. |
| Set MRM quantification method | Editable MRM method rows | Validates and publishes only `mrm_quantification_method_result`, including analyte/internal-standard links, response and fit settings, and MRM precursor/product m/z assignments. It does not configure sample roles or analyses. |
| MRM calibration | Connected `mrm_quantification_method_result`, `Quantification sample assignments`, fit and QC settings | Selects assigned reference analyses from the incoming peak table, extracts responses using precursor/product m/z, fits models, and evaluates QC. Publishes `calibration_result` and `calibration_models_result`; both share `calibration_id`. |
| MRM quantification | Connected method, calibration observation and model tables; `Quantification sample assignments`; sample-run QC and release settings | Selects assigned sample analyses from the incoming peak table and applies the supplied method and calibration to publish `quantification_result`. |
| Load calibration | Source and exact calibration selection | Resolves a stored calibration or loads the three-table disk bundle and outputs `calibration_result`, `calibration_models_result`, and the separately stored `mrm_quantification_method_result`. |

### 1.1 How analysis assignments and optional regex filters work

The calibration node's assignment table names calibrants and calibration QCs.
The quantification node's assignment table names unknowns, sample QCs, and
sample blanks. Each assignment identifies an analysis and target and supplies
the role and any applicable concentrations or preparation factors.
An analysis absent from the node's assignments is outside that node's scope.
Resolve names against acquisition metadata and require unambiguous matches.
Distinguish an unknown analysis name from a known analysis with zero detected
peaks. Report the latter as a missing response for the assigned target. An
empty assignment set must never select all rows. For the new nodes, use the
assignment selection while reading or indexing peak rows where practical.
Peak detection still runs once upstream on all loaded chromatograms.

When a separate filtered table is useful, filter the string `analysis` column
on the relevant branch. Every peak row of a given
analysis then receives the same decision, preserving its channel metadata and
peak evidence. Use separate include/exclude patterns for the two
nodes, with exclusion taking precedence. A missing or non-string column or
an invalid regex is a parameter error. A valid filter that matches nothing
returns a zero-row table with the original schema. Preserve input order and
source identity, and make the matched, unmatched, and excluded injection counts
inspectable. Compile the rules once and reuse matches for repeated values
while streaming the peak rows.

| Injection role | Route and purpose |
| --- | --- |
| Calibrator | Calibration branch. Eligible to fit when the assigned target concentration, response, and fit policy allow it. |
| Calibration QC | Calibration branch. Back-calculated against the fitted model for acceptance. |
| Unknown | Sample branch. Quantified for the targets in the inherited method. |
| Sample QC | Sample branch. Back-calculated and checked against its assigned concentration for batch release. |
| Blank or zero | Routed explicitly according to whether it checks calibration or the sample batch. Evaluate it under the selected blank or zero policy. |
| Wash, flush, or excluded | Kept in the routing audit and injection sequence. No routine concentration calculation. |

An optional regex prefilter narrows the available rows. It never adds
assignments or infers sample roles or concentrations. If a configured
prefilter drops an assigned injection, surface that discrepancy when the
upstream metadata identifies it. For Mix1, verify the calibration selection
includes both a standard such as
`250124_Mix1_0.009` and a QC such as `250124_Mix1_Kontrolle 9`, while the
sample selection includes `250124_Mix1_sample_14`. Leave wash and flush
analyses unassigned and exclude them explicitly in any configured prefilter.
Use branch counts and resolved analysis identities to
diagnose overlaps and unintended omissions in the mixed-batch workflow.
Keep per-target fit exclusions in the calibration settings.

An empty branch must remain empty through response assignment. Keep acquisition
order across both filters for carryover checks. Use upstream analysis metadata
to identify injections that yielded no peaks, so they can be reported as
missing responses when assigned. If the preceding injection's response is
unavailable, record an unevaluated status.

### 1.2 What happens in calibration

1. Configure **Set MRM quantification method** once with the compact method
   table. It emits `mrm_quantification_method_result`, which can feed calibration and
   quantification independently or be loaded from a stored result/bundle.
   Keep fit settings on analyte rows.
2. Enter known concentrations in a second table parameter keyed by standard or
   QC level and target, with explicit per-injection overrides where needed.
   One shared level definition can serve replicate injections. Resolve dilution,
   internal-standard concentration, and any target exclusions before fitting.
3. Use the connected method table and existing response extraction logic on
   the connected peak rows. Calibration does not emit another method table.
   Fit only eligible calibrator observations. Check fit
   status, range, and calibration-point diagnostics, then back-calculate the
   designated QCs and record calibration acceptance.
4. Publish `calibration_result` with reference observations, calibration QC,
   peak evidence, point inclusion and residual diagnostics, plus a shared
   `calibration_id`. Publish one row per target in `calibration_models_result`
   with fitted coefficients, limits, acceptance states, and the same
   calibration identity. The method table remains a separate reusable input.
   Failed fits and QC remain inspectable in the relevant table.

### 1.3 What happens in sample quantification

1. Receive `calibration_result` and `calibration_models_result` from the fit or
   load node, and connect the same `mrm_quantification_method_result` produced by the
   plan or calibration load. Validate matching
   calibration identity between observations and models and use the explicit
   method table before assigning peaks. Check that the input peak-processing recipe is
   compatible with the saved calibration. Use the recorded settings to
   configure **Find chromatogram peaks** in the sample-only workflow.
2. Resolve the incoming analysis metadata and actual preparation factors.
   Keep editable sample-node defaults and per-injection overrides for dilution
   and internal-standard concentration. Supply nominal concentrations for
   sample-run QC. Unknowns require no nominal analyte concentration.
3. Match each target's inherited transitions to the actual channels in each
   injection. Resolve numeric chromatogram indices from that acquisition.
   Assign the already integrated peaks, check qualifiers, and compute the
   response to which the fitted inverse is applied.
   Report missing or ambiguous channel matches per target.
4. Publish `quantification_result` with sample results, QC and blank outcomes,
   peak evidence, and the exact calibration identity. If the calibration cannot
   be released, publish a hold diagnostic and skip concentration calculation.
   Reporting can consume the results and provenance in a later node.

### 1.4 Keep plan inputs on their owning nodes

Reuse existing table parameter editors and validation directly on the MRM
nodes. Keep the general-purpose `mass_spec.chromatograms.mrm_calibration_and_quantification`,
the standalone chromatogram and peak nodes, and their existing contracts.
Add the simplified workflow as a separate demo. Share the existing
response selection, fitting, and inversion routines across the operations.
Preserve peak and EIC inspection in the new outputs.

### 1.5 Compact MRM method table

The **Set MRM quantification method** node owns the editable MRM-specific table
parameter and publishes the typed `mrm_quantification_method_result`. MRM calibration
and quantification consume that output as an input. Use transition fields
already present in `chromatograms_result` and carried through to the connected
`chromatogram_peaks_result`. The peak table is sufficient for matching, so there
is no additional required input edge from chromatogram points.

| Editable in the new method | Purpose |
| --- | --- |
| Target ID and role | Identify an analyte or internal standard and link an analyte to its assigned internal-standard target, when used. The link determines whether response-ratio normalization is used. |
| Quantifier Q1 and Q3, optional qualifier Q1 and Q3 | Select observed MRM transitions by `precursor_mz` and `product_mz`. Use a shared m/z tolerance setting by default, with a specific override only when the method requires one. |
| Polarity and expected retention window, where needed | Disambiguate transitions and choose eligible peaks. Use known `polarity` and the peak retention-time axis. Keep the expected window optional and distinguish it from the observed RT. |
| Response and curve settings | Keep area or height, model, and any non-default fit settings that control the result. Put weighting, intercept, replicate policy, and qualifier-ratio acceptance in advanced settings with explicit defaults. Calibration limits come from observed calibration points, and concentration units are supplied with sample assignments/results rather than duplicated in the method. Internal-standard targets have no fit settings. |

Offer a picker populated from observed transition pairs on the connected result
when available, with direct Q1/Q3 entry for authoring before data arrives.
Select transitions by precursor/product m/z and optional polarity, retention
time, and m/z tolerance. Do not configure signal type, detector, wavelength,
or a separate quantifier signal type in the method schema.
Keep detector/vendor, signal type, chromatogram type, wavelength, collision
energy, channel labels, local chromatogram indices, raw-file details, and
chemical descriptors out of the editable method table. They can still be
shown as observed evidence or resolved from a separate compound record.
Where Q1/Q3, polarity and retention criteria leave multiple eligible channels,
report the ambiguity. If an assay genuinely requires a channel discriminator,
allow deliberate selection from observed channels in an advanced control and
record its matching rule. Persist portable matching rules in the separate
`mrm_quantification_method_result` and keep source-local indices as result provenance.

Keep sample roles, calibration levels, nominal concentrations, dilution, and
internal-standard spike concentrations in the **Quantification sample
assignments** parameter on each consuming operation. The **MRM quantification**
node receives the explicit `mrm_quantification_method_result` from the plan node or a
calibration load/source, plus its own sample assignments and batch settings.
Build and validate the method once at the plan boundary and validate its shared
contract at calibration and quantification. Validate Mix1 and Pac with the
compact method, including missing and ambiguous transitions, and confirm the
default editor has no repeated acquisition metadata columns.

Use the same model representation and predict/invert functions for fitting
diagnostics and application. Preserve the current concentration basis. With
internal-standard normalization, the response is analyte signal divided by
internal-standard signal, and the calibration x value is nominal analyte
concentration divided by dilution and assigned internal-standard concentration.
Application restores the internal-standard scale for calculated concentration
and multiplies by dilution to obtain final concentration. Record the axis basis
and units explicitly, and distinguish limits in calibration space from their
sample-specific equivalents. Preserve valid out-of-range estimates as
diagnostics with their range status and mark them separately from reportable
values. Missing or invalid responses or inverses yield no numeric result.

Register the new operations and outputs in the catalogue. Give calibration and
sample results separate viewers as specified below. Establish numerical parity
with the existing combined workflow.

## 2. Make calibration reusable and auditable

- Expose separate `calibration_result`, `calibration_models_result`, and existing
  `mrm_quantification_method_result` typed ports for one immutable calibration.
  Observations and models are linked by `calibration_id`.
  Keep reference observations, fit inclusion and exclusions, residuals, and
  QC evidence in `calibration_result`. Store exactly one model row per target,
  including coefficients, bounds, and acceptance status, in
  `calibration_models_result`. Keep method settings in the existing
  `mrm_quantification_method_result` contract. Record producer and
  workflow revision, source batch and response IDs, method compatibility
  signature, coefficient semantics, response and concentration bases, and
  per-target acceptance. Keep large EIC payloads in response artifacts and
  reference their original rows. The sample branch produces its own
  `quantification_result` as a new result.
- Resolve the observations, models, and method table through typed edges from the side branch, exact published
  result IDs in the same project, a selected fit from a separate project, or a
  disk bundle. For disk and cross-project reuse, transfer all three typed tables
  together with a manifest
  that binds their identities and verifies their integrity. Preserve source
  provenance and include the QC evidence used for acceptance. Validate schema,
  identity, and completeness on import so points, coefficients, and method
  settings from different fits cannot be combined. Verify stored input binding
  and retention in the first implementation phase.
- For unattended runs, support a pinned calibration first. Add an explicitly
  approved method-to-calibration selection when routine operation needs
  rotation. Resolve that selection once at batch admission and pin the resolved
  ID across retries, even if a newer calibration is published. Store approval
  or revocation separately from immutable fit data. Make retention dependencies
  explicit so clearing run results cannot silently break a pinned calibration
  or the evidence referenced by a report.
- Use the explicit `mrm_quantification_method_result` as the source of truth for sample
  response assignment. Validate the calibration's internal method signature
  and check acquisition metadata against that table, including transitions and
  polarity. When reusing already extracted responses, verify their extraction
  signature against the method table, including response metric, processing, normalization,
  concentration basis, and units. Treat reporting-only edits as independent of
  calibration compatibility. Reject incompatible, unsupported, or ambiguous
  calibrations before processing when detectable. Represent missing or unfit
  target models explicitly and apply the configured hold/release policy. Never
  refit using QC or unknown samples to replace an unavailable calibration.
- Make result viewers navigate by recorded artifact and row IDs across runs.
  Link batch results to their calibration viewer so points and residuals remain
  accessible when the current batch has no calibrators. Show the selected
  calibration, its origin, and any hold reason in the viewer and report.

## 3. Connect tables by data kind and validate the receiving contract

Treat table wiring and input validation as separate decisions. When both
ends declare data kind `table`, accept the connection in the editor and graph
validator. This covers `features_result → table`,
`table → features_result`, and the peak-table round trip through the regex
filter. Apply the same rule to table-valued parameters. Under this rule, two
differently named specific table ports can also connect. The receiving
contract determines whether the resulting table can be used. Keep existing
compatibility rules for other data kinds.

At execution, resolve the incoming table and validate its actual schema
against the receiving operation's catalogue contract before invoking its
handler. Use the same input-validation path for canvas, CLI, MCP, schedule,
and inline or connected table parameters. A generic input can accept any
valid table. A specific input requires its declared columns and compatible
types, including nested element types and applicable nullability rules.
Respect optional columns and the receiving contract's policy on extra
columns. At minimum, accept equivalent schemas with a different column order
where consumers bind by name. Define permitted representations in the shared
validator and leave other conversions to explicit operations. Use Arrow
schema metadata for persisted tables and report known mismatches at design
time when available. Run authoritative validation on the resolved inputs even
when the producer advertises the expected semantic contract.

Treat binding as an operation-local view of the input. Preserve the source
artifact's ID, schema, and producer. A generic filter preserves table shape
and lineage in its output, while a typed consumer checks the columns and any
domain invariants it relies on. For example, the quantification consumer also
checks consistent calibration IDs and repeated model values per target. Report the failing node and port,
the source result, and missing columns or incompatible types. Stop that
operation before it publishes results.

Factor this work through the existing frontend port model, core workflow
validation, and shared runtime input resolution. Cover exact and generic
connections in both directions, structurally compatible differently named
tables, mismatched and missing columns, typed empty tables, failed table
parameter bindings, and the same diagnostics from CLI/MCP as from the app.

## 4. Admit and process incoming batches

Start with a drop directory and a structured batch manifest. The producer
publishes the manifest atomically after the acquisition files and required
companions are complete. Treat each supported directory-based acquisition as
one source dataset. Validate manifest paths against the configured inbox and
validate format-specific readiness before admission. Reuse the existing readers.

The manifest identifies the batch, source datasets, sample roles and injection
order, plus nominal concentrations, dilutions and internal-standard
concentrations where applicable. Convert it to the same branch assignment,
reference level, and preparation inputs used by the interactive nodes.
Resolve them against reader-provided analysis identities after import,
including files with multiple analyses. If the workflow uses regex
prefilters, validate that the assigned analyses agree with the selections.
Assignments must be deterministic. Missing, duplicate, or
ambiguous entries need a clear batch diagnostic. Use acquisition order for
carryover checks and persist that order in the audit record.

Use the existing project scheduler for periodic admission, with a durable inbox
ledger and the existing worker lifecycle for execution. Start with one batch at
a time per project. Specify the run-scoped binding for manifest and calibration
inputs before implementation. An empty inbox is an idle check. A claimed batch
records a stable batch key, source fingerprints, method and workflow revisions,
and calibration ID. Deduplicate unchanged deliveries and require an explicit
new revision or reprocessing request for changed data under a known batch key.
Reconcile claimed batches after service restart against execution and result
state. Bound retries to transient errors. Hold invalid or QC-blocked batches
with readable diagnostics.

Publish a single final report per successful batch revision and make recovery
idempotent if execution stops between result publication and ledger update.
Keep intermediate artifacts inspectable, and expose batch status, retries and
publication outcome through the app and shared command interfaces. Define
public CLI/MCP schemas and guidance in the semantic catalogue and use a shared
handler. Add a folder event trigger only if periodic polling fails the
acquisition latency requirement; it would use the same admission path.

## 5. Add compound identity, depiction, and reporting

- Add a typed compound registry keyed by a stable compound ID, with a link
  from each method target and its internal standard. Retain the supplied name,
  aliases, external identifiers when provided, original SMILES or InChI, and
  source/version provenance. Keep descriptive identities separate from measured
  transitions and method-specific target IDs. Resolve compound definitions
  during method preparation and reference an immutable compound revision in the
  outputs.
- Extend the existing Open Babel adapter usage to validate and normalize
  supplied structures. Store canonical isomeric SMILES, molecular formula,
  monoisotopic exact mass, InChI, InChIKey, optional xLogP, normalization status,
  and the tool version where available. Record missing, invalid, conflicting,
  or unsupported structures explicitly and allow name-only compounds when
  identity policy permits. Keep isotopic labels, charge, fragments, and supplied
  stereochemistry. Test the labeled internal standards with known input
  structures and masses. Keep computed molecular mass distinct from transition
  precursor or product m/z. See [Open Babel canonical SMILES](https://openbabel.org/docs/FileFormats/Canonical_SMILES_format.html).
- Reuse the shared structure SVG endpoint and viewer rendering pattern for
  analyte and internal-standard details. Cache by structure revision and render
  once per compound in reports. Store SVGs as separate report assets as needed,
  and keep it possible to review results when a depiction is unavailable.
  Use the compound revision from the completed run when regenerating reports.
  See [Open Babel 2D depiction](https://openbabel.org/docs/Depiction/depiction.html).
- Deliver a machine-readable result export and a human-readable batch report
  with concentrations and units, reportability, QC/blank/carryover findings,
  sample and calibration provenance, and a compound appendix with structures
  and descriptors. Include references to raw results and peak evidence.

## 6. Viewer design and implementation

| Result opened | What the viewer shows | Related data |
| --- | --- | --- |
| `calibration_result` or `calibration_models_result` | One **Calibration** view, with the fit, residuals, and model summary across the top and the reference points/QC table below. Preserve compound filtering, plot-to-row selection, copyable text, peak sparklines, and the peak detail modal. | Resolve sibling observations and model artifacts from the same producer and run, and verify their shared calibration identity. The method remains the separate `mrm_quantification_method_result`. |
| `quantification_result` produced by **MRM quantification** | The current **Results** layout as a standalone view. Include response/concentration plots and filters, result rows and flags, EIC sparklines, and peak details. A tab bar is unnecessary for this single view. | Read the selected quantification result. Use recorded model limits and any per-row scales needed for plot overlays. Link to the exact calibration viewer for fit and point inspection. |
| Existing combined-operation results | The established **Calibration** and **Results** tabs, rendered from the existing combined-operation artifacts. | Use the original data contract for the combined operation so saved projects retain their current inspection experience. |

Implementation in `frontend/src/plugins/mass-spec`:

1. Extract the calibration and results panels from
   [`QuantifySamplesViewer.tsx`](../frontend/src/plugins/mass-spec/QuantifySamplesViewer.tsx).
   Share the table, plot and peak-detail components, and preserve the existing
   two-panel composition for the combined operation. Give each new panel a
   data loader suited to its input contract. Use typed artifact provenance to
   select the composition for `quantification_result`, since both operations
   publish that contract.
2. Register both new calibration contracts against the shared Calibration
   viewer with their entry points and `plugin.manifest.json`, following
   the existing
   [`quantificationCalibrationModelsResults`](../frontend/src/plugins/mass-spec/viewers/quantificationCalibrationModelsResults/index.ts)
   and [`quantificationTableResults`](../frontend/src/plugins/mass-spec/viewers/quantificationTableResults/index.ts)
   registration pattern. Update the existing quantification entry point to
   route by artifact provenance and verify all registrations in the packaged
   frontend manifest.
3. Give each calibration pair one identity, including imported calibrations.
   Resolve both exact results by ID. The Results view
   should fetch only sample rows and any linked calibration fields needed for
   overlays. Fetch calibration rows when the Calibration view opens. If the
   table fails validation, show a
   specific diagnostic. Use the original result and stable row keys for
   plot-to-row navigation, evidence and export.
4. Page and filter table data through result queries. Request only columns
   needed for the active view and use bounded EIC previews for sparklines.
   Fetch full-resolution traces on demand for the selected peak and preserve
   its integration boundaries. Verify that navigation and filtering work
   beyond the first page. Reuse the same compound identity display in both
   viewers and load structures on demand.
5. Extend [the existing viewer test](../frontend/src/plugins/mass-spec/QuantifySamplesViewer.test.tsx)
   to cover opening either calibration table, exact fit selection across
   repeated runs/imports, missing linked artifacts, Results-only behavior for
   the new operation, and the combined viewer for existing results.
   In the packaged app, open each contract, filter, click a plot point to
   select its row, inspect EICs, and follow the batch's calibration link.

## 7. Data files, correctness checks, and performance

The following local development files were present under
`E:\example_files\raw_vendor_files\sciex\` when this plan was revised.
Use the shared `streamfind.data` checkout for supported datasets when present,
or pass the verified development data root explicitly. Keep each WIFF beside
its matching `.wiff.scan`. Track fixture recipes and expected checks in the
repository and keep vendor data and generated projects out of it.

| Input files relative to the data root | Validation use |
| --- | --- |
| `250124_Mix1.wiff` and `250124_Mix1.wiff.scan` | Primary end-to-end fixture. Diclofenac and sulfamethoxazole, their D4 internal standards, multiple analyses and calibration levels, QCs and unknowns. Keep the existing assignments and exclusions, and select Wagner for diclofenac and linear for sulfamethoxazole. Use the same input peak data to compare direct, regex-prefiltered, and stored-calibration runs. |
| `201023_Pac.wiff` and `201023_Pac.wiff.scan` | Paclitaxel without internal-standard normalization. Check raw-response calibration, qualifier matching, back-calculation and dilution. Use the Pac method and its own assignments. |
| `as_mzML/201023_Pac (2)..mzML` | Paired Pac export used by the existing SCIEX MRM reader parity check. Compare the matching chromatogram headers and traces as input evidence for that sample. Validate concentrations separately. |
| `201209_MM_2.wiff` and `201209_MM_2.wiff.scan` | Secondary no-internal-standard fixture for ifosfamide. Reuse its own method to check transition selection and the matrix of result statuses. |
| `220511_Nitrosamine_M220426_M220503_Vierlinden.wiff` and `220511_Nitrosamine_M220426_M220503_Vierlinden.wiff.scan` | Additional multi-analysis intake and throughput fixture. Use its own verified assignments and method if checking concentrations. |

### 7.1 Repeatable correctness runs

- Start with the tracked
  [Mix1 development workflow](../scripts/dev/workflows/resources/quantification-sciex-mix1.workflow.json)
  and existing [MRM demo](../cpp/plugins/mass_spec/resources/workflows/mrm-reusable-calibration.json)
  for transition, assignment and peak-finding settings. Capture the current
  combined operation as the parity baseline using the same model parameters
  and data. For Pac and the additional WIFFs, review the
  [SCIEX fixture script](../scripts/dev/cpp/test-quantification-sciex-fixtures.ps1),
  [alternative fixture script](../scripts/dev/cpp/test-quantification-sciex-alternative-fixtures.ps1),
  and [MRM reader parity script](../scripts/dev/cpp/verify-sciex-mrm-parity.ps1).
  Check their current invocation through `sfdev script info` before using or
  adapting them. Use a tracked development fixture recipe for the new canvas
  and keep the original workflow available as the reference run.
- Compare results by acquisition, analysis, target, sample role and selected
  transition. Compare the selected peak IDs, RT bounds, areas/heights,
  internal-standard and qualifier ratios, point inclusion, model family and
  coefficients, residuals, calculated/final concentrations, and statuses.
  Record exact matches for labels and identifiers and documented absolute and
  relative tolerances for numeric fields. Check nominal calibrator/QC values
  and a hand-calculated normalization and dilution case independently of
  parity. Baseline agreement establishes that the refactor preserves behavior.
- Run Mix1 with both a direct and a regex-filtered peak path, then repeat with
  the exact calibration loaded after reopen, from disk, and from another
  project. Use a sample-only assignment subset with no calibrators to prove no
  fit runs in that path. Test missing calibration rows, inconsistent IDs or
  repeated model fields, incompatible
  peak schemas, excluded analyses, and missing peaks. Run Pac as a separate
  assay with its own calibration. Use small synthetic native fixtures for
  deterministic edge cases in the calibration and quantification contracts.
- Validate Open Babel output using documented structure records for Mix1's
  analytes and the two D4 standards supplied with the method or verified
  reference records. Record source and structure revision, and compare the
  normalized identity, isotope labels, expected formula/mass, and depiction.
  Treat these structure records as fixture inputs distinct from the WIFFs.

### 7.2 Performance runs

- Benchmark the existing combined workflow, the new same-file direct and
  regex-filtered canvases, and the sample-only path with stored calibration.
  Use the same packaged build environment, machine, data, and comparable
  settings. Separate first executions from reruns that reuse cached results
  or warm filesystem data. Run repeated trials and record elapsed time for
  import, chromatogram loading, peak finding, each optional filter, fit, apply,
  and publication. Record peak worker memory, processed rows, artifact sizes,
  and the result IDs. Verify peak finding executes once and the stored
  calibration path performs no model fitting.
- Measure both viewers with Mix1 and a larger repeatable Arrow result made
  from fixture rows with distinct analysis IDs. Record time to first useful
  plot/table, query count and bytes, and time to filter or open an individual
  peak. Include deep pages and verify Results opens without fetching the
  calibration point table. Track peak-trace detail separately from initial
  rendering. Establish baseline timings and agree on regression tolerances
  before using them as acceptance gates.
- Use `sfdev` for focused CTest, frontend viewer checks, package and browser
  validation. Build the package from the worktree root and run the packaged app
  and service from `.worktrees\mass-spec-expansion\tmp\packaged_build`. For
  file-backed workflow runs, verify that port `8791` is free, then start the
  service with that package's
  `bin\streamfind.exe service start --port 8791`, and verify that the listener
  at `http://127.0.0.1:8791` belongs to the worktree package. Use the same
  package CLI to stop the service after validation and verify that it released
  the port. Put disposable projects and calibration exports under
  `tmp/projects/` and logs and performance summaries under `tmp/logs/`.
  Record the checkout and build, data paths and input checksums, method/settings,
  cache state, run count, and output result IDs alongside the measurements.

## Delivery order and acceptance

- [ ] **A. Baseline and contracts.** Capture current Mix1 outputs and a
  no-internal-standard fixture from a supported dataset. Map model and response
  fields, confirm typed stored-result binding, retention and cross-project
  transfer options, and register the operation parameter and artifact schemas.
  Implement table-kind wiring, shared receiving-schema validation and the
  schema-preserving regex filter. Verify `features_result` and
  `chromatogram_peaks_result` round trips through a generic output, including
  a zero-row result and a schema mismatch. Cover both concentration bases and
  separate declared and fitted limits. Register the compact MRM method
  parameter and its defaults alongside the existing method contract.
- [ ] **B. Split one WIFF and reuse calibration.** Import Mix1 once, load
  chromatograms, and find peaks once. Verify the direct connections select
  only the analyses assigned to each node and give equivalent results to
  the optional regex connections for the same assigned injections. Check
  unassigned and excluded analyses, empty assignments, unknown names, and
  assigned injections with no detected peaks. Check that QC rows do not
  enter the fit. Verify that parameters edited on
  each node and the equivalent manifest values resolve to the same assignments.
  Use Wagner for diclofenac and linear for sulfamethoxazole. Compare results for
  the same sample analyses using the connected observation/model tables, the
  exact stored pair after project reopen, a disk bundle, and a calibration transferred
  from a separate project. Verify the existing workflow and new demo both run,
  and that the sample branch uses inherited transitions with no calibrants.
  Verify the paired-table calibration viewer and the standalone Results viewer.
  Check the original injection
  ordering across the split, retained calibration evidence in the viewer,
  numerical parity for supported model families, and clear failures for
  incompatible channels, incomplete or mixed bundles, missing fits, invalid
  inverses, and unsupported artifact versions. Record the baseline and split
  correctness and performance checks from section 7 before advancing.
- [ ] **C. Automate intake and reporting.** Run file-drop acceptance on the
  packaged service through the public workflow path. Include a partial transfer,
  duplicate delivery, ambiguous assignment, QC hold, retry after interruption,
  and a calibration change during processing. Verify one logical result and
  report per completed batch revision, and that retries reuse the pinned
  calibration. Exercise both a multi-analysis vendor file and a complete
  directory-based acquisition if a supported fixture is available.
- [ ] **D. Enrich chemistry and finish the demo.** Validate analyte and labeled
  internal-standard descriptors, missing and contradictory structure inputs,
  and unchanged quantification for equivalent reporting-only metadata edits.
  Verify depiction and export in the packaged app, and exercise the complete
  unattended workflow with a repeatable manifest fixture and operator guide.

The first implementation slice covers generic table connections and the regex
operation in A, followed by the assignment-based single-WIFF canvas,
equivalence with optional regex prefilters, the connected calibration tables,
and same-project stored-result reuse in B.

### Acceptance progress — 2026-12-04

The checked items below record work verified in the packaged service on port
`8791`. The A and B headings remain open because their uncompleted acceptance
criteria are still required.

Latest A/B evidence from the packaged Mix1 reuse run and focused contracts:

- The 12-operation Mix1 workflow completed in 331.087 seconds. Its 64 sample
  rows matched across combined, direct, and regex paths. Closing and reattaching
  the project preserved the published calibration results and all 64 direct
  quantification rows.
- Loading the saved three-table calibration in a separate project completed in
  308.956 seconds and reproduced all 64 rows. A tampered method-file checksum
  was rejected after 97.614 seconds; a different method was rejected after
  313.592 seconds.
- The five focused native contracts passed: assignment/method validation,
  calibration fitting and inversion, typed Arrow result binding, table schema
  validation, and workflow result catalogue/project-database separation. The
  calibration contract covers linear, linear-through-zero, mean response
  factor, quadratic, power, Wagner, and Hill fit/predict/inverse behavior.
  Table binding covers typed zero-row tables, schema order, optional columns,
  and missing, incompatible, or wrongly nullable required columns. Assignment
  validation covers empty assignments, duplicate assignments, blank analysis
  names, and invalid concentrations.
- The focused calibration/quantification viewer frontend test passed (2/2).
  It now asserts both dilution-only axis labels for a no-internal-standard
  calibration and internal-standard-corrected concentration, response-ratio,
  and residual labels for an internal-standard calibration. This is
  component-level evidence; packaged-app viewer navigation has not yet been
  inspected.
- The standalone packaged bundle-contract check passed for valid load,
  unsupported version, incomplete file manifest, a manifest ID mismatch,
  observations mixed from a different calibration while carrying a valid file
  checksum, and a bad checksum. It verifies the load operation publishes the
  method, observation, and model tables for a valid bundle.
- The latest instrumented provenance report is
  `tmp/logs/mrm-calibration-reuse-f2c932ac8a.json`. It records input/package
  hashes, result IDs, row counts, workflow and operation elapsed times, and
  cache-hit telemetry. The primary project already had published results at
  test start, but the four measured runs reported no cache hits among successful
  operations. This is operation-level timing evidence, not the required fresh
  versus cached comparison; peak worker memory and viewer timings are also
  missing.

- [x] Table ports and table parameters connect by data kind, with receiving
  schemas checked at execution. The regex row filter preserves table shape.
- [x] Packaged Mix1 workflow matched 64 assigned sample rows across the
  combined, direct, and regex-filtered paths. Calibration fitted diclofenac
  with Wagner and sulfamethoxazol with linear regression.
- [x] No-internal-standard workflow completed with 7 models, 35 calibration
  observations, and 21 quantification rows. Its calibration bundle loaded into
  a separate project and reproduced all 21 compared rows. Checksum corruption
  and a method mismatch were rejected.
- [x] Six open projects were run. The 12-operation shared-branches workflow
  completed with 28 published results. The no-internal-standard workflow
  completed with 62 results after its save path was changed to a fresh
  temporary directory. The 5-operation reload workflow completed with 22
  results. The 20-operation NTA workflow completed with 42 results. The
  zero-operation project completed as a no-op.
- [x] The bundle validation project failed at quantification because its MRM
  method intentionally differed from the calibration method. This confirms
  the method-compatibility rejection path. Its 46 published intermediate
  results are expected for that negative test.
- [x] MRM operations now take the acquisition `analyses_result` alongside the
  peak table, and reject unknown or ambiguous assigned analysis names before
  peak matching. The focused validation contract accepts known analysis names
  independently of peak rows and rejects unknown and duplicate metadata names;
  packaged direct, filtered, and separate-project workflows all include the
  metadata connection.
- [ ] Complete the performance record with fresh and cached repeat runs and
  operation-level cache status. The latest report has input checksums, package
  identity, result IDs, four workflow timings, and operation timings, but uses
  a project with prior published results, records no cache hits, and lacks
  peak-memory and viewer timings.
- [ ] Finish A by verifying actual `features_result` and
  `chromatogram_peaks_result` through generic output round trips, including
  zero-row results. Generic typed zero-row binding, schema mismatch/nullability
  diagnostics, assignment structure corner cases, and model fit/inverse edge
  cases now pass focused contracts; verify the domain-result cases and
  concentration-basis examples together.
- [ ] Finish B with workflow-level numerical parity across the supported model
  matrix; empty, unknown, unassigned, excluded, and no-peak analysis cases; QC
  fit exclusion; absent fits; incompatible channels; and packaged-app viewer
  navigation. Same-project reopen and valid separate-project disk reuse now
  pass; invalid model inverses, unsupported bundle versions, incomplete and
  mixed calibration bundles, checksum failures, and method-signature failures
  are verified.
- [ ] Complete C file-drop admission, duplicate and partial delivery handling,
  QC holds, interruption and retry behavior, calibration pinning, and batch
  reports through the public workflow path.
- [ ] Complete D compound structure validation, descriptor checks, reporting
  exports, depiction in the packaged app, and a repeatable unattended workflow
  with its operator guide.

## Implementation checkpoint — 2026-12-02

The new split workflow has been exercised against
`E:\example_files\raw_vendor_files\sciex\250124_Mix1.wiff` in the packaged
worktree service on port `8791`. The validation project is
`tmp/projects/mrm-shared-branches-52ae44964c.sf`.

- One shared import, chromatogram load, and peak-finding path fed the old
  combined operation and the new direct and regex-filtered calibration and
  quantification paths. The validated graph contained 11 workflow operations;
  peak finding ran once.
- The new calibration nodes fitted diclofenac with Wagner and
  sulfamethoxazole with linear regression, both with successful fit status.
- The 64 unknown/blank rows from the new direct quantification node matched
  the old combined node, and the 64 rows from the regex-filtered branch matched
  the direct branch exactly for the compared result fields.
- The new save and load operations wrote a calibration bundle under
  `tmp/projects/mrm-calibration-bundle-52ae44964c/`. Quantification using the
  loaded tables produced 64 rows identical to the new direct quantification
  node (`0` differing rows).
- The packaged app is left open on the Mix1 workflow at `http://127.0.0.1:8791`
  for inspection.

This checkpoint verifies the new operations and same-project disk-bundle
round-trip. It does not complete acceptance A or B: no-internal-standard input,
cross-project calibration transfer, reopen/reload persistence, edge cases,
full viewer inspection, and the listed incompatibility/error paths still need
separate validation. Intake automation and chemistry enrichment remain later
phases C and D.

## 2026-12-04 implementation and workflow checks

The connected and disk workflows now bind each model to the effective method
and the calibration's default transition tolerance. A disk bundle uses three
separate Arrow tables and a versioned integrity manifest. Regenerate earlier
bundles with the current save operation. The calibration viewer selects outputs
from the same run and verifies their calibration ID.

Phases A and B remain open until the full fixture matrix is checked, including
project close/reopen persistence, model-family parity, the remaining edge
cases, packaged viewer navigation, and recorded performance. Phases C and D
remain open for batch intake, reports, and compound identity.

The refreshed package passed 58 native checks and 130 frontend tests. The
service on port `8791` listed all eight demos and resolved the bundled
Statistics CSV. The packaged CLI rejected a stale connection edit without
changing the graph. The NTA workflow generator saved and validated its
20-operation graph through MCP. The no-internal-standard MRM demo published
seven models, 35 calibration observations, and 21 quantification rows.

Mix1 produced 64 matching sample rows across the combined, direct, and regex
paths. Both split calibration nodes fitted diclofenac with Wagner and
sulfamethoxazol with linear regression. The no-internal-standard bundle was
loaded in a separate project and reproduced all 21 compared rows. Changing the
bundle checksum or substituting a height-based method for the fitted area-based
method was rejected.

On 2026-12-04, all six projects then open in the packaged app were run. The
shared-branches, no-internal-standard, reload, and NTA workflows completed.
The no-internal-standard project's existing bundle destination prevented its
first rerun, so that disposable workflow was updated to write to a fresh
directory and rerun successfully. The bundle mismatch project failed at the
expected method-signature check. The empty project completed as a no-op. The
service returned to a healthy idle state. These runs verified workflow
execution, not the remaining performance, edge-case, viewer, unattended intake,
or chemistry acceptance criteria listed above.
