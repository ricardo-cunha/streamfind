# Reader metadata parity and mzML verification plan

Status: completed (archived 2026-12-01; evidence through 2026-11-30)
Owner: streamfind mass-spec readers

This is the archived record of the implementation and verification completed
against the available corpus. It does not claim that unavailable vendor
evidence or every acquisition variation was verified. The remaining requests
are tracked in the
[reader parity follow-up plan](../future/reader_parity_missing_data_follow_up_plan.md).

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
  and native payload decoding. TOF DDA/SWATH isolation windows are now parsed
  and compared against positive/negative DDA and negative SWATH references.
  Single-period sample 31 and two-period sample 7 now match paired MRM mzML
  through the public reader; other MRM layouts and asymmetric-window fixture
  coverage remain open.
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
| Bruker BAF: both ACC1_25777 runs under raw_vendor_files/bruker, with profile and centroided XML. TSF: all 31 acquisitions and same-basename mzML exports in ms_merck/More Data OLED Routine for Ricardo. The 31 TSF runs and both BAF runs now pass public-reader header, selected-array, chromatogram, and reopen checks. | Obtain the reported 2020 Impact runs 14151_2, 14327_1 and 14329_3 as complete `.d` directories, with calibration state, matched mzML, and calibrant reference masses; these identifiers were absent from the inventory. Obtain numeric vendor-exported UV/DAD/analog tables with channel labels and units. For absolute m/z validation when `calibration.sqlite` is present, obtain a DataAnalysis-calibrated spectrum export or calibrant reference masses and calibration report. The selected policy is to use valid frame-mapped DataAnalysis calibration when present and acquisition `analysis.tsf` calibration otherwise. |
| SCIEX: raw_vendor_files/sciex/tof/220104_1_1.wiff, its scan sidecar and both XML exports; H: Kooperationslabor archive has 960 positive and 932 negative WIFF files with scan sidecars. `Swath-Fenster.xlsx` documents 12 negative and 11 positive SWATH m/z windows. | Obtain the source-sample-to-export map, acquisition method and conversion logs for the broader archive. Gather a matched source/mzML pair with genuinely asymmetric isolation offsets; none was found in the inspected corpus. |
| Thermo: all three `210705_mix1_{1,10,100}_01.raw` concentration runs and all 12 RAW files under `thermo/others`, each with matched profile and centroid mzML exports. All 15 triplets now pass the expanded public check. | Gather the MSConvert settings and an independent vendor scan report for known scans to characterize source-dependent low/high m/z, base peak, and precursor-intensity values; these are present but not asserted equal across representations. |
| Agilent MassHunter: 020/021/022 QTOF concentration series, six wastewater blanks, and ion_mobility/mix1.d and calibrant.d with paired mzML files. ChemStation: routine .D and 2DLC series. | QTOF header crosswalks cover the 020/021/022 series, BVCZ Intra-Day 1, and all six wastewater runs. Every one of the 27,329 wastewater MS/MS collision-energy headers matches its paired mzML; the raw method specifies 10/35 eV. Wastewater mzMLs are centroided and cannot validate native profile arrays. First/middle/final native-profile comparisons now cover all six wastewater runs. The 12 standalone calibration/blank acquisitions have paired-centroid header and sampled-array checks plus native-source chromatogram comparisons (2026-11-30). IMS `mix1.d` and `calibrant.d` selected native profile arrays match direct raw-source decoding; all 37,599 calibrant mzML headers crosswalk, while 202 raw scans have no mzML row. Calibrant DAD/auxiliary traces match `.cd/.cg` records. The IMS profile-mzML exports' shorter arrays and processing provenance remain unresolved; an independent MassHunter channel export is still needed. ChemStation `.MS`, `.CH`, and `.UV` values are compared directly with decoded native records; no mzML is needed. The 12 standalone calibration/blank acquisitions were verified on 2026-11-30; independent channel-label/unit confirmation remains open. |
| Shimadzu: karl.lcd, karl.txt and karl.mzML, plus adc.lcd and adc.txt. | MSConvert 3.0.22340 rejects `adc.lcd` with `E_UNSUPPORTEDFILE`; gather a vendor-exported numeric trace table or supported mzML with channel names and units. Gather a real chromatographic `.asc` with a known time unit and numeric points. Obtain the method/export settings and same-acquisition vendor trace data needed to explain the unmatched `karl.lcd`/`karl.txt` TIC/MRM differences. |
| Open formats: basic_tof in the managed data checkout has three mzXML replicates plus profile and centroid mzML. Its mrm and wastewater directories cover transitions and multi-run processing. | Confirm acquisition identity and processing level before pairing replicates. Gather fixtures for asymmetric and missing offsets, reordered binary arrays, and auxiliary chromatograms with explicit units where the existing files lack those cases. |

### Outstanding evidence at archive time

The requests in this historical section were transferred to the
[reader parity follow-up plan](../future/reader_parity_missing_data_follow_up_plan.md),
which is the current checklist for receiving and staging the missing data.
These entries document the state of the audit when this implementation plan
was closed.

These requests are specifically for source evidence unavailable in the local
corpus; they do not block checks that can be made against the raw container or
an existing matched export.

1. **SCIEX asymmetric TOF isolation:** provide a matched `.wiff` and adjacent
   `.wiff.scan`, its acquisition method/vendor report giving isolation target
   and lower/upper offsets, and an mzML converted from that exact acquisition.
   The 1,893-file sweep found no asymmetric isolation window.
2. **Bruker chromatogram labels and units:** export numeric time/intensity
   tables from DataAnalysis for the UV/DAD and analog/status traces in a
   matched TSF or BAF run. Include channel ID/name, wavelength or detector,
   time unit, intensity/physical unit, and the exact raw run identity. Existing
   mzML exports contain TIC/BPC only; native point values already match the
   Bruker SQLite trace blobs.
3. **Bruker calibrated m/z reference:** for a TSF run with
   `calibration.sqlite`, provide a DataAnalysis spectrum export made after
   that calibration state, or a vendor calibration report plus calibrant
   masses and frame mapping. The 31-run OLED corpus has exact intensities but
   26/28 calibrated runs show m/z deltas against acquisition-time mzML, up to
   0.041352426 Da. The parser policy is already set: use a valid mapped
   DataAnalysis calibration when present; fall back to `analysis.tsf` when
   absent.
4. **Bruker 2020 Impact missing acquisitions:** provide complete `.d`
   directories for `14151_2`, `14327_1`, and `14329_3`, plus calibration
   state, matched mzML, and calibrant reference masses. They were absent from
   the inspected locations.
5. **Agilent MassHunter channel labels/units:** provide a vendor-application
   export for a matched `.d` acquisition (prefer `ion_mobility/mix1.d` or a
   representative QTOF run) as numeric time/value columns, with channel IDs,
   DAD wavelengths, units, and acquisition identity. Native `.cd/.cg` parity
   is already checked; this export is needed to independently validate names
   and physical units.
6. **Shimadzu chromatogram ASC:** provide a real Shimadzu mass-spec
   chromatographic `.asc` file and a vendor view/export that establishes its
   section schema, time unit, and channel values. Located `.asc` files are
   Raman spectra.
7. **Shimadzu ADC:** provide a numeric vendor trace export for `adc.lcd`, or a
   supported mzML containing the same acquisition/channels and documented
   units. MSConvert 3.0.22340 rejects the available `adc.lcd` with
   `E_UNSUPPORTEDFILE` and writes no mzML.
8. **Shimadzu `karl` export differences:** provide the acquisition method,
   software/export versions/options, and numeric same-run vendor channel data
   for `karl.lcd` and `karl.txt`. This should identify why common TIC/MRM
   traces differ and why the LCD BPC/TXT MIC channels do not have same-ID
   counterparts; do not normalize these source values without that evidence.
9. **Thermo source-dependent scan metadata:** provide MSConvert command/options
   used for the paired profile and centroid exports and a vendor scan report
   for selected known scans, including low/high m/z bounds, base-peak m/z and
   intensity, TIC, and precursor intensity. All 15 triplets align on identity,
   retention time, TIC, and BPI; the remaining fields vary by representation
   and need source context before parity tolerances can be set.

**Agilent MassHunter triple quadrupole.** Both positive- and negative-ionisation
acquisitions are available under `E:/example_files/raw_vendor_files/agilent_mass_hunter/triple quad`.
The inventory lists all 95 acquisition directories: `20250918/001.d` through
`038.d` (38) and `20251009/001.d` through `057.d` (57). Neither batch
contained mzML beside the raw acquisitions on 2026-11-27. Identify each run by
batch and directory name. All 95 directories were structurally inspected; the
two selected runs below have worktree-local MSConvert references. Read polarity
from each scan/transition, because a scheduled acquisition method can contain
both signs. Compare Q1, Q3, collision energy, transition count, seconds, and
every transition intensity.

Initial matched-polarity references were generated on 2026-11-27:

- Positive: `20250918/001.d` (`20250818_ESIpos_AbwMonitor_4Reinigung.m`) to
  `tmp/reader-parity/agilent-qqq/20250918-positive/001.mzML`.
- Negative: `20251009/001.d` (`20250711_ESIneg.m`) to
  `tmp/reader-parity/agilent-qqq/20251009-negative/001.mzML`.
- Both used ProteoWizard MSConvert 3.0.22340 (6fe44c6), `--mzML`, no filters.
  The independent decoder found 0 spectra and respectively 52 and 29
  chromatograms: positive has 49 SRM, 1 TIC, and 2 generic MS traces; negative
  has 26 SRM, 1 TIC, and 2 generic MS traces. SRM headers include Q1/Q3,
  collision energy, and per-trace polarity; time arrays normalize to seconds.
- All 95 raw acquisitions use `MSScan.bin` version 5 with a 296-byte first
  record offset and 186-byte records; record counts agree with `MSTS.xml`.
  Both selected files use one block of format 3 with 12-byte one-point records
  in `MSPeak.bin`. The native reader handles this QQQ layout separately from
  the existing QTOF layout, reads Q1/Q3/CE/polarity and scan summary fields,
  groups transition points, and checks each point block against its scan TIC
  and base-peak values. The decoder supports 8-, 12-, and 16-byte point widths;
  only 12-byte records were present in these 95 acquisitions.
- Public MCP workflow validation passes for both samples. Positive reports
  15,005 spectra, 60 chromatogram headers, and 76,755 chromatogram points;
  negative reports 11,515 spectra, 37 headers, and 55,245 points. In each run,
  the sum of every header `array_length` equals the persisted point count. The
  49 positive and 26 negative SRM transition arrays were compared point by
  point against the paired mzML reference: times agree within 0.002 seconds and
  intensities within `max(0.02, 1e-5 × |reference|)`. Q1/Q3 matching allows
  0.01 m/z because MSConvert applies a small calibration shift; the reader
  preserves the native values.
- Native headers include TIC, all SRM transitions, BPC, and nine auxiliary
  traces. MSConvert references contain two auxiliary device traces, so the
  native reader retains seven additional channels plus BPC. The reference
  mzMLs contain no spectra, while the native files expose 15,005 and 11,515
  one-point spectra; this is a representation difference, not missing native
  data. The public workflow checks summary counts, selected spectrum headers
  and points, every chromatogram header, and all chromatogram point counts and
  transition arrays.
- Integration exposed that `mass_spec.base.get_raw_chromatograms` accumulated JSON
  rows without emitting its declared Arrow table. It now publishes typed
  `chromatograms_table` batches with nullable transition metadata.
- Reference exports and decoded `reference.json` files remain under
  `tmp/reader-parity/agilent-qqq/`; the supplied raw acquisitions were not
  modified.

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
| reader_agilent_chemstation.cpp, get_spectra_headers read the spectrum then called base_peak twice, rereading the same scan. | Header construction now computes TIC and both base-peak fields from one decoded spectrum. The 2DLC MS+UV and UV-only runs now pass direct native-record point comparisons through the public reader. |
| reader_agilent_ims.cpp exposes mobility at summary level and returns empty hardware/software metadata. | Trace the mobility axis from scan records through the public arrays. Compare axis units and point alignment against the mobility reference. Populate acquisition metadata only from identified records. |
| reader_bruker.cpp, the constructors load chromatogram arrays and bruker_chromatogram_units extracts bracketed units or BPC counts. Plain DAD descriptions can lack brackets. | Check UV units against a vendor channel export. Read source/chunk metadata for header requests and fetch selected blobs on demand. Check multi-chunk continuity, timing gaps, negative analog values and pressure/UV unit separation. |
| reader_thermo.cpp selects one representation per logical scan. Shimadzu LCD, TXT, ASC and mzXML use distinct paths in reader.cpp. | Compare Thermo scan identities and both exported processing levels. For Shimadzu compare LCD and TXT against the same detector channel before checking XML. For ASC verify the time scale independently. For mzXML verify nested scans, lazy array reads and the declared absence of chromatograms. |
| operations/base.cpp and operations/chromatograms/operations.cpp join headers and arrays when publishing chromatogram or spectrum points. | Implemented guards for header-column alignment, selected-index order, array cardinality, paired-axis lengths and declared point counts before returning results. Exercise reordered selections and verify the published analysis, index, units and point count for every group. |

## Implementation phases

### Phase 1 — Contract inventory and mzML reference

#### Work started — 2026-11-27

- Added the first shared field contract at
  `.plans/completed/reader_parity_contract.json` and a standard-library independent mzML
  decoder at `scripts/dev/cpp/reader_mzml_reference.py`. The decoder resolves
  referenceable parameter groups, supports IEEE float and signed integer
  arrays with zlib compression, preserves array roles, and normalizes declared
  time units to seconds. It fails explicitly on unsupported Numpress or other
  compression terms.
- Ran the decoder through `sfdev script run` against shared-corpus centroid,
  profile, and positive MRM mzML examples. The MRM file yielded zero spectra,
  62 chromatograms, and a 3,116-point TIC with declared seconds and detector
  count units.
- Improved the mzML reader to resolve referenceable parameter groups, parse
  SIM as well as TIC/BPC/SIC/SRM chromatograms, preserve selected ion m/z
  separately from the isolation target, stop manufacturing isolation bounds
  when offsets are absent, expose scan IDs and timestamp metadata, return
  parsed per-spectrum fields from indexed getters, and reject invalid selected
  indices or inconsistent payload lengths. Chromatogram header reads decode
  the time axis only to populate start/end seconds; signal intensity remains
  deferred until `get_chromatograms`.
- Compiled `streamfind_mass_spec_plugin` with `sfdev build backend --target
  streamfind_mass_spec_plugin`; the build and SDK plugin validation passed.
- The representative mzML public comparison is now complete for centroid and
  profile spectrum-only files and an MRM chromatogram-only file. Remaining
  Phase 1 work is the field availability matrix, deterministic multi-analysis
  selection, mobility coverage, and additional open-format inputs.

#### Public extraction boundary — 2026-11-27

- Added public-operation checks in `operations/base.cpp` for every spectrum
  and chromatogram header column, requested index order, returned array count,
  and exact paired-array lengths. A known header length must match; a lazy
  reader's unknown length is stored as null in header artifacts and checked
  against the arrays when decoded. Mismatches fail with analysis/index context
  before the operation returns an artifact instead of silently dropping rows
  or points.
- Added the same strict count and paired-array checks to the main
  `load_chromatograms` operation. Empty chromatogram selections now remain
  empty instead of passing an empty index list to a reader, where that list
  means “all chromatograms.”
- Corrected non-indexed targeted spectrum extraction so only the EIC
  preselection path filters by its candidate-index set; regular targeted
  extraction now reaches its target matching step.
- Rebuilt `streamfind_mass_spec_plugin` with `sfdev`; compilation and SDK
  plugin validation passed. Data-backed reordered-selection and saved-project
  checks for readers other than the QQQ cases below remain pending.
- Updated Agilent ChemStation spectrum-header construction to calculate TIC,
  base-peak m/z, and base-peak intensity from the same decoded scan rather than
  decoding that scan twice more. The plugin rebuilt and passed SDK validation;
  corpus comparison remains pending.

#### mzML public-reader parity — 2026-11-28

Added `scripts/dev/cpp/verify-mzml-reader-parity.ps1` and
`scripts/dev/cpp/compare_mzml_reader_parity.py`. The verifier runs the normal
public mass-spec reader workflow, closes and reopens its project, then compares
the persisted results with `reader_mzml_reference.py`. Spectrum arrays can be
limited to requested indices; chromatogram arrays are retrieved in bounded
pages. While a packaged workflow is active, the script waits on that worktree
package's service status and queries workflow state only after the active count
reaches zero.

Three shared-corpus inputs passed through the packaged reader on port 8791
using the expanded summary identity/range comparison, followed by a project
close/reopen check:

- `C:/Users/cunha/.streamfind/streamfind.data/data/mass_spec/basic_tof/00_tof_s_is_pos_cent-r001.mzML` has 1,886 centroid spectra and no chromatograms. Summary identity/range fields and every public spectrum header matched the independent decoder. Selected indices 0, 943, and 1885 returned 842 points total; maximum m/z error was 0.00001523 Da and intensities were identical. After project reopen, the summary, all 1,886 headers, and all selected points remained readable. Report: `tmp/reader-parity/mzml/4c07bf6731724584b29a7eeeb5435146/comparison.json`.
- `C:/Users/cunha/.streamfind/streamfind.data/data/mass_spec/mrm/estrogens/04_ms_mrm_neg_hormones_9ngml.mzML` has no spectra and 26 chromatograms. Summary identity/range fields, all chromatogram headers, and 22,312 time/intensity points matched; intensities were identical and maximum time error was 0.00003028 seconds. Persisted traces were retrieved after project reopen. Report: `tmp/reader-parity/mzml/4fbe2f28ce4c4acfac83f0884c34940a/comparison.json`.
- `C:/Users/cunha/.streamfind/streamfind.data/data/mass_spec/basic_tof/00_tof_s_is_pos_prof-r001.mzML` has 859 profile spectra and no chromatograms. Summary identity/range fields and all spectrum headers matched. Selected indices 0, 429, and 858 returned 13,114 points total; maximum m/z error was 0.00001526 Da and intensities were identical. After project reopen, the summary, all 859 headers, and selected arrays remained readable. Report: `tmp/reader-parity/mzml/7daedd24e44141e0a5d293fd08d5822b/comparison.json`.

Spectrum summary TIC and base-peak intensities are stored as float values by
the public reader, while the independent decoder retains mzML double
precision. The comparator therefore applies an explicit 1e-6 relative
intensity tolerance in addition to its small absolute tolerance. No public
mzML parser changes were required for these inputs. Mobility, multi-analysis,
and additional mzXML comparisons remain open.

