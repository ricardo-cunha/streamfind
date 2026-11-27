# Reader metadata parity and mzML verification plan

Status: active
Owner: streamfind mass-spec readers

Implementation starts with the contract inventory and independent mzML
decoder. Do not begin by broadening every vendor parser at once. Complete the
phases in order, update this document with evidence and completion notes, and
keep the corpus manifest beside this plan.

## Objective

Complete the generic reader outputs for every supported source format. For each
acquisition collect its summary, spectrum headers and arrays, chromatogram
headers and arrays, and compare them with a corresponding mzML export where
available. Preserve native-only information where mzML cannot represent it.
Use this work to identify and fix concrete parser and publication gaps.

Start with mzML as the independent reference implementation, then SCIEX TOF
isolation metadata and Agilent MassHunter triple quadrupole MRM. The latter
has 95 positive/negative vendor acquisitions recorded in the corpus manifest
without local mzML exports. Generate paired exports with MSConvert when needed.

## Scope

In scope:

- The generic spectrum, chromatogram, analysis-catalogue, and binary-array
  reader contracts.
- All currently supported specific readers under
  `cpp/plugins/mass_spec/src/readers/`.
- SCIEX WIFF TOF DDA, SCIEX WIFF MRM, mzML, and every other active reader
  registered in the reader factory.
- Native-to-mzML comparison using corresponding files converted with
  ProteoWizard MSConvert.
- Correct parsing and propagation of precursor m/z, isolation-window center,
  lower and upper bounds, MS level, polarity, retention time, collision energy,
  scan/index identifiers, array lengths, and chromatogram metadata.
- Contract tests and disposable data-backed verification scripts.

The migrated reader-expansion requirements below are part of this plan's
contract. They are not a second reader roadmap:

- Readers remain native, lazy, filename-independent, and processing-level
  preserving. The reader layer does not add runtime conversion, vendor SDK
  calls, external-reader fallback, or implicit centroiding.
- Every file exposes deterministic zero-based `analysis_index` values,
  lightweight headers, on-demand binary arrays, chromatogram metadata, and
  explicit bounds and errors.
- Persisted operations bind source files and selected analyses through typed
  inputs and artifact contracts. Reopening a project must reproduce the same
  analysis selection and artifact schema.
- Public operation columns remain aligned with the generic reader and semantic
  table contracts; reader-specific extensions must be explicit and documented.

## Current implementation baseline

The active reader set includes mzML, mzXML, Agilent MassHunter and ChemStation,
SCIEX WIFF, Bruker TSF and BAF, Thermo RAW, and the supported Shimadzu text
chromatogram/spectrum paths. Recent implementation work already covers parts
of the following baseline and must be verified rather than reimplemented:

- SCIEX has multi-analysis cataloguing, TOF metadata, MRM/SRM chromatograms,
  and native payload decoding; native isolation-window coverage still needs
  corpus-level verification and any missing method-layout variants.
- Thermo has scan metadata extraction, profile/centroid record selection,
  precursor/isolation fields, and TIC/BPC chromatograms; lazy decoding and
  malformed-container coverage remain to be audited.
- Bruker has TSF/BAF calibration selection, DataAnalysis recalibration,
  BAF mass correction, and all traces from `chromatography-data.sqlite`;
  calibration and chromatogram behavior still needs data-backed parity and
  reopen validation.
- mzML and text chromatogram readers already expose lazy or shared
  chromatogram metadata paths; their field coverage and unit/time semantics
  must be included in the same matrix.
- Agilent and ChemStation expose native UV/DAD traces; MassHunter IMS and
  other specialized paths require explicit support status in the matrix.

The remaining expansion work is therefore inspection, contract completion,
negative-path coverage, corpus verification, and operation/package validation.
Do not reopen an alternative backend or add a compatibility path to fill a
reader gap.

Out of scope:

- Changes to third-party code under `cpp/vendor/`.
- Treating mzML as authoritative when it drops vendor-specific information.
- Replacing profile data with a weighted-average centroiding algorithm.
- Changing workflow semantics or MetFrag matching rules except where a reader
  contract bug directly causes incorrect input data.

