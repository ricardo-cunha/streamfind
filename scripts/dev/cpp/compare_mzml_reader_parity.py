#!/usr/bin/env python3
"""Compare public mzML reader results with the independent mzML decoder."""

from __future__ import annotations

import argparse
import json
import math
from pathlib import Path
from typing import Any


TIME_TOLERANCE_SECONDS = 1e-4
MZ_TOLERANCE_DA = 1e-4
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


def close(left: Any, right: Any, tolerance: float, relative_tolerance: float = 0.0) -> bool:
    a, b = number(left), number(right)
    if a is None or b is None:
        return a is None and b is None
    return abs(a - b) <= tolerance + abs(b) * relative_tolerance


def arrays_by_role(record: dict[str, Any]) -> dict[str, list[Any]]:
    return {str(array.get("role")): array.get("values", []) for array in record.get("arrays", [])}


def normalized_path(value: Any) -> str | None:
    if value in (None, ""):
        return None
    return Path(str(value)).resolve().as_posix().casefold()


def read_point_pages(path: Path) -> list[dict[str, Any]]:
    rows: list[dict[str, Any]] = []
    if not path.is_file():
        raise ValueError(f"public chromatogram point file is missing: {path}")
    with path.open(encoding="utf-8-sig") as source:
        for line_number, line in enumerate(source, 1):
            if not line.strip():
                continue
            page = json.loads(line)
            if not isinstance(page, list):
                raise ValueError(f"{path}:{line_number}: expected a JSON array page")
            rows.extend(page)
    return rows