#### Reader API field-surface audit — 2026-11-28

Cross-checked the reader interface and `read_mass_spec_files` persistence
boundary against `reader_parity_contract.json`. The contract now also records
reader-only fields which the current project tables omit: software records,
hardware records, and calibration provenance. The generic
analysis, spectrum-header, chromatogram-header, and array field lists are
inventoried; per-format availability and representation are still unfinished.

The audit found these implementation gaps to resolve in later parser and
operation tasks:

- Precursor scan linkage was missing for mzML, and several reader accessors
  used ambiguous zero-filled placeholders while SCIEX returned an empty
  vector. This is resolved below: mzML `precursor/@spectrumRef` is mapped to
  the referenced scan ID, unavailable links use the `-1` reader sentinel,
  SCIEX returns a row-aligned sentinel vector, and the public schema stores
  missing values as null while retaining scan ID zero as valid.
- `get_software` and `get_hardware` are not consumed by the public read
  operation. `get_calibration_provenance` is returned to the workflow caller
  when non-empty, but is not persisted in the analyses table.
- Non-SCIEX formats now receive a one-entry catalogue with an empty optional
  source number, persisted as null. SCIEX retains its native sample number and
  source-aware selection; nonzero selection on other readers is rejected.
- The public importer now maps non-finite real header values to SQL null, and
  preserves unavailable chromatogram precursor/product m/z as null while
  rounding finite transition values. Spectrum-header vectors still default to
  zero, so reader-specific zero placeholders remain ambiguous and must not be
  reclassified without field-level evidence.
- The parity contract is not yet the single source of field lists for the
  operations and comparison scripts; those currently maintain column lists in
  code. Wire the contract into validation after the intended public schema is
  settled.

The precursor-scan implementation and tandem mzML public-reader comparison
are complete. The shared centroid fixture resolves 1,141 `spectrumRef` links
with no unresolved references; its report and follow-up regression runs are
recorded in the dated evidence below. The shared importer now maps non-finite
real metadata to null, but reader-level zero placeholders, software/hardware/
calibration persistence, and contract-driven schema validation remain open.

The reader catalogue exposes mzML, mzXML, Shimadzu TXT/LCD, ASC, SCIEX WIFF,
Bruker BAF/TSF, Agilent MassHunter/ChemStation, and Thermo RAW factories. The
generic field inventory is complete enough to begin a reader-by-reader
availability matrix, but this audit does not claim every format's field
availability, units, missing-value behavior, or analysis ordering has been
verified. Existing public MRM checks provide selected-sample evidence for the
multi-analysis WIFF catalogue: sample 31 maps to
`201023_Pac_CStk1-04 (4)` among 81 analyses, and sample 7 maps to
`201209_MM_2_CStk1-02` among 74 analyses. Both selection results survived
project reopen. A repeated public result read before and after project reopen
now confirms stable ordered names, zero-based analysis indices, and ascending
source sample numbers for both WIFF catalogues. SCIEX is the only currently
registered multi-analysis reader; other factories expose a single analysis.
Single-analysis formats publish a null `source_analysis_number` when no vendor
identifier exists; the public mzXML check verifies index zero and null after
project reopen. Remaining field-surface gaps are listed below.

Static catalogue review confirms SCIEX source sample numbers are deduplicated
and enumerated through `std::set<int>` in ascending order. Other current
factories create one catalogue entry at index zero; selecting any other index
is rejected. Their `source_analysis_number` is explicitly unavailable
(`null`) rather than a fabricated zero; SCIEX retains its real source sample
number. The field remains an integer in the public schema and the optional
value maps to SQL null when the source has no identifier.

#### Public persistence boundary: field and missing-value behavior — 2026-11-28

This audit follows each reader value through `read_mass_spec_files` into the
public tables. It describes shared serialization behavior; it does not assert
that every reader marks unavailable values correctly or that each format has
been compared against a reference.

| Public surface and fields | Current reader/API representation | Current public-table conversion | Contract gap or evidence still needed |
| --- | --- | --- | --- |
| Summary identity: `file_name`, `file_path`, `file_dir`, `file_extension`, `format`, `type` | Strings; single-analysis readers currently fill identity, and `type` comes from `get_type()`. | Values are emitted as strings. Empty strings remain empty strings; they are not converted to null. Extension is lowercased. | Check availability per format and decide whether an empty identity string means unavailable. Public identity checks cover ChemStation, QQQ, and all SCIEX catalogue rows. |
| Summary timestamp: `time_stamp` | String; some readers return empty when acquisition time is unavailable. | Empty timestamp alone maps to SQL null. Non-empty timestamp text is preserved as supplied. | Timestamp formats are source-specific. MassHunter `.d` now reads `AcquiredTime` from `Contents.xml`, falling back to `sample_info.xml` `AcqTime`, and preserves the ISO 8601 offset. Public checks cover QQQ, QTOF, IMS, and ChemStation timestamps; unavailable values remain null. |
| Summary counts, ranges, mobility, concentration, replicate, blank | Counts and mobility flag are scalar values; ranges are floats. Concentration is unavailable in this importer; replicate and blank are empty strings. | Counts and boolean are emitted directly; non-finite range values become SQL null; `concentration` is null; replicate/blank remain empty strings. | Confirm each reader's units and whether zero range values can be measured. |
| Summary per-spectrum vectors: `polarity`, `mode`, `level`, `configuration` | `MASS_SPEC_SUMMARY` stores integer vectors, one value per spectrum. | Not stored in `analyses_table`; equivalent fields are read into `spectra_headers_table`. | No public summary-vector artifact exists. Confirm whether the separate header rows satisfy downstream consumers or whether these vectors need a public table representation. |
| Analysis catalogue: `analysis_index`, `source_analysis_number`, `analysis` | Index is zero-based. SCIEX exposes its source sample number and embedded sample label. Agilent MassHunter uses `AcqData/sample_info.xml` `Sample Name` as an optional suffix to the raw filename stem. | Source number is nullable and becomes SQL null when absent. Index and analysis name are emitted as integer/string. An absent or filename-equal MassHunter sample label leaves the filename stem unchanged. | SCIEX ordering/selection and MassHunter sample-derived names are checked after project reopen; only mzXML has a public null-source-number assertion after reopen. |
| Spectrum header integers: `index`, `scan`, `level`, `mode`, `polarity`, `configuration` | Integer vectors; `resize_all` defaults them to zero, and availability varies by reader. | Emitted as integers, including zero. There is no generic unavailable-integer-to-null mapping for these fields. | Zero can be a real identifier/value for some fields. Reader-specific availability must be established before changing defaults or nullability. |
| Spectrum header precursor charge | Integer vector; `resize_all` initializes it to `MASS_SPEC_MISSING_PRECURSOR_CHARGE` (`INT_MIN`). | The sentinel maps to SQL null; supplied positive or negative charge values are retained. BAF and TSF map source NULL/zero placeholders to the sentinel. | Charge validity is field-specific: zero is not a valid precursor charge. Other readers still need source-specific checks for values they explicitly assign. |
| Spectrum header point count and parent: `array_length`, `precursor_scan` | Negative array length is the unknown-length sentinel; missing precursor scan is `MASS_SPEC_MISSING_SCAN_NUMBER` (`-1`). | Negative length and precursor scan `-1` map to SQL null; scan ID zero is retained. | These two sentinel mappings are implemented. Other integer metadata has no shared missing sentinel. |
| Spectrum header reals: m/z bounds, base peak, TIC, RT, mobility, isolation window, precursor values, collision energy | Float vectors default to zero; a reader may set an unavailable value to NaN. Mobility units and some energy units are source-specific. | Non-finite values become SQL null; finite zero remains zero. | Reader-level zero placeholders remain ambiguous. Per-field defaults and units need public evidence; do not infer missingness from zero. |
| Chromatogram header identity and labels: `chromatogram_id`, signal/type, detector, channel, units | Strings default empty; empty IDs are replaced with `chromatogram_<index>`. | Strings are emitted as supplied after ID harmonization; other empty strings remain empty, not null. | Synthetic IDs preserve row identity but do not prove a native ID existed. Check labels and units against each source format. |
| Chromatogram header integers: `index`, `polarity` | Integer vectors default to zero. | Emitted as integers, including zero; there is no missing-polarity mapping. | Missing polarity and true polarity values need explicit reader-level semantics. |
| Chromatogram header point count: `array_length` | Negative value means unknown lazy length. | Negative length maps to SQL null. | Known lengths are checked against decoded arrays by the public loader; per-format source counts still need coverage. |
| Chromatogram header reals: precursor/product m/z, activation energy, wavelength, interval, start/end time, multiplier | Optional float vectors initialize to NaN; intensity multiplier initializes to 1.0. Readers may replace values. | Non-finite values become SQL null. Finite precursor/product m/z values are rounded to two decimals. Multiplier remains 1 when not supplied. | Verify units and whether the default multiplier is valid for every source. |
| Chromatogram points: time, raw intensity, baseline, intensity | Reader API returns time/intensity float arrays. | Non-finite optional metadata and transition m/z become null. Time and source intensity are emitted directly; raw and final intensity are equal, baseline is zero. | Point-array non-finite time/intensity handling and detector units are not normalized by this importer. Validate arrays and units per reader. |
| Reader-only metadata: software, hardware, calibration provenance | Reader accessors return these separately from the five principal output surfaces. | Software/hardware are omitted. Calibration provenance is returned in the operation result when non-empty, but is not persisted in `analyses_table`. | Persistence and public schema design remain open; calibration provenance also needs an explicit source/state meaning. |

The common time-unit target is seconds for spectrum RT and chromatogram time.
Unit conversion occurs inside format readers; the publication operation passes
those values through without unit metadata or a second conversion. The
reader-by-reader source and public-evidence matrices below record known
conversions. Any unverified or source-declared unit must remain an open matrix
cell rather than being inferred from a numeric value.

#### Shared nullable numeric serialization — 2026-11-28

The shared `read_mass_spec_files` importer now checks parsed real values for
finiteness and emits SQL null for NaN or infinity, while preserving finite
zero. Chromatogram precursor/product m/z now checks availability before
two-decimal normalization in both header and point rows; a missing value no
longer becomes zero through `normalize_mz`. Reader vectors that still use zero
for unavailable metadata remain unchanged because the importer cannot safely
infer missingness from zero. Spectrum point metadata also emits null for
non-finite precursor m/z, isolation bounds, and collision energy. The public
header API uses `MASS_SPEC_MISSING_PRECURSOR_CHARGE` (`INT_MIN`) for an unknown
charge and maps that sentinel to SQL null. BAF and TSF map missing source
charges and zero placeholders to this sentinel; valid nonzero values are
retained.

Validation: `sfdev build backend --target streamfind_mass_spec_plugin` compiled
and linked the plugin, and SDK plugin validation passed. `git diff --check`
passed, `reader_parity_contract.json` parsed successfully, and `sfdev package`
passed all 54 CTest checks. The Bruker verifier now sets MS1/MS2 intensity
cutoffs to zero when checking raw point counts; its operation defaults would
otherwise filter valid low-intensity points. The packaged BAF rerun on port
8791 passed with zero comparison warnings. After project close and result
reload, all 10 UV/analog headers had null precursor and product m/z; 4,194
spectrum headers, 2,631 selected spectrum points, 11 chromatogram headers, and
751,621 chromatogram points remained intact. Report:
`tmp/reader-parity/bruker/8ead20c77f484a199710895eafb856ff/comparison.json`.
An initial run using the operation's default intensity cutoffs returned 1,689
selected points against 2,631 declared; this was a verifier configuration
issue and passed after setting both cutoffs to zero. The packaged service was
stopped and port 8791 was released.

#### Bruker BAF precursor metadata against mzML — 2026-11-28

The public field audit found that the BAF parser exposed `PerSpectrumVariables`
precursor and collision-energy values on MS1 spectra even though the matched
mzML marks precursor, isolation, and collision-energy metadata unavailable.
For the 1,175 MS1 spectra, five fields had been populated from acquisition
defaults. The parser now publishes these fields as NaN/null on MS1, preserves
their source values on MS2, and keeps absent precursor intensity null. The BAF
charge variable uses zero for unknown charge, so zero is translated to the
reader's dedicated missing-charge sentinel; actual signed charge values are
preserved.

The Bruker comparator now checks nullable precursor m/z, isolation target and
bounds, collision energy, charge, and precursor intensity for every spectrum
header. On the positive BAF centroid pair, all 4,194 headers now match their
mzML counterparts for those fields, array length, level, polarity, and RT; the
metadata mismatch count is zero. Selected arrays 0/2097/4193 and all 751,621
native chromatogram points also passed. After project close/reload, all 10
UV/analog headers retained null precursor/product m/z. Report:
`tmp/reader-parity/bruker/37386f8e471841d5af88aca475b0292b/comparison.json`.
The package passed all 54 CTest checks and mass-spec SDK validation; the
service was stopped and port 8791 released.

#### Bruker TSF nullable precursor metadata — 2026-11-28

The public field audit found that the TSF reader turned missing values from
`FrameMsMsInfo` into zero-filled precursor metadata. The source charge column
contains SQL `NULL` for unknown charge; calling DuckDB's integer getter on
those rows had converted it to zero. The reader now maps SQL `NULL` and the
invalid zero-charge placeholder to `MASS_SPEC_MISSING_PRECURSOR_CHARGE`, while
retaining source charge values 1 and 14. It also publishes NaN/null for
precursor, isolation, collision-energy, charge, and precursor-intensity fields
on MS1. TSF has no precursor-intensity column, so this field remains null on
MS/MS as well. Native MS/MS collision energy remains available even though the
matched mzML export omits that field.

The paired file is
`E:/example_files/ms_merck/More Data OLED Routine for Ricardo/ACC1_27989_3_blank_P1-E-3_1_2022_13395.d`
with its same-basename `.mzML`. The source `FrameMsMsInfo` table contains 2,144
MS/MS rows: 1,483 null charges, 635 charges of 1, and 26 charges of 14. The
public reader now matches mzML precursor m/z, isolation target/bounds, and
charge on all 2,955 headers; MS1 metadata remains null, and all 2,144 native
collision energies match the source SQLite values. The comparator also
verifies point-row metadata against each selected header. Spectra
0/1477/2954 retain identical intensity arrays and have maximum m/z deltas of
0.0001209/0.0001216/0.0001212 Da. All 11 chromatogram headers and 530,578
points matched the raw SQLite traces. After project close/reopen, the summary,
all 2,955 headers, selected 4,737 spectrum points, all 11 chromatogram headers,
and all chromatogram points were retained. There were zero parity warnings.

Reports:
`tmp/reader-parity/bruker/853ac97648f14a1fa767d7f3cacfc2b1/comparison.json`
and the raw `FrameMsMsInfo` assertion added to
`tmp/reader-parity/bruker/853ac97648f14a1fa767d7f3cacfc2b1/comparison-rechecked.json`.
The updated package passed all 54 CTest checks and mass-spec SDK validation.
The package service was confirmed to run from this worktree, stopped after
verification, and port 8791 was released. TSF calibration-state variants and
independent UV/analog detector units remain open separately.

#### SCIEX analysis catalogue stability — 2026-11-28

The public-reader checker now requests `analysis_index` and
`source_analysis_number` with every SCIEX analysis row. It verifies that the
published indices are contiguous and zero-based, source sample numbers are
positive, unique and ascending, analysis names are unique, and the selected
sample identified by native chromatogram IDs has exactly one matching
catalogue row. In the extraction project it reads the complete catalogue
before closing the project and again after reopening it, then compares each
ordered `(analysis_index, source_analysis_number, analysis)` tuple.

Both available paired MRM examples pass:

- `201023_Pac.wiff`: 81 analyses, source samples 1–81. Sample 31 maps to
  `201023_Pac_CStk1-04 (4)` at analysis index 30/source sample 31. The public
  MRM comparison passed with 4,364 selected points; the catalogue tuple list
  was unchanged after reopen. Report:
  `tmp/reader-parity/sciex-mrm/public-sample-31-e10552db270947d1a1b691fd5b7e42cb.json`.
- `201209_MM_2.wiff`: 74 analyses, source samples 1–74. Sample 7 maps to
  `201209_MM_2_CStk1-02` at analysis index 6/source sample 7. The public MRM
  comparison passed with 15,000 selected points; the catalogue tuple list was
  unchanged after reopen. Report:
  `tmp/reader-parity/sciex-mrm/public-sample-7-6d6f98179128456891a762a7b8bcb882.json`.

The verification ran through this worktree's packaged MCP client and service
on port 8791. Both reports have `passed: true`, zero issues, and
`catalogue_order_stable_after_reopen: true`. The service was stopped after
the runs and the port was released. The checker is
`scripts/dev/cpp/verify-sciex-mrm-parity.ps1`.

#### Missing source-analysis identifiers on single-analysis readers — 2026-11-28

`MASS_SPEC_ANALYSIS::source_analysis_number` is now optional. The SCIEX
catalogue continues to populate its vendor sample number; the single-entry
catalogue used by readers without a native analysis number now stores no value.
The read operation persists that value as SQL/JSON null, and SCIEX selection
checks that its source number is present before constructing the selected
reader. The semantic column definition and existing parity contract both
describe null for unavailable identifiers.

The packaged public mzXML check now asserts `analysis_index = 0` and a null
`source_analysis_number` after project reopen. On
`E:/example_files/ms_basic_mzxml/00_hrms_mix1_pos_mzxml_cent-r001.mzXML`, all
6,716 spectrum headers, the selected first/middle/final arrays (117 total
points), and the zero-chromatogram result passed. The public report records
the null source identifier at
`tmp/reader-parity/mzxml/21b843c4cedc46a6aaa346d47813f137/public-reader.json`.
The packaged build passed all 54 CTest checks and mass-spec SDK validation.

This verifies the mzXML public path; the optional catalogue representation
applies to every non-SCIEX factory. Additional format-specific public checks
will be collected as the field-availability matrix advances.

#### Reader-by-reader field availability — source-code baseline (2026-11-28)

This matrix records what the implementations currently expose. It is a
code-reading baseline, not a claim of field-by-field parity or complete
data-backed verification. A parser entry marked "yes" means the reader
implements the corresponding header and array accessors; it does not establish
that every array is correct for every acquisition variation.

