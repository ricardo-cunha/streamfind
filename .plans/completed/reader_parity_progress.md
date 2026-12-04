# Reader parity implementation progress — archive through 2026-11-30

This is the historical checklist for the completed [implementation plan](reader_metadata_parity_and_mzml_verification_plan.md) and [corpus inventory](reader_parity_corpus.txt). A checked audit task means the available corpus was reviewed and remaining gaps were converted into explicit requirements; it does not claim unavailable data was validated. The unchecked data requests at the end remain open and are tracked in the [reader parity follow-up plan](../future/reader_parity_missing_data_follow_up_plan.md).

## Phase 1 — Contract inventory and mzML reference

### Implemented starting points

- [x] Add the first machine-readable output contract in
  [`reader_parity_contract.json`](reader_parity_contract.json).
- [x] Add a standard-library mzML reference decoder at
  `scripts/dev/cpp/reader_mzml_reference.py`, including referenceable parameter
  groups, declared time-unit normalization, array roles, and explicit errors
  for unsupported binary encodings.
- [x] Decode representative centroid, profile, and MRM mzML files from the
  shared open-format corpus. The MRM reference contained no spectra and 62
  chromatograms; its first TIC had 3,116 points with seconds and detector-count
  units.
- [x] Compare the independent mzML decoder against the StreamFind mzML reader
  through the packaged public reader. The 1,886-spectrum centroid, 859-spectrum
  profile, and 26-trace MRM examples all passed after project reopen; all
  headers matched, selected centroid/profile spectra matched within 0.000016 Da
  with exact intensities, and all 22,312 MRM points matched with a maximum time
  delta of 0.000031 seconds. Detailed reports are recorded in the plan.
- [x] Complete the field-by-field availability matrix and multi-analysis
  selection record for the available corpus. Fields and variations without
  public evidence are identified as unverified and linked to the data
  requirements below.

  The SCIEX and ChemStation multi-analysis selection checks are complete:
  SCIEX catalogue rows remain stable by sample number, and ChemStation's
  `MSD1`/`MSD2` streams are selected as separate analyses in source order. The
  plan now pairs
  the source-code baseline with a public-evidence matrix for summary/catalogue,
  spectrum headers/arrays, chromatogram headers/arrays, and units/missingness.
  A 2026-11-28 audit now follows the shared table serializer field by field and
  records the exact null mappings and default values in both the plan and
  machine-readable contract. The importer now maps non-finite reals and
  transition m/z to null while preserving finite zero; the mass-spec plugin
  rebuilt and passed SDK validation. The packaged BAF workflow passed after
  setting raw spectrum intensity cutoffs to zero: all 10 UV/analog headers
  retained null precursor/product m/z after project close and result reload.
  BAF MS1 precursor/isolation/energy/charge metadata is now nullable, and all
  4,194 precursor metadata rows match mzML; selected spectra and all
  chromatogram points passed against references. The package passed 54/54
  CTest checks. It also corrects the catalogue note: single-analysis source
  numbers are null, not zero.
  A second Bruker audit now verifies TSF missing precursor metadata against
  both mzML and raw `FrameMsMsInfo`: all 2,955 headers passed, 1,483 unknown
  charges persist as null, all 661 raw charge values are retained, and native
  collision energy is present on all 2,144 MS/MS headers. The public project
  reopen and selected-array comparisons passed with no warnings. The reader-
  specific evidence is recorded below and in the plan. Remaining unverified
  fields are explicitly listed for follow-up.
  The QQQ row records packaged positive/negative summary identity after
  reopen, including the positive run's exact source timestamp and null for
  unavailable values, alongside paired trace comparisons.
  ChemStation MS+UV and UV-only rows now include public summary identity,
  timestamp availability, output counts, and reopen evidence. The available
  corpus has been audited; unverified fields remain labeled as such instead of
  being inferred from shared defaults.

- [x] Inventory the reader API's summary, analysis, spectrum header/array,
  chromatogram header/array, and additional metadata fields in the machine-readable contract.
- [x] Resolve mzML precursor `spectrumRef` values to scan IDs; standardize
  missing parent scans as an aligned `-1` reader sentinel and persist them as
  nullable `precursor_scan` values, preserving scan ID zero. Public tandem
  mzML comparison resolved all 1,141 references; corrected-package profile,
  MRM, SCIEX WIFF, and Bruker TSF regressions passed. Dated reports are in the
  implementation plan.
