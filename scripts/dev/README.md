# Development-stage scripts

These scripts are outside the official test suites. The official C++ gate is
independent and does not require external vendor data, Java, or MetFrag.

## C++ development checks

Run these against the active C++ backend:

```powershell
scripts\dev\cpp\test-data.ps1
scripts\dev\cpp\test-nta.ps1 -MaxAnalyses 3
scripts\dev\cpp\test-vendor-readers.ps1 -Vendor Shimadzu
```

To verify a chromatogram-only Shimadzu TXT export, including its persisted
analysis type and every trace point against the source text, pass its path with
`-ExpectChromatogramOnly -VerifyTxtSourcePoints`:

```powershell
sfdev script run cpp/test-vendor-readers.ps1 -- `
  -Vendor Shimadzu `
  -InputPath 'E:\example_files\raw_vendor_files\shimadzu\karl.txt' `
  -ExpectChromatogramOnly -RequireMic -VerifyTxtSourcePoints -SkipBuild
```

To run the same check against the current packaged build, start that package's
service on an available worktree port from 8791 through 8890, then pass
`-Packaged -ServiceEndpoint http://127.0.0.1:<port>`.

ChemStation `.D` data is verified directly against its native `.MS`, `.CH`,
and `.UV` records; an mzML export is not required. If the `.D` contains more
than one MS stream, select one analysis per run and use every scan index. For
the 2DLC fixture, export and compare `MSD1` and `MSD2` independently:

```powershell
$chemstation = 'E:\example_files\raw_vendor_files\agilent_chemstation\2DLC\250626_Mix-1_50x100ng-mL 2025-06-26 09-05-34\001-D2F-B1-Flush.D'
$scanIndices = (0..465) -join ','

sfdev script run cpp/test-vendor-readers.ps1 -- `
  -Vendor AgilentChemstation -InputPath $chemstation `
  -AnalysisNames '001-D2F-B1-Flush_MSD1' -SpectrumIndices $scanIndices `
  -ExportSpectrumPath tmp\reader-parity\agilent-chemstation\MSD1-spectra.json `
  -ExportChromatogramsPath tmp\reader-parity\agilent-chemstation\MSD1-chromatograms.json `
  -Packaged -ServiceEndpoint http://127.0.0.1:8791 -SkipBuild

sfdev script run cpp/compare_agilent_chemstation_source.py -- `
  $chemstation tmp\reader-parity\agilent-chemstation\MSD1-chromatograms.json `
  --public-spectra tmp\reader-parity\agilent-chemstation\MSD1-spectra.json `
  --output tmp\reader-parity\agilent-chemstation\MSD1-source-comparison.json
```

Repeat with `001-D2F-B1-Flush_MSD2` as the analysis name and update the export
names. For a UV-only
ChemStation `.D`, use `-ExpectChromatogramOnly` and export its chromatograms,
then run the same comparator without `--public-spectra`; it decodes `.UV`
traces directly.

MassHunter `.d` directories can have a numbered raw filename that differs
from the sample label stored in `AcqData/sample_info.xml`. The analysis name
now combines the raw filename stem and embedded `Sample Name`, for example
`001_TW`. If the sample label is missing or equals the filename stem, that
stem is used alone. Pass `-ExpectedAnalysisName` to a public reader check to
assert the resulting label after project reopen.

MassHunter `.d` summary timestamps use `AcqData/Contents.xml` `AcquiredTime`,
with `AcqData/sample_info.xml` `AcqTime` as a fallback. The reader preserves
fractional seconds and the original timezone offset. Pass `-ExpectedTimestamp`
to assert the exact source string after project reopen.

The vendor-reader workflow also has an Agilent IMS path. It defaults to
`agilent_mass_hunter\ion_mobility\mix1.d`, checks selected first/middle/final
frame headers, and reads the first profile spectrum with zero intensity
cutoffs. For a packaged run:

```powershell
sfdev script run cpp/test-vendor-readers.ps1 -- `
  -Vendor AgilentIms `
  -InputPath 'E:\example_files\raw_vendor_files\agilent_mass_hunter\ion_mobility\mix1.d' `
  -Packaged -ServiceEndpoint http://127.0.0.1:8791 -SkipBuild
```

To export the public Agilent IMS chromatograms and compare every point plus
detector/channel metadata with the acquisition's `.cd/.cg` source records:

```powershell
sfdev script run cpp/test-vendor-readers.ps1 -- `
  -Vendor AgilentIms `
  -InputPath 'E:\example_files\raw_vendor_files\agilent_mass_hunter\ion_mobility\mix1.d' `
  -Packaged -ServiceEndpoint http://127.0.0.1:8791 -SkipBuild `
  -ExportChromatogramsPath tmp\reader-parity\agilent-ims\mix1-public-chromatograms.json

sfdev script run cpp/compare_agilent_dad_source.py -- `
  'E:\example_files\raw_vendor_files\agilent_mass_hunter\ion_mobility\mix1.d' `
  tmp\reader-parity\agilent-ims\mix1-public-chromatograms.json `
  --output tmp\reader-parity\agilent-ims\mix1-dad-source-comparison.json
```

To compare the native IMS profile blocks directly, request public arrays for
the first, middle, and final raw scans. The export contains only those selected
headers and arrays, even though the acquisition has 760,028 scans:

```powershell
sfdev script run cpp/test-vendor-readers.ps1 -- `
  -Vendor AgilentIms `
  -InputPath 'E:\example_files\raw_vendor_files\agilent_mass_hunter\ion_mobility\mix1.d' `
  -SpectrumIndices '0,379990,760026' `
  -ExportSpectrumPath tmp\reader-parity\agilent-ims\mix1-public-profile-selected.json `
  -Packaged -ServiceEndpoint http://127.0.0.1:8791 -SkipBuild

sfdev script run cpp/compare_agilent_ims_source.py -- `
  'E:\example_files\raw_vendor_files\agilent_mass_hunter\ion_mobility\mix1.d' `
  tmp\reader-parity\agilent-ims\mix1-public-profile-selected.json `
  --output tmp\reader-parity\agilent-ims\mix1-source-profile-comparison.json
```

The comparator decodes each selected `MSProfile.bin` RLE block, applies the
frame's calibration from `MSMassCal.bin`, and checks all public m/z and
intensity points plus scan metadata. The paired 26-point profile mzML is a
header/crosswalk reference, not a pointwise reference for the native
165,376-point profiles.

The `calibrant.d` IMS variation has 37,801 raw scans and a paired
`calibrant.mzML`. Select its first, middle, and final scans for direct raw
profile and chromatogram checks, then use the mzML only for header crosswalk:

```powershell
sfdev script run cpp/test-vendor-readers.ps1 -- `
  -Vendor AgilentIms `
  -InputPath 'E:\example_files\raw_vendor_files\agilent_mass_hunter\ion_mobility\calibrant.d' `
  -SpectrumIndices '0,18900,37800' `
  -ExportSpectrumPath tmp\reader-parity\agilent-ims\calibrant-public-profile-selected.json `
  -ExportChromatogramsPath tmp\reader-parity\agilent-ims\calibrant-public-chromatograms.json `
  -Packaged -ServiceEndpoint http://127.0.0.1:8791 -SkipBuild

sfdev script run cpp/compare_agilent_ims_source.py -- `
  'E:\example_files\raw_vendor_files\agilent_mass_hunter\ion_mobility\calibrant.d' `
  tmp\reader-parity\agilent-ims\calibrant-public-profile-selected.json `
  --mzml-reference tmp\reader-parity\agilent-ims\calibrant-reference.json `
  --output tmp\reader-parity\agilent-ims\calibrant-source-profile-comparison.json

sfdev script run cpp/compare_agilent_dad_source.py -- `
  'E:\example_files\raw_vendor_files\agilent_mass_hunter\ion_mobility\calibrant.d' `
  tmp\reader-parity\agilent-ims\calibrant-public-chromatograms.json `
  --output tmp\reader-parity\agilent-ims\calibrant-dad-source-comparison.json
