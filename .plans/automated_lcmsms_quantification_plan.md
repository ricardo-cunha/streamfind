# Automated LC–MS/MS quantification

Status: active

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

The same sample quantification branch accepts the calibration table and models
from a side branch of the same acquisition, stored results, a disk bundle, or
a separate project. The branch inherits the configured MRM method from that
pair and can process QC, blanks, and unknowns in a new acquisition. The
existing quantification operations and their workflow remain available.
Compound records add structures and descriptors for analytes and internal
standards to results and reports.

## Starting point in this checkout

- The [MRM workflow demo](../cpp/plugins/mass_spec/resources/workflows/mrm-quantification.json)
  reads acquisition files, loads chromatograms, finds peaks, and connects
  `mass_spec.set_quantification_plan` to `mass_spec.quantify`. The plan node
  validates project-specific assignments against `analysesTable`.
- `mass_spec.quantify` already has internal response-extraction, fitting, and
  model-application stages, but the operation runs all three. It publishes
  `quantificationTable` and `quantificationCalibrationModelsTable`; calibration
  points are assembled internally and their diagnostics are attached to results.
  The current viewer discovers the two tables as sibling artifacts.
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
- Table-port compatibility currently permits `anyTable` in either direction
  when both ports use the `table` data kind. Other table-port pairings compare
  semantic contract IDs. Table parameters have separate matching rules. The
  new graph needs a shared validation path for actual tables received through
  these connections.

## 1. Proposed canvas for one WIFF file

Read the WIFF and its companion files once for metadata. **Load chromatograms**
uses the analyses and chromatogram headers to publish `chromatogramsTable`.
**Find chromatogram peaks** consumes it and publishes `chromatogramPeaksTable`.
Connect that table directly to both MRM nodes for the simplest canvas. Each
node's `analysesAssignment` table parameter selects the named analyses and
targets it processes. Keep **Regex filter table rows** as an optional node on
either branch and as a separate generic table operation.

```mermaid
flowchart TD
    Read["Read mass spec files"] -->|Analyses and chromatogram headers| Load["Load chromatograms"]
    Load -->|chromatogramsTable| Peaks["Find chromatogram peaks"]
    Peaks -->|chromatogramPeaksTable| Fit["MRM calibration"]
    Peaks -->|chromatogramPeaksTable| Quantify["MRM quantification"]
    Fit -->|calibrationTable| Quantify
    Fit -->|calibrationModelsTable| Quantify
    Quantify --> Results["quantificationTable"]
```

For a batch of new sample chromatograms, the same read → load → find peaks
chain feeds **MRM quantification**. **Load calibration** supplies its other
two inputs. Include a sample filter when the input contains injections that
should be omitted.

| Canvas node | Editable parameters | Connected data and published results |
| --- | --- | --- |
| Read mass spec files → Load chromatograms → Find chromatogram peaks | Source paths, chromatogram selection, and peak finding settings on their existing nodes | Reads metadata, loads points, and detects and integrates peaks once before the split. Publishes one shared `chromatogramPeaksTable`. |
| Regex filter table rows (optional) | String column, inclusion and exclusion regex rules, case option | Takes a generic table and returns a generic table with the selected rows and the same column schema. Set the column to `analysis` when filtering peak rows. |
| MRM calibration | Method table, reference analysis assignment table, fit and QC settings | Selects assigned reference analyses from the incoming peak table, assigns responses to method targets, fits models, and evaluates QC. Publishes `calibrationTable` and `calibrationModelsTable`. |
| MRM quantification | Sample analysis assignment table, preparation defaults and overrides, sample-run QC and release settings | Selects assigned sample analyses from the incoming peak table, inherits the method from the two calibration tables, applies the models, and publishes a fresh `quantificationTable`. |
| Load calibration | Source and exact calibration selection | Resolves a stored calibration or loads its disk bundle and outputs the same two typed tables as MRM calibration. |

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

1. Edit the compact MRM method table directly in **MRM calibration**, using
   the transition fields described in section 1.5. Enter the analyte and
   internal-standard targets once. Keep fit settings on analyte rows.