| Reader and implementation | Spectra headers and arrays | Chromatogram headers and arrays | Source-level gaps or verification limits |
| --- | --- | --- | --- |
| mzML — `cpp/plugins/mass_spec/src/readers/reader.cpp` | Yes. XML spectrum metadata and lazy numeric arrays; precursor `spectrumRef` is resolved to scan ID. | Yes. XML chromatogram metadata and time/intensity arrays; declared time units are normalized to seconds. | Optional CV terms can be absent; several numeric accessors still use zero placeholders. Per-field missingness and array-role cases need broader fixtures. |
| mzXML — `reader.cpp` | Yes. Flat and nested scans are traversed in acquisition order; source scan number is separate from zero-based reader index. Binary m/z/intensity arrays honor precision, byte order, compression, and pair order. | No chromatogram-list implementation; reports zero channels. | `centroided`, scan statistics, precursor attributes, collision energy, and `windowWideness` are parsed when present; ISO 8601 hour/minute/second retention times normalize to seconds. Configuration and mobility remain unavailable. Public coverage passes all three matched centroid runs; the available files have no nested scans or profile representation, so those variations still need data. |
| Shimadzu TXT — `reader.cpp` | No; this is a chromatogram-only text reader. | Yes. Shared text-block parser exposes channel metadata and time/intensity arrays. | Optional numeric metadata starts as NaN and the intensity multiplier defaults to 1. A minute-to-second conversion helper exists. `karl.txt` exposes TIC, MIC, MRM, and LC status sections; MIC labels are now preserved. All public `karl.txt` points match the source text exactly after source multipliers and minute-to-second conversion. Cross-export LCD/TXT MS-trace differences remain unresolved. |
| Shimadzu ASC — `reader.cpp` | No; chromatogram-only. | Yes. Uses the shared text chromatogram block/header path. | ASC section interpretation and time unit are not empirically established. Require a representative file with a known point/time reference. |
| Shimadzu LCD — `reader.cpp` | Yes. TLM-derived discrete transition spectra and method-derived precursor, polarity, and collision-energy metadata. | Yes. Shared chromatogram block path. | The 10,458-spectrum `karl.lcd` core headers and all 20,916 points now match `karl.mzML`; the reader uses centroid mode. Scan numbers differ by the documented zero-based/public versus one-based mzML convention. Isolation target is unavailable in the LCD path; CE and 590 precursor values differ from the converted mzML. Base-peak and two TIC differences also remain source-dependent. Do not infer isolation bounds or rewrite metadata without vendor acquisition/export evidence. |
| SCIEX WIFF — `cpp/plugins/mass_spec/src/readers/reader_sciex.cpp` | Yes. Source scan metadata, TOF/MRM arrays, precursor data, and isolation bounds; supports multiple source analyses. | Yes. TIC/BPC and transition/channel traces with headers and arrays. | Parent scan is unavailable and returned as the missing-scan sentinel; mode/configuration/mobility and some activation metadata are unpopulated. Existing public evidence covers selected TOF DDA/SWATH and two MRM examples, not every method layout or asymmetric isolation case. |
| Bruker TSF — `cpp/plugins/mass_spec/src/readers/reader_bruker.cpp` | Yes. Frame metadata, calibrated spectra, MS/MS precursor and symmetric isolation bounds, source charge, and native collision energy. MS1-only precursor fields are nullable; precursor intensity is unavailable. | Yes. BPC, DAD/UV, and analog/status channels exposed through the common chart interface. | Mobility/configuration are unavailable. Calibration provenance is separate from the analysis row. UV/analog units still need an independent vendor export. |
| Bruker BAF — `reader_bruker.cpp` | Yes. Line and profile spectrum paths with source metadata and calibrated arrays. MS1 precursor/isolation/energy/charge metadata is nullable; MS2 fields align with paired mzML on all 4,194 headers. | Yes. BPC, DAD/UV, and analog/status channels. | Mobility/configuration remain defaulted. Precursor intensity is null because BAF does not provide it. Existing checks cover selected BAF centroid/profile cases; all remaining representations and detector units are not covered. |
| Agilent MassHunter QQQ — `cpp/plugins/mass_spec/src/readers/reader_agilent.cpp` | Yes. Native scan and centroid arrays with scan statistics, RT, polarity, precursor m/z, and collision energy. | Yes. Native TIC/BPC, SRM/MRM transitions, and auxiliary channels. Native RT is converted from minutes to seconds. | The three isolation-window accessors currently alias precursor m/z, and the generic header window fields remain zero-filled. Do not interpret them as real bounds. Mode/configuration/mobility/charge/parent scan are not source-populated. Positive and negative QQQ traces have public paired-mzML checks. |
| Agilent MassHunter QTOF — `cpp/plugins/mass_spec/src/readers/reader_agilent.cpp` | Yes. Native centroid and profile arrays with source scan metadata and per-scan mass calibration. Profile m/z values are calculated from the profile block's flight-time axis and the calibration referenced by that scan. | Yes. Native TIC/BPC and acquisition channels use the shared Agilent chromatogram path. | The 020/021/022 Aceton/Uracil concentration series and all six wastewater runs now match unfiltered MSConvert profile exports at first, middle, and final scans. Their paired full mzMLs are centroided and used for header alignment, not profile-array comparison. The 12 standalone calibration/blank acquisitions pass paired-centroid header and selected-array checks (2026-11-30); profile-mode arrays for this corpus remain unverified. |
| Agilent MassHunter IMS — `cpp/plugins/mass_spec/src/readers/reader_agilent_ims.cpp` | Yes. Profile arrays, frame-derived MS1/MS2 and collision energy, frame-method polarity, calibrated mass-axis bounds, and scan-level mobility; RT is seconds and mobility is milliseconds. | Yes. DAD/UV chromatograms. | Per-frame `MSMassCal.bin` records override the method default calibration. Precursor/isolation and precursor intensity are null when the source frame has no finite values; charge and parent scan remain unavailable. First/middle/final profile arrays match native data exactly. Independent vendor-application confirmation of DAD channel labels and units remains open. |
| Agilent ChemStation — `cpp/plugins/mass_spec/src/readers/reader_agilent_chemstation.cpp` | Yes when MSD data is present. `MSD1.MS`, `MSD2.MS`, numbered MSD streams, and `DATA.MS` are exposed as ordered analyses; scan IDs and RT come from source, while TIC and base-peak fields are derived from decoded arrays. | Yes. `.CH` and `.UV` channels. | Polarity, mode, configuration, and precursor fields are not source-populated. Acquisition date comes from the MS header, with a fallback to the first `Method started` event in the UTF-16 `RUN.LOG` when the MS header is absent. The representative dual-stream MS+UV and UV-only traces pass direct native-record comparisons; broader acquisition variations remain open. |
| Thermo RAW — `cpp/plugins/mass_spec/src/readers/reader_thermo.cpp` | Yes. One selected profile or centroid representation per logical scan with source scan metadata. | Yes. Native RAW provides TIC and BPC; the paired MSConvert profile/centroid mzML files in this corpus provide TIC only. | Parent scan, configuration, mobility, and precursor intensity are unavailable/defaulted. All 15 matched triplets pass complete header, selected-array, TIC/BPC, and reopen checks. Full profile arrays remain longer than centroid arrays on every scan; retrieve them with a negative minimum intensity to preserve negative baseline points. Independent vendor scan reports are still needed for source-dependent m/z bounds and precursor-intensity interpretation. |

#### Public evidence by reader output surface — 2026-11-28

This second matrix separates parser support from checks that have actually
passed through the public reader. `Full` means all rows or points in the named
field scope were checked for the cited example; it does not mean every schema
field was compared. `Selected` means only chosen rows or arrays were checked.
`Counts` means row/point counts and declared lengths were checked without full
value comparison. `None` means no public data-backed check is recorded. `N/A`
means the source format has no such output surface.

| Reader | Summary/catalogue | Spectrum headers | Spectrum arrays | Chromatogram headers | Chromatogram arrays | Unit, missing-value, and remaining evidence |
| --- | --- | --- | --- | --- | --- | --- |
| mzML | Full on centroid, profile, MRM, and tandem examples; summaries persisted after reopen. | Full for the compared header fields across each file. | Selected centroid/profile/tandem arrays; exact values on the cited compatible representations. | Full for all 26 MRM headers; other examples include zero or derived channels. | Full for 22,312 MRM points. | Declared time units normalize to seconds; 1,141 precursor references resolved. Optional CV terms and zero-filled unavailable numeric metadata still need field-specific fixtures. |
| mzXML | Full summaries for all 11 available files; source analysis number is null. | Full available headers, including matched mzML field comparisons. | First/middle/last arrays checked across 11 files; exact arrays on matched centroid pairs. Nested traversal has a synthetic fixture only. | N/A: the inspected mzXML files contain no chromatogram records and this reader publishes none. | N/A for the inspected format inputs. | RT normalizes to seconds. Unknown levels remain unknown. Some mzXML `high_mz` values are absent while paired mzML contains them; profile and real nested-scan files are still missing. |
| Shimadzu TXT | Full summary/type check on `karl.txt`; persisted after reopen. | N/A: chromatogram-only input. | N/A. | Full 90-header inventory on `karl.txt`. | Full 45,862-point comparison against source text; values match exactly after source multiplier application. | Source time in minutes converts to seconds. TXT MIC/MRM/status channels have no matched mzML point arrays; LCD/TXT differences remain unresolved. |
| Shimadzu ASC | None. | N/A: expected chromatogram-only input. | N/A. | None. | None. | No Shimadzu chromatographic ASC fixture has been found; the located `.asc` files are Raman spectra. Need a real ASC file and known time/intensity reference. |
| Shimadzu LCD | Summary and counts checked on `karl.lcd`; persisted after reopen. | Full core-field comparison on all 10,458 headers; scan is one-based in mzML and zero-based in the reader. Other reported differences: 1,763 mzML zero base-peak m/z values, two TIC values by 4 counts, 590 precursor m/z values by 0.02 Da, all 10,458 isolation targets absent in LCD, and collision energy differs from the method-derived 30 eV. | All 10,458 arrays / 20,916 points match paired mzML exactly as unordered m/z/intensity pairs. Public mode is centroid. | All 90 headers retrieved; type/counts persisted after reopen. | All 45,862 point rows are present; independent mzML matches 20/20 BPC and 19/20 TIC traces. TXT source check validates its 45,862 points, but all 60 common LCD/TXT TIC/MRM traces differ and 10 status traces match. | Preserve unresolved export differences. The scan-number offset is a numbering convention; isolation, CE, precursor and base-peak differences need acquisition/method or vendor-export evidence. TXT times are seconds after conversion; up to 0.03003 s LCD/TXT delta reflects TXT's 0.001-minute precision. |
| SCIEX WIFF | Full catalogue order/source IDs on the 81- and 74-analysis MRM files; sample 31 also verifies file name/path/directory/extension for every analysis before and after reopen. | Full checked fields for 5,311 positive DDA MS2 rows, 3,129 negative DDA MS2 rows, and 29,688 matched negative SWATH rows; positive DDA has 8,963/8,964 matched headers and negative DDA exposes 9,272 headers, all with polarity matching the native method and reference. | First/middle/final positive and negative DDA profile arrays compared; exact intensities, maximum m/z deltas 0.000031 Da positive and 0.0000301 Da negative. | Full selected MRM header sets: four traces for sample 31 and 16 for sample 7. DDA examples publish zero chromatograms. | Full sample 31 and sample 7 MRM traces; 4,364 and 15,000 points respectively, intensities exact. | All times are seconds. Negative TOF polarity now comes from the WIFF experiment header. Parent scan is unavailable and represented by the missing sentinel. No asymmetric isolation fixture was found; other MRM layouts remain open. |
| Bruker TSF | Summary/count fields checked on representative runs and survived project reopen. | All 2,955 headers checked for length, level, polarity, RT, and nullable precursor/isolation/charge fields against mzML; MS1 unavailable fields are null and all 2,144 native MS/MS collision energies match raw `FrameMsMsInfo`. | Three selected centroid arrays have exact intensities; in this acquisition-calibration fallback run, maximum m/z delta is 0.000122 Da. | All native chromatogram headers checked against SQLite on cited runs. | Every available TSF trace point matched SQLite exactly, including 530,578, 1,124,503, and 1,268,469-point runs. | Chromatogram times are seconds. DAD intensity units are absent from source descriptions; analog units are only partially declared. A post-DataAnalysis vendor spectrum export remains desirable for runs with recalibration. |
| Bruker BAF | The packaged 4,194-scan run summary and outputs survived project close/reopen. | All 4,194 headers match mzML for array length, level, polarity, RT, precursor, isolation bounds, collision energy, charge, and precursor intensity. | Three selected centroid arrays passed against mzML with zero intensity cutoffs; profile mzML arrays were not compared pointwise with native centroid arrays. | All 11 native headers per run checked against SQLite; after reopen, all 10 UV/analog headers had null precursor/product m/z. | All trace points matched SQLite exactly on cited runs, including both profile references; 751,621 points survived reopen on the checked run. | Times are seconds. UV units are absent from source descriptions; analog units are partially available. More acquisitions and independent detector-unit references remain open. |
| Agilent MassHunter QQQ | Packaged positive/negative summaries include embedded sample labels (`001_TW` and `001_1µg/l_Neo_O4__47541+Mix2_240426+Dicamba`). The positive `20250918/001.d` timestamp now matches source `AcquiredTime` exactly after reopen. | Selected spectrum headers checked; counts are 15,005 positive and 11,515 negative spectra. | Selected spectrum points checked; no profile/centroid variation is covered by these two QQQ acquisitions. | All 60 positive and 37 negative headers retrieved; declared lengths sum to persisted counts. | All 49 positive and 26 negative SRM arrays compared with paired mzML within stated time/intensity tolerances; auxiliary traces retained. | Native retention times convert from minutes to seconds. Missing timestamps remain null. Isolation bounds, mode, mobility, charge, and parent scan are not source-populated; broader QQQ variations remain open. |
| Agilent MassHunter QTOF | Packaged workflows cover the 020/021/022 concentration series, BVCZ Intra-Day 1, and all six wastewater runs; embedded sample labels and exact timestamps were asserted for the three profile-verified runs, and all six workflows reopened successfully. | Full headers align to paired mzML for the concentration series (7,761/7,805/7,870), BVCZ (677), and the three previously crosswalked wastewater runs (6,871/7,923/8,115). CE was independently compared for every MS/MS scan in all six wastewater pairs: 27,329 matches, zero mismatches. | The three concentration-series raw profiles match unfiltered MSConvert arrays. BVCZ public centroid arrays at indices 0/338/676 match paired centroid mzML (exact intensities, max m/z delta 0.00013213 Da). Wastewater native-profile arrays at first/middle/final scans match unfiltered MSConvert nonzero bins for all six runs, with exact intensities and a maximum m/z delta of 0.00006103 Da. | Concentration runs publish 15 headers each; BVCZ publishes 18; all six wastewater runs publish 16 each. | Concentration runs retain 343,706/343,702/343,703 points; BVCZ 101,059; wastewater runs retain 303,801–306,332 points. Three checked wastewater channel sets match raw records. | BVCZ timestamp `2021-01-26T18:27:21.7392660+01:00` is preserved although its paired mzML drops the offset. The three profile-verified wastewater runs retain their exact `+02:00` timestamps; the other public workflows passed project reopen. Wastewater mzMLs are centroided and not profile-array references. The reader reads fixed CE values from `AcqMethod.xml`, filters `MSPeriodicActuals.bin` candidates to that method list, and infers a missing value only when directly observed scans validate the complete configured cycle. All 27,329 MS/MS headers now match the paired mzML's 10/35 eV values with zero extraneous CE values. The 12 standalone calibration/blank acquisitions are verified in the 2026-11-30 follow-up; independent channel-label/unit confirmation remains open. |
| Agilent MassHunter IMS | Packaged public workflows cover `mix1.d` (760,028 raw scans) and `calibrant.d` (37,801 raw scans), each publishing 15 chromatograms and preserving source identity. `mix1.d` timestamp is preserved as `2019-10-09T11:08:06.7392846+02:00`. | `mix1.d`: full headers ingested and sampled raw indices verify frame metadata; all 758,457 paired mzML headers crosswalk. `calibrant.d`: all 37,599 mzML headers uniquely crosswalk by RT/mobility with no level, polarity, or CE mismatches; 202 raw-only scans remain. | `mix1.d`: first/middle/final arrays (496,128 points total) match direct `MSProfile.bin` decoding. `calibrant.d`: first/middle/final arrays (539,424 points total) match direct raw decoding. The paired IMS mzML arrays are shorter and have different TIC values, so they are not pointwise native-profile references; processing provenance remains open. | All 15 chromatogram headers retrieved for each public workflow. | `mix1.d`: 324,060 points; `calibrant.d`: 19,641 points. Both sets match raw `.cd/.cg` time/intensity records. | Mobility is milliseconds (`FrameDtPeriod=0.119736` for mix1; `0.163904` for calibrant). Reader applies the source calibration records. Precursor/isolation values remain null when absent; charge and parent scan remain unavailable. Independent vendor-application confirmation of channel labels/units remains open. |
| Agilent ChemStation | Summary identity and counts checked after reopen on dual-stream and single-stream 2DLC acquisitions plus two UV-only acquisitions. Both dual-stream rows are stable; UV-only timestamps are preserved. | Dual-stream: all 466 headers in each stream match source identity, RT, counts, TIC, and base peak. Single-stream: all 676 headers match; UV-only correctly publishes zero spectrum rows. | Dual-stream: all 8,854 `MSD1` and 426,207 `MSD2` points match direct `.MS` decoding. Single-stream: all 13,520 points match. | 2DLC `.CH` traces match all 33,601 points per acquisition. The two-channel UV-only set matches 108 traces/72,900 points; the four-channel DAD set matches 106 `.UV` plus four `.CH` traces/1,320,440 points. | All public trace times are seconds. Source-record comparisons cover `.CH` and `.UV` point values and header metadata. | These ChemStation checks use native binary records as their reference; a paired mzML is not required. Broader acquisition variations remain open. |
| Thermo RAW | All 15 RAW/profile/centroid triplets publish summaries and survive project reopen. | 124,508 raw scans (99,899 MS2) align across RAW/profile/centroid headers; TIC and BPC scan intensities match exactly across representations. | First RAW and centroid arrays match exactly on all 15 runs; full first profile arrays match their declared lengths. All profile arrays are longer than centroid arrays on every scan. | Native RAW: 2 traces (TIC/BPC) per run. Paired mzML: 1 TIC trace per run. | All 249,016 native RAW trace points and 124,508 mzML TIC points match their corresponding scan headers; max time delta 0.0000005 s, max intensity delta 0.000000501. All headers, selected spectrum rows, trace headers, and trace rows remain queryable after reopen. | Retention times and trace times are seconds. MSConvert pairs omit a separate BPC trace, but BPI values match all scan headers. `min_intensity_ms1/ms2` must be below negative baseline values for lossless profile retrieval. Source-dependent low/high m/z, base-peak m/z, and precursor intensity are recorded but not treated as equal across representations. |