## Design decisions to preserve

- Keep one generic reader API and one owning implementation path per format;
  do not add compatibility shims or duplicate readers.
- Keep native raw/profile data available to callers that request it.
- Apply centroiding only at the explicit extraction boundary used by MS1/MS2
  feature loading, using apex/top-trace selection rather than weighted
  averaging.
- Represent isolation windows as explicit metadata with center, lower bound,
  upper bound, and provenance. Do not infer a symmetric window when native
  bounds are available.
- Distinguish the instrument isolation window from an operation’s target
  matching tolerance. A workflow parameter such as `isolation_window` must be
  documented as either full width or half-width and must not silently replace
  native scan metadata.

## Development corpus and files to gather

[File inventory](reader_parity_corpus.txt) lists local candidates by directory.
Each filename belongs to the preceding bracketed directory. A .D entry means
the entire acquisition directory. Keep WIFF and its adjacent .wiff.scan file
together. Inventory scope includes MS acquisition containers, recognized XML
exports, Shimadzu text exports and shared example tables. Copies in the managed
data checkout, sibling checkout and E-drive mirror have separate locations.
These are discovered paths. Confirm identity by acquisition metadata before
using a pair as a numerical reference.

| Start with these local runs | Gather or establish before closing coverage |
| --- | --- |
| Bruker BAF: both ACC1_25777 runs under raw_vendor_files/bruker, with profile and centroided XML. TSF: the 31 acquisitions and 31 XML exports in ms_merck/More Data OLED Routine for Ricardo. | Obtain the reported 2020 Impact runs 14151_2, 14327_1 and 14329_3 with complete .d directories, calibration state, matched mzML and calibrant reference masses. Those identifiers were absent from the inventory. For one UV/pressure run obtain the instrument-exported time/value tables with units for channels omitted by MSConvert. |
| SCIEX: raw_vendor_files/sciex/tof/220104_1_1.wiff, its scan sidecar and both XML exports. Use the root WIFF collection and both export folders for multi-sample MRM. | Obtain the source-sample-to-export map, acquisition method and conversion logs. Identify the Kooperationslabor 2022–2024 Diclofenac-D4 DDA controls and a known SWATH run with independently documented windows. Request raw pairs and unpicked mzML for any controls that cannot be identified locally. |
| Thermo: 210705_mix1_1_01.raw and the 12 RAW files under thermo/others, with profile and centroid export folders. | Recover converter options and a vendor scan report for a run with both profile and centroid records and a known precursor window. |
| Agilent MassHunter: 020_Aceton_Uracil_Mix1_01-r001.d, wastewater runs and the ion_mobility/calibrant.d acquisition. ChemStation: routine .D and 2DLC series. | Match the MassHunter XML exports to acquisitions. Gather mobility-resolved reference arrays with axis units, a paired ChemStation MS export and channel exports for DAD/2DLC runs. No mzML was listed inside the ChemStation corpus directory. |
| Shimadzu: karl.lcd, karl.txt and karl.mzML, plus adc.lcd and adc.txt. | Gather adc.mzML if the converter exposes that acquisition, otherwise use its channel export as the reference. Gather a supported mass-spec ASC example with a known time unit and point table. |
| Open formats: basic_tof in the managed data checkout has three mzXML replicates plus profile and centroid mzML. Its mrm and wastewater directories cover transitions and multi-run processing. | Confirm acquisition identity and processing level before pairing replicates. Gather fixtures for asymmetric and missing offsets, reordered binary arrays, and auxiliary chromatograms with explicit units where the existing files lack those cases. |