2. Enter known concentrations in a second table parameter keyed by standard or
   QC level and target, with explicit per-injection overrides where needed.
   One shared level definition can serve replicate injections. Resolve dilution,
   internal-standard concentration, and any target exclusions before fitting.
3. Use the existing response extraction logic on the connected peak rows.
   Record upstream peak-processing provenance with the method snapshot.
   Fit only eligible calibrator observations. Check fit
   status, range, and calibration-point diagnostics, then back-calculate the
   designated QCs and record calibration acceptance.
4. Publish two outputs. `calibrationTable` holds the reference observations,
   calibration QC and peak evidence. `calibrationModelsTable` holds fitted
   coefficients, limits, and acceptance states. Bind both to the same immutable
   calibration identity and persist the method snapshot with the pair.
   A failed fit or QC remains inspectable with its acceptance status.

### 1.3 What happens in sample quantification

1. Receive both calibration tables from the fit or load node. Validate that
   they belong to the same calibration and read the frozen method settings
   before assigning peaks. Check that the input peak-processing recipe is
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
4. Publish `quantificationTable` with sample results, QC and blank outcomes,
   peak evidence, and the exact calibration identity. If the calibration cannot
   be released, publish a hold diagnostic and skip concentration calculation.
   Reporting can consume the results and provenance in a later node.

### 1.4 Keep plan inputs on their owning nodes

Reuse existing table parameter editors and validation directly on the two new
MRM nodes. Keep `mass_spec.set_quantification_plan`, `mass_spec.quantify`,
the standalone chromatogram and peak nodes, and their existing contracts.
Add the simplified workflow as a separate demo. Share the existing
response selection, fitting, and inversion routines across the operations.
Preserve peak and EIC inspection in the new outputs.

### 1.5 Compact MRM method parameter

Give the new **MRM calibration** node its own MRM-specific table parameter
schema. Use the transition fields already present in `chromatogramsTable`
and carried through to the connected `chromatogramPeaksTable`. The peak
table is sufficient for matching, so there is no additional required input
edge from the chromatogram points. Keep the existing method schema for the
existing general-purpose quantification nodes.

| Editable in the new method | Purpose |
| --- | --- |
| Target ID and role | Identify an analyte or internal standard and link an analyte to its assigned internal-standard target, when used. The link determines whether response-ratio normalization is used. |
| Quantifier Q1 and Q3, optional qualifier Q1 and Q3 | Select observed MRM transitions by `precursor_mz` and `product_mz`. Use a shared m/z tolerance setting by default, with a specific override only when the method requires one. |
| Polarity and expected retention window, where needed | Disambiguate transitions and choose eligible peaks. Use known `polarity` and the peak retention-time axis. Keep the expected window optional and distinguish it from the observed RT. |
| Response and curve settings | Keep area or height, concentration unit, model, and any non-default fit settings that control the result. Put weighting, intercept, limits, replicate policy, and qualifier-ratio acceptance in advanced settings with explicit defaults. Internal-standard targets have no fit settings. |

Offer a picker populated from observed transition pairs on the connected result
when available, with direct Q1/Q3 entry for authoring before data arrives.
Use signal and chromatogram type to recognize MRM/SRM from the incoming rows.
Keep detector/vendor, signal type, chromatogram type, wavelength, collision
energy, channel labels, local chromatogram indices, raw-file details, and
chemical descriptors out of the editable method table. They can still be
shown as observed evidence or resolved from a separate compound record.
Where Q1/Q3, polarity and retention criteria leave multiple eligible channels,
report the ambiguity. If an assay genuinely requires a channel discriminator,
allow deliberate selection from observed channels in an advanced control and
record its matching rule. Persist portable matching rules in the calibration
snapshot and keep source-local indices as result provenance.

Keep sample roles, calibration levels, nominal concentrations, dilution, and
internal-standard spike concentrations in `analysesAssignment`. The new
**MRM quantification** node receives the compact method through the calibration
snapshot and needs only the applicable sample assignments and batch settings.
Build and validate the compact method once at the new node boundary and reuse
the current response-selection and model code. Validate Mix1 and Pac with the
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

