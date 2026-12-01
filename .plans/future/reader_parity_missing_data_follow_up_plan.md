# Reader parity follow-up: missing data and remaining work

**Status:** Future work; the current corpus implementation and audit are
complete. Remaining tasks require vendor exports, conversion provenance, or
acquisition files that were not present in the inspected locations.

## Completed plan and evidence

This plan continues the archived reader-parity work:

- [Completed implementation and verification plan](../completed/reader_metadata_parity_and_mzml_verification_plan.md)
- [Completed corpus inventory and data-request record](../completed/reader_parity_corpus.txt)
- [Completed implementation checklist](../completed/reader_parity_progress.md)
- [Machine-readable reader contract](../completed/reader_parity_contract.json)

The completed plan records the implementation, per-format public-reader
comparisons, the 13-case parser failure/bounds matrix, and its limits. The
available raw corpus has been audited. Public workflows cover summary,
spectrum headers and arrays, chromatogram headers and points, and project
reopen for representative files. ChemStation is checked against its native
`.MS`, `.CH`, and `.UV` records and does not need mzML. No code change should be
made solely to make two representations look alike; use the same-acquisition
vendor evidence below to decide whether a difference is a parsing defect or a
real source/processing difference.

## Missing materials to gather

Keep each original acquisition and required sidecars together and unchanged.
Exports must be from the same acquisition and include numeric values, stable
scan or channel identifiers, units, instrument/software version, and export
settings. If a matched mzML is absent beside the raw file, first check the
corpus inventory for a same-acquisition export elsewhere. Generate one with
MSConvert only when the format and requested representation are supported;
record the exact command and version. Generate and inspect it first under this
worktree's `tmp/reader-parity/`; after provenance and acquisition identity are
confirmed, stage the accepted reference under the corresponding shared
`streamfind.data/data/mass_spec/reader_parity/.../references/` directory.