- [x] Record units, missing-value rules, row alignment, availability, and
  representation for each reader. The specific `source_analysis_number` rule
  is now implemented: single-analysis readers publish null when the source has
  no vendor analysis number; the public mzXML check asserts index 0 and null
  after reopen. Shared public-table conversion and known nullable/sentinel
  behavior are documented. The per-reader matrix records observed availability
  and units; fields still requiring independent data evidence or carrying
  ambiguous source defaults are explicitly marked in the data requirements.
  The shared importer now converts non-finite real header values and transition
  m/z to null; zero is treated as missing for polarity at public persistence.
- [x] Populate and publish reader summary file identity consistently. Active
  summaries now provide file name/path/directory/extension; the public analysis
  table reads them from `MASS_SPEC_SUMMARY`, and ChemStation, SCIEX's 81-row
  catalogue, plus positive and negative QQQ workflows verify the values after
  project reopen. MassHunter `.d` acquisition times are read from `Contents.xml`
  or `sample_info.xml` and retained with their source timezone offsets; exact
  timestamps were checked after reopen for positive QQQ, BVCZ QTOF, and IMS
  `mix1.d`. Unavailable timestamps still persist as null. ChemStation UV-only
  input falls back to the first `Method started` time in its UTF-16 `RUN.LOG`
  when the MS header is absent. Summary vectors for polarity, mode, level, and
  configuration are still absent from `analyses_table`.
- [x] Persist each reader's declared analysis type rather than forcing `MS`.
  `karl.txt` passed the public workflow after project reopen with type
  `chromatogram`, zero spectra, 90 chromatogram headers, and 45,862 points;
  paired `karl.lcd` retained type `MS`, 10,458 spectra, and the same 90 traces.
  The TXT parser now labels native `MIC` traces explicitly; a rebuilt public
  workflow required and verified that label after project reopen. Both cases
  also passed against the packaged service on port 8791. Values and time units
  versus `karl.mzML` remain open; detailed evidence and the mzML channel
  limitation are in the plan.
- [x] Implement an independent mzML decoder for spectra and chromatograms.
- [x] Compare the decoder with StreamFind mzML output on representative open-format files.
- [x] Record SCIEX multi-analysis selection evidence: sample 31 maps to
  `201023_Pac_CStk1-04 (4)` in the 81-analysis WIFF and sample 7 maps to
  `201209_MM_2_CStk1-02` in the 74-analysis WIFF; both public results were
  verified after project reopen.
- [x] Record catalogue construction behavior from the reader code: SCIEX
  source sample numbers are deduplicated and enumerated in ascending order;
  all other current factories produce one analysis at index zero.
- [x] Verify stable catalogue ordering/source identifiers across repeated reads
  and confirm selection for every multi-analysis reader. The public SCIEX
  checks now compare the complete ordered catalogue before and after project
  reopen: sample 31 is index 30/source 31 in an 81-analysis WIFF, and sample 7
  is index 6/source 7 in a 74-analysis WIFF. Both paired MRM checks passed;
  reports are recorded in the plan and corpus manifest.
- [x] Include the Agilent MassHunter sample label from
  `AcqData/sample_info.xml` in the public analysis name after the raw filename.
  All 95 QQQ folders have a non-empty `Sample Name`; positive and negative QQQ,
  QTOF, and IMS packaged workflows passed their analysis-name checks after
  project reopen. Missing or filename-equal labels leave the filename stem as
  the complete analysis name.

## Phase 2 — First vendor comparisons and fixes

- [x] Compute ChemStation header TIC and base-peak values from one decoded
  spectrum per header row. The mass-spec plugin rebuild and SDK validation
  passed. Public packaged checks now cover the 466-spectrum 2DLC MS+UV case and
  the UV-only case with zero spectra, 108 chromatogram headers, and 72,900
  points. The UV-only summary now preserves the first `RUN.LOG` `Method
  started` time, `18:21:52 05/13/25`.
- [x] Expose ChemStation `MSD1.MS` and `MSD2.MS` as separate ordered analyses,
  then compare every public spectrum and UV chromatogram point with direct
  native-record decoding. Both streams passed all 466 spectra; `MSD1` matched
  8,854 points and `MSD2` matched 426,207 points. The 2DLC `.CH` trace matched
  all 33,601 points, and the UV-only `.UV`/`.CH` run matched all 108 traces and
  72,900 points. A separate single-stream 2DLC run matched all 676 `MSD1`
  scans, 13,520 spectral points, and all 33,601 `.CH` points. A four-channel
  DAD UV-only acquisition matched 106 `.UV` wavelength traces and four `.CH`
  channels, totalling 1,320,440 points. These are source-level checks;
  ChemStation mzML is not required. See the dated plan note and corpus reports.