This evidence matrix is intentionally narrower than the source-code baseline:
it records demonstrated public behavior for particular data, not general
support guarantees. Per-field missingness and row alignment remain open where
the cited checks compare only selected fields or point counts.

The public `read_mass_spec_files` operation reads file name, path, directory,
extension, format, counts, ranges, and timestamp from `MASS_SPEC_SUMMARY`, and
reads analysis type from `MASS_SPEC_FILE::get_type()`. Empty summary timestamps
are persisted as null; MassHunter timestamp strings with fractional seconds and
timezone offsets are retained as source text. Summary identity is now populated for the active reader
implementations, including SCIEX, Bruker TSF/BAF, Agilent MassHunter and
ChemStation, Thermo, and Shimadzu LCD; the public ChemStation and QQQ checks
verify source identity after project reopen. The QQQ summary includes format,
type, timestamp, per-spectrum metadata vectors, counts, ranges, and mobility.
Summary polarity, mode, level, and configuration vectors remain omitted from
`analyses_table`; this persistence gap is not resolved by the identity checks.

The chromatogram-only case passed through the public MCP workflow using
`E:/example_files/raw_vendor_files/shimadzu/karl.txt`: after project close and
reopen, the analysis summary reported type `chromatogram`, zero spectra, 90
chromatogram headers, and 45,862 persisted chromatogram points. The verifier
also checked each header's declared point count against the saved point table.
This confirms type persistence and trace output for this TXT file; it does not
verify every TXT time-unit variant or the ASC parser.

The paired `karl.lcd` workflow also passed after project reopen with type `MS`,
10,458 spectra, 90 chromatogram headers, and 45,862 persisted chromatogram
points. These two public runs verify the summary type distinction and point
count integrity for this LCD/TXT pair; chromatogram values and time units have
not yet been compared point-by-point with `karl.mzML`.

Both checks were repeated against the worktree package built by `sfdev package`
and its CLI-managed service on port 8791. All 54 CTest checks passed in the
package workflow. The packaged TXT and LCD results survived project reopen;
the packaged TXT run also required and verified MIC classification. The
service was stopped through the packaged CLI afterward.

Source inspection counted 20 TIC, 20 MIC, 40 transition (MRM) blocks, and 10
LC status traces in `karl.txt`, for 90 total. The parser previously labeled the
MIC blocks as generic `MS Chromatogram`; it now classifies the native `MIC`
token explicitly (and also recognizes BPC, SIC, and SIM labels). The public
workflow verifier requires a `MIC` trace ID and checks that every matching ID
retains `chromatogram_type` `MIC`; the rebuilt plugin and the saved/reopened
public workflow passed. Summing all 90 source `# of Points` declarations gives
45,862, exactly the count persisted by the reader. The independent decoder
reports 10,458 spectra and 40 chromatograms in paired `karl.mzML` (20 TIC and
20 BPC), so it cannot serve as the full reference for the TXT's MIC, MRM, or LC
status arrays.

Data-backed public checks now cover mzML centroid/profile/MRM/tandem, all
available mzXML examples, Shimadzu TXT and LCD summaries/chromatograms, SCIEX
TOF DDA/SWATH headers and MRM traces, Bruker TSF/BAF spectra and native
chromatograms, positive/negative Agilent QQQ traces, an Agilent IMS packaged
workflow, and one Thermo profile/centroid triplet. ChemStation dual-stream MS
and UV-only channels now pass public data-backed native-source comparisons;
broader ChemStation variations and Shimadzu ASC still lack coverage. IMS now has sampled public headers
and array-count coverage, but not full field-by-field public alignment or
pointwise profile/DAD parity. Across the covered readers, unavailable-value
semantics, full field-level row alignment, all channel values, and all
representation and analysis-selection variations remain incomplete as marked
in the evidence matrix above.

#### Agilent MassHunter QQQ native traces — 2026-11-27

- Added the MSScan version 5 layout and native MSPeak transition decoder in
  `reader_agilent.cpp`, including scan-count reconciliation, bounds checks,
  point-block validation, native polarity, and conversion of retention times
  to seconds. QQQ detection now accepts directories with `MSPeak.bin` when
  `MSProfile.bin` is absent. TIC, BPC, SRM transitions, and auxiliary
  instrument channels use the reader header/array interface.
- Changed `get_raw_chromatograms` to emit the typed chromatogram point table in
  batches. The MCP development check waits for workflow completion, checks the
  summary, spectrum headers/points, all chromatogram headers and their declared
  versus persisted point counts, and compares every SRM point with the paired
  mzML reference.
- `sfdev build backend --target streamfind_mass_spec_plugin` passed SDK
  validation. The MCP workflow check passed for both representative raw files
  and their generated references. Each project was closed and reopened before
  result retrieval; published inventories, point counts, and all SRM arrays
  still passed. The packaged positive/negative verification was completed on
  2026-11-28 below.

#### Agilent QQQ summary persistence and packaged polarity checks — 2026-11-28

- Filled the QQQ `get_summary()` fields for format, type, source file identity,
  timestamp, polarity/mode/level/configuration, counts, mass/time ranges, and
  ion mobility. The public analyses table continues to derive file identity
  from the input path; empty timestamps now persist as null.
- Extended `test-vendor-readers.ps1` to assert `AgilentMassHunterD`, type `MS`,
  source path/name/directory/extension, and timestamp availability after the
  project is closed and reopened. At this earlier checkpoint the two QQQ
  timestamps were null; the later source-timestamp implementation and checks
  are recorded in the 2026-11-29 entry below.
- Built the worktree package with `sfdev package`; all 54 CTest checks passed.
  Confirmed the service executable was
  `.worktrees/mass-spec-reader-extension/tmp/packaged_build/bin/streamfind-server.exe`
  on port 8791.
- The positive run `20250918/001.d` reopened with 15,005 spectra and 60
  chromatograms (76,755 points); all 49 MRM arrays matched its paired mzML
  reference. The negative run `20251009/001.d` reopened with 11,515 spectra
  and 37 chromatograms (55,245 points); all 26 MRM arrays matched the paired
  reference. Both checks also verified source summary identity, polarity, and
  declared/persisted trace lengths. The packaged service was stopped and port
  8791 was confirmed released.
- Remaining QQQ gaps include source-unavailable isolation bounds, mode,
  mobility, charge, and parent scan, plus additional acquisition and
  representation variations. The broader Phase 1 field matrix remains open.

#### Agilent MassHunter sample-name analysis labels — 2026-11-29

MassHunter QQQ folders use numbered raw directory names such as `001.d`,
while `AcqData/sample_info.xml` stores the sequence's actual `Sample Name`.
All 95 QQQ folders in the corpus have a non-empty sample name (42 distinct
labels). The reader catalogue now uses that value as an optional analysis
suffix; public names combine the raw filename stem and sample name, for
example `001_TW`. An absent or filename-equal sample name produces the filename
stem without a redundant suffix. The summary keeps its original `.d` filename,
path, and directory.

The packaged public-reader workflow now has an `-ExpectedAnalysisName` assertion
that checks the label after project close/reopen. Positive QQQ
`20250918/001.d` passed as `001_TW` (15,005 spectra, 60 chromatograms, 76,755
points; all 49 SRM arrays matched mzML). Negative QQQ `20251009/001.d` passed
as `001_1µg/l_Neo_O4__47541+Mix2_240426+Dicamba` (11,515 spectra, 37
chromatograms, 55,245 points; all 26 SRM arrays matched mzML). Regression
checks passed for QTOF `020_Aceton_Uracil_Mix1_01-r001.d` with its distinct
sample label, and IMS `mix1.d` where the embedded sample name equals the raw
filename stem. `sfdev package` passed all 54 CTest checks and mass-spec SDK
validation before the packaged checks; the worktree service on port 8791 was
stopped after verification.

#### Reader summary identity and ChemStation UV-only publication — 2026-11-28

- Updated reader summaries to populate source file name, path, directory, and
  extension across SCIEX, Bruker TSF/BAF, Agilent IMS/ChemStation, Thermo, and
  Shimadzu LCD. The public `read_mass_spec_files` operation now takes those
  identity fields from the summary, along with format, counts, ranges, and
  timestamp; analysis type continues to come from `get_type()`. Empty
  timestamps persist as null. Per-spectrum summary vectors are available from
  the reader API but are still not stored in `analyses_table`.
- `read_mass_spec_files` emits typed spectrum-header and chromatogram-header
  tables even when a selected analysis has no rows for one of those surfaces.
  This keeps the public output inventory valid for chromatogram-only inputs.
- The packaged ChemStation 2DLC MS+UV workflow for
  `E:/example_files/raw_vendor_files/agilent_chemstation/2DLC/250626_Mix-1_50x100ng-mL 2025-06-26 09-05-34/001-D2F-B1-Flush.D`
  reopened with 466 spectra, one chromatogram, and 33,601 points. Summary
  identity matched the source and the acquisition timestamp was non-empty.
- The packaged UV-only workflow for
  `E:/example_files/raw_vendor_files/agilent_chemstation/250513_Pac_Frei 2025-05-13 18-16-09/250313_Pac_Frei--002.D`
  reopened with type `UV`, zero spectra, 108 chromatogram headers, and 72,900
  points. Header lengths matched the persisted point count. Its UV records do
  not contain an absolute timestamp, but the associated UTF-16 `RUN.LOG` does.
  The reader now falls back to its first `Method started` timestamp only when
  the MS header has no acquisition date; the public summary retained the exact
  log value `18:21:52 05/13/25` after reopen. This is the method-start time and
  can precede detector sampling; the log also contains later reanalysis events.
  The MS+UV run still uses its MS-header timestamp. No independent detector-
  value or paired-mzML comparison is claimed.
- Rechecked the packaged positive and negative MassHunter QQQ workflows:
  15,005/11,515 spectra, 60/37 chromatogram headers, and 76,755/55,245 points.
  All 49/26 SRM transition arrays again matched their paired mzML references.
  The service executable belonged to this worktree's `tmp/packaged_build` and
  port 8791 was released after verification.
- Extended and ran the SCIEX sample 31 public workflow against the packaged
  reader. It checked file name, path, directory, and extension for all 81
  catalogue rows before and after project reopen. The existing paired MRM
  comparison still passed for all four traces and 4,364 points; the report is
  `tmp/reader-parity/sciex-mrm/public-sample-31-99f5d8ec8b514cdb862390b61d4e86ec.json`.
- The summary and empty-output changes rebuilt with `sfdev build backend
  --target streamfind_mass_spec_plugin`; all 13 focused mass-spec CTest checks
  passed. The UTF-16 `RUN.LOG` timestamp fallback then passed the same focused
  suite, and `sfdev package` passed all 54 CTest checks before packaging the
  final reader. The UV-only timestamp assertion and MS+UV regression both
  passed against that package.
- The broader summary-field, unit, missing-value, detector-channel, and
  source/mzML comparison matrices remain open.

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

#### SCIEX TOF isolation verification — 2026-11-27

The SCIEX reader now exposes DDA/SWATH isolation center, lower bound and upper
bound through the normal spectrum-header contract. SWATH method windows set
the reader's experiment count to one survey experiment plus the method's
window count, so each product scan is assigned to its matching method range.
For legacy TOF DDA headers, the repeated 1.0 Da method width is converted to
0.5 Da lower/upper offsets around the precursor m/z. The public development
check is `scripts/dev/cpp/verify-sciex-tof-isolation.ps1`; it reads the WIFF and
mzML files through `mass_spec.base.read_mass_spec_files` and compares public header
results in scan order, aligning any omitted converted scans by retention time
and window.

The user workbook `H:/Project_241206_Kooperationslabor/Swath-Fenster.xlsx`,
sheet `Tabelle1`, labels the `Start` and `Ende` columns as m/z. Its negative
schedule has these 12 ranges, all matched against the negative SWATH WIFF
method stream:

`60–95.3`, `94.3–120.7`, `119.7–161.6`, `160.6–195.9`, `194.9–221.7`,
`220.7–248.5`, `247.5–285.6`, `284.6–321.8`, `320.8–362.7`, `361.7–427.6`,
`426.6–586.4`, `585.4–999.6`.

The workbook's positive schedule has 11 ranges:

`59.5–81.2`, `80.2–107.5`, `106.5–143.7`, `142.7–181.3`, `180.3–219.4`,
`218.4–255.1`, `254.1–298.3`, `297.3–340.2`, `339.2–442.1`, `441.1–532.4`,
`531.4–999.6`.

Public-reader comparisons:

- Positive DDA: `E:/example_files/raw_vendor_files/sciex/tof/220104_1_1.wiff`
  against `220104_1_1-vorl1.mzML`; all 5,311 MS2 headers matched with zero
  target or bound difference.
- Negative DDA: `H:/Project_241206_Kooperationslabor/neg/241022_1/241022_1_1.wiff`
  against the generated vendor-centroided mzML; all 3,129 MS2 headers matched
  with zero target or bound difference.
- Negative SWATH: `.../neg/241022_1/241022_1_23.wiff` against both generated
  profile and vendor-centroided MS2-only mzML exports. The WIFF has 29,692 MS2
  headers; each export contains 29,688. All 29,688 reference scans aligned,
  all 12 windows matched, and the four absent trailing source scans were
  identified as reader scan IDs 32163–32166.
  Maximum target difference was zero, maximum lower/upper-bound difference
  was 0.00003 Da, and maximum matched retention-time difference was zero.
- Positive SWATH: `H:/Project_241206_Kooperationslabor/pos/220104_1/220104_1_23.wiff`
  against its paired `220104_1_23-ZAW1299374_swath.mzML`. The raw source has
  29,703 MS2 headers and the mzML has 29,700; all reference rows aligned, with
  the final three raw scans absent from the conversion. All 12 source/mzML
  windows matched; maximum target delta was zero, lower/upper-bound delta was
  0.00003 Da, and RT delta was zero. No asymmetric offsets were present. The
  positive workbook schedule is not a matched schedule for this 2022 run: its
  339.2–442.1 interval combines the raw method's adjacent 339.2–385.7 and
  384.7–442.1 windows. Use the raw method and paired mzML for this run's
  expected windows. Public comparison report:
  `tmp/reader-parity/sciex-isolation/220104_1_23-a88e969856fb4ee080f52bd9d2526e2e.json`.

The profile SWATH export used MSConvert 3.0.22340.6fe44c6 with
`--filter "msLevel 2"`; the vendor-centroided export used
`--filter "peakPicking vendor msLevel=1-" --filter "msLevel 2"`. Raw/mzML
reports are under `tmp/reader-parity/sciex-isolation/` and run logs are under
`tmp/logs/` in this worktree.

A read-only method-header sweep of the 1,892 positive/negative H: WIFF files
plus the local E: SCIEX TOF file opened all 1,893 files successfully. It found
24,648 `ExperimentHeader` value pairs of `(1.0, 1.0)` and 319 `SWATHMethod`
streams, each with 12 windows. No asymmetric isolation offsets were present.
Therefore asymmetric parsing remains unverified until a suitable native
WIFF/mzML pair is added; the existing comparisons verify exact available
bounds but do not claim asymmetric fixture coverage.

#### SCIEX compact MRM payload-offset and chromatogram verification — 2026-11-28

Public parity on a two-period MRM sample exposed a shared record-framing bug in
`read_idx_float_records()`. The WIFF `Idx` offsets point into the scan data area
after a 24-byte sample-block header, as already handled by the TOF scan reader.
The MRM float reader omitted that header size. With ten fields per record, it
therefore read the previous record's final six values followed by the current
record's first four. With four fields per record, the 24-byte error crossed two
record boundaries. This made channels appear cyclically reordered and shifted
their values by one or two points. The earlier sample-31 workaround discarded
three records and rebased the times, masking this offset for two-channel
records while dropping valid endpoints.

The MRM reader now uses the same 24-byte sample-data base as the TOF reader,
with checked bounds, and compact MRM traces retain all index records at their
original seconds-normalized timestamps. The three-record skip and time-origin
rebasing have been removed.

**Single-period sample 31.** The matched pair is
`E:/example_files/raw_vendor_files/sciex/201023_Pac.wiff` with its adjacent
`201023_Pac.wiff.scan` sidecar and
`E:/example_files/raw_vendor_files/sciex/as_mzML/201023_Pac (2)..mzML`. The
mzML labels the two SRM traces Q1 854.233, Q3 569.1/285.9, and collision
energies 13/21. Native public headers report Q1 854.23 (0.003 Da rounding
difference) and matching Q3/CE. Sample 31 maps by native transition IDs to
analysis `201023_Pac_CStk1-04 (4)`. TIC, BPC, and both SRM traces now match all
1,091 points with zero intensity error; maximum RT difference is
0.00000696 seconds. The reopened project retained 81 summary rows, four
headers, and 4,364 points. Report:
`tmp/reader-parity/sciex-mrm/public-sample-31-37be9d8b21d54ab7b20d23da700b68c2.json`.

**Two-period sample 7.** The matched pair is
`E:/example_files/raw_vendor_files/sciex/201209_MM_2.wiff` with its adjacent
`.wiff.scan` sidecar and
`E:/example_files/raw_vendor_files/sciex/as_mzML/201209_MM_2.mzML`. The public
reader maps sample 7 to `201209_MM_2_CStk1-02`. Its 16 MS traces comprise TIC,
BPC, ten transitions with 800 points in period 1, and four transitions with
900 points in period 2 (15,000 point rows total). Every intensity matches the
matched mzML exactly; maximum RT difference is 0.00001465 seconds. The
reopened project retained 74 summary rows, all 16 headers, and all 15,000
points. Report:
`tmp/reader-parity/sciex-mrm/public-sample-7-cdf657b8f47841fca256782cde7ff3e9.json`.

The packaged check is `scripts/dev/cpp/verify-sciex-mrm-parity.ps1`; it reads
the WIFF analysis catalog, selects the matched sample, checks transition
metadata and all trace points, and repeats summary/header/point retrieval after
closing and reopening the project. A fresh unfiltered MSConvert export and an
export using `--ignoreMissingZeroSamples` remain under
`tmp/reader-parity/sciex-mrm/`; the option did not change the point layout. The
reference mzML also contains a non-MS `Agilent Pump - Agilent Pump Pressure
(0) (channel 1)` trace, for which the WIFF reader exposes no corresponding
native channel. The final worktree package was built with `sfdev package`; all
53 CTest tests passed.

#### Bruker TSF/BAF chromatogram and spectrum verification — 2026-11-27