| Priority / reader | Missing files or evidence and where to gather them | Work enabled |
| --- | --- | --- |
| P1 — SCIEX TOF asymmetric isolation | One positive or negative `.wiff` plus adjacent `.wiff.scan`, a matched mzML from that acquisition, and the acquisition method/vendor report showing the precursor target and unequal lower/upper offsets. Candidate corpus locations are `H:\Project_241206_Kooperationslabor\pos` and `...\neg`, and `E:\example_files\raw_vendor_files\sciex\tof`. The known negative run `H:\Project_241206_Kooperationslabor\neg\241022_1\241022_1_1.wiff` has its sidecar and profile mzML, but is not known to contain an asymmetric window. | Verify native asymmetric bounds, preserve center and unequal offsets through public headers, compare against the matched mzML and vendor report, and add a focused regression case. The 1,893-file sweep found no asymmetric pair. |
| P1 — Bruker OLED Routine chromatograms | From TSF/BAF runs under `E:\example_files\ms_merck\More Data OLED Routine for Ricardo` and `E:\example_files\raw_vendor_files\bruker`, provide numeric time/intensity exports for UV/DAD, pump pressure, status, and other analog channels. Include channel IDs/names, detector, wavelength, time base/unit, and intensity/physical unit. Existing mzML commonly contains only TIC/BPC. | Independently confirm channel classification, labels, units, values, and seconds normalization for all native traces; update the parser only where the export proves a defect. |
| P1 — Bruker 2020 Impact acquisitions and calibration | Provide complete `.d` directories for `14151_2`, `14327_1`, and `14329_3` (not found in the inspected locations), with calibration state and same-acquisition mzML. For runs containing `calibration.sqlite`, provide a DataAnalysis-calibrated spectrum export or vendor calibration report, frame mapping, and calibrant reference masses. | Add the missing acquisition layouts if they are intended to be supported. Validate the post-acquisition calibration mapping and absolute m/z against vendor evidence; retain acquisition-time calibration fallback when no valid mapped recalibration is present. |
| P1 — Agilent MassHunter channel semantics | For a matched `.d` under `E:\example_files\raw_vendor_files\agilent_mass_hunter`, export numeric DAD and auxiliary channel traces with channel IDs/names, wavelengths, time units, physical units, and acquisition identity. Prefer a QTOF or IMS run with multiple channels. | Verify native chromatogram names, labels, units, wavelengths, and numeric values independently of the raw `.cd/.cg` parser. |
| P1 — Agilent MassHunter QQQ metadata | For one or more of the 95 runs under `E:\example_files\raw_vendor_files\agilent_mass_hunter\triple quad` (batches `20250918` and `20251009`), provide the method/report describing transition mode, Q1/Q3, collision energy, polarity, and which isolation/parent/charge fields should exist. Positive and negative chromatogram traces already have paired MSConvert references. | Compare each source field with the public headers and report; populate fields only when the source makes them available. Keep positive/negative mode and scheduled polarity distinctions explicit. |
| P1 — Agilent IMS conversion/representation | For `E:\example_files\raw_vendor_files\agilent_mass_hunter\ion_mobility\mix1.d` or `calibrant.d`, provide the exact MSConvert version, command, filters, and peak-picking options used for the paired profile mzML, or a vendor-exported profile spectrum linked to a native scan ID. Current paired mzML arrays are shorter than `MSProfile.bin`; `calibrant.d` also has raw scan records without mzML rows. | Determine whether the array-length difference is conversion processing, omitted scans, or a reader issue. Compare equivalent array roles/representations and document the valid scan crosswalk. |
| P1 — Shimadzu ADC and LCD/TXT traces | In `E:\example_files\raw_vendor_files\shimadzu`, provide a numeric vendor trace export or supported same-acquisition mzML for `adc.lcd` (MSConvert 3.0.22340 returned `E_UNSUPPORTEDFILE`). For `karl.lcd`/`karl.txt`, provide method and export settings plus numeric vendor data for TIC, MRM, BPC/MIC, and status channels, with time precision and units. | Resolve the ADC channel coverage and explain the unmatched `karl` trace IDs/values before changing reader normalization or labels. |
| P1 — Shimadzu chromatographic ASC | Provide one actual mass-spectrometry chromatography `.asc` file and a vendor view/export that identifies its section schema, time unit, channel names, and numeric points. No chromatographic ASC was found in the Shimadzu folder; located `.asc` examples in the shared corpus are Raman spectra. Place the new example with the Shimadzu raw examples and record its source identity. | Determine whether this ASC layout is an active supported reader format and, if so, implement and verify its chromatogram headers and points. |
| P1 — Thermo scan-header provenance | Under `E:\example_files\raw_vendor_files\thermo`, select a matched RAW/profile/centroid triplet. Provide the exact MSConvert version, command, options, filters, and a Thermo scan report/table for identified MS1 and MS2 scans with low/high m/z, base-peak m/z/intensity, TIC, and precursor intensity. | Distinguish native values from conversion-dependent metadata, set justified comparison tolerances, and correct only source-proven parsing gaps. |
| P2 — Additional acquisition layouts | For each additional MassHunter QQQ/QTOF/IMS or ChemStation generation/layout that must be supported, provide one unmodified raw acquisition with sidecars, its method/settings, and a matching vendor report or converted reference. Specify which versions/layouts are in scope; no additional layout should be inferred from filenames alone. | Extend parser support and the corpus only for explicitly intended variations, with a public-reader regression for each new layout. |
| Optional — real nested mzXML | Provide a vendor-generated nested-scan mzXML only if real-file coverage is required. The synthetic three-scan nested fixture already passes, and no real nested file was found in the inspected corpus. | Cross-check real nested traversal, scan ordering, headers, and arrays; otherwise retain the synthetic fixture as the documented coverage. |
| P2 — Open-format edge fixtures | If those cases are required by the supported contract, provide matched fixtures for asymmetric/missing offsets, reordered binary arrays, and auxiliary chromatograms with explicit units. Start with `basic_tof`, `mrm`, and wastewater examples in the shared `streamfind.data` checkout; confirm acquisition identity and processing level first. | Add focused contract cases for each actually supported edge representation. |

## Shared `streamfind.data` corpus for reader checks

The newly added native C++ reader contracts do not read external files:
`mzml_precursor_contract.cpp` uses in-memory spectrum IDs/references, and
`sciex_tof_polarity_contract.cpp` uses an in-memory WIFF header byte vector.
The project/schema fixtures used by other mass-spec CTests are inside this
repository. `data_contract.cpp` reads only the existing wastewater CSV and
mzML fixtures from the configured shared `streamfind.data` root. No raw vendor
container is currently present in that shared data checkout; the raw data
below is therefore needed only for development-stage, data-backed checks under
`scripts/dev/`, not as a dependency of CTest.

Add the following minimum representative raw inputs and their required
sidecars to `~/.streamfind/streamfind.data/data/mass_spec/reader_parity/`.
Retain the vendor directory structure where a format uses a folder container.
Include matched references when available; put MSConvert-produced references
in a sibling `references/` directory and record their commands and settings.