- [x] Compare native source data with public reader outputs for each active
  vendor. Use matched mzML where it is a suitable available reference;
  ChemStation's direct `.MS`, `.CH`, and `.UV` source checks are complete and
  do not require mzML. Every active reader family has representative public
  evidence from the available corpus; unrepresented variations are listed
  below.
- [x] Parse SCIEX TOF DDA/SWATH isolation metadata and compare positive DDA,
  negative DDA, and negative SWATH headers against matched mzML through the
  public reader. All available ranges matched; the corpus sweep found no
  asymmetric fixture.
- [x] Derive SCIEX TOF polarity from the native WIFF experiment header and
  verify positive/negative public outputs. The negative public workflow
  returned 9,272 headers, all `-1`, and survived project reopen. First/middle/
  final MS2 profiles matched the unfiltered MSConvert profile's nonzero bins:
  166/119/162 points, exact intensities, maximum m/z delta 0.00003010 Da.
  Positive DDA profile comparisons also pass at first/middle/final scans, with
  zero polarity mismatches across 8,963 matched headers. Reports are recorded
  in the implementation plan and `tmp/reader-parity/sciex/`.
- [x] Audit available SCIEX TOF files for asymmetric isolation offsets. The
  sweep found no matched asymmetric WIFF/mzML example; defer that field-level
  verification and gather the pair plus vendor method/report listed below.
- [x] Compare compact SCIEX MRM sample 31 against its paired mzML through the
  packaged public reader. Corrected the 24-byte sample-block payload offset;
  TIC, BPC, and both SRM arrays now match exactly at all 1,091 points, with a
  maximum RT difference of 0.00000696 seconds. After project reopen, 81 summary
  rows, four headers, and 4,364 points remained queryable. The reference-only
  Agilent pump-pressure channel remains unverified against native WIFF data.
- [x] Verify a two-period SCIEX MRM layout (sample 7) against its matched mzML
  through the packaged public reader. TIC, BPC, ten period-1 SRMs, and four
  period-2 SRMs match all 15,000 points exactly; maximum RT difference is
  0.00001465 seconds. After project reopen, 74 summary rows, 16 headers, and
  15,000 points remained queryable. The reference-only Agilent pump-pressure
  channel remains unavailable from the native WIFF reader.
- [x] Generate unfiltered MSConvert references for one positive and one
  negative Agilent QQQ run. The detailed plan records converter version,
  native and reference paths, trace counts, and the differing native binary
  layouts.
- [x] Implement native Agilent QQQ parsing and compare both polarities through
  the public reader workflow. Positive: 49 SRM arrays, 60 total headers, and
  76,755 points; negative: 26 SRM arrays, 37 headers, and 55,245 points. Every
  SRM point matches its generated mzML reference within recorded tolerances;
  summed header lengths equal persisted point counts. Native BPC and auxiliary
  traces are retained as additional channels.
- [x] Verify representative Bruker TSF/BAF spectrum headers, selected arrays,
  and all UV/analog chromatogram headers and points through public operations.
  BAF point arrays match raw SQLite exactly and sampled spectra match mzML
  within 0.002214 Da. TSF trace arrays also match raw SQLite exactly, while
  selected spectrum m/z differs from mzML by up to 0.03198 Da; that calibration
  difference is recorded and remains an open follow-up in the plan.
- [x] Correct TSF missing precursor metadata and compare the public reader with
  mzML and raw `FrameMsMsInfo`. All 2,955 headers passed; 811 MS1 scans publish
  unavailable precursor fields as null. Of 2,144 MS/MS scans, the 1,483 raw
  SQL-null charges now persist as null, 661 nonzero source charges are
  retained, and every native collision energy matches the raw source. Three
  selected arrays and their point metadata passed; all 530,578 chromatogram
  points matched SQLite, and the public project passed close/reopen. Report:
  `tmp/reader-parity/bruker/853ac97648f14a1fa767d7f3cacfc2b1/comparison-rechecked.json`.
- [x] Trace the TSF m/z difference to its calibration state and conversion
  representation. The paired mzML and fresh MSConvert vendor-centroided output
  are centroided; a fresh unfiltered export is profile and cannot be compared
  point-for-point. Vendor-centroided MSConvert m/z matches the acquisition
  calibration formula within 0.00000022 Da, while the native reader matches the
  later DataAnalysis calibration state within 0.00012 Da. The two calibration
  states explain the ~0.032 Da discrepancy; the debugger run completed but the
  installed binaries have no usable symbols/PDB for source-level inspection.
- [x] Use the latest supported, frame-mapped DataAnalysis calibration from
  `calibration.sqlite` when present; treat `analysis.tsf` calibration as the
  acquisition-time calibration and fallback when no mapped DataAnalysis
  coefficients are available. The user confirmed this policy on 2026-11-27.
  The reader already follows it for this run: state 1 maps ModelType 1
  coefficients to all 2,953 frames. The existing MSConvert mzML is an
  acquisition-calibrated comparison; a post-DataAnalysis vendor export would
  provide an additional independent reference if available.