```

All selected native profile points and all 15 chromatograms match their raw
source blocks; chromatogram times are seconds. The mzML crosswalk matches
37,599 headers; 202 raw-only scans remain, and every paired mzML array is
shorter than the 179,808-point native profile. Do not compare arrays across
these representations. IMS acquisitions
with more than 100,000 scans export only selected headers, which keeps the
large `mix1.d` header result bounded while allowing the complete 37,801-row
calibrant header crosswalk.

For Agilent QTOF profile spectra, use the packaged `AgilentQtof` workflow to
export selected public spectra, then compare them to one-scan, unfiltered
MSConvert profile references. Keep peak-picking filters off so the reference
retains the raw profile representation. The paired full `as_mzML` file for the
020 QTOF run is centroided; use `compare_agilent_qtof_mzml.py` for header
alignment across that representation difference and
`compare_agilent_qtof_profile.py` for same-representation array checks.
Export public indices 0, 3880, and 7760 from the packaged service:

```powershell
sfdev script run cpp/test-vendor-readers.ps1 -- `
  -Vendor AgilentQtof `
  -InputPath 'E:\example_files\raw_vendor_files\agilent_mass_hunter\020_Aceton_Uracil_Mix1_01-r001.d' `
  -SpectrumIndices '0,3880,7760' `
  -ExportSpectrumPath tmp\reader-parity\agilent-qtof-020-public-profile-selected.json `
  -Packaged -ServiceEndpoint http://127.0.0.1:8791 -SkipBuild
```

Generate one-scan profile mzML references for the same indices with MSConvert's
`--filter "index N"` option and no peak-picking filter. Decode each with
`reader_mzml_reference.py --output <json>`, then compare the matching index.
For example, the profile reference for index 0 is compared with:

```powershell
sfdev script run cpp/compare_agilent_qtof_profile.py -- `
  tmp\reader-parity\agilent-qtof-020-profile\profile-reference.json `
  tmp\reader-parity\agilent-qtof-020-public-profile-selected.json `
  --public-index 0 `
  --output tmp\reader-parity\agilent-qtof-020-profile\profile-comparison.json
```

The recorded 020 QTOF comparisons cover first, middle, and final scans. Read
the corpus notes for the corresponding reference files and the observed
MSConvert final-scan TIC/base-peak metadata discrepancy.

The same profile/header workflow now covers `021_Aceton_Uracil_Mix1_1-r001.d`
at indices `0,3902,7804` and `022_Aceton_Uracil_Mix1_10-r001.d` at indices
`0,3934,7869`. Their paired full mzML files are in
`E:\example_files\raw_vendor_files\agilent_mass_hunter\as_mzML\`; both are
centroided, so decode them for header crosswalk only. Generate single-scan
profile references with no peak-picking filter and compare each to the public
profile export. Exact reports and the observed MSConvert header/array
discrepancies are listed in `.plans/completed/reader_parity_corpus.txt`.

Use `-ExportChromatogramsPath tmp\reader-parity\shimadzu\<name>.json` to save
the public headers and arrays for a paired comparison. Compare LCD and TXT
exports, optionally with the decoded mzML reference, using:

```powershell
sfdev script run cpp/compare_shimadzu_reader_parity.py -- `
  tmp\reader-parity\shimadzu\karl-lcd-public.json `
  tmp\reader-parity\shimadzu\karl-txt-public.json `
  --report tmp\reader-parity\shimadzu\karl-lcd-txt-comparison.json `
  --mzml-reference tmp\reader-parity\shimadzu\karl-mzml-reference.json
