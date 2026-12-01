#!/usr/bin/env python3
"""Compare Agilent MassHunter and paired mzML headers, respecting representation."""

from __future__ import annotations

import argparse
import json
import math
import struct
import sys
from pathlib import Path
from typing import Any


RT_TOLERANCE_SECONDS = 1e-3
MZ_TOLERANCE_DA = 2e-4
INTENSITY_ABSOLUTE_TOLERANCE = 1e-5
INTENSITY_RELATIVE_TOLERANCE = 1e-6


def number(value: Any) -> float | None:
    if value is None:
        return None
    try:
        result = float(value)
    except (TypeError, ValueError):
        return None
    return result if math.isfinite(result) else None


def float32(value: float) -> float | None:
    try:
        return struct.unpack("<f", struct.pack("<f", value))[0]
    except (OverflowError, struct.error):
        return None


def arrays_by_role(spectrum: dict[str, Any]) -> dict[str, list[Any]]:
    return {str(array.get("role")): array.get("values", []) for array in spectrum.get("arrays", [])}


def compare_arrays(actual: list[Any], expected: list[Any], *, mz: bool) -> dict[str, Any]:
    if len(actual) != len(expected):
        return {
            "matches": False,
            "actual_points": len(actual),
            "expected_points": len(expected),
            "maximum_absolute_delta": None,
            "first_mismatch_index": None,
        }
    maximum_delta = 0.0
    maximum_reference_rounding = 0.0
    first_mismatch: int | None = None
    for index, (left, right) in enumerate(zip(actual, expected)):
        a, b = number(left), number(right)
        reference_rounding = 0.0
        if mz and b is not None:
            # The public Agilent reader publishes m/z values as IEEE-754 float32.
            # Include the reference value's actual float32 rounding error in
            # the comparison tolerance while retaining the full-precision
            # delta for reporting.
            rounded_reference = float32(b)
            if rounded_reference is not None:
                reference_rounding = abs(rounded_reference - b)
                maximum_reference_rounding = max(maximum_reference_rounding, reference_rounding)
        delta = None if a is None or b is None else abs(a - b)
        if delta is None:
            if first_mismatch is None:
                first_mismatch = index
            continue
        maximum_delta = max(maximum_delta, delta)
        if mz:
            tolerance = MZ_TOLERANCE_DA + reference_rounding
        else:
            tolerance = INTENSITY_ABSOLUTE_TOLERANCE + abs(b) * INTENSITY_RELATIVE_TOLERANCE
        if delta > tolerance and first_mismatch is None:
            first_mismatch = index
    return {
        "matches": first_mismatch is None,
        "actual_points": len(actual),
        "expected_points": len(expected),
        "maximum_absolute_delta": maximum_delta,
        "maximum_reference_float32_rounding": maximum_reference_rounding if mz else None,
        "first_mismatch_index": first_mismatch,
    }