**Agilent MassHunter triple quadrupole.** Both positive- and negative-ionisation
acquisitions are available under `E:/example_files/raw_vendor_files/agilent_mass_hunter/triple quad`.
The inventory lists all 95 acquisition directories: `20250918/001.d` through
`038.d` (38) and `20251009/001.d` through `057.d` (57). Neither batch
contained mzML on 2026-11-27. Identify each run by batch and directory name.
For the first comparison select measured transitions covering both polarities.
Read polarity from the acquired trace or scan, since the method XML can mention
both signs. Compare Q1, Q3, collision energy where available, transition count,
retention times in seconds, and each transition's full intensity array.

**Other located references.** The SCIEX control archive is
`H:/Project_241206_Kooperationslabor`. Start with the WIFF, scan sidecar and
`-Kontrolle1.0.mzML` in `pos/220428_1` (run `220428_1_15`) and
`pos/240109_1` (run `240109_1_17`). Choose a negative control from `neg/`
for conversion. For the unmatched Bruker BAF example use
`E:/merk_files/Bruker MS + Thermo HPLC/ACC1_24551_1_Blankfinal_Y-E1_1_2021_3264.d`.

### Produce a missing mzML reference

When the matching mzML is absent beside its source, check the inventory's
export folders and confirm source identity, sample and processing level.
If a suitable reference is still missing, run ProteoWizard MSConvert from the
development terminal. Pass the entire vendor acquisition directory or file.
Use a source-specific output directory under the current worktree's
`tmp/` to keep identically numbered batches distinct. From the checkout root:

```powershell
msconvert --help
$raw = 'E:/example_files/raw_vendor_files/agilent_mass_hunter/triple quad/20250918/001.d'
$out = 'tmp/reader-parity/agilent-qqq/20250918/001'
New-Item -ItemType Directory -Force -Path "$out/native", "$out/vendor-centroid" | Out-Null
msconvert "$raw" --mzML --outdir "$out/native"
# Optional comparison for runs containing profile spectra
msconvert "$raw" --mzML --filter "peakPicking vendor msLevel=1-" --outdir "$out/vendor-centroid"
```

The first command requests the acquired representation and preserves profile
data where available. Vendor peak picking applies to spectra and must be the
first filter. For MRM runs, begin with the unfiltered export and inspect the
chromatogram list even when the spectrum list is empty. Check conversion exit
status, source identity, polarity, scan/trace counts and actual representation
in the output before accepting it. Record detector channels absent from the
export and compare them against a vendor channel export when available.

For each accepted pair record raw path (including sidecars), source sample
number, XML path, acquisition mode, conversion version/filters and hashes.
Record known omissions per channel. Use the full inventory for regression
sweeps after one identified pair per reader passes. Record unavailable
reference files separately from measured mismatches.

## Implementation sequence for one acquisition

1. **Establish an independent reference.** Read mzML spectrumList and
   chromatogramList directly in the development checker. Resolve CV terms and
   referenceable parameter groups. Decode arrays by semantic role, precision
   and compression, and normalize time from its declared unit. Fail with the
   accession for an unsupported encoding. Check the StreamFind mzML reader
   against this output before using it to diagnose vendor differences.
2. **Exercise the normal entry point.** Open MASS_SPEC_FILE, enumerate the
   catalogue, select each analysis, then collect get_summary(),
   get_spectra_headers(), get_chromatograms_headers(), get_spectra(indices)
   and get_chromatograms(indices). Read arrays in bounded batches. Compare
   headers before and after loading payloads. Request a reversed noncontiguous
   subset to catch accidental use of output position as source index.
3. **Compare every layer.** Check summary identity, timestamps, acquisition
   ranges, levels, polarity, modes, mobility and counts. Compare every header
   column from the field matrix, including scan/precursor links and detector
   metadata. For each matched spectrum compare ordered m/z and intensity
   pairs plus additional measured axes where present. For each matched trace
   compare ordered time in seconds and measured signal in its own unit. Check
   each array length before pointwise comparison. Report missing/extra rows,
   first divergent point and maximum absolute/relative error per array.
   Require a reason for each unmatched acquisition, spectrum, trace or axis.
4. **Fix the first divergence in its owner.** Re-run the same pair and a
   neighboring acquisition. Confirm the public header and raw-point tables
   carry the corrected values through a saved and reopened project. Record
   which fields the native file supplies beyond the XML export.