Added `scripts/dev/cpp/verify-bruker-reader-parity.ps1` and its independent
raw/mzML comparator `scripts/dev/cpp/compare_bruker_reader_parity.py`. The
check runs `mass_spec.base.read_mass_spec_files`, spectrum-header/array operations,
and chromatogram-header/array operations through the public MCP workflow. It
captures chromatogram points in filtered pages under the worktree's `tmp/` so
large detector channels do not accumulate in PowerShell memory. The comparator
checks public output against an independently decoded mzML and each raw
`chromatography-data.sqlite` trace source/chunk.

Representative matched pairs:

- TSF: `E:/example_files/ms_merck/More Data OLED Routine for Ricardo/ACC1_28203_3_blank_P1-E-1_1_2022_13794.d`
  against the same-basename `.mzML` in that directory. All 2,953 public
  spectrum headers aligned with mzML in count, array length, level, polarity,
  and retention time (maximum delta 0.000122 seconds). Selected spectra
  0/1476/2952 had identical point counts and intensities; their maximum m/z
  differences were 0.03177, 0.03198, and 0.03190 Da. This is outside the
  0.005 Da comparison tolerance. The existing mzML records ProteoWizard
  3.0.24040 and centroided representation for all 2,953 spectra. Fresh
  ProteoWizard 3.0.22340 exports were made under the worktree's `tmp/`:
  unfiltered output is profile (all 2,953 spectra), while
  `peakPicking vendor msLevel=1-` output is centroid (all 2,953). Only the
  centroided export is a representation-compatible comparison; it reproduces
  the native reader's point counts and intensities for the sampled spectra but
  retains the same m/z offset. The unfiltered profile array lengths differ
  substantially and are not a valid point-for-point centroid comparison.
- Calibration provenance explains that offset. All TSF frames use acquisition
  `MzCalibration` ID 1 in `analysis.tsf`. The file also contains a newer
  DataAnalysis calibration state (state 1, dated 2025-09-30) with a frame map
  covering all 2,953 frames and ModelType 1 coefficients. The native reader's
  selected m/z values reproduce those DataAnalysis coefficients within
  0.00012 Da. Fresh MSConvert vendor-centroided m/z values reproduce the
  acquisition coefficients, including the acquisition temperature adjustment,
  within 0.00000022 Da. Thus the ~0.032 Da difference is calibration-state
  selection, not centroiding. The user confirmed on 2026-11-27 that a valid,
  frame-mapped DataAnalysis calibration in `calibration.sqlite` is authoritative
  when present; `analysis.tsf` holds the acquisition-time calibration and is
  the fallback when no mapped DataAnalysis coefficients are available. The
  current reader already follows this policy and reports acquisition-calibrated
  frames in its calibration provenance. The paired MSConvert mzML therefore
  remains useful for validating acquisition-time calibration, while a
  post-DataAnalysis vendor export would add an independent reference for the
  later state if available.
- The fresh vendor-centroid conversion was also run under GDB and completed
  normally; its mzML SHA-256 is identical to the non-debug conversion. The
  installed `msconvert.exe` has no symbol table, the installation has no PDB,
  and GDB reported missing debug information for loaded libraries, preventing
  source-level breakpoints in the calibration routine. Raw SQLite coefficients,
  native-frame TOFs, and output m/z were instead checked independently against
  both calibration formulas. Debugger transcript: `tmp/logs/msconvert-tsf-gdb.log`.
- The TSF reader published 18 trace headers and 1,268,469 points. All header
  identities, classifications, units available in the source descriptions,
  wavelengths, lengths, times, and intensity values matched the raw SQLite
  trace database exactly after its float32 time conversion. This includes four
  UV/DAD channels at 210, 254, 280, and 340 nm and 13 analog channels, including
  pressure, flow, solvent ratios, temperatures, and instrument status. The DAD
  source descriptions carry no intensity unit. Temperature descriptions in
  this TSF database contain a replacement character in place of the degree
  symbol; the reader preserves that source text.
- The TSF mzML contains TIC and BPC only. The native BPC is sparse (741 points
  versus 2,953 mzML BPC points); all 741 native points matched a nearby mzML
  point within 0.000230 seconds with identical intensity. mzML TIC has no
  corresponding native `TraceSources` entry. MSConvert did not preserve the
  UV/analog channels, so a vendor-exported channel table is still needed for
  independent detector-value/unit validation.
- BAF: `E:/example_files/raw_vendor_files/bruker/ACC1_25777_1_blank_P1-A-1_1_2022_9271.d`
  against `E:/example_files/raw_vendor_files/bruker/centroided/ACC1_25777_1_blank_P1-A-1_1_2022_9271.mzML`.
  All 4,194 public spectrum headers aligned in count, array length, level,
  polarity, and retention time (maximum delta 0.000242 seconds). Selected
  spectra 0/2097/4193 had identical point counts and intensities, with maximum
  m/z difference 0.002214 Da, within tolerance.
- The BAF reader published 11 trace headers and 751,621 points; all metadata,
  times, and values matched raw SQLite exactly. The channels are BPC, two UV/DAD
  traces at 254 and 310 nm, and eight analog traces for pressure, flow, solvent
  ratios, and temperatures. UV units are absent from the source descriptions;
  bracketed analog units are preserved. The BAF mzML contains TIC/BPC only.
  Its sparse native BPC (1,047 points) matched all nearest mzML BPC points
  within 0.001301 seconds with identical intensities. The BAF profile mzML and
  the second BAF run were initially unverified; the second run is now covered
  below. Both profile references are now covered by the bounded-memory check
  recorded after the second-run entry.

The current report files are under `tmp/reader-parity/bruker/` (TSF run
`370a5e8e0bf346ecb6ab68855375b718`, BAF run
`4d40917ca43e43a685ac703c1aa5153d`, second BAF run
`2d17b7d47fa445dc976be16af80cb355`, BAF profile runs
`5d848c4d9be54a408d4b7e92b08ee2e3` and
`edc69b974ed14408ad3bb191bf77b13b`, and fresh MSConvert exports under
`msconvert-3.0.22340/`). Build targets
`streamfind_mass_spec_plugin` and `streamfind_mcp` were current and reported no
work to do. No Bruker reader source changes were needed for these trace arrays.
Both available BAF profile references are now covered by the bounded-memory
check below. Remaining Bruker work is coverage of other candidate runs and
obtaining independent UV/analog channel units and values. A post-DataAnalysis
TSF reference would add an independent numerical check for the selected
recalibration state.

#### Bruker second BAF run verification — 2026-11-28

Verified
`E:/example_files/raw_vendor_files/bruker/ACC1_25777_1_P1-A-7_1_2022_9272.d`
against
`E:/example_files/raw_vendor_files/bruker/centroided/ACC1_25777_1_P1-A-7_1_2022_9272.mzML`
through the isolated packaged public reader on port 8791. The report is
`tmp/reader-parity/bruker/2d17b7d47fa445dc976be16af80cb355/comparison.json`.

- All 4,172 public spectrum headers matched the mzML count, lengths, levels,
  polarity, and indices; the largest retention-time difference was
  0.000242 seconds. Selected spectra 0, 2085, and 4171 had matching point counts
  and identical intensities. Their maximum m/z differences were 0.001162,
  0.001134, and 0.001168 Da, within the 0.005 Da comparison tolerance.
- All 11 public chromatogram headers and 751,584 points matched the raw
  `chromatography-data.sqlite` traces exactly, including time and intensity
  values. The channels are BPC, DAD signals at 254 and 310 nm, pressure, flow,
  solvent ratios A-D, and left/right temperatures.
- The sparse native BPC has 1,010 points versus 4,172 mzML BPC points. Every
  native point matched its nearest mzML point within 0.001227 seconds with
  identical intensity. As in the first run, mzML carries no UV/analog traces.
- The paired centroid comparison passed with no warnings. This run did not
  include a saved-project reopen check. Both available BAF profile references
  are covered in the following entry.

#### Bruker BAF profile verification — 2026-11-28

Added streaming mzML decoding to `scripts/dev/cpp/reader_mzml_reference.py`.
It releases each completed XML spectrum after retaining its header, and the
`--spectrum-indices` option decodes binary arrays only for selected scans. The
Bruker verifier's `-SelectedMzmlSpectrumArrays` option uses this mode, while
the default still decodes every array. The comparator keeps profile and
centroid spectra distinct: it checks compatible headers and records
representation differences, but does not assert pointwise equality between a
profile scan and a centroid scan. `-Packaged -ServiceEndpoint` directs the MCP
client to the isolated worktree package service.

Both profile references were processed in this mode through the packaged
public-reader workflow on port 8791:

- Blank BAF: `E:/example_files/raw_vendor_files/bruker/ACC1_25777_1_blank_P1-A-1_1_2022_9271.d` against `E:/example_files/raw_vendor_files/bruker/profile/ACC1_25777_1_blank_P1-A-1_1_2022_9271.mzML`. All 4,194 headers aligned in index, level, polarity, and retention time (maximum delta 0.000242 seconds). The mzML declares profile mode for all spectra while the native reader returns centroid mode. Selected profile spectra 0/2097/4193 each contain 513,281 points, compared with 1,108/727/796 native points; these arrays are not representation-compatible and were not compared numerically. All 11 chromatogram headers and 751,621 points matched raw SQLite exactly. The sparse native BPC (1,047 points) matched the nearest profile mzML BPC points within 0.001301 seconds with identical intensity. Report: `tmp/reader-parity/bruker/5d848c4d9be54a408d4b7e92b08ee2e3/comparison.json`.
- Second BAF: `E:/example_files/raw_vendor_files/bruker/ACC1_25777_1_P1-A-7_1_2022_9272.d` against `E:/example_files/raw_vendor_files/bruker/profile/ACC1_25777_1_P1-A-7_1_2022_9272.mzML`. All 4,172 headers aligned with the maximum retention-time delta of 0.000242 seconds. All mzML spectra are profile while native spectra are centroid. Selected profile arrays at 0/2085/4171 each contain 513,281 points, compared with 1,052/670/704 native points; no pointwise equality is claimed. All 11 chromatogram headers and 751,584 points matched raw SQLite exactly. The sparse native BPC (1,010 points) matched nearest profile BPC points within 0.001227 seconds with identical intensity. Report: `tmp/reader-parity/bruker/edc69b974ed14408ad3bb191bf77b13b/comparison.json`.
- Each profile input is about 17 GB. During the first profile decode, the Python decoder's observed working set was about 107 MB while streaming the file. The selected-array reports retain all headers and chromatograms plus only the three requested spectrum arrays. Both checks passed with no integrity issues; their only warning is the expected profile/centroid mismatch across all spectra. Project reopen was not part of these profile runs.

The updated parity helper uses the packaged MCP executable and package
catalogue, with the explicit service endpoint when `-Packaged` is supplied. An
initial profile attempt using the default build-tree MCP did not complete
because it connected outside the intended package service; the helper now
supports the explicit package endpoint and both final profile checks used it.
No Bruker reader source changes were needed.

#### Additional Bruker TSF run and calibration cross-check — 2026-11-28

Verified
`E:/example_files/ms_merck/More Data OLED Routine for Ricardo/ACC1_27170_1_blank_P1-A-1_1_2022_11833.d`
against its same-basename mzML through the packaged public reader on port 8791.
The run contains 3,051 spectra and 17 native chromatograms (1,124,503 points).
All spectrum headers matched count, array length, level, polarity, and index;
maximum RT delta was 0.000122 seconds. Selected spectra 0/1525/3050 had
matching point counts (1,645/930/928) and identical intensity arrays. The
median signed public-minus-mzML m/z deltas were 0.001709/0.003629/0.003628 Da;
maximum deltas were 0.010762/0.010741/0.010746 Da. Report:
`tmp/reader-parity/bruker/294a5ce48a56483d94be438663435e26/comparison.json`.

The 17 trace headers and all 1,124,503 public points matched the raw SQLite
trace chunks exactly. This run has BPC, three DAD channels at 270, 350, and
254 nm, and 13 analog traces for pressure, flow, solvent ratios, tuning,
temperatures, and UV lamp voltage. Native BPC is sparse (774 points versus
3,051 mzML points); every point matched the nearest mzML point within
0.000234 seconds with identical intensity.

`calibration.sqlite` contains DataAnalysis calibration state 1 dated
2025-05-12, with ModelType 1 frame calibrations mapped to all 3,051 frames.
`analysis.tsf` assigns every frame to acquisition calibration ID 1. The reader
therefore uses the mapped DataAnalysis coefficients under the policy confirmed
by the user. A fresh ProteoWizard 3.0.22340 vendor-centroided export from this
raw directory retained the same point counts and intensities as the public
arrays and reproduced the same selected m/z delta metrics as the existing
matched mzML. This supports the interpretation that the matched mzML reflects
the acquisition calibration; it is not an independent post-DataAnalysis
calibration reference. Fresh export:
`tmp/reader-parity/bruker/msconvert-3.0.22340/tsf-27170-blank-centroid/ACC1_27170_1_blank_P1-A-1_1_2022_11833.mzML`.
Its public-reader report is
`tmp/reader-parity/bruker/c2fcb611be824d929d4fa219181cce20/comparison.json`.
A vendor export made after DataAnalysis calibration, or calibrant reference
masses for this run, is still needed to independently validate absolute m/z
under the selected later calibration state. No reader code changes were needed.

#### TSF acquisition-calibration fallback verification — 2026-11-28

Verified
`E:/example_files/ms_merck/More Data OLED Routine for Ricardo/ACC1_27989_3_blank_P1-E-3_1_2022_13395.d`
against its same-basename mzML through the packaged public reader on port 8791.
This acquisition has no `calibration.sqlite`; `analysis.tsf` contains two
`MzCalibration` rows and every frame references acquisition calibration ID 1.
The reader's acquisition-calibration fallback produced no m/z warnings.

- All 2,955 spectrum headers aligned in count, length, level, polarity, and
  index; maximum RT delta was 0.0001224 seconds.
- Selected spectra 0/1477/2954 had matching lengths (1,841/1,262/1,634) and
  identical intensity arrays. Maximum m/z deltas were 0.0001209/0.0001216/
  0.0001212 Da, within the 0.005 Da comparison tolerance.
- All 11 chromatogram headers and 530,578 points matched raw SQLite exactly.
  Channels include DAD at 370 and 254 nm, pressure, flow, four solvent ratios,
  and left/right temperatures. The sparse 763-point native BPC matched nearest
  mzML BPC points within 0.000221 seconds with identical intensity.
- The public-reader comparison passed without warnings. Its project was then
  closed and reopened through the public result-inventory operation; all
  published outputs remained readable and their counts agreed with the saved
  headers: one summary row, 2,955 spectrum headers, 4,737 selected spectrum
  points, 11 chromatogram headers, and all 530,578 chromatogram points. The
  verifier now records and asserts these persistence counts. Comparison report:
  `tmp/reader-parity/bruker/3a43d303cec04a698cd6a760f03c47e5/comparison.json`;
  reopen evidence: `tmp/reader-parity/bruker/3a43d303cec04a698cd6a760f03c47e5/public-reader.json`.

This confirms the acquisition-calibration fallback on a matched TSF/mzML pair.
No Bruker reader source changes were needed.

#### Precursor scan linkage and corrected-package regression — 2026-11-28

Implemented and persisted precursor scan identity across the reader boundary.
The mzML reader recognizes scan identifiers in both `scan=` and `scanId=` IDs,
retains each precursor's `spectrumRef`, and resolves it after all spectrum IDs
are indexed. `MASS_SPEC_MISSING_SCAN_NUMBER` is `-1`; readers without a parent
scan return that value with one entry per spectrum. The public
`precursor_scan` column is nullable and is ordered after mobility in the
runtime and semantic result schemas. Explicit scan ID zero remains valid.
The independent mzML decoder resolves the same references and the parity
comparator checks exact parent scan IDs and flags unresolved references.

Added the pure scan-ID and precursor-reference resolution helpers to
`reader_mzml_precursor.hpp` and a focused native contract at
`tests/unit/mzml_precursor_contract.cpp`. It checks `scan=` and `scanId=`
parsing, valid scan zero, absent/malformed/overflow IDs, forward references,
missing links, and vector alignment. The new focused CTest passed. The Windows
package was then rebuilt in this worktree with `sfdev package`; mass-spec SDK
validation passed and all 54 CTest tests passed. Through that rebuilt package's
public service on port 8791, tandem centroid mzML comparison passed for 1,886
spectra, including all 1,141 referenced precursor scans, and the project reopen
check passed. Latest report:
`tmp/reader-parity/mzml/f1044b30011b48f4889d6eec258c6792/comparison.json`.
The previous corrected-schema package report is also retained at
`tmp/reader-parity/mzml/48b68da8d0db4ea1b9b6e4a787ff19a5/comparison.json`.
After that package build, corrected-schema regressions also passed for the
profile mzML (859 spectra; report
`tmp/reader-parity/mzml/9f26ac11abc74ca2a8513215450a711a/comparison.json`)
and chromatogram-only MRM mzML (26 traces, 22,312 points; report
`tmp/reader-parity/mzml/272a47c8e72549d794d640b745173d7b/comparison.json`),
both with successful project reopen.

The SCIEX WIFF public-reader check for sample 31 passed after the change:
four native chromatogram headers and all 4,364 selected points matched, and
reopen preserved 81 summary rows, four headers, and all selected points.
Report:
`tmp/reader-parity/sciex-mrm/public-sample-31-b29de47bbff1455e9b23c58a2e524571.json`.
A packaged Bruker TSF regression also passed with 2,955 spectrum headers,
11 chromatogram headers, 530,578 chromatogram points, and successful project
reopen; report:
`tmp/reader-parity/bruker/f597295e18244948a469f1489ca0a759/comparison.json`.
This Bruker run is an integration regression; its comparator does not yet
assert precursor-scan values. Other vendor readers still need direct coverage
of the sentinel and nullable persistence behavior.

#### Bruker TSF full OLED Routine public verification — 2026-11-30

Expanded the packaged public-reader comparison to every one of the 31 TSF
acquisitions under
`E:/example_files/ms_merck/More Data OLED Routine for Ricardo`, each paired
with its same-basename mzML. All 31 passed summary, complete spectrum-header,
first/middle/final selected-array, chromatogram-header, full chromatogram-array,
and project close/reopen checks. Across the corpus, 115,828 spectra and
36,617,502 native chromatogram points were read. Every native trace identity,
time, and intensity matched `chromatography-data.sqlite` exactly (zero
mismatches and zero maximum time/intensity delta); all 93 selected spectrum
arrays retained exact intensities.