| Format / coverage | Raw files to stage in `streamfind.data` | Existing source and accompanying files |
| --- | --- | --- |
| SCIEX WIFF TOF, positive and negative | `sciex/tof/positive/220104_1_1.wiff` plus `220104_1_1.wiff.scan`; `sciex/tof/negative/241022_1_1.wiff` plus `241022_1_1.wiff.scan`; include the unfiltered/profile mzML references for both. | Positive source: `E:\example_files\raw_vendor_files\sciex\tof`; negative source: `H:\Project_241206_Kooperationslabor\neg\241022_1`. |
| SCIEX MRM, single- and two-period | `sciex/mrm/201023_Pac.wiff` plus `.wiff.scan`, and `201209_MM_2.wiff` plus `.wiff.scan`; include their matched mzML references. | `E:\example_files\raw_vendor_files\sciex`; references are in its `as_mzML` folder. These cover 81- and 74-analysis catalogues and 1- and 2-period MRM layouts. |
| Bruker BAF | Entire `bruker/baf/ACC1_25777_1_blank_P1-A-1_1_2022_9271.d` folder, including `analysis.baf`, `analysis.baf_idx`, `analysis.sqlite`, and `chromatography-data.sqlite`; include profile and centroid mzML references. | `E:\example_files\raw_vendor_files\bruker` and its `profile`/`centroided` folders. |
| Bruker TSF with chromatograms and recalibration metadata | Entire `bruker/tsf/ACC1_27166_4_P1-F-1_1_2022_11896.d` folder, including `analysis.tsf`, `analysis.tsf_bin`, any `calibration.sqlite`, and `chromatography-data.sqlite`; include its matched mzML. | `E:\example_files\ms_merck\More Data OLED Routine for Ricardo`. Keep the `.d` directory complete so calibration and trace metadata are available. |
| Agilent MassHunter QQQ, both polarities | Entire `agilent_mass_hunter/qqq/positive/20250918/001.d` and `agilent_mass_hunter/qqq/negative/20251009/001.d` folders; include a no-filter mzML reference for each, plus a vendor method/report when provided. | `E:\example_files\raw_vendor_files\agilent_mass_hunter\triple quad`; generate missing mzML under `references/` with MSConvert. |
| Agilent MassHunter QTOF | Entire `agilent_mass_hunter/qtof/020_Aceton_Uracil_Mix1_01-r001.d` folder and its paired mzML reference. | `E:\example_files\raw_vendor_files\agilent_mass_hunter`; the existing pair is centroided and should be labeled as such. |
| Agilent MassHunter IMS, bounded and full-size examples | Minimum: entire `agilent_mass_hunter/ims/calibrant.d` folder and `calibrant.mzML`. Extended scale: entire `agilent_mass_hunter/ims/mix1.d` folder, `mix1.mzML`, and `mix1_profile.mzML`. | `E:\example_files\raw_vendor_files\agilent_mass_hunter\ion_mobility`. Keep the smaller calibrant set for routine checks and the 760,028-scan mix1 set for explicit scale/regression runs. |
| Agilent ChemStation MS+UV and UV-only | Entire `chemstation/ms_uv/001-D2F-B1-Flush.D` folder and entire `chemstation/uv_only/250313_Pac_Frei--002.D` folder, including all `.MS`, `.CH`, `.UV`, and method/log files used by each acquisition. | `E:\example_files\raw_vendor_files\agilent_chemstation\2DLC\250626_Mix-1_50x100ng-mL 2025-06-26 09-05-34` and `E:\example_files\raw_vendor_files\agilent_chemstation\250513_Pac_Frei 2025-05-13 18-16-09`. ChemStation tests compare native files directly and do not require mzML. |
| Shimadzu LCD/TXT | `shimadzu/karl.lcd`, `karl.txt`, and `karl.mzML`; also `adc.lcd` and `adc.txt` for the unsupported-conversion case. Add a supported mzML for `adc.lcd` only if a verified conversion becomes available. | `E:\example_files\raw_vendor_files\shimadzu`. The actual chromatography `.asc` is not present and should be added only after it is supplied. |
| Thermo RAW profile/centroid triplet | `thermo/210705_mix1_1_01.raw` plus its profile mzML from `as_mzML_profile` and centroid mzML from `as_mzML`. | `E:\example_files\raw_vendor_files\thermo`. Preserve the exact MSConvert commands/settings for both exports. |
| Open mzML/mzXML baseline | No additional copy required for the currently audited centroid, profile, MRM, wastewater, or flat mzXML examples; they already exist under `data/mass_spec/basic_tof`, `mrm`, and `wastewater`. Add a vendor-generated nested mzXML only if real nested coverage is in scope. | Existing shared `streamfind.data` checkout. |