Illustrative contract checks inside one selected analysis:

```cpp
const auto headers = file.get_chromatograms_headers(indices);
const auto arrays = file.get_chromatograms(indices);
require(headers.size() == indices.size() && arrays.size() == indices.size());
for (std::size_t i = 0; i < indices.size(); ++i) {
  require(headers.index.at(i) == indices.at(i));
  require(arrays.at(i).size() == 2);
  require(arrays[i][0].size() == arrays[i][1].size());
  require(arrays[i][0].size() == static_cast<std::size_t>(headers.array_length.at(i)));
}
```

Use explicit tolerance entries per quantity and processing level. Start
with exact counts and ordering for like-for-like representations. Set numeric
tolerances from source precision, conversion settings and reference runs and
record them before evaluating the wider corpus.

## Code review targets

| Owner and observed behavior | First change and regression check |
| --- | --- |
| reader.cpp, mzml::Reader::get_chromatograms_headers sets MS/counts and zero transition fields. Another header parsing block reads isolation and activation metadata. | Share one per-node parser across indexed and complete reads. Use chromatogram, precursor, product and binary-array CVs. Test a transition with known Q1/Q3/CE and a non-MS trace through the public getter. Verify missing values survive publication. |
| reader_sciex.cpp, SciexReader exposes TOF precursor m/z while window and collision-energy getters return empty vectors. MRM payload loading is deferred. | Resolve native method/scan records by sample, period, experiment and cycle. Populate one scan record consumed by scalar and batch getters. Verify a second WIFF sample, asymmetric DDA windows, and stable MRM header lengths before and after payload access. |
| reader_agilent_chemstation.cpp, get_spectra_headers reads the spectrum then calls base_peak twice, which rereads the same scan. | Use index metadata for lightweight fields. When derived metrics are requested, compute TIC and both base-peak fields from one decoded spectrum. Test a profile run and a detector-only run. |
| reader_agilent_ims.cpp exposes mobility at summary level and returns empty hardware/software metadata. | Trace the mobility axis from scan records through the public arrays. Compare axis units and point alignment against the mobility reference. Populate acquisition metadata only from identified records. |
| reader_bruker.cpp, the constructors load chromatogram arrays and bruker_chromatogram_units extracts bracketed units or BPC counts. Plain DAD descriptions can lack brackets. | Check UV units against a vendor channel export. Read source/chunk metadata for header requests and fetch selected blobs on demand. Check multi-chunk continuity, timing gaps, negative analog values and pressure/UV unit separation. |
| reader_thermo.cpp selects one representation per logical scan. Shimadzu LCD, TXT, ASC and mzXML use distinct paths in reader.cpp. | Compare Thermo scan identities and both exported processing levels. For Shimadzu compare LCD and TXT against the same detector channel before checking XML. For ASC verify the time scale independently. For mzXML verify nested scans, lazy array reads and the declared absence of chromatograms. |
| operations/base.cpp joins header and array results when emitting raw points. | Reject mismatched row counts, array cardinalities or lengths before emitting a result. Exercise a reordered selection and verify the published analysis, index, units and point count for every group. |

## Implementation phases

### Phase 1 — Contract inventory and mzML reference

Complete the field matrix, machine-readable field description, and independent
mzML decoder described below. Exercise spectrum and chromatogram headers and
arrays through the public reader facade. Add decoder coverage for referenceable
parameter groups, supported compression and numeric types, time units, and
array-role CVs. Establish tests from small fixtures before vendor comparisons.

Exit when all fields have explicit units/missing semantics and the independent
decoder agrees with the normal mzML reader on selected files from each open
format family.

### Phase 2 — First vendor comparisons and fixes

Use one source-matched acquisition per format and representation. Run the full
five-output comparison. Fix mismatches at the owning reader and add a focused
contract test for each fix. Prioritize SCIEX TOF isolation metadata, Agilent
QQQ transitions, Bruker chromatogram traces, and Thermo profile/centroid
selection. Run MSConvert on selected Agilent QQQ positive and negative runs
with an unfiltered export first. Add vendor centroided exports only for runs
that contain profile spectra.