def compare_headers(public: dict[str, Any], reference: dict[str, Any], *, same_representation: bool) -> dict[str, Any]:
    issues: list[str] = []
    processing_differences: list[str] = []
    checks: dict[str, Any] = {}
    if public.get("scan") != reference.get("scan"):
        issues.append(f"scan number differs: public={public.get('scan')!r}, reference={reference.get('scan')!r}")
    for field in ("level", "polarity"):
        left, right = number(public.get(field)), number(reference.get(field))
        if left is None or right is None or left != right:
            issues.append(f"{field} differs: public={public.get(field)!r}, reference={reference.get(field)!r}")
    left_length, right_length = number(public.get("array_length")), number(reference.get("array_length"))
    if left_length is None or right_length is None or left_length != right_length:
        message = f"array_length differs: public={public.get('array_length')!r}, reference={reference.get('array_length')!r}"
        (issues if same_representation else processing_differences).append(message)
    expected_mode = {"profile": 0, "centroid": 1}.get(reference.get("representation"))
    public_mode = number(public.get("mode"))
    if expected_mode is not None and public_mode != expected_mode:
        message = f"mode differs: public={public.get('mode')!r}, reference={reference.get('representation')!r}"
        (issues if same_representation else processing_differences).append(message)
    public_rt, reference_rt = number(public.get("rt")), number(reference.get("rt_seconds"))
    rt_delta = None if public_rt is None or reference_rt is None else abs(public_rt - reference_rt)
    if rt_delta is None or rt_delta > RT_TOLERANCE_SECONDS:
        issues.append(f"retention time differs: delta={rt_delta!r} s")
    checks["retention_time_delta_seconds"] = rt_delta

    optional_fields = (
        ("tic", "tic", 1e-3),
        ("precursor_mz", "selected_precursor_mz", MZ_TOLERANCE_DA),
        ("activation_ce", "collision_energy", 1e-3),
    )
    optional_deltas: dict[str, float | None] = {}
    for public_field, reference_field, tolerance in optional_fields:
        left, right = number(public.get(public_field)), number(reference.get(reference_field))
        missing_zero_sentinel = public_field in ("precursor_mz", "activation_ce") and (
            (left is None and right == 0.0) or (left == 0.0 and right is None)
        )
        if (left is None and right is None) or missing_zero_sentinel:
            optional_deltas[public_field] = None
            continue
        delta = None if left is None or right is None else abs(left - right)
        optional_deltas[public_field] = delta
        if public_field == "tic" and right is not None:
            tolerance = max(tolerance, abs(right) * 1e-5)
        if delta is None or delta > tolerance:
            message = f"{public_field} differs: public={public.get(public_field)!r}, reference={reference.get(reference_field)!r}"
            (issues if same_representation else processing_differences).append(message)
    checks["optional_metadata_absolute_deltas"] = optional_deltas
    checks["issues"] = issues
    checks["processing_representation_differences"] = processing_differences
    return checks


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("reference", type=Path, help="JSON from reader_mzml_reference.py")
    parser.add_argument("public", type=Path, help="selected public spectrum export from test-vendor-readers.ps1")
    parser.add_argument("--output", type=Path, required=True, help="write comparison JSON report")
    args = parser.parse_args()

    try:
        reference = json.loads(args.reference.read_text(encoding="utf-8"))
        public = json.loads(args.public.read_text(encoding="utf-8-sig"))
        reference_summary = reference.get("summary", {})
        public_summary_rows = public.get("summary", [])
        issues: list[str] = []
        if len(public_summary_rows) != 1:
            issues.append(f"expected one public summary row, got {len(public_summary_rows)}")
            public_summary: dict[str, Any] = {}
        else:
            public_summary = public_summary_rows[0]

        reference_spectra = {int(row["index"]): row for row in reference.get("spectra", [])}
        public_headers = {int(row["index"]): row for row in public.get("spectra_headers", [])}
        public_points = {str(key): value for key, value in public.get("spectra_points", {}).items()}
        expected_count = int(reference_summary.get("number_spectra", len(reference_spectra)))
        public_count = int(public_summary.get("number_spectra", -1))
        public_binary_arrays = number(public_summary.get("number_spectra_binary_arrays"))
        count_checks = {
            "reference_spectra": expected_count,
            "public_summary_spectra": public_count,
            "reference_headers": len(reference_spectra),
            "public_headers": len(public_headers),
            "reference_binary_arrays": int(reference_summary.get("number_spectra_binary_arrays", 2 * expected_count)),
            "public_binary_arrays": None if public_binary_arrays is None else int(public_binary_arrays),
        }
        if public_count != expected_count or len(public_headers) != expected_count:
            issues.append("public spectrum summary/header counts differ from paired mzML")
        if count_checks["public_binary_arrays"] is not None and count_checks["public_binary_arrays"] != count_checks["reference_binary_arrays"]:
            issues.append("public spectrum binary-array count differs from paired mzML")
        reference_indices = set(reference_spectra)
        public_indices = set(public_headers)
        if reference_indices != public_indices:
            issues.append(
                "public spectrum header indices differ from paired mzML: "
                f"public-only={sorted(public_indices-reference_indices)[:8]}, "
                f"reference-only={sorted(reference_indices-public_indices)[:8]}"
            )

        header_results: dict[str, Any] = {}
        representation_results: dict[int, bool] = {}
        header_mismatch_count = 0
        representation_mismatch_count = 0
        maximum_rt_delta = 0.0
        for index in sorted(reference_indices & public_indices):
            reference_mode = {"profile": 0, "centroid": 1}.get(reference_spectra[index].get("representation"))
            public_mode = number(public_headers[index].get("mode"))
            same_representation = reference_mode is not None and public_mode == reference_mode
            representation_results[index] = same_representation
            if not same_representation:
                representation_mismatch_count += 1
            result = compare_headers(public_headers[index], reference_spectra[index], same_representation=same_representation)
            header_results[str(index)] = result
            if result["issues"]:
                header_mismatch_count += 1
            delta = result.get("retention_time_delta_seconds")
            if delta is not None:
                maximum_rt_delta = max(maximum_rt_delta, delta)
        if header_mismatch_count:
            issues.append(f"{header_mismatch_count} of {len(header_results)} spectrum headers differ")

        decoded_indices = reference.get("spectrum_arrays_decoded_indices")
        if decoded_indices is not None and sorted(int(index) for index in public_points) != sorted(int(index) for index in decoded_indices):
            issues.append("public selected spectrum indices differ from decoded reference arrays")
        array_results: dict[str, Any] = {}
        total_selected_points = 0
        for index_text, rows in public_points.items():
            index = int(index_text)
            expected = reference_spectra.get(index)
            if expected is None:
                issues.append(f"selected public spectrum {index} is missing from paired mzML")
                continue
            reference_arrays = arrays_by_role(expected)
            if not representation_results.get(index, False):
                expected_points = len(reference_arrays.get("m/z", []))
                array_results[str(index)] = {
                    "comparable": False,
                    "reason": "public and mzML spectra use different processing representations",
                    "public_points": len(rows),
                    "reference_points": expected_points,
                }
                total_selected_points += len(rows)
                continue
            actual_mz = [row.get("mz") for row in rows]
            actual_intensity = [row.get("intensity") for row in rows]
            mz_result = compare_arrays(actual_mz, reference_arrays.get("m/z", []), mz=True)
            intensity_result = compare_arrays(actual_intensity, reference_arrays.get("intensity", []), mz=False)
            array_results[str(index)] = {"comparable": True, "mz": mz_result, "intensity": intensity_result}
            total_selected_points += len(rows)
            if not mz_result["matches"] or not intensity_result["matches"]:
                issues.append(f"selected spectrum {index} arrays differ from paired mzML")

        report = {
            "reference_path": str(args.reference.resolve()),
            "public_path": str(args.public.resolve()),
            "representations": {
                "reference": sorted({str(row.get("representation")) for row in reference_spectra.values()}),
                "public_modes": sorted({int(number(row.get("mode"))) for row in public_headers.values() if number(row.get("mode")) is not None}),
                "mismatched_spectrum_count": representation_mismatch_count,
                "binary_array_count_available": count_checks["public_binary_arrays"] is not None,
                "selected_arrays_compared": sum(1 for index in public_points if representation_results.get(int(index), False)),
                "selected_arrays_skipped": sum(1 for index in public_points if not representation_results.get(int(index), False)),
            },
            "counts": count_checks,
            "headers": {
                "compared": len(header_results),
                "mismatch_count": header_mismatch_count,
                "maximum_retention_time_delta_seconds": maximum_rt_delta,
                "tolerance_seconds": RT_TOLERANCE_SECONDS,
                "selected_results": {key: header_results[key] for key in public_points if key in header_results},
            },
            "arrays": array_results,
            "array_comparison_precision": {
                "public_mz": "IEEE-754 float32; comparison reports full-precision m/z deltas and adds each mzML point's float32 rounding error to the 0.0002 Da tolerance",
                "intensity": "existing absolute and relative tolerance",
            },
            "selected_public_point_count": total_selected_points,
            "issues": issues,
            "passed": not issues,
        }
        args.output.parent.mkdir(parents=True, exist_ok=True)
        args.output.write_text(json.dumps(report, indent=2, allow_nan=False) + "\n", encoding="utf-8")
        print(json.dumps({key: value for key, value in report.items() if key not in ("headers", "arrays")}, indent=2))
        print(json.dumps({"selected_headers": report["headers"]["selected_results"], "selected_arrays": report["arrays"]}, indent=2))
        return 0 if report["passed"] else 1
    except (OSError, ValueError, KeyError, json.JSONDecodeError) as exc:
        print(f"compare_agilent_qtof_mzml: {exc}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    raise SystemExit(main())