Three acquisitions lack `calibration.sqlite`; their selected m/z arrays match
the acquisition-time mzML within 0.000122 Da with no m/z warnings. Of the 28
runs containing mapped DataAnalysis calibration, 26 produce selected m/z
warnings against acquisition-time mzML (76 warning entries; maximum delta
0.041352426 Da). Selected intensities remain exact. This supports a different
calibration state in the reference pair but does not independently validate
absolute calibrated m/z. The calibration policy is settled: use valid,
frame-mapped DataAnalysis calibration when present and `analysis.tsf`
acquisition calibration otherwise. Obtain a post-DataAnalysis vendor spectrum
export or calibrant reference set to validate absolute m/z on calibrated runs.

The 31-row acquisition/results table and summary statistics are in
`.plans/completed/reader_parity_corpus.txt`. Per-run public evidence is in
`tmp/reader-parity/bruker/<report-id>/comparison.json`; the batch and summary
artifacts are under `tmp/scratch/bruker-tsf-*`. The verifier was optimized to
use public API row counts while retaining point-by-point comparison of every
saved chromatogram point.

#### Thermo profile/centroid verification — 2026-11-28

The representative matched triplet is
`E:/example_files/raw_vendor_files/thermo/others/22090901_H2O_1_pos.raw`,
`E:/example_files/raw_vendor_files/thermo/others/profile/22090901_H2O_1_pos.mzML`,
and
`E:/example_files/raw_vendor_files/thermo/others/centroided/22090901_H2O_1_pos.mzML`.
No new MSConvert output was required. The worktree check is
`scripts/dev/cpp/test-thermo-cross-format.ps1`; it stages uniquely named copies
under worktree `tmp/scratch/` so the public analysis results cannot collide on
the shared basename. It reads all three inputs in one disposable project,
waits for the workflow, pages all spectrum headers, and retrieves full point
arrays for the first scan through public MCP operations.

The isolated package was built with `sfdev package`; its CTest run passed all
53 tests. The package-managed service was verified healthy on port 8791, and
the packaged MCP check completed successfully with
`pwsh -NoProfile -File scripts/sfdev.ps1 script run cpp/test-thermo-cross-format.ps1 -- -SkipBuild -Packaged`.
Each input returned 7,028 scans (1,172 MS1 and 5,856 MS2). Scan identity and
the required shared metadata passed across the RAW, profile mzML, and centroid
mzML headers; the largest retention-time difference was 0.000062 seconds.
The profile mzML declares every scan profile (`mode=0`), while the centroid
mzML declares every scan centroid (`mode=1`). Across all 7,028 matched scans,
the profile array is longer every time (7,028 longer, zero equal, zero
shorter). The first scan has 9,152 profile points versus 639 centroid points.
The RAW and centroid first-scan arrays both contain 639 points and match
exactly for every m/z and intensity value (maximum error 0 Da).

The source-dependent header fields `lowmz`, `highmz`, `bpmz`, `bpint`, `tic`,
and `precursor_intensity` are present and numeric, but are not asserted equal
across sources. The report records their differences; for example, RAW versus
centroid `lowmz` differs by up to 76.602425 Da and `precursor_intensity` by up
to 245,480,960 in the reader's reported intensity units. These fields need
separate characterization before they can be treated as parity failures.
After the initial read, the check closed and reopened its project through the
public API. The persisted three-row summary, all 21,084 spectrum headers, and
all 10,430 selected first-scan points remained queryable with their expected
row counts. The project was closed again and the staged data/project files
were removed. This completes representative Thermo profile/centroid selection
and saved-project coverage; broader Thermo runs remain open.

#### Thermo RAW profile/centroid corpus and chromatograms — 2026-11-30

Expanded the public packaged-reader check to all 15 matched triplets: the 12
RAW acquisitions in `E:/example_files/raw_vendor_files/thermo/others` and the
three `210705_mix1` concentration acquisitions in `thermo/`. Across 124,508
scans (99,899 MS2), all RAW/profile/centroid headers align; profile mzML
declares profile mode and has more array points than centroid mzML on every
scan. The first RAW and centroid arrays match exactly for every run, and all
first profile arrays return their complete header-declared lengths. TIC and
BPC scan-header intensities match across all three representations exactly.

Each native RAW run exposes TIC and BPC (249,016 points total); each paired
profile and centroid mzML exposes one TIC trace (124,508 points per export
set). Every public trace's time/intensity values match its spectrum-header
RT/TIC/BPI values. Maximum trace time difference is 0.0000005 seconds and
maximum intensity difference is 0.000000501. All 15 workflows persisted their
summary, complete spectrum headers, selected first-scan arrays, chromatogram
headers, and every chromatogram point through project close/reopen.

The harness preserves negative profile baseline values by setting
`min_intensity_ms1` and `min_intensity_ms2` to the lowest finite double; a
zero minimum had dropped negative points and falsely failed the header-length
check. It also retries up to four transient packaged-service response errors
while polling workflow state. The detailed 15-run scan/trace table is in
`.plans/completed/reader_parity_corpus.txt`; each `sfdev` run log is under
`tmp/logs/sfdev-script-*.log`.

The paired MSConvert profile and centroid exports contain TIC but no BPC
chromatogram. Native BPC is checked completely against its per-scan BPI
header values, which align exactly with both mzML header sets. An independent
vendor scan report is still needed to characterize source-dependent `lowmz`,
`highmz`, `bpmz`, and `precursor_intensity`; those values remain visible in
the per-run logs and are not treated as parity failures.

#### Shimadzu TXT source integrity and LCD/mzML cross-check — 2026-11-28

The matched inputs are `E:/example_files/raw_vendor_files/shimadzu/karl.txt`,
`karl.lcd`, and `karl.mzML`. The public packaged-reader TXT workflow was rerun
with source-point verification and project close/reopen. It returned type
`chromatogram`, zero spectra, 90 chromatogram headers, and 45,862 points. Every
time and intensity value matched the source TXT sections exactly (maximum
deltas 0 seconds and 0 intensity) after applying the source
`Intensity Multiplier` to both LC chromatogram and LC status sections, and
converting source minutes to seconds. The public export is
`tmp/reader-parity/shimadzu/karl-txt-public.json`.

The paired packaged LCD export returned type `MS`, 10,458 spectra, 90
chromatogram headers, and 45,862 points. The cross-export checker matched 70
same-ID traces: all 10 LC status traces agree within the configured tolerances,
while all 20 TIC and 40 MRM traces differ in intensity. The largest intensity
difference is 382,956; the maximum time difference is 0.030029297 seconds,
consistent with the TXT source's 0.001-minute time precision. LCD has 20 BPC
traces without same-ID TXT counterparts; TXT has 20 MIC traces without
same-ID LCD counterparts. This establishes that TXT parsing is faithful to
its source but does not explain why LCD and TXT exports differ. Preserve the
differences and investigate their export/acquisition semantics before changing
reader output values.

The independent `karl.mzML` reference contains 20 TIC and 20 BPC traces. Its
point arrays match 20/20 LCD BPC traces and 19/20 LCD TIC traces exactly. The
unmatched TIC is `10-14MS(E+) TIC`; the cause remains open. The mzML reference
does not provide the TXT MIC, MRM, or status trace arrays, so it cannot resolve
those comparisons. The combined comparator report is
`tmp/reader-parity/shimadzu/karl-lcd-txt-comparison.json`; public LCD and mzML
exports are `tmp/reader-parity/shimadzu/karl-lcd-public.json` and
`tmp/reader-parity/shimadzu/karl-mzml-reference.json`. These are generated
worktree artifacts, not corpus files.

#### Shimadzu LCD full-spectrum comparison — 2026-11-30

The packaged public workflow for `karl.lcd` was rerun on the isolated worktree
service at port 8791. After closing and reopening its project, it retained the
summary, all 10,458 spectrum headers, 90 chromatogram headers, and 45,862
chromatogram points. The reader's discrete TLM transition spectra report
centroid mode. Every core header field (index, array length, level, mode,
polarity, and retention time) matches the paired `karl.mzML`; all 10,458 public
spectrum arrays match all 20,916 mzML points exactly after sorting by m/z.
Report: `tmp/reader-parity/shimadzu/karl-lcd-mzml-all-spectra-comparison.json`.

The complete-header comparison also records non-core differences without
treating converted mzML as unquestioned source truth: its scan field is
one-based versus the reader's zero-based index; 1,763 mzML base-peak m/z values
are zero while LCD values are populated; two TIC values differ by 4; 590
precursor m/z values differ by 0.02 Da; all LCD isolation-target fields are
unavailable while mzML has a value; and LCD method metadata reports 30 eV while
mzML contains varying values. The scan difference is a numbering convention.
Acquisition/method details or an independent vendor report are still needed to
resolve the other metadata differences. Preserve these values pending that
evidence. Public export and full independent mzML decoder output are under
`tmp/reader-parity/shimadzu/karl-lcd-all-spectra.json` and
`tmp/reader-parity/shimadzu/karl-mzml-reference-all-spectra.json`.

#### mzXML public-reader and paired-export verification — 2026-11-28

The managed shared corpus contains three matched centroid pairs under
`C:/Users/cunha/.streamfind/streamfind.data/data/mass_spec/basic_tof/`:
`00_tof_s_is_pos_mzxml_cent-r001/r002/r003.mzXML` and their corresponding
`00_tof_s_is_pos_cent-r001/r002/r003.mzML` files. Their scan counts are 1,886,
1,880, and 1,892. The mzXML files are flat (no nested `<scan>` elements) and
contain no chromatogram records. Other `.asc` files found in the managed data
are Raman spectra, not Shimadzu chromatogram exports.

The reader now assigns zero-based array indices while preserving mzXML `num`
as the source scan number. It parses the centroid flag and available scan and
precursor metadata, handles ISO 8601 duration components in seconds, minutes,
and hours, recursively visits nested scans, honors peak pair ordering, and
rejects inconsistent peak counts, missing declared payloads, and invalid
selected indices. The independent `reader_mzxml_reference.py` decoder and the
public `verify-mzxml-reader-parity.ps1` check compare every summary/header row,
three selected spectra (first, middle, last), chromatogram absence, and saved
project reopen results.

All three packaged public-reader runs passed with zero comparison issues:

- r001: 1,886 headers and 842 selected points; report
  `tmp/reader-parity/mzxml/159d15969b85495c87a84cf7002fc814/comparison.json`.
- r002: 1,880 headers and 1,423 selected points; report
  `tmp/reader-parity/mzxml/b20c437a86af4939abb2f4ce1b011c4b/comparison.json`.
- r003: 1,892 headers and 824 selected points; report
  `tmp/reader-parity/mzxml/d352ad7aff9f47a48d82ded0f8f22d89/comparison.json`.

The paired mzML/mzXML reference comparator found equal spectrum counts and no
differences in level, centroid mode, polarity, array length, m/z bounds,
base-peak fields, TIC, precursor values, charge, or collision energy. The
largest retention-time difference was 0.005 seconds. All sampled m/z and
intensity arrays matched exactly: 842, 1,423, and 824 points respectively.
The sources use different scan identifiers, so the cross-format comparison
aligns by acquisition order and does not equate those identifiers. Reports:
`tmp/reader-parity/mzxml/r001-cross-format-comparison.json`,
`tmp/reader-parity/mzxml/r002-cross-format-comparison.json`, and
`tmp/reader-parity/mzxml/r003-cross-format-comparison.json`.

#### External mzXML and large-file coverage — 2026-11-28

The six additional inputs under `E:/example_files/ms_basic_mzxml/` were all
verified through the packaged public reader on worktree port 8791. Their
reports are in `tmp/reader-parity/mzxml/`:

- Centroid `00_hrms_mix1_pos_mzxml_cent-r001/r002/r003.mzXML`: 6,716, 6,744,
  and 6,783 headers; selected arrays contained 117, 23, and 8,065 points.
  All summary/header rows, selected arrays, empty chromatogram results, and
  project reopen checks passed. The matched `00_hrms_mix1_pos_cent-r001/r002/
  r003.mzML` references have the same scan counts. Cross-format comparisons
  have exact sampled arrays and a maximum RT delta of 0.005 seconds. The
  mzXML files omit `high_mz` on 226, 256, and 248 scans respectively; the
  paired mzML files each contain one derived chromatogram absent from the
  mzXML source. TIC and base-peak intensity rounding stays within a relative
  delta of 5.0e-6. Reports are
  `external-r001/r002/r003-cross-format-comparison.json`.
- Profile `00_hrms_s_is_pos_mzxml_prof-r001/r002/r003.mzXML`: 6,716, 6,744,
  and 6,783 headers; selected arrays contained 1,365, 584, and 77,180 points.
  All three passed summary/header, array, no-chromatogram, and project reopen
  checks. The files are about 2.11–2.16 GB each. No matching
  `00_hrms_s_is_pos_prof*.mzML` exists anywhere under `E:/example_files`;
  the `00_hrms_mix1_pos_prof*.mzML` files are a different sample and are not
  valid pairs. Reports:
  `tmp/reader-parity/mzxml/b0196cafc1034c8a85be852626f577fd/comparison.json`,
  `tmp/reader-parity/mzxml/f65f169d866f4114a849fd6e43dba8f2/comparison.json`,
  and
  `tmp/reader-parity/mzxml/3245b35d4ce64675811546135f49d2e1/comparison.json`.

Two matched files under `E:/example_files/ms_tisler_examples/` each contain
31,691 flat scans and no chromatogram elements. Their paired mzML references
also contain 31,691 scans and two derived chromatograms. Public-reader checks
passed for every summary and header row, first/middle/last profile arrays, and
project reopen. Blank3 matched 18,586 selected points and QC3 matched 21,794;
all sampled m/z and intensity arrays were exact. Cross-format max RT delta is
0.005 seconds. The paired mzML omits `precursor_intensity` on 2,020 headers;
that source availability gap and the two mzML-only derived chromatograms are
reported separately from spectrum mismatches. Reports:
`tmp/reader-parity/mzxml/6be1be0ad3ea4b769ee9e07585fa2590/comparison.json`,
`tmp/reader-parity/mzxml/0f369601cfe541d98ad1c27aaa165217/comparison.json`,
`tmp/reader-parity/mzxml/tisler-blank3-cross-format-comparison.json`, and
`tmp/reader-parity/mzxml/tisler-qc3-cross-format-comparison.json`. The Tisler
pair also confirms that the source uses 27,601 unclassified `msLevel` values;
those remain unknown in the reader rather than being guessed.

All 11 mzXML files found in `E:/example_files` are flat and contain no
`<chromatogram>` elements. A three-scan nested mzXML fixture under worktree
`tmp/scratch/` exercised recursive index order,
MS2 precursor metadata, arrays, empty chromatogram results, and project reopen;
it passed all checks. Its report is
`tmp/reader-parity/mzxml/33e850b9730d412a8fe06d9dd4c98230/comparison.json`.
The verifier now disables level selection and sets MS1/MS2 minimum intensities
to zero, so zero-valued profile points and unclassified scans remain in its
array comparison. Those intensity parameters were added to the public raw
spectra operation because its C++ implementation already supported them. The
mzXML summary also now includes a real 0-second start time and treats absent
retention time as missing.

The latest package was built with `sfdev package`; all 54 CTest checks passed,
and the mass-spec plugin passed SDK validation. The packaged service was
verified inside this worktree on port 8791. A mass-spec chromatographic `.asc`
example remains unavailable: the discovered `.asc` files are Raman spectra.
No real nested mzXML file was found, so nested behavior is covered by the
synthetic public-reader fixture.

#### Agilent IMS frame metadata and calibration — 2026-11-28

The paired Agilent data are under
`E:/example_files/raw_vendor_files/agilent_mass_hunter/ion_mobility/`:
`mix1.d`, `mix1_profile.mzML`, `mix1.mzML`, and `calibrant.d` with
`calibrant.mzML`. `mix1.d` has 1,514 frames and 760,028 scan records. Its frame
table contains 757 `frag_class=1` frames and 757 `frag_class=2` frames; the
latter carry 20 eV collision energy. `IMSFrameMeth.xml` declares Hi/Lo
fragmentation (`FragOpMode=8`) and a 0.119736 ms drift-time period. The three
raw isolation fields are NaN on every frame.

The reader now maps frame class 1/2 to MS1/MS2, preserves frame collision
energy, derives polarity from the frame method, publishes missing precursor
and isolation fields as null, and uses the per-frame calibration record at
`IMSFrameRecord.mass_cal_offset` in `MSMassCal.bin`. Frames without an override
use the method's referenced default calibration. This also fixes summary and
spectrum mass-axis bounds that previously came from the IMS peak-X fields.

Independent crosswalk of the full `mix1_profile.mzML` header list to raw scans
by retention time and drift time matched all 758,457 exported spectra uniquely.
Maximum differences were about 2.1e-11 s for retention time and 7.2e-15 ms for
drift time; raw frame class/MS level and collision energy/null availability
matched for every row. The mzML export omits 1,571 raw scan rows. Its MS2
precursor values and full-spectrum isolation windows have no corresponding
finite values in the raw frame isolation columns, so the native reader leaves
those fields null instead of presenting the export's derived full-range window
as a measured precursor isolation.

Packaged public workflow on port 8791 passed after project close and reopen.
The summary retains all 760,028 raw spectra and ion mobility; the public
headers at raw indices 0, 379,990, and 760,026 agree with raw frame level,
polarity, RT, mobility, and energy. The selected first profile publishes all
165,376 native points with MS1/MS2 minimum-intensity cutoffs set to zero. All
15 chromatogram headers and 324,060 points were published. `sfdev package`
passed all 54 CTest checks and mass-spec SDK validation. The package service
was stopped through its CLI and port 8791 was released.

The packaged public chromatogram export was compared against the native
`AcqData/*.cd` descriptors and their `*.cg` value blocks with
`scripts/dev/cpp/compare_agilent_dad_source.py`. All 15 traces and all 324,060
time/intensity points matched. Maximum time delta was 0.00006055 s and maximum
intensity delta was 0.00000379. The two UV channels are `DAD1B` (254 nm, mAU)
and `DAD1C` (280 nm, mAU); the other 13 channels cover DAD temperature and
voltage, autosampler temperature, pump pressure/flow/composition, and column
temperature, with units from the descriptors. The public export preserves the
detector, channel, units, wavelength availability, and interval metadata.
No standalone Agilent channel export was found in the MassHunter corpus, so
independent confirmation of vendor-application labels and physical units is
still needed. Public export and comparison report are under
`tmp/reader-parity/agilent-ims/`.