```

The comparison report is written even when common traces differ; the script
returns a failure status for those differences so they remain visible. When an
mzML reference is supplied, every LCD TIC/BPC trace must also match for the
comparison to pass.

The annotation regression check reads project registration metadata from
DuckDB and reads the published feature rows directly from their Arrow IPC
result-store payloads. Install its Python dependencies into the repository
`.venv`, then invoke it through `sfdev`:

```powershell
.venv\Scripts\python.exe -m pip install -r scripts\dev\cpp\requirements.txt
sfdev script run cpp/test_annotate_components.py
```

The regression check skips data-backed cases when its disposable projects are
absent from `tmp/projects/`; it does not treat DuckDB as the storage format for
published table rows.

Add `-RunPipeline` to `test-nta.ps1` for the expensive NTA workflow. Example
data is resolved from the shared `<user>/.streamfind/streamfind.data` checkout;
`sfdev setup --components data` provisions it on demand. Override the location
with `STREAMFIND_EXAMPLE_DATA_ROOT`. Vendor fixtures use
`STREAMFIND_VENDOR_DATA_ROOT`.

The C++ scripts use the native catalogue generated at:

```text
tmp\build\windows\core\semantic_catalogue\catalogue.duckdb
```

`cpp/verify-sciex-tof-isolation.ps1` compares SCIEX TOF WIFF MS2 isolation
headers with one or more MSConvert mzML exports through the public reader
workflow. Set `STREAMFIND_SERVICE_ENDPOINT` to this worktree's running local
service on its assigned port from 8791–8890. Separate multiple mzML paths and
expected SWATH `low:high` pairs with semicolons. The check compares windows in
scan order using retention time when conversion omitted scans, and writes its
report and transcript under `tmp/`.

`cpp/verify-sciex-mrm-parity.ps1` compares native WIFF MRM traces with a paired
mzML through the public reader. It also checks the full analysis catalogue's
zero-based order and source sample numbers before and after project reopen,
then confirms the requested sample maps to the same catalogue row as its
native transition headers.

`cpp/compare_sciex_tof_profile.py` checks WIFF TOF profile arrays and polarity
against an unfiltered MSConvert profile reference. For a DDA file with no
chromatograms, pass `-AllowNoChromatograms`; use `-IncludeAllSpectrumHeaders`
to export the complete header list and `-SpectrumIndices` to select arrays.
Lazy readers may report an unknown array length before decoding, so export each
selected spectrum in a separate workflow when the harness cannot infer the
array count for a multi-selection. Example public export:

```powershell
sfdev script run cpp/test-vendor-readers.ps1 -- `
  -Vendor Sciex `
  -InputPath 'H:\Project_241206_Kooperationslabor\neg\241022_1\241022_1_1.wiff' `
  -SpectrumIndices '73' -IncludeAllSpectrumHeaders -AllowNoChromatograms `
  -Packaged -ServiceEndpoint http://127.0.0.1:8791 -SkipBuild `
  -ExportSpectrumPath tmp\reader-parity\sciex\negative-public-73.json
```

Compare one or more public array exports with the decoded MS2-only profile
reference (repeat `--public-array` for each selected public export):

```powershell
sfdev script run cpp/compare_sciex_tof_profile.py -- `
  --public-headers tmp\reader-parity\sciex\negative-public-73.json `
  --public-array tmp\reader-parity\sciex\negative-public-73.json `
  --reference tmp\reader-parity\sciex\negative-profile-reference-selected.json `
  --output tmp\reader-parity\sciex\negative-profile-comparison.json
```

## Mass-spec reader reference decoder

`cpp/reader_mzml_reference.py` is the independent mzML reference path for
reader-parity work. It uses only Python's standard library, resolves
`referenceableParamGroupRef`, decodes supported numeric and zlib arrays, keeps
the original array roles, and normalizes declared scan/chromatogram time units
to seconds. It reports unsupported array encodings with their CV accession.
The JSON contract used for the wider comparison is
`.plans/completed/reader_parity_contract.json`.

Write generated reference JSON under the current checkout's `tmp/` directory:

```powershell
sfdev script run cpp/reader_mzml_reference.py -- `
  'C:\data\sample.mzML' `
  --output tmp\reader-parity\sample-reference.json