The SCIEX asymmetric-window acquisition, Bruker 2020 Impact runs
`14151_2`/`14327_1`/`14329_3`, Shimadzu chromatography `.asc`, and independent
vendor channel/calibration exports remain unavailable. Add them to this shared
corpus when supplied, with the provenance requested in the table above. Do not
copy `E:` or `H:` paths into C++ test code. Data-backed comparisons should
resolve files from the shared data root and run as development checks; C++
CTest contracts should remain fileless or use small backend-neutral fixtures
stored in the repository.

## MSConvert reference generation

Use the installed MSConvert `--help` to select options appropriate to the
source. Do not treat an export as profile or centroided based on its directory
name; inspect the output metadata and arrays. For profile/reference-preserving
conversion, start without peak-picking filters. For a vendor-centroided
comparison, use the vendor peak-picking filter first and record its exact
settings. MRM acquisitions may yield chromatograms and zero spectra, so inspect
both lists.

Example pattern; choose a unique output directory for each acquisition:

```powershell
msconvert --help
$raw = 'E:/example_files/raw_vendor_files/agilent_mass_hunter/triple quad/20250918/001.d'
$out = 'tmp/reader-parity/agilent-qqq/20250918/001'
New-Item -ItemType Directory -Force -Path "$out/profile", "$out/vendor-centroid" | Out-Null
msconvert "$raw" --mzML --outdir "$out/profile"
msconvert "$raw" --mzML --filter "peakPicking vendor msLevel=1-" --outdir "$out/vendor-centroid"
```

For every generated reference, record the raw path and sidecars, source sample
identity, MSConvert version and full arguments, output path, processing level,
polarity, spectrum/trace counts, and a checksum. Never overwrite the raw source
or silently substitute a reference from a different run.

## Work to do when materials arrive

### Phase 1 — Intake and provenance

- [ ] Check each received raw file/directory and all sidecars against the
  request above; preserve the originals.
- [ ] Record sample/acquisition identity, instrument and software versions,
  method identity, units, vendor export settings, and stable scan/channel IDs.
- [ ] Add received raw acquisitions and required sidecars to the shared
  `streamfind.data/data/mass_spec/reader_parity/` layout above; record exact
  source and shared-corpus locations, and explicitly mark requests that were
  not supplied or are out of scope. Keep large vendor data out of this repo.
- [ ] Generate missing matched mzML references with MSConvert under
  `tmp/reader-parity/`, verify acquisition identity and processing settings,
  then stage accepted references in the matching shared `references/`
  directory with complete provenance.

### Phase 2 — Resolve the source-evidence gaps

- [ ] Verify SCIEX asymmetric isolation center and both offsets against the
  method/report and matched mzML.
- [ ] Verify Bruker UV/DAD/pump/status/analog chromatogram identities, units,
  times, and points against numeric vendor exports.
- [ ] Validate Bruker DataAnalysis calibration against a same-run calibrated
  spectrum or certified calibrant masses and frame mapping.
- [ ] Verify Agilent MassHunter channel labels/units, QQQ source metadata, and
  IMS profile-mzML processing provenance.
- [ ] Resolve Shimadzu ADC availability, the `karl.lcd`/`karl.txt` trace
  differences, and the chromatographic ASC schema and units.
- [ ] Resolve Thermo source-dependent header fields for selected MS1/MS2 scans
  in a profile/centroid triplet.
- [ ] Add only the explicitly requested additional acquisition layouts and
  optional real nested mzXML coverage.

### Phase 3 — Implement and verify evidence-backed changes

- [ ] Update reader code and the machine-readable contract only where the new
  evidence demonstrates a parsing, metadata, units, or missing-value defect.
- [ ] Add or extend a focused C++ contract test for code-level behavior and a
  development-stage public-reader comparison under `scripts/dev/` for the
  supplied raw data. Keep large files in the shared data checkout; keep
  generated reports/projects/logs in this worktree's `tmp/`.
- [ ] Verify summary, full headers, selected/all required spectrum arrays,
  chromatogram headers and points, seconds-based times, selected-index order,
  and project close/reopen through the packaged service.
- [ ] Compare against the same-acquisition mzML and vendor export with
  representation-aware tolerances. Explain each remaining mismatch by source,
  conversion, or unsupported-layout evidence.
- [ ] Update the completed-plan corpus, contract, and progress record with
  file paths, conversion commands, report locations, results, and remaining
  gaps. Move this future plan to `.plans/completed/` when all in-scope requests
  are resolved or explicitly closed as unavailable/out of scope.

## Completion criteria

The follow-up is complete when every P1 request is either received and
verified or explicitly closed with a reason; any P2/optional item is resolved
according to the supported-format scope; all evidence-backed code changes pass
the relevant native and packaged public-reader checks; and the corpus,
machine-readable contract, and progress record agree. Missing user-supplied
files remain listed as blockers with their exact requested contents and
locations rather than being represented as verified behavior.