Selected native spectrum and chromatogram point parity is established for
`mix1.d`; the complete 760,028-scan profile array set has not been compared.
A no-extra-filter
MSConvert export of raw `mix1.d` spectrum index 0 and the first spectrum from
`mix1_profile.mzML` agree exactly: frame 1, RT 4.339 s, mobility 0 ms, MS2,
20 eV, 26 points, and TIC 9. The corresponding `mix1.mzML` spectrum is
centroided and has the same point count/TIC, with slightly shifted m/z values.
However, raw `MSScan.bin` row 1 declares 165,376 profile points and TIC
1,652,813, which the public native reader preserves from `MSProfile.bin`.
Thus the paired “profile” export does not establish pointwise parity with the
full native profile. Direct native-source parity now covers raw indices 0,
379,990, and 760,026; results are recorded below. Keep the paired mzML as a
header/crosswalk reference only until its 26-point profile provenance is
explained. Single-spectrum conversion artifacts are under
`tmp/reader-parity/agilent-ims/single-scan/`. The public DAD and auxiliary
traces match all raw `.cd/.cg` values and metadata; a separate vendor-application
channel export remains unavailable for an independent unit/label check.
`calibrant.d`/`calibrant.mzML` contain 37,801/37,599 spectra, all MS1. The
public first/middle/final native profile arrays and all published
chromatograms now match direct raw-source decoding. All 37,599 mzML headers
crosswalk uniquely by RT and mobility, but 202 raw-only scans have no mzML row.
Every matched mzML spectrum has a shorter array than the 179,808-point native
profile, and TIC values differ substantially; the mzML is therefore a header
reference, not a pointwise profile oracle. Its processing provenance remains
unresolved.

#### Agilent IMS native profile block parity — 2026-11-29

The packaged public reader was rerun after project close/reopen for raw indices
0, 379,990, and 760,026. The test harness now accepts explicit IMS indices and
exports only the selected headers and arrays rather than serializing all
760,028 header rows. `compare_agilent_ims_source.py` independently decodes the
selected `MSScan.bin` records, reads each `MSProfile.bin` RLE block, and applies
the frame-specific calibration referenced by `IMSFrame.bin` into
`MSMassCal.bin`.

All 496,128 public profile points matched the native source exactly: maximum
m/z delta was 0 Da and maximum intensity delta was 0 for all three scans. Each
scan contains 165,376 points. The first scan uses profile format ID 2; the
middle and final scans use ID 1. Decoded profile intensity sums match the raw
scan TIC values (1,652,813; 30; and 9). The middle and final scans have sparse
profiles and correctly preserve unavailable base-peak metadata as null; the
final MS1 scan also has null collision energy. The paired 26-point mzML row is
not a pointwise profile reference; its provenance remains open without
blocking this direct native-source parity result. Report and public export are
under `tmp/reader-parity/agilent-ims/`.

The same direct-source comparison now covers `calibrant.d` at raw indices 0,
18,900, and 37,800. Each public array contains 179,808 points; all 539,424
points match its `MSProfile.bin` RLE block exactly (zero m/z and intensity
delta). The selected raw scan TICs equal the decoded intensity sums
(15,541,141; 655,468; and 7). `IMSFrame.bin` contains no per-frame calibration
override for these records, so the method's default mass calibration is used.
The frame method declares positive polarity and a 0.163904 ms drift-time
period.

The public mzML header crosswalk uniquely aligns all 37,599 mzML spectra by RT
and mobility (maximum deltas 4.00002e-6 s and 2.0e-6 ms), with no MS-level,
polarity, or collision-energy mismatches. The raw acquisition has 202
additional scans. All matched mzML arrays are shorter than the native profile,
and the maximum TIC difference is 16,356,261; the arrays were deliberately not
compared pointwise across these representations. The public reader's 15
chromatograms and all 19,641 points match direct `.cd/.cg` source decoding;
chromatogram times are normalized to seconds.
Reports and exports are `tmp/reader-parity/agilent-ims/calibrant-source-profile-comparison.json`,
`tmp/reader-parity/agilent-ims/calibrant-dad-source-comparison.json`,
`tmp/reader-parity/agilent-ims/calibrant-public-profile-selected.json`, and
`tmp/reader-parity/agilent-ims/calibrant-public-chromatograms.json`.

#### Agilent QTOF profile axis and calibration — 2026-11-28

The source is
`E:/example_files/raw_vendor_files/agilent_mass_hunter/020_Aceton_Uracil_Mix1_01-r001.d`;
its paired full reference is
`E:/example_files/raw_vendor_files/agilent_mass_hunter/as_mzML/020_Aceton_Uracil_Mix1_01-r001.mzML`.
The paired mzML is centroided, while the native raw reader returns profile
spectra. Therefore its arrays cannot establish native profile parity. Separate
one-scan MSConvert exports with no peak-picking filter were generated for raw
indices 0, 3,880, and 7,760.

The former profile reader interpolated `SpectrumParamValues.MinX..MaxX` across
the point count. Those values describe the scan window, not the measured profile
axis. The raw profile block contains the first flight time and flight-time
step; the corresponding scan record supplies `MassCalOffset` into
`MSMassCal.bin`. The reader now converts each flight-time bin through that
scan's calibration. Public arrays match all nonzero profile intensities at the
three sampled indices, with maximum m/z error 0.0000611 Da. Nonzero point
counts are 4,777, 107,074, and 1,806 respectively. Native header TIC and
base-peak intensity equal the decoded public array sum and maximum.

The paired centroid mzML aligns all 7,761 public scan headers on scan identity,
level, polarity, and retention time (maximum RT delta 0.000057 s); array
comparisons are skipped across the profile/centroid representation difference.
MSConvert's final profile mzML has TIC/BPI metadata that do not equal its
decoded profile-array sum/maximum, though the arrays and raw header statistics
agree exactly. Its middle-scan TIC differs from the profile array sum by two
counts. Treat those as converter metadata discrepancies, not parser array
failures.

The packaged workflow persisted 7,761 spectra, 15 chromatogram headers, and
343,706 chromatogram points after project reopen. The worktree package passed
all 54 CTest checks and mass-spec SDK validation. The isolated service was
stopped and port 8791 released. Reports and generated references are recorded
in `.plans/completed/reader_parity_corpus.txt` under `tmp/reader-parity/agilent-qtof-020*`.

#### Agilent QTOF concentration-series verification — 2026-11-29

Extended profile-axis verification to the matched 021 (1 ng/mL) and 022
(10 ng/mL) QTOF runs. Their paired full mzML files are in
`E:/example_files/raw_vendor_files/agilent_mass_hunter/as_mzML/`; both are
centroided, so profile arrays were compared only with unfiltered MSConvert
single-scan profile exports. Public workflows were run through the worktree
package on port 8791, checked embedded analysis names, and reopened their
projects before result retrieval.

`021_Aceton_Uracil_Mix1_1-r001.d` has 7,805 spectra and 15 chromatograms
(343,702 points). Raw indices 0, 3,902, and 7,804 matched the unfiltered
MSConvert profile references in all nonzero intensity bins; there were zero
intensity mismatches and maximum m/z delta was 0.00006103 Da. Its 7,805 public
headers crosswalked to the paired centroid mzML with no comparison issues;
selected RT deltas were at most 0.000113 s. MSConvert middle/final profile
metadata disagreed with both native header statistics and decoded arrays, so
the report retains those converter discrepancies separately from the exact
array match.

`022_Aceton_Uracil_Mix1_10-r001.d` has 7,870 spectra and 15 chromatograms
(343,703 points). Raw indices 0, 3,934, and 7,869 matched every nonzero
intensity bin; there were zero intensity mismatches and maximum m/z delta was
0.00006104 Da. Its 7,870 public headers crosswalked to the paired centroid
mzML with no comparison issues; selected RT deltas were at most 0.000121 s.
MSConvert reported a middle-scan TIC/BPI discrepancy and a two-count final TIC
discrepancy; native header statistics equal the exact public array sums/maxima.
Both paired-mzML reports skip array comparison because the references are
centroided while the native acquisitions are profile.

Public exports, reference decodes, and comparison reports are recorded in
`.plans/completed/reader_parity_corpus.txt` under `tmp/reader-parity/agilent-qtof-021*`
and `agilent-qtof-022*`. The three concentration series are now covered at
sampled profile points. Representative wastewater profiles from both
polarities and a separate positive-run calibration file are checked in the
next dated entry; the remaining wastewater replicates and calibration
acquisitions remain open.

#### Agilent MassHunter timestamp and QTOF centroid/chromatogram verification — 2026-11-29

The shared MassHunter timestamp reader now prefers `AcqData/Contents.xml`
`AcquiredTime` and falls back to `AcqData/sample_info.xml` `AcqTime`. It keeps
the original ISO 8601 fraction and timezone offset. QQQ, QTOF, and IMS reader
summary paths use this helper. The MCP development harness now decodes JSON
dates as strings so PowerShell does not coerce them to local `DateTime` values
and lose the source offset before the public assertion.

The packaged positive QQQ `triple quad/20250918/001.d` workflow passed after
project close/reopen with analysis name `001_TW`, timestamp
`2025-09-18T12:25:20.6143543+02:00`, 15,005 spectra, 60 chromatograms, and
76,755 points. All 49 SRM arrays matched the paired mzML references.

The packaged QTOF `BVCZ_Intra-Day_1.d` workflow passed after project
close/reopen with timestamp `2021-01-26T18:27:21.7392660+01:00`, 677 spectra,
18 chromatograms, and 101,059 points. Raw records contain both profile and
centroid blocks; the reader selects centroid mode where centroid blocks exist.
All 677 public headers aligned with the paired centroid mzML. Selected arrays
at indices 0, 338, and 676 had exact intensity values and maximum m/z delta
0.00013213 Da; selected RT deltas were at most 0.000008 s. Paired-mzML TIC
deltas were 0, 2, and 3 counts. All 18 chromatograms and 101,059 points
matched the raw `.cd/.cg` and `MSScan.bin` sources. The paired mzML records the
same timestamp wall time as `2021-01-26T18:27:21Z`, dropping the raw `+01:00`
offset; the raw timestamp remains authoritative.

The packaged IMS `ion_mobility/mix1.d` workflow passed after project
close/reopen with timestamp `2019-10-09T11:08:06.7392846+02:00`, 760,028
spectra, 15 chromatograms, and 324,060 points. The package was built in this
worktree; its service ran on port 8791 and was stopped after verification.
Reports and logs are listed in `.plans/completed/reader_parity_corpus.txt` under the
2026-11-29 MassHunter timestamp and BVCZ entry. QTOF wastewater/calibration
variation coverage and independent vendor confirmation of channel labels and
units remain open.

#### Agilent QTOF wastewater profiles and run-specific calibration — 2026-11-29

The six `06_*Blank-r00N.d` QTOF wastewater acquisitions all have paired
`01_ww_*_blank-r00N.mzML` files. Each raw file has its own `MSMassCal.bin`;
the negative r001, positive r001, and positive r003 calibration payloads are
distinct (577,236, 665,604, and 681,732 bytes respectively). This verifies
three calibration states across negative and positive polarity. Public
workflows now cover all six raw/mzML pairs for spectrum headers and CE. At the
2026-11-29 checkpoint, independent first/middle/final profile-array comparisons
covered negative r001 and positive r001/r003; negative r002/r003 and positive
r002 were pending profile-array checks, which are completed in the
2026-11-30 follow-up below.

The three profile-verified acquisitions were read through the packaged public
QTOF reader, closed and reopened, then compared at first/middle/final scans with
individual unfiltered MSConvert 3.0.22340 profile references generated using
`--mzML --filter "index N"` and no peak-picking filter. The raw reader returns
profile mode (`mode=0`) with 165,376 points per spectrum for negative r001 and
165,344 for both positive runs. All compared nonzero bins had identical
intensities; the largest calibrated m/z delta across all nine scans was
0.00005987 Da, below the 0.0001 Da comparator tolerance. MSConvert's selected
profile scan header TIC/base-peak values differed from its binary arrays on
some middle/final scans; the public raw TIC and base-peak fields agree with
the public profile array sum and maximum, and the MSConvert arrays agree with
those same public arrays.

| Raw acquisition | Timestamp preserved | Scans | Selected indices and nonzero bins | Maximum m/z delta | Chromatograms |
| --- | --- | ---: | --- | ---: | --- |
| `06_neg_Blank-r001.d` | `2022-06-17T19:47:05.3445384+02:00` | 6,871 | 0/3435/6870: 691/108/73 | 0.00005944 Da | 16 traces; 303,842 points |
| `06_pos_Blank-r001.d` | `2022-06-17T17:53:52.5984791+02:00` | 7,923 | 0/3961/7922: 77/173/57 | 0.00005923 Da | 16 traces; 305,946 points |
| `06_pos_Blank-r003.d` | `2022-06-17T19:09:14.5593695+02:00` | 8,115 | 0/4057/8114: 104/188/85 | 0.00005987 Da | 16 traces; 306,332 points |

All nine selected scans had zero nonzero-intensity mismatches. The paired mzML
files are centroided, so their arrays are not pointwise references for native
profiles. CE values were compared for every MS/MS header in all six pairs; all
27,329 public values match mzML exactly, and only the configured 10/35 eV
settings occur:

| Raw run | MS/MS headers | 10 eV | 35 eV | CE mismatches |
| --- | ---: | ---: | ---: | ---: |
| `06_neg_Blank-r001.d` | 3,492 | 1,746 | 1,746 | 0 |
| `06_neg_Blank-r002.d` | 3,691 | 1,846 | 1,845 | 0 |
| `06_neg_Blank-r003.d` | 3,836 | 1,918 | 1,918 | 0 |
| `06_pos_Blank-r001.d` | 5,363 | 2,682 | 2,681 | 0 |
| `06_pos_Blank-r002.d` | 5,438 | 2,719 | 2,719 | 0 |
| `06_pos_Blank-r003.d` | 5,509 | 2,755 | 2,754 | 0 |

`AcqMethod.xml` stores the fixed collision-energy list in
`MethodReport/SCICDevicesXml`. The reader extracts this ordered list and only
accepts `MSPeriodicActuals.bin` candidates matching a configured energy. It
infers a missing per-scan value only when direct observations validate the
complete ordered cycle across the run and every configured energy is observed
repeatedly. This removed spurious 15/20/25/30 eV values from overlapping binary
reads and avoids carrying an old energy into a missing final record. The last
actuals groups in positive r001 and r003 have no configured CE candidate; the
validated cycle resolves those scans to 10 eV, matching mzML. Earlier false
`29.99785`/`29.997433` values also came from elapsed-time fields near 30 minutes
and are no longer emitted.

The corrected reader was rebuilt and packaged; all 54 CTest checks passed.
All six public workflows passed after project reopen, each with 16
chromatograms. Selected final-scan profile arrays still match unfiltered
MSConvert references with zero intensity mismatches and m/z deltas 0.00002611
Da (positive r001) and 0.00003011 Da (positive r003). First/middle/final
profile-array comparisons for the remaining negative r002/r003 and positive
r002 runs are recorded in the 2026-11-30 follow-up below.

For the three profile-verified acquisitions, all 16 public chromatogram traces
matched `.cd/.cg` and `MSScan.bin` source records exactly, including every
value and time point. Their public timestamps with `+02:00` offsets and
embedded sample names passed after project reopen. The packaged service was
stopped and port 8791 released. Exports, profile references, and comparison
reports are listed in `.plans/completed/reader_parity_corpus.txt` under the 2026-11-29
QTOF wastewater entry.
Independent vendor confirmation of channel labels/units remains open.

#### Agilent QTOF remaining wastewater profile arrays — 2026-11-30

Completed the independent profile-array comparison for the three previously
pending wastewater acquisitions. Each public-reader workflow selected the
first, middle, and final raw scan, persisted the summary/header/array results,
closed and reopened its project, and exported through the packaged service on
port 8791. MSConvert 3.0.22340 generated individual unfiltered profile mzML
references from the raw `.d` directories with `--mzML --filter "index N"` and
no peak-picking filter. The paired full mzMLs remain centroided and are not
profile-array references.

| Raw acquisition | Scans | Selected indices and matching nonzero bins | Maximum m/z delta | Result |
| --- | ---: | --- | ---: | --- |
| `06_neg_Blank-r002.d` | 6,906 | 0/3452/6905: 430/164/96 | 0.00005979 Da | Exact nonzero intensities; all three comparisons passed |
| `06_neg_Blank-r003.d` | 6,850 | 0/3425/6849: 534/92/136 | 0.00005979 Da | Exact nonzero intensities; all three comparisons passed |
| `06_pos_Blank-r002.d` | 8,017 | 0/4008/8016: 176/252/70,525 | 0.00006103 Da | Exact nonzero intensities; all three comparisons passed |

The public reader returns dense profile arrays (165,376 bins for negative
scans and 165,344 for positive scans); unfiltered MSConvert omits zero bins.
The comparator therefore checks ordered nonzero bins, exact intensities,
calibrated m/z (tolerance 0.0001 Da), scan identity, MS level, polarity,
profile representation, retention time, and public raw TIC/base-peak values
against their own arrays. All nine comparisons passed with zero nonzero
intensity mismatches. Across all six wastewater runs, the worst profile m/z
delta is 0.00006103 Da. The standalone calibration acquisitions are checked in
the next dated follow-up. Independent channel-label/unit confirmation remains
open.

Artifacts are listed in `.plans/completed/reader_parity_corpus.txt` in the
2026-11-30 follow-up. Reusable export and comparison scripts are
`scripts/dev/cpp/verify-agilent-qtof-profile.ps1` and
`scripts/dev/cpp/compare_agilent_qtof_profile.py`.

#### Agilent MassHunter QTOF standalone calibration acquisitions — 2026-11-30

The calibration corpus is in
`E:\example_files\ms_uv_bvcz_quant_ident`. Each raw `.d` directory has a
same-stem paired centroid mzML in that folder:

| Run | Raw `.d` | Paired mzML | Spectra | Public chromatograms / points |
| --- | --- | --- | ---: | ---: |
| 0.5 | `0.5.d` | `0.5.mzML` | 591 | 19 / 102,382 |
| 1 | `1.d` | `1.mzML` | 591 | 19 / 102,383 |
| 1.5 | `1.5.d` | `1.5.mzML` | 591 | 19 / 102,382 |
| 2 | `2.d` | `2.mzML` | 591 | 19 / 102,382 |
| 2.5 | `2.5.d` | `2.5.mzML` | 591 | 19 / 102,384 |
| 3 | `3.d` | `3.mzML` | 591 | 19 / 102,382 |
| 3.5 | `3.5.d` | `3.5.mzML` | 592 | 19 / 102,390 |
| 4 | `4.d` | `4.mzML` | 591 | 19 / 102,382 |
| 4.5 | `4.5.d` | `4.5.mzML` | 591 | 19 / 102,382 |
| 5 | `5.d` | `5.mzML` | 591 | 19 / 102,385 |
| Blank | `Blank.d` | `Blank.mzML` | 591 | 19 / 102,382 |
| BVCZ calibration repeat | `BVCZ Kal 24-3 0.5.d` | `BVCZ Kal 24-3 0.5.mzML` | 591 | 19 / 102,382 |