def compare_arrays(
    actual: list[Any],
    expected: list[Any],
    *,
    tolerance: float,
    relative_tolerance: float = 0.0,
) -> tuple[bool, float | None, int | None]:
    if len(actual) != len(expected):
        return False, None, None
    maximum = 0.0
    first_bad: int | None = None
    for index, (left, right) in enumerate(zip(actual, expected)):
        a, b = number(left), number(right)
        delta = None if a is None or b is None else abs(a - b)
        if delta is None:
            if first_bad is None:
                first_bad = index
            continue
        maximum = max(maximum, delta)
        allowed = tolerance + (0.0 if b is None else abs(b) * relative_tolerance)
        if delta > allowed and first_bad is None:
            first_bad = index
    return first_bad is None, maximum, first_bad


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--reference", required=True, type=Path)
    parser.add_argument("--public", required=True, type=Path)
    parser.add_argument("--output", required=True, type=Path)
    args = parser.parse_args()

    reference = json.loads(args.reference.read_text(encoding="utf-8"))
    public = json.loads(args.public.read_text(encoding="utf-8-sig"))
    issues: list[str] = []
    checks: dict[str, Any] = {}

    summary_rows = public.get("summary", [])
    reference_summary = reference.get("summary", {})
    if len(summary_rows) != 1:
        issues.append(f"expected one public summary row, got {len(summary_rows)}")
        native_summary: dict[str, Any] = {}
    else:
        native_summary = summary_rows[0]
    expected_spectra = int(reference_summary.get("number_spectra", len(reference.get("spectra", []))))
    expected_chromatograms = int(reference_summary.get("number_chromatograms", len(reference.get("chromatograms", []))))
    public_spectra = public.get("spectra_headers", [])
    public_chromatograms = public.get("chromatogram_headers", [])
    checks["counts"] = {
        "spectra": {"reference": expected_spectra, "public_summary": int(native_summary.get("number_spectra", -1)), "public_headers": len(public_spectra)},
        "chromatograms": {"reference": expected_chromatograms, "public_summary": int(native_summary.get("number_chromatograms", -1)), "public_headers": len(public_chromatograms)},
        "spectrum_binary_arrays": {"reference": int(reference_summary.get("number_spectra_binary_arrays", 2 * expected_spectra)), "public_summary": int(native_summary.get("number_spectra_binary_arrays", -1))},
    }
    if int(native_summary.get("number_spectra", -1)) != expected_spectra or len(public_spectra) != expected_spectra:
        issues.append("public spectrum summary/header counts differ from the independent decoder")
    if int(native_summary.get("number_chromatograms", -1)) != expected_chromatograms or len(public_chromatograms) != expected_chromatograms:
        issues.append("public chromatogram summary/header counts differ from the independent decoder")
    summary_mismatches = 0
    for public_field, reference_field in (("file_name", "file_name"), ("format", "format"), ("type", "type")):
        if str(native_summary.get(public_field, "")).casefold() != str(reference_summary.get(reference_field, "")).casefold():
            summary_mismatches += 1
    for public_field, reference_field in (("file_path", "file_path"), ("file_dir", "file_dir")):
        if normalized_path(native_summary.get(public_field)) != normalized_path(reference_summary.get(reference_field)):
            summary_mismatches += 1
    if str(native_summary.get("file_extension", "")).casefold() != str(reference_summary.get("file_extension", "")).casefold():
        summary_mismatches += 1
    if int(native_summary.get("number_spectra_binary_arrays", -1)) != int(reference_summary.get("number_spectra_binary_arrays", 2 * expected_spectra)):
        summary_mismatches += 1
    for public_field, reference_field in (("start_rt", "start_rt"), ("end_rt", "end_rt")):
        expected_value = reference_summary.get(reference_field)
        if expected_value is not None and not close(native_summary.get(public_field), expected_value, TIME_TOLERANCE_SECONDS):
            summary_mismatches += 1
    reference_spectrum_headers = reference.get("spectra", [])
    positive_low_bounds = [number(item.get("low_mz")) for item in reference_spectrum_headers]
    positive_low_bounds = [value for value in positive_low_bounds if value is not None and value > 0.0]
    positive_high_bounds = [number(item.get("high_mz")) for item in reference_spectrum_headers]
    positive_high_bounds = [value for value in positive_high_bounds if value is not None and value > 0.0]
    reference_bounds = {
        "min_mz": min(positive_low_bounds) if positive_low_bounds else None,
        "max_mz": max(positive_high_bounds) if positive_high_bounds else None,
        "basis": "positive lowest/highest observed m/z metadata across all decoded spectrum headers",
    }
    for public_field in ("min_mz", "max_mz"):
        expected_value = reference_bounds[public_field]
        actual_value = native_summary.get(public_field)
        if expected_value is None and number(actual_value) == 0.0:
            continue
        if expected_value is not None and not close(actual_value, expected_value, MZ_TOLERANCE_DA):
            summary_mismatches += 1
    if native_summary.get("has_ion_mobility") != reference_summary.get("has_ion_mobility"):
        summary_mismatches += 1
    if summary_mismatches:
        issues.append(f"{summary_mismatches} public summary fields differ from the independent decoder")
    checks["summary"] = {
        "field_mismatch_count": summary_mismatches,
        "compared_fields": ["file_name", "file_path", "file_dir", "file_extension", "format", "type", "number_spectra", "number_chromatograms", "number_spectra_binary_arrays", "min_mz", "max_mz", "start_rt", "end_rt", "has_ion_mobility"],
        "reference_mz_bounds": reference_bounds,
    }

    ref_spectra = {int(item["index"]): item for item in reference.get("spectra", [])}
    reference_scan_by_id = {
        str(item.get("id")): int(item["scan"])
        for item in reference.get("spectra", [])
        if item.get("id") not in (None, "") and item.get("scan") is not None
    }
    for item in reference_spectrum_headers:
        if "precursor_spectrum_ref" in item:
            spectrum_ref = item.get("precursor_spectrum_ref")
            if spectrum_ref in (None, ""):
                item["precursor_scan"] = None
            elif str(spectrum_ref) in reference_scan_by_id:
                item["precursor_scan"] = reference_scan_by_id[str(spectrum_ref)]
            else:
                item["precursor_scan"] = None
                issues.append(f"mzML precursor spectrumRef {spectrum_ref!r} does not resolve to a spectrum id")
    actual_spectra = {int(item["index"]): item for item in public_spectra}
    if set(actual_spectra) != set(ref_spectra):
        issues.append("public spectrum header indices differ from the independent decoder")
    header_mismatches = 0
    maximum_rt_delta = 0.0
    spectrum_field_pairs = (
        ("scan", "scan", 0.0),
        ("array_length", "array_length", 0.0),
        ("level", "level", 0.0),
        ("mode", "mode", 0.0),
        ("polarity", "polarity", 0.0),
        ("precursor_scan", "precursor_scan", 0.0),
        ("lowmz", "low_mz", MZ_TOLERANCE_DA),
        ("highmz", "high_mz", MZ_TOLERANCE_DA),
        ("bpmz", "base_peak_mz", MZ_TOLERANCE_DA),
        ("bpint", "base_peak_intensity", INTENSITY_ABSOLUTE_TOLERANCE),
        ("tic", "tic", INTENSITY_ABSOLUTE_TOLERANCE),
        ("window_mz", "isolation_target_mz", MZ_TOLERANCE_DA),
        ("window_mzlow", "isolation_lower_mz", MZ_TOLERANCE_DA),
        ("window_mzhigh", "isolation_upper_mz", MZ_TOLERANCE_DA),
        ("precursor_mz", "selected_precursor_mz", MZ_TOLERANCE_DA),
        ("precursor_intensity", "precursor_intensity", INTENSITY_ABSOLUTE_TOLERANCE),
        ("precursor_charge", "precursor_charge", 0.0),
        ("activation_ce", "collision_energy", 1e-4),
    )
    for index, expected in ref_spectra.items():
        actual = actual_spectra.get(index)
        if actual is None:
            continue
        for public_field, reference_field, tolerance in spectrum_field_pairs:
            left, right = actual.get(public_field), expected.get(reference_field)
            if public_field == "polarity":
                # Polarity has no valid zero code; reader-side unknown is SQL
                # NULL while the mzML reference decoder uses zero internally.
                left = None if number(left) in (None, 0.0) else left
                right = None if number(right) in (None, 0.0) else right
            # Some readers encode an unavailable numeric field as zero in a typed column.
            if public_field != "polarity" and right is None and number(left) == 0.0:
                continue
            relative_tolerance = (
                INTENSITY_RELATIVE_TOLERANCE
                if public_field in {"bpint", "tic", "precursor_intensity"}
                else 0.0
            )
            if not close(left, right, tolerance, relative_tolerance):
                header_mismatches += 1
        rt_delta = abs((number(actual.get("rt")) or 0.0) - (number(expected.get("rt_seconds")) or 0.0))
        maximum_rt_delta = max(maximum_rt_delta, rt_delta)
        if not close(actual.get("rt"), expected.get("rt_seconds"), TIME_TOLERANCE_SECONDS):
            header_mismatches += 1
    checks["spectrum_headers"] = {
        "field_mismatch_count": header_mismatches,
        "maximum_retention_time_delta_seconds": maximum_rt_delta,
        "retention_time_tolerance_seconds": TIME_TOLERANCE_SECONDS,
        "compared_fields": [pair[0] for pair in spectrum_field_pairs] + ["rt"],
    }
    if header_mismatches:
        issues.append(f"{header_mismatches} public spectrum header fields differ from the independent decoder")

    selected_points = public.get("spectra_points", {})
    decoded_indices = reference.get("spectrum_arrays_decoded_indices")
    if decoded_indices is not None and sorted(int(index) for index in selected_points) != sorted(int(index) for index in decoded_indices):
        issues.append("selected public spectrum indices differ from the arrays decoded by the reference")
    selected_point_count = 0
    spectrum_array_results: list[dict[str, Any]] = []
    for index_text, native_rows in selected_points.items():
        index = int(index_text)
        expected_spectrum = ref_spectra.get(index)
        if expected_spectrum is None:
            issues.append(f"selected public spectrum index {index} is absent from reference")
            continue
        expected_arrays = arrays_by_role(expected_spectrum)
        expected_mz = expected_arrays.get("m/z", [])
        expected_intensity = expected_arrays.get("intensity", [])
        actual_mz = [row.get("mz") for row in native_rows]
        actual_intensity = [row.get("intensity") for row in native_rows]
        mz_ok, max_mz, first_bad_mz = compare_arrays(actual_mz, expected_mz, tolerance=MZ_TOLERANCE_DA)
        intensity_ok, max_intensity, first_bad_intensity = compare_arrays(
            actual_intensity,
            expected_intensity,
            tolerance=INTENSITY_ABSOLUTE_TOLERANCE,
            relative_tolerance=INTENSITY_RELATIVE_TOLERANCE,
        )
        selected_point_count += len(native_rows)
        spectrum_array_results.append({
            "index": index,
            "public_points": len(native_rows),
            "reference_points": len(expected_mz),
            "mz_arrays_match": mz_ok,
            "maximum_mz_delta_da": max_mz,
            "first_mz_mismatch_index": first_bad_mz,
            "intensity_arrays_match": intensity_ok,
            "maximum_intensity_delta": max_intensity,
            "first_intensity_mismatch_index": first_bad_intensity,
        })
        if not mz_ok or not intensity_ok:
            issues.append(f"selected spectrum {index} point arrays differ from the independent decoder")

    ref_chromatograms = {int(item["index"]): item for item in reference.get("chromatograms", [])}
    actual_chromatograms = {int(item["index"]): item for item in public_chromatograms}
    if set(actual_chromatograms) != set(ref_chromatograms):
        issues.append("public chromatogram header indices differ from the independent decoder")
    chrom_field_mismatches = 0
    chromatogram_point_count = 0
    chromatogram_results: list[dict[str, Any]] = []
    point_file_map = public.get("chromatogram_point_files", {})
    for index, expected in ref_chromatograms.items():
        actual = actual_chromatograms.get(index)
        if actual is None:
            continue
        expected_fields = (
            ("chromatogram_id", "id"),
            ("array_length", "array_length"),
            ("chromatogram_type", "type"),
            ("signal_type", "signal_type"),
            ("detector", "detector"),
            ("channel", "channel"),
            ("units", "intensity_unit"),
        )
        for public_field, reference_field in expected_fields:
            right = expected.get(reference_field)
            left = actual.get(public_field)
            if left is None and right is None:
                continue
            # Empty strings and null are equivalent only for optional descriptive fields.
            if public_field in {"signal_type", "detector", "units"} and left in (None, "") and right in (None, ""):
                continue
            if left != right:
                chrom_field_mismatches += 1
        for public_field, reference_field in (
            ("polarity", "polarity"),
            ("precursor_mz", "precursor_mz"),
            ("activation_ce", "collision_energy"),
            ("product_mz", "product_mz"),
            ("start_time", "start_time_seconds"),
            ("end_time", "end_time_seconds"),
        ):
            right, left = expected.get(reference_field), actual.get(public_field)
            if right is None and number(left) == 0.0:
                continue
            if not close(left, right, TIME_TOLERANCE_SECONDS if "time" in public_field else MZ_TOLERANCE_DA):
                chrom_field_mismatches += 1
        page_path = Path(point_file_map.get(str(index), ""))
        rows = read_point_pages(page_path)
        expected_arrays = arrays_by_role(expected)
        expected_times = expected_arrays.get("time", [])
        expected_intensities = expected_arrays.get("intensity", [])
        actual_times = [row.get("rt") for row in rows]
        actual_intensities = [row.get("raw_intensity") for row in rows]
        time_ok, max_time, first_bad_time = compare_arrays(actual_times, expected_times, tolerance=TIME_TOLERANCE_SECONDS)
        intensity_ok, max_intensity, first_bad_intensity = compare_arrays(
            actual_intensities,
            expected_intensities,
            tolerance=INTENSITY_ABSOLUTE_TOLERANCE,
            relative_tolerance=INTENSITY_RELATIVE_TOLERANCE,
        )
        chromatogram_point_count += len(rows)
        chromatogram_results.append({
            "index": index,
            "chromatogram_id": expected.get("id"),
            "public_points": len(rows),
            "reference_points": len(expected_times),
            "time_arrays_match_seconds": time_ok,
            "maximum_time_delta_seconds": max_time,
            "first_time_mismatch_index": first_bad_time,
            "intensity_arrays_match": intensity_ok,
            "maximum_intensity_delta": max_intensity,
            "first_intensity_mismatch_index": first_bad_intensity,
        })
        if not time_ok or not intensity_ok:
            issues.append(f"chromatogram {index} point arrays differ from the independent decoder")
    checks["chromatogram_headers"] = {"field_mismatch_count": chrom_field_mismatches, "compared_count": len(actual_chromatograms)}
    if chrom_field_mismatches:
        issues.append(f"{chrom_field_mismatches} public chromatogram header fields differ from the independent decoder")
    checks["spectrum_arrays"] = spectrum_array_results
    checks["chromatogram_arrays"] = chromatogram_results
    checks["project_reopen"] = public.get("project_reopen", {})
    if not checks["project_reopen"].get("verified", False):
        issues.append("public result data was not confirmed after closing and reopening the project")
    checks["counts"]["selected_spectrum_points"] = selected_point_count
    checks["counts"]["chromatogram_points"] = chromatogram_point_count
    checks["tolerances"] = {
        "time_seconds": TIME_TOLERANCE_SECONDS,
        "m_z_da": MZ_TOLERANCE_DA,
        "intensity_absolute": INTENSITY_ABSOLUTE_TOLERANCE,
        "intensity_relative": INTENSITY_RELATIVE_TOLERANCE,
    }
    report = {
        "source": reference.get("source_path"),
        "reference": str(args.reference),
        "public_reader_source": public.get("source_path"),
        "counts": {
            "spectra": expected_spectra,
            "chromatograms": expected_chromatograms,
            "selected_spectrum_points": selected_point_count,
            "chromatogram_points": chromatogram_point_count,
        },
        "checks": checks,
        "issues": issues,
        "passed": not issues,
    }
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(json.dumps(report, indent=2, allow_nan=False) + "\n", encoding="utf-8")
    print(
        f"Public reader parity passed={report['passed']}; spectra={expected_spectra}; "
        f"chromatograms={expected_chromatograms}; selected spectrum points={selected_point_count}; "
        f"chromatogram points={chromatogram_point_count}; issues={len(issues)}"
    )
    for issue in issues:
        print(f"ERROR: {issue}")
    print(f"Report: {args.output}")
    return 0 if report["passed"] else 1


if __name__ == "__main__":
    raise SystemExit(main())