```

This decoder is the reference side of the comparison; it does not by itself
compare the StreamFind reader or validate vendor data.

## mzML public-reader parity check

`cpp/verify-mzml-reader-parity.ps1` compares the independent decoder with the
public mzML reader, including summary/header rows, selected spectrum arrays,
all chromatogram arrays, and results read after project close/reopen. It
supports spectrum-only and chromatogram-only mzML files. Supply
`-SpectrumIndices` for files containing spectra to keep reference decoding
bounded; chromatogram arrays are captured in pages. Use the packaged service
from this worktree on its assigned port:

```powershell
sfdev script run cpp/verify-mzml-reader-parity.ps1 -- `
  -MzmlPath 'C:/data/example.mzML' `
  -SpectrumIndices '0,500,1000' `
  -Packaged -ServiceEndpoint 'http://127.0.0.1:8791' -SkipBuild
```

Reports, decoded references, public outputs, and logs stay under
`tmp/reader-parity/mzml/` and `tmp/logs/`.

## mzXML public-reader parity check

`cpp/verify-mzxml-reader-parity.ps1` checks the public reader against the
independent `cpp/reader_mzxml_reference.py` decoder. It compares the full
summary and spectrum headers, selected m/z/intensity arrays, the declared
absence of chromatograms, and the persisted results after project reopen. The
selected-point operation uses all spectrum levels and zero minimum intensity
so unknown source levels and zero-valued profile points remain in the array
comparison. If `-SpectrumIndices` is omitted, it checks the first, middle, and
final scans. The public summary check also requires the single-analysis
catalogue to expose index zero and a null `source_analysis_number` when mzXML
does not provide a vendor analysis number.
Run it through the packaged service assigned to this worktree:

```powershell
sfdev script run cpp/verify-mzxml-reader-parity.ps1 -- `
  -MzxmlPath 'C:/data/example.mzXML' `
  -Packaged -ServiceEndpoint 'http://127.0.0.1:8791' -SkipBuild
```

For a paired mzXML/mzML export, decode the matching mzML with
`cpp/reader_mzml_reference.py` and compare both reference JSON files with
`cpp/compare_mzxml_mzml_references.py`. Reports and public outputs stay under
`tmp/reader-parity/mzxml/`. The comparison aligns spectra by acquisition order;
the two formats can assign different source scan identifiers.

`cpp/verify-reader-parse-failure.ps1` creates a truncated mzXML fixture under
`tmp/scratch/`, runs the mass-spec reader operation through the packaged MCP
service, and checks that the failed operation publishes no artifacts after
the project is reopened. Pass `-InputPath` to exercise another malformed
fixture already under `tmp/scratch/`. Add `-ReadRawSpectrum` when the reader
should first publish its headers and then exercise `get_raw_spectra` on
spectrum index zero; the report separately counts any upstream artifacts
that remain after the raw-spectrum operation fails. Start this worktree's
packaged service on its assigned port first:

```powershell
sfdev script run cpp/verify-reader-parse-failure.ps1 -- `
  -ServiceEndpoint 'http://127.0.0.1:8791'
```

For a parser-specific fixture, pass its worktree-local path, for example:

```powershell
sfdev script run cpp/verify-reader-parse-failure.ps1 -- `
  -InputPath 'tmp/scratch/reader-failure-matrix/bruker-tsf-invalid-offset.d' `
  -ReadRawSpectrum -ServiceEndpoint 'http://127.0.0.1:8791'