- Expose `calibrationTable` and `calibrationModelsTable` as two typed ports
  for one immutable, versioned calibration. Store the method snapshot and QC
  evidence with the pair, using result metadata or catalogue-defined data that
  travels with the tables. The points table records the observations, fit
  inclusion and exclusions, and residuals. The model table supplies the
  coefficients and bounds used to calculate concentrations. Record producer and
  workflow revision, source batch and response IDs, method compatibility
  signature, coefficient semantics, response and concentration bases, and
  per-target acceptance. Keep large EIC payloads in response artifacts and
  reference their original rows. The sample branch produces its own
  `quantificationTable` as a new result.
- Resolve the same pair through two typed edges from the side
  branch, exact published result IDs in the same project, a selected fit
  from a separate project, or a disk bundle. For disk and cross-project reuse,
  transfer both typed tables and the method snapshot together with a manifest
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
- Use the inherited method as the source of truth for sample response assignment.
  Validate the calibration's internal method signature and check acquisition
  metadata against the snapshot, including transitions and polarity. When
  reusing already extracted responses, verify their extraction signature
  against the snapshot, including response metric, processing, normalization,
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
validator. This covers `featuresTable → anyTable`,
`anyTable → featuresTable`, and the peak-table round trip through the regex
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
domain invariants it relies on. For example, the calibration consumer also
checks that the pair came from the same fit. Report the failing node and port,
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
| `calibrationTable` or `calibrationModelsTable` | One **Calibration** view, with the fit, residuals, and models across the top and the reference points/QC table below. Preserve compound filtering, plot-to-row selection, copyable text, peak sparklines, and the peak detail modal. | Resolve the exact model and observations pair from either result. Show the fit identity, settings and QC outcomes. |
| `quantificationTable` produced by **MRM quantification** | The current **Results** layout as a standalone view. Include response/concentration plots and filters, result rows and flags, EIC sparklines, and peak details. A tab bar is unnecessary for this single view. | Read the selected quantification result. Use recorded model limits and any per-row scales needed for plot overlays. Link to the exact calibration viewer for fit and point inspection. |
| Existing combined-operation results | The established **Calibration** and **Results** tabs, rendered from the existing combined-operation artifacts. | Use the original data contract for the combined operation so saved projects retain their current inspection experience. |

Implementation in `frontend/src/plugins/mass-spec`:

1. Extract the calibration and results panels from
   [`QuantifySamplesViewer.tsx`](../frontend/src/plugins/mass-spec/QuantifySamplesViewer.tsx).
   Share the table, plot and peak-detail components, and preserve the existing
   two-panel composition for the combined operation. Give each new panel a
   data loader suited to its input contract. Use typed artifact provenance to
   select the composition for `quantificationTable`, since both operations
   publish that contract.
2. Register both new calibration contracts against the shared Calibration
   viewer with separate entry points and `plugin.manifest.json` files, following
   the existing
   [`quantificationCalibrationModelsResults`](../frontend/src/plugins/mass-spec/viewers/quantificationCalibrationModelsResults/index.ts)
   and [`quantificationTableResults`](../frontend/src/plugins/mass-spec/viewers/quantificationTableResults/index.ts)
   registration pattern. Update the existing quantification entry point to
   route by artifact provenance and verify all registrations in the packaged
   frontend manifest.
3. Give the two calibration outputs a shared calibration identity and exact
   result references discoverable from either artifact, including imported
   calibrations. Resolve that pair from published results by ID. The Results
   view should fetch only the sample rows and any linked model fields needed
   for overlays. Fetch calibration point rows when the calibration view opens.
   If a referenced artifact is missing or the pair fails validation, show a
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
  and existing [MRM demo](../cpp/plugins/mass_spec/resources/workflows/mrm-quantification.json)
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
  fit runs in that path. Test missing or mixed calibration pairs, incompatible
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
  schema-preserving regex filter. Verify `featuresTable` and
  `chromatogramPeaksTable` round trips through a generic output, including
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
  the same sample analyses using the connected table pair, the exact stored
  pair after project reopen, a disk bundle, and a calibration transferred
  from a separate project. Verify the existing workflow and new demo both run,
  and that the sample branch uses inherited transitions with no calibrants.
  Verify the paired calibration viewer and the standalone Results viewer.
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
equivalence with optional regex prefilters, the connected calibration pair,
and same-project stored-result reuse in B.