Exit when these representative acquisitions have explained header and array
coverage and the fixed values reach public artifacts after project reopen.

### Phase 3 — Format and variation coverage

Extend the comparison across the corpus manifest. Cover SCIEX DDA, MRM and
SWATH where an identified source run exists; Agilent QQQ positive and negative
MRM, QTOF, IMS and ChemStation; Bruker TSF/BAF and UV/analog traces; Thermo
profile and centroid; Shimadzu LCD/TXT; mzML/mzXML; and ASC chromatogram exports.
Mark unavailable evidence by file/field and request only the missing pairs
listed in the corpus section.

Exit when every format/variation has a tested pair or a specific unavailable
field/data reason, and no unexplained mismatch remains in the representative
set.

### Phase 4 — Operations, workflows, and release package

Run focused native contracts, development parity checks, persisted raw header
and point operations, project reopen checks, then the packaged MCP workflow
validation. Keep development checks under `scripts/dev/`, use the worktree's
`sfdev` build/package workflow and isolated `tmp/`, and record commands and
results here. Do not mark the plan complete until the acceptance criteria pass.

## Phase 1 — Inventory the generic contract

1. Enumerate the reader interface and all fields returned by:
   - file summary and analysis catalogue;
   - spectrum headers;
   - spectrum binary arrays;
   - chromatogram headers and arrays;
   - precursor and activation metadata;
   - analysis selection and source identifiers.
2. Build a field matrix with, for every field:
   - generic field name and type;
   - units and valid missing-value representation;
   - required/optional status;
   - expected cardinality and row alignment;
   - whether it is native, derived, or unavailable;
   - parser implementations currently supplying it.
3. Record all format factory branches and identify fields that currently return
   empty vectors, zeroes, or placeholder values.
4. Add a machine-readable contract description used by the verification tools,
   rather than duplicating field lists in each test.
5. For every supported reader, record whether analysis enumeration is
   deterministic and whether a selected analysis can accidentally fall back to
   analysis zero. Add explicit checks for multi-analysis files, source
   identifiers, filename-independent construction, and summary/header row
   alignment.
6. Record native processing representation separately for profile, centroid,
   line, sparse, and derived chromatogram data. Preserve the representation in
   the availability status instead of reducing it to a generic peak list.

Deliverable: a reviewed reader-field matrix and a contract schema covering
every generic field.

## Comparison model requirements

1. Define stable correspondence keys between native data and converted mzML:
   - source file and analysis number/name;
   - acquisition mode and polarity;
   - scan number where preserved;
   - retention time with a documented tolerance;
   - MS level;
   - precursor m/z and isolation-window identity.
2. Define field-specific comparison tolerances:
   - exact equality for categorical fields and analysis selection;
   - bounded tolerance for retention time and m/z;
   - relative/intensity tolerance for TIC, BPC, and profile arrays;
   - set or sequence comparison for chromatogram identifiers;
   - explicit handling of vendor fields absent from mzML.
3. Define expected transformations made by MSConvert, including centroiding,
   scan numbering, spectrum ordering, compression, and possible loss of vendor
   metadata.
4. Require the report to distinguish:
   - parser disagreement;
   - MSConvert transformation;
   - information unavailable in one representation;
   - unsupported or ambiguous native metadata.

Deliverable: comparison specification and tolerance configuration.

## Native metadata extraction requirements

1. SCIEX WIFF TOF:
   - locate the native method/experiment records containing precursor target,
     isolation lower/upper offsets, collision energy, polarity, and acquisition
     mode;
   - populate the generic spectrum header fields for each MS2 scan;
   - preserve asymmetric windows;
   - distinguish DDA, SWATH/DIA, and MRM records;
   - keep MRM transition windows in chromatogram metadata rather than treating
     them as ordinary DDA spectra.