All 12 public-reader workflows completed on the packaged worktree service,
closed and reopened their projects, and preserved the summary, all spectrum
headers, selected centroid arrays, all chromatogram headers, and every
chromatogram point. The paired mzMLs are centroided. Public spectrum headers
align across all 7,093 scans. First/middle/final selections cover 36 centroid
arrays (use indices `0,295,590`, except `3.5.d`, whose last index is `591`);
all intensity arrays match exactly. The largest public-float32 versus
mzML-double m/z delta is 0.000244059 Da in `3.5.d`, exactly the measured
float32 rounding distance for that point. One adjacent-float case in `2.5.d`
has a 0.0001221 Da full-precision delta, within the base 0.0002 Da tolerance.
The comparison helper now reports full-precision deltas and adds each mzML
value's measured float32 rounding error to that base tolerance. A direct raw
`MSPeak.bin`/`MSMassCal.bin` calculation for all selected scans of
`BVCZ Kal 24-3 0.5.d` and the final selected scan of `2.5.d` reproduces the
public m/z arrays exactly after float32 output conversion; no reader-code
change was needed for these cases.

All 228 chromatogram traces (19 per run; 819,070 points total) were compared
against native `.cd/.cg` channel records and `MSScan.bin` TIC/BPC values.
Trace identity, labels, units, type, headers, point counts, and ordered arrays
passed. Maximum time delta was 0.000030274 s and maximum intensity delta was
16 counts within the source comparator's per-value tolerance. Among selected
spectrum headers, the maximum RT delta was 0.000028 s and maximum TIC delta
was 50 counts, within the comparator's relative TIC tolerance.

MSConvert 3.0.22340 was also used to produce a fresh vendor-centroid BVCZ
reference with `--filter 'peakPicking vendor msLevel=1-'`; the selected arrays
passed against both this export and the paired mzML. The other 11 runs already
had paired mzMLs, so no additional conversion was needed. These checks cover
native centroid spectra; the paired centroid mzMLs do not verify profile-mode
arrays for this calibration set.

Public exports, references, and reports are listed in
`.plans/completed/reader_parity_corpus.txt` under the 2026-11-30 calibration entry.
The reusable comparator is `scripts/dev/cpp/compare_agilent_qtof_mzml.py`;
its Agilent m/z comparison explicitly accounts for the reader's float32 output
precision.

#### Agilent ChemStation source-level verification — 2026-11-29

ChemStation `.D` verification does not require mzML. Its `MSD*.MS`, `.CH`,
and `.UV` records are directly decodable, so compare public reader headers and
arrays against an independent decoder of those native records. The 2DLC
fixture contains both `MSD1.MS` and `MSD2.MS`; expose each scan stream as a
deterministically ordered analysis and retain their distinct scan timing and
point counts. Compare the shared UV `.CH` trace to its raw record values. Keep
MSConvert's unsupported-input result as provenance only; it is not a blocker
or a request for a ChemStation mzML export.

Implementation and public-source comparisons passed in the packaged worktree:

- `MSD1.MS`: all 466 scans and 8,854 points matched. Maximum RT delta was
  0.000015 s, maximum m/z delta 0.00001221 Da, and intensity delta was zero.
- `MSD2.MS`: all 466 scans and 426,207 points matched. Maximum RT delta was
  0.000015 s, maximum m/z delta 0.00002442 Da, and intensity delta was zero.
- The associated `DAD1A.ch` trace matched all 33,601 points in each analysis;
  maximum time delta was 0.00002466 s and maximum intensity delta was
  0.00009531.
- The UV-only `.D` matched all 108 traces and 72,900 points across `DAD1.UV`,
  `DAD1A.ch`, and `DAD1B.ch`; maximum time delta was 0.00002442 s and maximum
  intensity delta was 0.00000763.
- A separate single-stream 2DLC acquisition,
  `E:/example_files/raw_vendor_files/agilent_chemstation/2DLC/250702_Mix-1+IS_50x100ng-mL 2025-07-02 09-46-06/001-D2F-B1-Flush.D`,
  matched all 676 `MSD1.MS` scans and 13,520 spectral points. Maximum RT delta
  was 0.000015 s, maximum m/z delta 0.00001221 Da, and intensity delta zero.
  Its `DAD1A.ch` trace matched all 33,601 points; maximum time delta was
  0.00002466 s and maximum intensity delta was 0.00007201.
- The UV-only multi-channel acquisition,
  `E:/example_files/raw_vendor_files/agilent_chemstation/251001_Ocaspar 2025-10-01 16-33-32/251001_Ocaspar--023.D`,
  contains four saved `.CH` channels (214, 220, 254, and 280 nm) and 106
  wavelengths in `DAD1.UV` (190–400 nm). The packaged public workflow matched
  all 110 trace headers and 1,320,440 points against native records; maximum
  time delta was 0.00004883 s and maximum intensity delta was 0.00006104.
- The public workflows passed after project close/reopen. The package passed
  all 54 CTest checks and mass-spec SDK validation. Reports and exact commands
  are in `.plans/completed/reader_parity_corpus.txt`.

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

Implementation and the audit of the available corpus were completed on
2026-11-30. Dated Phase 1/2 notes record public reader checks,
source/reference paths, converter versions, evidence, and remaining fields.
All 15 Thermo profile/centroid triplets now pass public summary,
spectrum-header, selected-spectrum, TIC/BPC trace, and saved-project reopen
checks. Shimadzu TXT values match its
source export exactly, while LCD/TXT MS traces and one LCD/mzML TIC remain
unresolved. Bruker UV/DAD units still need a numeric vendor-exported
time/intensity table; the available report plot is qualitative only. The
follow-up plan owns those unresolved requests; this document preserves the
completed implementation record and evidence as of the closure date.

#### SCIEX TOF polarity and profile-array comparison — 2026-11-30

WIFF `MethodSubtree/MethodN/DeviceMethodN/Period0/ExperimentN/ExperimentHeader`
stores a little-endian 16-bit ion-mode code at byte offset 86. Code `0` maps to
positive (`+1`), code `1` maps to negative (`-1`), and truncated or unknown
codes remain unknown. The reader assigns this polarity per experiment to both
the lightweight header and decoded spectrum. Conflicting values across
candidate method headers remain unknown. This replaces the TOF reader's
previous hardcoded positive polarity.

The mapping was checked in positive WIFF files from the E: raw corpus and the
H: positive control directory, and negative files from the H: control
directory. Their independent mzML references report the corresponding
positive/negative values. The new `streamfind_mass_spec_sciex_tof_polarity_contract`
checks both codes, truncated headers, and unsupported codes.

For profile-array parity, MSConvert 3.0.22340 created a no-peak-picking
MS2-only reference for `H:/Project_241206_Kooperationslabor/neg/241022_1/241022_1_1.wiff`.
The packaged public reader returned all 9,272 spectrum headers with polarity
`-1`; the workflow closed and reopened its project. The selected public MS2
arrays aligned to reference indices 0, 1564, and 3128:

| Public index | Reference index | Public/reference nonzero points | Full reference profile points | Maximum m/z delta | Intensity mismatches |
| ---: | ---: | ---: | ---: | ---: | ---: |
| 73 | 0 | 166 / 166 | 487 | 0.00002940 Da | 0 |
| 5454 | 1564 | 119 / 119 | 329 | 0.00003010 Da | 0 |
| 9258 | 3128 | 162 / 162 | 452 | 0.00002894 Da | 0 |

Positive DDA arrays were already compared at public indices 0, 4482, and 8962;
the updated comparator now also verifies polarity across every matched header.
It matched 8,963 of 8,964 public/reference headers, with one unmatched final
public row, zero polarity differences, and zero selected-array point
mismatches. The negative profile comparison matched all 3,129 reference MS2
headers, reported zero polarity differences, and passed all three selected
arrays. The profile reference includes zero-valued bins that the sparse WIFF
reader omits, so array comparison uses ordered nonzero m/z/intensity pairs.

Reports and exports remain under `tmp/reader-parity/sciex/`:

- `tof-positive-dda-profile-comparison.json`
- `tof-negative-dda-profile-comparison.json`
- `tof-negative-public-73.json`, `tof-negative-public-5454.json`, and
  `tof-negative-public-9258.json`
- `tof-negative-profile-reference-selected.json`

The packaged build passed SDK validation and all 55 CTest checks. Asymmetric
isolation offsets remain unverified because the inspected archive has no
matched example with unequal lower and upper offsets; the exact acquisition,
sidecar, method/vendor bounds, and matched mzML still appear in the data
requirements above.

## Available-corpus closure audit and data requests — 2026-11-30

The available example corpus has now been reviewed across all active reader
families. Representative public workflows cover summary, spectrum headers,
selected spectrum arrays, chromatogram headers, chromatogram points, and saved
project reopen where those outputs exist. ChemStation is compared directly to
its native `.MS`, `.CH`, and `.UV` records; it does not require mzML. The
reader-parity progress checklist marks these corpus audits complete while
keeping evidence gaps below as explicit follow-up requirements.

This audit also corrected public persistence for unknown polarity. Reader value
`0` is not a valid ion polarity; `read_mass_spec_files` now writes SQL NULL for
zero-valued spectrum and chromatogram polarity, preserving `+1` and `-1`. The
machine-readable contract records the rule and the SCIEX WIFF TOF experiment
header mapping. SCIEX profile comparator usage and the required one-selected-
spectrum export pattern for lazy unknown lengths are documented in
`scripts/dev/README.md`.

The updated package passed all 55 CTest checks and mass-spec SDK validation.
The public Tisler QC3 mzXML workflow then passed after project reopen with
31,691 headers: 27,601 previously unknown polarity values are SQL NULL and
4,090 known positive values remain `+1`. Its mzXML parity report passes with
zero issues at
`tmp/reader-parity/mzxml/eb7477d52806497aba28293581b5f332/comparison.json`.
The comparator now normalizes reference decoder zero and public NULL as the
same unknown polarity, without relaxing comparisons for `+1` or `-1`.

### Outstanding data requests at closure

These requests were transferred to the
[reader parity follow-up plan](../future/reader_parity_missing_data_follow_up_plan.md).
The unchecked items below are retained as a historical record and are not
closed by this archived plan.

Keep each original acquisition and its required sidecars together. Exports must
come from that same acquisition and include numeric values, units, a stable
scan/channel identifier, instrument/software version, and the conversion or
export settings.

1. **SCIEX TOF asymmetric isolation:** one positive or negative WIFF acquisition
   with `.wiff.scan`, a matched mzML, and the vendor method/report showing the
   precursor target plus unequal lower and upper isolation offsets. The
   inspected 1,893-file sweep found no asymmetric pair.
2. **Bruker UV/DAD/analog and recalibration:** from an OLED Routine TSF/BAF run
   under `E:\example_files\ms_merck\More Data OLED Routine for Ricardo`, export
   numeric time/intensity tables for every UV, DAD, pump, status, and analog
   channel with channel labels, detector, wavelength, units, and time base.
   Also provide either a DataAnalysis-calibrated spectrum export from a run
   with `calibration.sqlite` or certified calibrant reference masses acquired
   in that same run. This independently validates channel units and the
   post-acquisition calibration mapping.
3. **Agilent MassHunter channel labels/units:** for one existing `.d` run with
   DAD and auxiliary traces, export numeric points from MassHunter and include
   labels, wavelength, physical units, time units, and channel identifiers.
   Prefer one QTOF or IMS run with multiple detector channels. For QQQ also
   provide the method/report for transition mode, Q1/Q3, collision energy, and
   any isolation fields expected to be available; current positive and
   negative examples validate native MRM points but do not establish these
   absent header fields.
4. **Agilent IMS representation provenance:** for `mix1.d` or `calibrant.d`,
   provide the exact MSConvert command, version, filters, and peak-picking
   settings that produced the paired profile mzML, or a vendor-exported profile
   spectrum linked to a native scan ID. The paired mzML arrays are shorter than
   `MSProfile.bin`, so they currently serve only as header crosswalks.
5. **Thermo source-dependent headers:** for one existing RAW/profile/centroid
   triplet, provide the exact MSConvert command/options and a Thermo scan report
   or exported scan table with source low/high m/z, base-peak m/z, and precursor
   intensity for identified MS1 and MS2 scans. Current mzML references omit or
   transform some of these fields.
6. **Shimadzu LCD/TXT differences:** for the existing `karl.lcd`/`karl.txt`
   pair, provide acquisition method and export settings plus a numeric
   vendor-generated trace/header export. Include TIC, MRM, and status channels,
   time precision and units, intensity units, precursor/isolation fields, and
   collision-energy settings. MSConvert 3.0.22340 returns
   `E_UNSUPPORTEDFILE` for `adc.lcd`; provide a supported conversion or its
   vendor trace export.
7. **Shimadzu chromatographic ASC:** one actual chromatography `.asc` export
   with known time units and numeric points. The discovered `.asc` examples are
   Raman spectra and cannot validate chromatogram parsing.
8. **Additional acquisition variants:** for any MassHunter QQQ/QTOF/IMS or
   ChemStation version/layout beyond those enumerated in
   `reader_parity_corpus.txt`, provide one representative unmodified raw
   acquisition, its method/settings, and a matching vendor report or converted
   reference. Add only variations that are intended to be supported.
9. **Real nested mzXML (optional):** provide a vendor-generated nested-scan
   mzXML only if real-file coverage is required; synthetic three-scan nested
   traversal already passes. The available real mzXML corpus contains no nested
   scans.

All vendor exports should be numeric and from the same acquisition as the raw
directory/file. Include units, method/software version, conversion command and
filters, and a scan/channel identifier that maps every exported row to its
source. Preserve the original raw directory and required sidecars unchanged.

### Packaged parser failure and bounds matrix — 2026-11-30

The rebuilt worktree package was exercised through the public workflow service
on port 8791. The verifier checks a bounded error response, that the failing
operation publishes no result artifacts, and the result inventory after the
project is closed and reopened. Ten malformed fixtures reached the expected
parser family; three additional cases reached binary payload or locator checks.
Every workflow failed with a diagnostic under 500 characters, and every
failing operation had zero published artifacts after reopen. For the two
failures at operation 2 below, four upstream header artifacts remain by design;
the failed point-data operation added none.

| Parser case | Failure observed | Failed op | Diagnostic chars | Report |
| --- | --- | ---: | ---: | --- |
| mzML truncated XML | Start/end tag mismatch | 1 | 296 | `tmp/reader-parity/errors/reader-parse-failure-11697562331d4de39051f7d5a8f18903.json` |
| mzXML truncated XML | Start/end tag mismatch | 1 | 297 | `tmp/reader-parity/errors/reader-parse-failure-ccf1b0b0e16f4dc2a0d91501aa7dee27.json` |
| SCIEX WIFF truncated OLE header | Truncated while reading uint16 | 1 | 289 | `tmp/reader-parity/errors/reader-parse-failure-5a366e0e9fa14c8c87683377b9e8f2f6.json` |
| Shimadzu LCD truncated OLE header | Truncated while reading uint16 | 1 | 289 | `tmp/reader-parity/errors/reader-parse-failure-14681d06e46547538e99f91309a4d75d.json` |
| ChemStation short `MSD1.MS` | Data file is too short | 1 | 438 | `tmp/reader-parity/errors/reader-parse-failure-428883088c8248b1b0514eccdeb4f0c8.json` |
| MassHunter QQQ invalid `MSScan.bin` | Invalid scan header | 1 | 287 | `tmp/reader-parity/errors/reader-parse-failure-3d993c8447584caf986146e7d11ea9de.json` |
| MassHunter IMS invalid `IMSFrame.bin` | Unsupported record layout | 1 | 300 | `tmp/reader-parity/errors/reader-parse-failure-c460cd708cdb45029432834ae6feb3d2.json` |
| Thermo RAW invalid header | Invalid RAW file header | 1 | 277 | `tmp/reader-parity/errors/reader-parse-failure-85e64caef01e4520a5f93b265c5c6324.json` |
| Bruker TSF missing schema | Required `Frames` table is missing | 1 | 305 | `tmp/reader-parity/errors/reader-parse-failure-fe0a34c2946f4835ae56a52360c30c3a.json` |
| Bruker BAF missing schema | Required spectrum tables are missing | 1 | 361 | `tmp/reader-parity/errors/reader-parse-failure-5d9bf98e34554286ab4cd3e5b49d2100.json` |
| mzML short binary payload | Decoded array length differs from `defaultArrayLength` | 2 | 305 | `tmp/reader-parity/errors/reader-parse-failure-1b2205903dcb481d9d1c563c2d7b7a0a.json` |
| Bruker TSF invalid frame locator | Frame offset is outside `analysis.tsf_bin` | 2 | 291 | `tmp/reader-parity/errors/reader-parse-failure-c3870013338840f7a9381935d2687ec0.json` |
| Bruker BAF invalid profile locator | Profile point count is outside `analysis.baf` | 1 | 300 | `tmp/reader-parity/errors/reader-parse-failure-1ca976bbaa3a47e48834d542346f82b5.json` |

The TSF offset case used a worktree copy of
`E:\example_files\ms_merck\More Data OLED Routine for Ricardo\ACC1_27166_4_P1-F-1_1_2022_11896.d`;
the first frame's `TimsId` was set to `INT64_MAX`. The BAF offset case used a
worktree copy of
`E:\example_files\raw_vendor_files\bruker\ACC1_25777_1_P1-A-7_1_2022_9272.d`;
the first spectrum's line and profile locators were changed to their maximum
56-bit offsets. Original source files were left untouched. The XML payload case
declares two 32-bit values per array but provides only one.

The first missing-schema Bruker run exposed DuckDB's internal missing-table
error from `sqlite_scan`; the reader now enumerates `sqlite_master` and reports
missing required tables before querying them. The fresh public matrix confirms
both TSF and BAF now return bounded reader diagnostics. The package rebuild
passed 55/55 CTest checks and mass-spec SDK validation.

These are representative failure and range checks, not exhaustive fuzzing of
every integer-overflow path or every binary record layout. The cross-family
matrix is complete for the available fixture classes; the remaining parity
checkboxes below are data-gathering requirements, not blocked implementation
tasks. Continue to distinguish this evidence from broad fuzz coverage.