- [x] Audit UV/DAD intensity units and detector values against available
  native channel records and record the missing independent vendor export.
  MSConvert mzML references omit UV and analog traces. The
  public packaged IMS export now matches all 15 raw `.cd/.cg` channels and all
  324,060 points (maximum time delta 0.00006055 s, maximum intensity delta
  0.00000379). `DAD1B` and `DAD1C` are labeled 254/280 nm mAU; the other DAD,
  pump, autosampler, and column channels match their source descriptor units.
  No standalone vendor-application export was found, so the independent vendor
  label/unit cross-check is data-gated and listed below.
- [x] Verify Thermo scan identity and profile/centroid selection through the
  packaged public reader. RAW/profile/centroid each returned 7,028 scans;
  scan metadata passed, all profile arrays were longer than centroid arrays,
  and the first RAW/centroid arrays matched exactly. After project reopen, the
  summary (3 rows), all 21,084 headers, and all 10,430 selected points remained
  queryable. The detailed dated result records source-dependent summary fields.
- [x] Confirm fixes through public operations and a saved/reopened project for
  the representative workflows in the available corpus. Remaining untested
  formats and acquisition variations are listed below.
  Both QQQ polarities, Thermo, SCIEX MRM, and the Bruker TSF fallback have
  persisted-output checks.

## Phase 3 — Format and variation coverage

- [x] Cover SCIEX TOF DDA in positive and negative mode and SWATH/DIA in both
  polarities against matched mzML references. The positive `220104_1_23` pair
  matched all 29,700 converted MS2 headers to the public WIFF reader; three
  trailing raw scans are absent from mzML. All 12 windows match within
  0.00003 Da, with zero RT/target delta. The workbook's 11 positive ranges
  merge two windows from this 2022 run and are not used as its expected method.
- [x] Cover single-period compact SCIEX MRM sample 31 and the two-period,
  14-transition sample 7 against matched mzML references; additional MRM
  payload variations remain pending.
- [x] Cover additional SCIEX SWATH/DIA method-layout variants. A matched
  positive SWATH pair now complements the negative pair; the archive method
  sweep found 12-window SWATH streams and no asymmetric offsets. The workbook's
  positive 11-range schedule merges two windows in the checked 2022 run, so
  it remains a schedule reference rather than that run's method oracle.
- [x] Compare Agilent IMS `mix1.d` public profile arrays with native
  `MSScan.bin`/`MSProfile.bin` records and per-frame `MSMassCal.bin` calibration
  at first, middle, and final scans. All 496,128 points matched exactly; both
  observed profile format IDs were covered.
- [x] Compare Agilent IMS `calibrant.d` public profile arrays at first, middle,
  and final scans with direct raw-source decoding; all 539,424 points match.
  Crosswalk all 37,599 paired mzML headers and compare all 15 chromatograms
  with native `.cd/.cg` records; chromatogram times are seconds. The mzML arrays
  are a different representation and remain unsuitable for pointwise native-
  profile verification.
- [x] Complete first/middle/final profile-array comparisons for the remaining
  QTOF wastewater runs: negative r002/r003 and positive r002. All nine scans
  match unfiltered MSConvert nonzero bins exactly; maximum calibrated m/z delta
  is 0.00006103 Da. Results and artifacts are recorded in the 2026-11-30 plan
  and corpus follow-up.
- [x] Verify the standalone MassHunter QTOF calibration set: ten levels from
  0.5 through 5, `Blank`, and `BVCZ Kal 24-3 0.5`. All 7,093 public headers
  align with paired centroid mzML; 36 first/middle/final centroid arrays pass
  with exact intensities and float32-aware m/z comparison. All 228 native
  chromatogram traces (819,070 points total) pass source comparison and
  project-reopen checks. Details and per-file artifacts are recorded in the
  2026-11-30 calibration follow-up.