2. SCIEX WIFF MRM:
   - verify transition precursor/product values, period/experiment/transition
     identity, start/end times, and collision energy;
   - ensure TIC/BPC and other chromatograms retain their signal type and units.
3. mzML:
   - verify target, lower-offset, and upper-offset CV parsing;
   - preserve selected-ion precursor m/z separately from isolation center;
   - handle missing or asymmetric offsets without manufacturing incorrect
     bounds.
4. Audit all remaining readers for the same fields and implement the intended
   behavior at their owning parser boundary.
5. Add provenance/availability indicators where a generic field cannot be
   obtained natively, so missing metadata is visible rather than represented as
   an indistinguishable zero.
6. Audit truncation, overflow, sparse payload, invalid offset, inconsistent
   array-length, and malformed-container handling for each native parser.
   Errors must be bounded and must not leave a partially published artifact.
7. Keep calibration provenance and processing-level metadata available to the
   public operation boundary, including Bruker acquisition/DataAnalysis
   calibration selection and Thermo/SCIEX representation choices.

Deliverable: complete, format-specific population of the generic metadata
contract with unit tests for native parsing helpers.

## Isolation filtering and target matching

1. Update the shared target-extraction logic so that a candidate MS2 scan must
   satisfy:
   - MS level, polarity, retention-time, and precursor matching rules; and
   - the native isolation-window constraint when valid bounds are available.
2. Keep the feature-target precursor tolerance as a separate, explicit
   parameter used only when native isolation metadata is unavailable or when
   the operation intentionally requests a broader search.
3. Replace ambiguous parameter naming and descriptions. In particular, make
   clear whether `isolation_window` is a total width or a half-width, and avoid
   using `feature_mz ± 0.65` accidentally when a 0.65 Da total window is
   intended.
4. Add diagnostics to the operation result/log:
   - candidate scans before native-window filtering;
   - scans rejected by precursor matching;
   - scans rejected by native isolation bounds;
   - scans accepted through fallback matching because native bounds were absent.
5. Verify that product-ion filtering remains independent of precursor isolation:
   product m/z must not be used as a substitute for precursor-window matching.

Deliverable: deterministic MS2 selection with auditable native-window and
fallback behavior.

## Reader-parity checker requirements

Implement a development-stage checker under `scripts/dev/` using the repository
`.venv`. It should:

1. Accept a native file and its MSConvert mzML counterpart.
2. Enumerate every analysis and compare summaries, headers, arrays, and
   chromatograms using the contract schema.
3. Produce machine-readable JSON/CSV results and a human-readable HTML report.
4. Show per-field coverage, mismatch counts, tolerances, and representative
   examples.
5. Flag all zero/empty native fields when the mzML counterpart contains valid
   values, with special emphasis on isolation metadata.
6. Compare profile and centroid representations separately; do not classify
   expected profile-vs-centroid differences as parser failures.
7. Support focused filters for a file, analysis, scan range, MS level, polarity,
   precursor range, and retention-time range.
8. Verify ordering and row alignment independently from value comparison.
9. Exit nonzero for contract violations, missing required fields, or mismatches
   beyond configured tolerances.

The checker must resolve the shared example-data location according to the
repository instructions and keep disposable reports under the checkout `tmp/`.

Deliverable: reusable parity checker, schema-driven reports, and developer
documentation.

## Test data and ProteoWizard workflow

1. Assemble a representative corpus for each active format and acquisition
   mode, including:
   - SCIEX WIFF TOF DDA with MS1/MS2 profile data;
   - SCIEX WIFF MRM;
   - SWATH/DIA where supported;
   - mzML originals and MSConvert-generated mzML counterparts.
2. For every native file, record the exact MSConvert command, version, options,
   centroid/profile mode, and source checksum.
3. Include the Kooperationslabor controls spanning 2022–2024, especially
   Diclofenac-D4 and other internal standards with diagnostic MS2 ions.