```

The report is written under `tmp/reader-parity/errors/` and includes the
bounded diagnostic, failed operation id, failed-operation artifact count,
upstream artifact count, and project-reopen check.

## Bruker public-reader parity check

`cpp/verify-bruker-reader-parity.ps1` runs the public mass-spec workflow for one
Bruker `.d` acquisition, captures spectrum headers, selected spectrum arrays,
and all chromatogram headers and points, then compares them with the matched
mzML and the acquisition's `chromatography-data.sqlite`. It checks every
stored UV and analog trace directly against its raw SQLite chunks, because
MSConvert mzML exports may include only TIC/BPC and omit detector channels.
Generated reference, public-reader, comparison, and log files stay under
`tmp/reader-parity/bruker/` and `tmp/logs/`.

The mzML decoder streams spectrum records to keep XML memory bounded. For very
large profile references, pass `-SelectedMzmlSpectrumArrays` to retain all
spectrum headers while decoding point arrays only for the requested
`-SpectrumIndices`. Point arrays are compared only when the native and mzML
representations match; profile-versus-centroid differences are reported.
Pass `-Packaged -ServiceEndpoint http://127.0.0.1:<port>` to run the public
workflow through a packaged worktree MCP client and its isolated service.

Run it for a representative TSF and BAF acquisition with spectrum indices
spread across each run:

```powershell
sfdev script run cpp/verify-bruker-reader-parity.ps1 -- `
  -SourcePath 'E:\example_files\ms_merck\More Data OLED Routine for Ricardo\ACC1_28203_3_blank_P1-E-1_1_2022_13794.d' `
  -MzmlReference 'E:\example_files\ms_merck\More Data OLED Routine for Ricardo\ACC1_28203_3_blank_P1-E-1_1_2022_13794.mzML' `
  -SpectrumIndices 0,1476,2952 `
  -Packaged -ServiceEndpoint http://127.0.0.1:8791

sfdev script run cpp/verify-bruker-reader-parity.ps1 -- `
  -SourcePath 'E:\example_files\raw_vendor_files\bruker\ACC1_25777_1_blank_P1-A-1_1_2022_9271.d' `
  -MzmlReference 'E:\example_files\raw_vendor_files\bruker\centroided\ACC1_25777_1_blank_P1-A-1_1_2022_9271.mzML' `
  -SpectrumIndices 0,2097,4193 `
  -Packaged -ServiceEndpoint http://127.0.0.1:8791
```

For a large profile export, add `-SelectedMzmlSpectrumArrays` and use its
matched `.d` path and profile mzML path. The decoder still checks all spectrum
headers and chromatograms, but only the selected spectrum arrays are retained.

The script builds the mass-spec plugin and MCP executable unless `-SkipBuild`
is supplied after building those same targets from the current worktree.

## Editable workflow projects

Use `sfdev workflows` to create a validated workflow project in the repository's
`tmp/projects/` directory through MCP. The StreamFind service must already be
running. These commands create the project and workflow but do not execute
operations, so you can open and edit the project before running it.

```powershell
sfdev workflows nta [--project-name NAME] [--url ENDPOINT] [--force]
sfdev workflows impurities [--project-name NAME] [--url ENDPOINT] [--force]
sfdev workflows quantification [--project-name NAME] [--url ENDPOINT] [--force]
```

The NTA template uses the shared wastewater mzML and target files from
`<user>/.streamfind/streamfind.data`. The impurity template uses the
`ACC1_27166_4` files in
`E:\example_files\ms_merck\More Data OLED Routine for Ricardo`. Quantification
is based on a tracked workflow snapshot extracted from the
`quantification-sciex-mix1` development project. That template retains
the original SCIEX input path, so update it if the source data is elsewhere.

Each command has a deterministic default project name. If the project already
exists, choose another `--project-name` or pass `--force` to replace it. Force
removes the existing `.sf` project folder and workflow JSON
sidecar; close the project in the app before replacing it. Use `--url` to
target a non-default service endpoint. Use
`sfdev workflows <name> --dry-run` to preview the helper invocation; dry-run
does not contact MCP or create a project.