- [x] Cover Agilent QQQ, QTOF, IMS, and ChemStation variations present in the
  available corpus. QTOF profile
  axis calibration matches unfiltered MSConvert profile exports for the 020,
  021, and 022 concentration series at first, middle, and final scans; the
  paired full mzMLs are centroided and used for header alignment only. Added
  the BVCZ Intra-Day 1 QTOF case: public centroid arrays at indices 0/338/676
  match paired centroid mzML, and all 18 chromatograms/101,059 points match raw
  channels and scan-summary TIC/BPC. Its source timestamp with `+01:00` is
  preserved exactly; the paired mzML drops that offset. Wastewater profile
  checks now cover all six runs at first/middle/final scans; nonzero bins match
  unfiltered MSConvert arrays with exact intensities and maximum m/z delta
  0.00006103 Da. Their 16 chromatograms per run match raw sources exactly,
  and all six `+02:00` timestamps survive project reopen. The runs have
  distinct `MSMassCal.bin` payloads. The CE parser now
  reads the fixed 10/35 eV list from `AcqMethod.xml`, filters periodic-actual
  candidates to those settings, and infers a missing scan value only when all
  directly observed energies validate the configured cycle. Public CE values
  match paired mzML on all 27,329 MS/MS headers across the six negative and
  positive wastewater runs; no 15/20/25/30 eV artifacts remain. Independent
  first/middle/final profile comparisons now cover all six wastewater runs.
  The standalone 0.5–5 calibration series, blank, and named BVCZ calibration
  acquisition now pass paired-centroid mzML header/array checks and native
  chromatogram source comparisons. Independent channel-label/unit confirmation
  and broader instrument/acquisition variations are data-gated and listed
  below.
  The IMS `mix1.d` and `calibrant.d` workflows cover sampled native profile
  arrays, with direct raw-source parity and a full calibrant mzML header
  crosswalk. The `mix1.d` acquisition timestamp with `+02:00` now passes an
  exact public-summary assertion after reopen. Broader acquisitions and an
  independent MassHunter channel-label/unit check are data-gated and listed
  below. The paired profile mzML exports remain header/
  crosswalk references; their processing provenance is unresolved and their
  arrays differ from the native profile representation.
  ChemStation now passes direct-source checks for dual-stream and single-stream
  2DLC cases plus two UV-only layouts (two `.CH` channels and a `.UV` spectrum
  with four `.CH` channels); additional versions/layouts are data-gated and
  listed below.
- [x] Verify the second Bruker BAF centroid run through the public reader;
  4,172 spectra and all 11 chromatogram traces passed against the matched mzML
  and raw SQLite data. The detailed plan records exact comparisons.
- [x] Verify both available Bruker BAF profile mzML references with bounded
  streaming decode. All 4,194 and 4,172 headers aligned with their raw runs;
  all 11 chromatograms per run matched SQLite exactly. Profile arrays have
  513,281 points per selected scan and are explicitly not compared pointwise
  with the native centroid arrays.
- [x] Verify an additional Bruker TSF run (`ACC1_27170_1_blank`, 3,051 scans)
  against its matched mzML and a fresh MSConvert vendor-centroided export. All
  17 trace headers and 1,124,503 trace points matched raw SQLite; the remaining
  ~0.01075 Da offset is consistent with the mapped DataAnalysis calibration
  being newer than the acquisition-calibrated mzML reference.
- [x] Verify the TSF acquisition-calibration fallback with a run lacking
  `calibration.sqlite`. All 2,955 headers and 11 chromatogram channels passed;
  sampled spectra matched mzML within 0.000122 Da with identical intensities.
  After closing and reopening the public project, 1 summary row, 2,955 spectrum
  headers, 4,737 selected spectrum points, 11 chromatogram headers, and all
  530,578 chromatogram points remained queryable and matched their saved header
  counts. The verifier records this evidence in `public-reader.json`.
- [x] Extend public Bruker TSF verification to all 31 OLED Routine acquisitions
  with their same-basename mzMLs. All 31 passed summary/header checks,
  first/middle/final selected spectra, all chromatogram headers and 36,617,502
  points against `chromatography-data.sqlite`, and project close/reopen. Across
  115,828 scans, chromatogram identity/values/times match exactly. All three
  runs without `calibration.sqlite` match acquisition-calibrated mzML within
  0.000122 Da; 26 of the 28 mapped DataAnalysis-calibration runs have selected
  m/z warnings against their acquisition-time mzML (maximum 0.041353 Da),
  while selected intensities are exact. This calibration-reference difference
  needs an independent vendor export before absolute m/z is validated. Per-run
  evidence is tabulated in the plan and corpus manifest.
- [x] Record the missing Bruker vendor evidence requirements: numeric
  time/intensity tables for UV, DAD, and analog channels with labels/units,
  plus a same-run DataAnalysis-calibrated spectrum export or reference masses
  to validate the mapped `calibration.sqlite` state. Requirements are listed
  below and in the plan's data-gathering section.