4. Compare native and converted data at both header and peak-list levels.
5. Specifically verify whether m/z 214-related traces are:
   - present in the same precursor-isolated scan in both formats;
   - only present in WIFF profile data;
   - created by centroid/clustering;
   - associated with a different precursor or acquisition mode.

Deliverable: reproducible corpus manifest and baseline comparison reports.

## Native/plugin and workflow validation

1. Add focused C++ tests under the owning mass-spec reader test area for:
   - isolation-window parsing;
   - asymmetric windows;
   - DDA versus SWATH versus MRM classification;
   - header cardinality and alignment;
   - profile-to-centroid apex selection;
   - target extraction with and without native bounds.
2. Keep data-backed comparisons and workflow runs in `scripts/dev/`, not in the
   official CTest suite.
3. Run the checker against the corpus before and after the implementation.
4. Re-run the relevant Kooperationslabor WIFF and mzML workflows from clean
   result stores, then compare:
   - selected MS2 scan counts;
   - feature MS2 peak counts;
   - precursor/window assignments;
   - internal-standard shared fragments and cosine scores;
   - Diclofenac-D4 diagnostic traces.
5. Confirm that MRM chromatograms remain intact and that SWATH controls are not
   accidentally treated as normal DDA controls.
6. Add operation-level tests for spectra headers, chromatogram headers,
   TIC/BPC/raw arrays, native UV/analog/status traces, bounded flattened
   results, and source-analysis selection. Register only small backend-neutral
   fixtures in the native suite; keep large vendor data and parity runs in
   `scripts/dev/`.
7. Validate readers through packaged MCP operation graphs, not only direct
   library calls. Confirm that failed or malformed input publishes no partial
   artifact and that reopening the project reproduces the selected analysis and
   result schema.

## Package and inspection validation

1. Run the narrowest native tests and the parity checker.
2. Rebuild the Windows package through `sfdev` from the current sources; do not
   patch `tmp/packaged_build` directly.
3. Start the packaged service through its package CLI and verify the executable
   and service endpoint belong to the intended package.
4. Load disposable validation projects and inspect the generated header tables,
   feature MS2 tables, and HTML parity reports.
5. Record all commands, build identifiers, package paths, test results, and
   known limitations in the completion notes.

## Acceptance criteria

- Every generic reader field has an explicit status for every active parser:
  parsed, derived, unavailable-with-reason, or not applicable.
- SCIEX WIFF TOF DDA exposes valid precursor isolation center/lower/upper
  bounds whenever the native file contains them.
- Native isolation-window filtering is distinct from feature-target matching
  tolerance and is visible in operation diagnostics.
- Corresponding WIFF and MSConvert mzML files select the same precursor scans
  within documented tolerances, or the report explains every difference.
- Profile-to-centroid differences are quantified without weighted averaging and
  do not create broad artificial clusters.
- The Diclofenac-D4 comparison identifies whether the m/z 214 trace is native,
  co-isolated, or introduced/retained during profile processing.
- MRM, DDA, and SWATH data remain separated and retain their correct output
  types.
- Every supported reader preserves its native processing level and returns
  deterministic metadata without silently selecting analysis zero.
- Unsupported or malformed data produces a bounded public error and no partial
  artifact publication.
- Native operation results use the same canonical column names and row
  alignment as the semantic contracts.
- C++ tests, development checks, clean workflow runs, and packaged validation
  all pass before the plan is marked complete.

## Risks and open questions

- SCIEX method metadata may encode isolation windows in different OLE streams
  across instrument/software generations; the parser must report unsupported
  layouts explicitly.
- MSConvert may not preserve all native SCIEX fields, so mzML is a comparison
  reference, not an unquestionable ground truth.
- Some DDA files may have precursor m/z but no explicit isolation bounds. These
  cases require a documented fallback and must not silently appear equivalent to
  a narrow native window.
- Profile data can contain real low-intensity ions as well as sampling noise;
  parity reports must retain raw evidence so filtering decisions are auditable.

## Completion note

Completion record: implementation has not started. Add dated records here as
phases pass, including unresolved reference files and fields.
