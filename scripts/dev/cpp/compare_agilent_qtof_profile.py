#!/usr/bin/env python3
"""Compare a public Agilent QTOF profile with an unfiltered MSConvert scan."""

from __future__ import annotations

import argparse
import json
import math
import sys
from pathlib import Path
from typing import Any


MZ_TOLERANCE_DA = 1e-4
TIME_TOLERANCE_SECONDS = 1e-3


def finite(value: Any) -> float | None:
    try:
        result = float(value)
    except (TypeError, ValueError):
        return None
    return result if math.isfinite(result) else None


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("reference", type=Path, help="one-scan unfiltered profile mzML decoder JSON")
    parser.add_argument("public", type=Path, help="public Agilent reader export JSON")
    parser.add_argument("--output", type=Path, required=True, help="write comparison report JSON")
    parser.add_argument("--public-index", type=int, default=0, help="selected spectrum index in the public export")
    args = parser.parse_args()

    try:
        reference = json.loads(args.reference.read_text(encoding="utf-8"))
        public = json.loads(args.public.read_text(encoding="utf-8-sig"))
        issues: list[str] = []
        reference_spectra = reference.get("spectra", [])
        if len(reference_spectra) != 1:
            raise ValueError(f"expected one reference spectrum, found {len(reference_spectra)}")
        reference_spectrum = reference_spectra[0]
        public_headers = {int(row["index"]): row for row in public.get("spectra_headers", [])}
        public_header = public_headers.get(args.public_index)
        public_points = public.get("spectra_points", {}).get(str(args.public_index))
        if public_header is None or not isinstance(public_points, list):
            raise ValueError(f"public export must include spectrum header and points for index {args.public_index}")

        if int(public_header.get("scan", -1)) != int(reference_spectrum.get("scan", -2)):
            issues.append("scan number differs")
        if int(public_header.get("level", -1)) != int(reference_spectrum.get("level", -2)):
            issues.append("MS level differs")
        if int(public_header.get("polarity", 0)) != int(reference_spectrum.get("polarity", 0)):
            issues.append("polarity differs")
        if int(public_header.get("mode", -1)) != 0 or reference_spectrum.get("representation") != "profile":
            issues.append("the compared spectra are not both profile representation")

        public_rt = finite(public_header.get("rt"))
        reference_rt = finite(reference_spectrum.get("rt_seconds"))
        rt_delta = None if public_rt is None or reference_rt is None else abs(public_rt - reference_rt)
        if rt_delta is None or rt_delta > TIME_TOLERANCE_SECONDS:
            issues.append("retention time differs")

        expected_arrays = {str(array.get("role")): array.get("values", []) for array in reference_spectrum.get("arrays", [])}
        expected_mz = expected_arrays.get("m/z", [])
        expected_intensity = expected_arrays.get("intensity", [])
        public_intensities = [finite(row.get("intensity")) for row in public_points]
        reference_intensities = [finite(value) for value in expected_intensity]
        reference_nonzero = [(finite(mz), finite(intensity)) for mz, intensity in zip(expected_mz, expected_intensity) if finite(intensity) not in (None, 0.0)]
        public_nonzero = [(finite(row.get("mz")), finite(row.get("intensity"))) for row in public_points if finite(row.get("intensity")) not in (None, 0.0)]
        if len(expected_mz) != len(expected_intensity):
            issues.append("reference m/z and intensity arrays have different lengths")
        if any(value is None for value in public_intensities + reference_intensities):
            issues.append("non-finite profile intensities were found")
        if len(public_points) != int(public_header.get("array_length", -1)):
            issues.append("public point count differs from its spectrum header")
        if len(public_nonzero) != len(reference_nonzero):
            issues.append("nonzero profile-bin counts differ")

        maximum_mz_delta = 0.0
        intensity_mismatches = 0
        first_mz_mismatch: int | None = None
        first_intensity_mismatch: int | None = None
        for index, (actual, expected) in enumerate(zip(public_nonzero, reference_nonzero)):
            actual_mz, actual_intensity = actual
            expected_mz_value, expected_intensity_value = expected
            if None in (actual_mz, actual_intensity, expected_mz_value, expected_intensity_value):
                issues.append("non-finite profile values were found")
                break
            mz_delta = abs(actual_mz - expected_mz_value)
            maximum_mz_delta = max(maximum_mz_delta, mz_delta)
            if mz_delta > MZ_TOLERANCE_DA and first_mz_mismatch is None:
                first_mz_mismatch = index
            if actual_intensity != expected_intensity_value:
                intensity_mismatches += 1
                if first_intensity_mismatch is None:
                    first_intensity_mismatch = index

        if first_mz_mismatch is not None:
            issues.append(f"calibrated m/z differs at nonzero-bin ordinal {first_mz_mismatch}")
        if intensity_mismatches:
            issues.append(f"profile intensity differs at {intensity_mismatches} nonzero bins")

        public_array_sum = sum(value for value in public_intensities if value is not None)
        reference_array_sum = sum(value for value in reference_intensities if value is not None)
        public_array_max = max(public_intensities, default=None)
        reference_array_max = max(reference_intensities, default=None)
        public_tic = finite(public_header.get("tic"))
        public_base_peak_intensity = finite(public_header.get("bpint"))
        public_tic_array_delta = None if public_tic is None else abs(public_tic - public_array_sum)
        public_base_peak_array_delta = None if public_base_peak_intensity is None or public_array_max is None else abs(public_base_peak_intensity - public_array_max)
        if public_tic_array_delta is None or public_tic_array_delta > 1e-3:
            issues.append("raw scan TIC differs from the public profile intensity sum")
        if public_base_peak_array_delta is None or public_base_peak_array_delta > 1e-3:
            issues.append("raw scan base-peak intensity differs from the public profile maximum")

        public_base_peak_mz = finite(public_header.get("bpmz"))
        reference_base_peak_mz = finite(reference_spectrum.get("base_peak_mz"))
        base_peak_mz_delta = None if public_base_peak_mz is None or reference_base_peak_mz is None else abs(public_base_peak_mz - reference_base_peak_mz)
        if base_peak_mz_delta is None or base_peak_mz_delta > MZ_TOLERANCE_DA:
            issues.append("base-peak m/z differs")

        reference_tic = finite(reference_spectrum.get("tic"))
        reference_base_peak_intensity = finite(reference_spectrum.get("base_peak_intensity"))
        reference_metadata_observations = {
            "reference_tic_delta_from_public_raw_header": None if reference_tic is None or public_tic is None else reference_tic - public_tic,
            "reference_tic_delta_from_reference_array_sum": None if reference_tic is None else reference_tic - reference_array_sum,
            "reference_base_peak_intensity_delta_from_public_raw_header": None if reference_base_peak_intensity is None or public_base_peak_intensity is None else reference_base_peak_intensity - public_base_peak_intensity,
            "reference_base_peak_intensity_delta_from_reference_array_max": None if reference_base_peak_intensity is None or reference_array_max is None else reference_base_peak_intensity - reference_array_max,
        }

        report = {
            "reference_path": str(args.reference.resolve()),
            "public_path": str(args.public.resolve()),
            "public_index": args.public_index,
            "scan": int(public_header.get("scan", -1)),
            "representation": "profile",
            "public_points": len(public_points),
            "reference_points": len(expected_mz),
            "public_nonzero_points": len(public_nonzero),
            "reference_nonzero_points": len(reference_nonzero),
            "retention_time_delta_seconds": rt_delta,
            "public_base_peak_mz_delta_da": base_peak_mz_delta,
            "public_profile_array_sum": public_array_sum,
            "reference_profile_array_sum": reference_array_sum,
            "public_profile_array_max_intensity": public_array_max,
            "reference_profile_array_max_intensity": reference_array_max,
            "public_header_vs_profile_array": {
                "tic_absolute_delta": public_tic_array_delta,
                "base_peak_intensity_absolute_delta": public_base_peak_array_delta,
            },
            "reference_metadata_observations": reference_metadata_observations,
            "maximum_nonzero_mz_delta_da": maximum_mz_delta,
            "mz_tolerance_da": MZ_TOLERANCE_DA,
            "nonzero_intensity_mismatches": intensity_mismatches,
            "first_mz_mismatch_ordinal": first_mz_mismatch,
            "first_intensity_mismatch_ordinal": first_intensity_mismatch,
            "issues": issues,
            "passed": not issues,
        }
        args.output.parent.mkdir(parents=True, exist_ok=True)
        args.output.write_text(json.dumps(report, indent=2, allow_nan=False) + "\n", encoding="utf-8")
        print(json.dumps(report, indent=2))
        return 0 if report["passed"] else 1
    except (OSError, ValueError, KeyError, json.JSONDecodeError) as exc:
        print(f"compare_agilent_qtof_profile: {exc}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    raise SystemExit(main())