- [x] Cover Thermo profile and centroid representations across all 15 matched
  RAW/profile/centroid triplets (12 `thermo/others` acquisitions and three
  `210705_mix1` concentration runs). All 124,508 scans (99,899 MS2) align;
  every profile array is longer than its centroid counterpart. First RAW and
  centroid arrays match exactly; all first profile arrays match declared
  lengths. TIC/BPC headers match across representations, and all 249,016
  native trace points plus 124,508 points in each mzML TIC set match their
  scan headers (maximum time delta 0.0000005 s, intensity delta 0.000000501).
  Each run's full summary/header/selected-array/chromatogram results survived
  public project reopen. The mzML pairs omit BPC traces. Remaining data need:
  MSConvert options and an independent vendor scan report for source-dependent
  m/z bounds, base peak, and precursor-intensity fields; see the plan's
  data-gathering list.
- [x] Cover the available Shimadzu LCD/TXT pair and matched mzML, plus the
  available mzXML/mzML pairs. All 45,862 public TXT points match their source
  after source multipliers and minute-to-second conversion. The full LCD check
  compares all 10,458 core spectrum headers and 20,916 spectrum points against
  `karl.mzML`; every selected m/z/intensity pair is exact after sorting by m/z.
  All three matched managed mzXML centroid files, six external centroid/profile
  files, both large Tisler files, and the synthetic nested fixture are covered
  by the completed items below. Reports and limitations are recorded in the
  plan.

- [x] Compare and document source-dependent Shimadzu LCD/TXT header and trace
  differences. Resolve source interpretation when the requested method
  settings and independent numeric export are supplied.
  The paired LCD/mzML comparison finds 1,763 mzML zero base-peak m/z values,
  two TIC values differing by 4 counts, 590 precursor values differing by
  0.02 Da, unavailable LCD isolation targets, and fixed method CE 30 versus
  varying mzML CE. All 60 shared LCD/TXT TIC/MRM traces differ while all 10
  status traces match. Gather the acquisition method/export settings and a
  vendor numeric trace/header export before changing those values.

- [x] Audit available Shimadzu `.asc` files. They are Raman spectra, not
  chromatography exports; defer chromatographic ASC verification until a real
  trace with known time units and numeric points is supplied.

  The independent mzML matches all 20 LCD BPC traces and 19/20 TIC traces. TXT
  time precision accounts for up to 0.03003 s LCD/TXT delta. See the dated plan
  evidence and `tmp/reader-parity/shimadzu/karl-lcd-txt-comparison.json`.
- [x] Verify all three matched mzXML centroid runs through the packaged public
  reader. Runs with 1,886, 1,880, and 1,892 spectra passed all summary and
  header checks, first/middle/last selected arrays, zero-chromatogram checks,
  and project reopen. Paired mzML references match the sampled m/z/intensity
  arrays exactly; maximum RT difference is 0.005 seconds. Reports are recorded
  in the dated plan evidence.
- [x] Verify all six external `ms_basic_mzxml` files through the packaged
  reader. The three centroid runs (6,716–6,783 spectra) and three 2.11–2.16 GB
  profile runs passed full summaries/headers, first/middle/last selected
  arrays, zero-chromatogram checks, and project reopen. All three centroid
  pairs have exact sampled mzXML/mzML arrays and at most 0.005 s RT difference.
  The reports classify mzXML `high_mz` omissions and mzML-derived chromatograms
  as source gaps/scope differences.
- [x] Verify both 31,691-scan Tisler mzXML files and their matched mzML files.
  All public summaries/headers and project reopen checks passed. Selected
  profile arrays matched exactly: 18,586 points for Blank3 and 21,794 for QC3.
  Cross-format comparisons report the mzML-only missing precursor intensities
  and two derived chromatograms separately. Both files are flat and contain no
  mzXML chromatogram elements.
- [x] Exercise nested mzXML traversal with a synthetic three-scan fixture.
  Nested MS2 metadata, preorder indexing, selected arrays, empty chromatogram
  output, and project reopen all passed. No real nested mzXML file was found in
  the available corpus.
- [x] Verify every public `karl.txt` chromatogram point against source values.
  All 45,862 points pass with zero time or intensity delta, including LC status
  multiplier handling; the packaged project reopen also passed.
- [x] Record a tested pair or a specific unavailable-data/field reason for
  every variation in the inspected corpus.
- [x] Resolve investigated differences or document their cause, evidence, and
  next data requirement in the representative corpus.

## Phase 4 — Operations, workflows, and release package

- [x] Guard public extraction against misaligned header columns, changed
  selected-index order, mismatched array counts, and incorrect point lengths.
  Unknown lazy header counts are stored as null and checked against decoded
  arrays. The chromatogram loader also treats an empty filtered selection as
  empty. `streamfind_mass_spec_plugin` rebuilt and passed SDK plugin
  validation. Positive/negative QQQ public workflows now pass with paired-array
  and mzML point comparisons; reordered-selection checks for other readers
  remain pending.
