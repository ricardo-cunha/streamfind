# Reader parity implementation progress

Use this checklist alongside the detailed [implementation plan](reader_metadata_parity_and_mzml_verification_plan.md) and [corpus inventory](reader_parity_corpus.txt). Mark a task complete when its evidence or deliverable is recorded in the plan.

## Phase 1 — Contract inventory and mzML reference

- [ ] Inventory all summary, analysis, spectrum header/array, and chromatogram header/array fields.
- [ ] Record units, missing-value rules, row alignment, availability, and representation for each reader.
- [ ] Implement an independent mzML decoder for spectra and chromatograms.
- [ ] Compare the decoder with StreamFind mzML output on representative open-format files.
- [ ] Record deterministic analysis selection and multi-analysis coverage.

## Phase 2 — First vendor comparisons and fixes

- [ ] Compare one matched source/mzML pair for each active vendor reader.
- [ ] Fix SCIEX TOF isolation metadata and verify asymmetric windows.
- [ ] Compare Agilent triple-quad positive and negative MRM acquisitions. Generate initial mzML references with MSConvert.
- [ ] Verify Bruker spectra and UV/analog chromatogram headers and arrays.
- [ ] Verify Thermo scan identity and profile/centroid selection.
- [ ] Confirm fixes through public operations and a saved/reopened project.

## Phase 3 — Format and variation coverage

- [ ] Cover SCIEX DDA and MRM, plus SWATH/DIA when a source pair is identified.
- [ ] Cover Agilent QQQ, QTOF, IMS, and ChemStation variations.
- [ ] Cover Bruker TSF/BAF and available trace channels.
- [ ] Cover Thermo profile and centroid representations.
- [ ] Cover Shimadzu LCD/TXT, mzML/mzXML, and chromatographic ASC inputs.
- [ ] Record a tested pair or a specific unavailable-data/field reason for every variation.
- [ ] Resolve or document all differences in the representative corpus.

## Phase 4 — Operations, workflows, and release package

- [ ] Complete focused native reader contract tests.
- [ ] Complete development parity checks and record reports.
- [ ] Verify raw header and point artifacts, row alignment, and project reopen behavior.
- [ ] Validate through a packaged MCP workflow in this worktree.
- [ ] Record build, test, package, and known limitation evidence in the implementation plan.

## Cross-phase reader contract

- [ ] All five public outputs are checked for each selected analysis: summary, spectrum headers, spectrum arrays, chromatogram headers, and chromatogram arrays.
- [ ] Array counts and lengths match headers, selected indices remain aligned, and times use seconds.
- [ ] Missing values retain explicit availability semantics instead of ambiguous zero placeholders.
- [ ] Malformed or unsupported data produces a bounded error without partial artifact publication.
- [ ] Native processing level and calibration provenance are preserved and reported.