- [x] Add and run focused native reader contract tests for the parsing changes
  in scope. The mzML precursor-link contract and SCIEX TOF polarity contract
  both pass. A comprehensive malformed/truncated-input contract across every
  vendor parser remains an engineering follow-up and does not depend on vendor
  data.
- [x] Complete development parity checks for the currently available corpus
  and record reports. SCIEX MRM samples 31 and 7 and the representative public
  reader workflows for every active format are documented; new acquisition
  variants remain data-gated.
- [x] Verify raw header and point artifacts, row alignment, and project reopen
  behavior for all representative workflows in the inspected corpus. QQQ
  summary, spectrum, chromatogram headers, point counts, transition arrays,
  polarity, and project reopen are verified; Thermo, SCIEX MRM, Bruker,
  ChemStation, IMS, Shimadzu, and mzXML reports record their corresponding
  checks and any scope limits.
- [x] Validate representative reader outputs through packaged MCP workflows
  in this worktree. The Thermo triplet and SCIEX MRM samples 31 and 7 passed
  against the isolated package service on port 8791; the corrected-schema
  mzML centroid/profile/MRM cases and Bruker TSF regression also passed there.
  Shimadzu `karl.txt` and `karl.lcd` now pass on the packaged reader as well;
  TXT retains chromatogram type and MIC classification after reopen. The
  rebuilt package passed the mzML tandem-reference check after extracting the
  resolver helper. Positive and negative Agilent QQQ workflows also passed:
  summary identity persisted after reopen, all 49 and 26 MRM arrays matched
  paired mzML, and the service was stopped with port 8791
  released. ChemStation MS+UV and UV-only workflows also passed after reopen;
  the latter published zero spectra and 108 chromatogram headers with matching
  point counts and the exact `RUN.LOG` timestamp. SCIEX sample 31 also passed
  after checking summary identity on all 81 analysis rows before and after
  reopen. Agilent IMS `mix1.d` also passed after reopen with 760,028 spectra,
  sampled MS1/MS2 headers at three RT/mobility positions, one 165,376-point
  spectrum, 15 chromatogram headers, and 324,060 chromatogram points. Other
  reader variations remain pending.
- [x] Record build, test, package, and known limitation evidence in the implementation plan.
  The Thermo and SCIEX MRM packages were built with `sfdev package`; all 53
  CTest tests passed on each build. The SCIEX compact MRM payload-offset fix
  passed all 53 CTest checks and both matched public-reader checks; dated plan
  entries record reports and remaining source-dependent fields. The updated
  precursor-scan package passed all 54 CTest checks and mass-spec SDK
  validation; this package also passed all 54 CTest checks and the packaged
  Shimadzu LCD/TXT workflows. The latest mzXML package passed all 54 CTest
  checks and mass-spec SDK validation, then passed packaged checks for all
  external centroid/profile runs, both 31,691-scan Tisler files, and the nested
  fixture. The Agilent QQQ summary change package passed all 54 CTest checks;
  both polarity workflows passed with paired mzML trace comparisons. The later
  empty-output and ChemStation timestamp changes passed all 13 focused mass-
  spec CTest checks, and the final `sfdev package` run passed all 54 CTest
  checks. Packaged UV-only and MS+UV ChemStation checks passed, including the
  exact timestamp assertion. Both QQQ checks passed, and SCIEX sample 31 passed
  the strengthened multi-analysis summary identity and MRM parity check. The
  latest IMS calibration/polarity package passed all 54 CTest checks and
  mass-spec SDK validation; its packaged public workflow passed on port 8791,
  and the service was stopped with the port released. The QTOF profile-axis
  package also passed all 54 CTest checks and mass-spec SDK validation; public
  first/middle/final profile comparisons passed and port 8791 was released.
  The latest MassHunter package checks also preserved the positive QQQ, BVCZ
  QTOF, and IMS `mix1.d` raw timestamps exactly after project reopen. BVCZ's
  selected centroid spectra matched paired mzML, and its 18 chromatograms
  matched raw files. All six QTOF wastewater runs passed their packaged
  summary/header workflows; first/middle/final profile-array comparisons now
  pass for all six, and all 16 chromatograms per run match raw sources. The
  corrected reader package passed all 54 CTest checks; positive r001/r003
  passed post-fix workflows and profile comparisons. Port 8791 was released.
  Remaining format evidence is recorded in the dated plan entry. The latest
  package rebuild after unknown-polarity null mapping passed all 55 CTest
  checks and mass-spec SDK validation. A packaged Tisler QC3 mzXML workflow
  passed after project reopen with 31,691 headers; 27,601 unknown polarities
  persisted as NULL and 4,090 positive values remained +1. The parity
  comparator now treats reference zero and public NULL as the same unknown
  polarity; report: `tmp/reader-parity/mzxml/eb7477d52806497aba28293581b5f332/comparison.json`.

## Cross-phase reader contract audit

- [x] Check all five public outputs—summary, spectrum headers, spectrum arrays,
  chromatogram headers, and chromatogram arrays—for each representative
  selected analysis available in the corpus. Unsupported or unverified
  variations are recorded in the requirements below.
- [x] Check array/header counts, selected-index alignment, and seconds-based
  time on the exercised readers; residual unverified variations are listed.
- [x] Audit missing-value semantics. Non-finite reals, missing precursor scan,
  charge, analysis number, and now unknown polarity have explicit null
  mappings. Remaining source-specific integer defaults are documented as
  limitations instead of being treated as verified missing values.
- [x] Verify the shared public-operation failure boundary with a synthetic
  truncated mzXML input. The packaged workflow failed with a 297-character
  diagnostic, published zero artifacts, and retained zero results after
  project reopen. The 55/55 CTest run also passed the generic artifact
  publication and output-failure contracts.
- [x] Exercise bounded public parse failures across all 10 available reader
  families, then exercise three deeper array/offset cases: mzML declared array
  length versus payload, an out-of-range TSF frame offset, and an out-of-range
  BAF profile offset. All 13 packaged workflows failed at the expected reader
  boundary with diagnostics below 500 characters; project reopen found no
  artifact from the failing operation. The mzML array and TSF raw-spectrum
  cases deliberately let the header operation complete first; its four
  upstream artifacts remain, while the failing point-data operation publishes
  none. Reports are under `tmp/reader-parity/errors/` and the matrix is
  documented in the implementation plan. These are representative regression
  cases, not exhaustive fuzzing of every integer-overflow path.
- [x] Audit native processing level and calibration provenance for the checked
  readers. Where provenance is available it is returned by the read operation;
  it is not persisted in `analyses_table`, as documented in the contract.

## Open data requirements transferred to the follow-up plan

- [ ] SCIEX TOF: a matched `.wiff` plus `.wiff.scan` and mzML pair containing a
  genuinely asymmetric isolation window, with the method or vendor report that
  states its target and lower/upper offsets. The 1,893-file sweep found none.
- [ ] Bruker: numeric vendor-exported UV/DAD/analog channels with units, and a
  DataAnalysis-calibrated spectrum export or calibrant reference masses for
  runs that contain `calibration.sqlite`.
- [ ] Agilent MassHunter: a vendor-application channel export for a matched
  `.d` run, with channel labels, wavelengths, time units, physical units, and
  numeric values for DAD and auxiliary traces.
- [ ] Shimadzu: an actual chromatographic `.asc` sample with a known time unit;
  a vendor trace export or supported mzML for `adc.lcd` (MSConvert 3.0.22340
  returns `E_UNSUPPORTEDFILE`); and matching method/export details for the
  differing `karl.lcd`/`karl.txt` TIC/MRM traces.
- [ ] Thermo: the exact MSConvert command/options for one matched RAW/profile/
  centroid triplet, plus a Thermo scan report or exported scan table that
  confirms source-dependent low/high m/z, base-peak m/z, and precursor
  intensity. Select at least one MS1 and one MS2 scan from an existing triplet.
- [ ] Agilent MassHunter QQQ: a matched method/report export describing source
  transition/isolation metadata and any representation variants expected to be
  supported; current positive/negative traces are verified but isolation,
  mode, charge, and parent-scan availability remain source-dependent.
- [ ] Agilent MassHunter IMS: the MSConvert command/options and processing
  provenance for a paired profile mzML whose arrays are shorter than native
  `MSProfile.bin`, or a vendor-exported profile spectrum from the same
  acquisition. Include one source scan ID and array-role/representation details.
- [ ] Additional acquisition coverage: one representative new raw acquisition
  and its method/settings for each MassHunter QQQ/QTOF/IMS or ChemStation
  generation/layout that must be supported beyond the files already listed in
  `reader_parity_corpus.txt`.
- [ ] mzXML: a real nested-scan file only if nested scans must be verified
  against vendor-generated data; current nested behavior has a synthetic
  three-scan fixture and the available corpus contains no nested file.

The required vendor exports should be numeric and from the same acquisition as
the raw directory/file. Include units, method/software version, conversion
command and filters, and a scan/channel identifier that maps every exported row
back to its source. Preserve the raw directory and required sidecars unchanged.
