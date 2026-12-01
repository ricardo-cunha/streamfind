#!/usr/bin/env python3
"""Compare matched mzXML and mzML reference exports by acquisition order."""

from __future__ import annotations

import argparse
import json
import math
from pathlib import Path
from typing import Any


HEADER_FIELDS = (
    "level",
    "mode",
    "polarity",
    "array_length",
    "low_mz",
    "high_mz",
    "base_peak_mz",
    "base_peak_intensity",
    "tic",
    "selected_precursor_mz",
    "precursor_intensity",
    "precursor_charge",
    "collision_energy",
)


def load(path: Path) -> dict[str, Any]:
    with path.open("r", encoding="utf-8") as source:
        value = json.load(source)
    if not isinstance(value, dict) or not isinstance(value.get("spectra"), list):
        raise ValueError(f"Invalid spectrum reference: {path}")
    return value


def finite(value: Any) -> float | None:
    if value is None or (isinstance(value, str) and not value.strip()):
        return None
    parsed = float(value)
    return parsed if math.isfinite(parsed) else None


def compare(mzxml: dict[str, Any], mzml: dict[str, Any], rt_tolerance: float) -> dict[str, Any]:
    left = mzxml["spectra"]
    right = mzml["spectra"]
    issues: list[str] = []
    availability_gaps: list[dict[str, Any]] = []
    format_scope_differences: list[dict[str, Any]] = []
    if len(left) != len(right):
        issues.append(f"spectrum counts differ: mzXML={len(left)} mzML={len(right)}")

    shared_count = min(len(left), len(right))
    field_results: dict[str, dict[str, Any]] = {}
    numeric_tolerances = {
        "low_mz": (1e-4, 0.0),
        "high_mz": (1e-4, 0.0),
        "base_peak_mz": (1e-4, 0.0),
        "base_peak_intensity": (1e-3, 1e-5),
        "tic": (1e-3, 1e-5),
        "selected_precursor_mz": (1e-4, 0.0),
        "precursor_intensity": (1e-3, 1e-5),
        "collision_energy": (1e-4, 0.0),
    }
    for field in HEADER_FIELDS:
        mismatches = 0
        maximum_delta = 0.0
        maximum_relative_delta = 0.0
        absolute_tolerance, relative_tolerance = numeric_tolerances.get(field, (0.0, 0.0))
        missing_left = 0
        missing_right = 0
        for index in range(shared_count):
            a, b = left[index].get(field), right[index].get(field)
            if field == "precursor_charge":
                # mzXML's explicit zero and mzML's absent charge both mean
                # that the charge was not supplied by the source.
                a = None if a in (None, 0) else a
                b = None if b in (None, 0) else b
            elif field == "level":
                # Empty or zero levels represent unclassified scans in several
                # real mzXML/mzML exports; retain them as unavailable metadata.
                a = None if a in (None, "", 0) else a
                b = None if b in (None, "", 0) else b
            elif field == "polarity":
                a = None if a in (None, 0) else a
                b = None if b in (None, 0) else b
            if a is None or b is None:
                if a is not None or b is not None:
                    missing_left += int(a is None)
                    missing_right += int(b is None)
                continue
            delta = abs(float(a) - float(b))
            maximum_delta = max(maximum_delta, delta)
            relative_delta = delta / max(abs(float(a)), abs(float(b)), 1e-300)
            maximum_relative_delta = max(maximum_relative_delta, relative_delta)
            if delta > absolute_tolerance and relative_delta > relative_tolerance:
                mismatches += 1
        field_results[field] = {
            "mismatches": mismatches,
            "maximum_absolute_delta": maximum_delta,
            "maximum_relative_delta": maximum_relative_delta,
            "absolute_tolerance": absolute_tolerance,
            "relative_tolerance": relative_tolerance,
        }
        if mismatches:
            issues.append(f"{mismatches} {field} header values differ")
        if missing_left or missing_right:
            availability_gaps.append({
                "field": field,
                "mzxml_missing_count": missing_left,
                "mzml_missing_count": missing_right,
                "note": "The field is absent in one source representation or was explicitly unclassified; values were not inferred.",
            })

    rt_mismatches = 0
    maximum_rt_delta = 0.0
    for index in range(shared_count):
        a, b = finite(left[index].get("rt_seconds")), finite(right[index].get("rt_seconds"))
        if a is None or b is None:
            rt_mismatches += int(a is not None or b is not None)
            continue
        delta = abs(a - b)
        maximum_rt_delta = max(maximum_rt_delta, delta)
        if delta > rt_tolerance:
            rt_mismatches += 1
    if rt_mismatches:
        issues.append(f"{rt_mismatches} retention times differ by more than {rt_tolerance:g} seconds")

    decoded_indices = sorted(int(index) for index in mzxml.get("spectrum_arrays_decoded_indices", []))
    other_indices = sorted(int(index) for index in mzml.get("spectrum_arrays_decoded_indices", []))
    if decoded_indices != other_indices:
        issues.append("the references decode different selected spectrum indices")
    arrays: list[dict[str, Any]] = []
    for index in decoded_indices:
        if index >= shared_count:
            issues.append(f"selected spectrum index {index} is outside the paired reference")
            continue
        a_arrays = {item.get("role"): item.get("values", []) for item in left[index].get("arrays", [])}
        b_arrays = {item.get("role"): item.get("values", []) for item in right[index].get("arrays", [])}
        for role in ("m/z", "intensity"):
            a_values, b_values = a_arrays.get(role, []), b_arrays.get(role, [])
            maximum = max(
                (abs(float(a) - float(b)) for a, b in zip(a_values, b_values)),
                default=0.0,
            ) if len(a_values) == len(b_values) else None
            passed = len(a_values) == len(b_values) and maximum == 0.0
            arrays.append({
                "index": index,
                "role": role,
                "mzxml_values": len(a_values),
                "mzml_values": len(b_values),
                "maximum_absolute_delta": maximum,
                "exact_match": passed,
            })
            if not passed:
                issues.append(f"selected spectrum {index} {role} arrays differ")

    mzxml_summary = mzxml.get("summary", {})
    mzml_summary = mzml.get("summary", {})
    mzxml_chromatograms = int(mzxml_summary.get("number_chromatograms", 0))
    mzml_chromatograms = int(mzml_summary.get("number_chromatograms", 0))
    if mzxml_chromatograms != mzml_chromatograms:
        if mzxml_chromatograms == 0 and mzml_chromatograms > 0:
            format_scope_differences.append({
                "feature": "chromatograms",
                "mzxml_count": mzxml_chromatograms,
                "mzml_count": mzml_chromatograms,
                "note": "This mzXML file has no chromatogram elements; the paired mzML contains derived chromatograms.",
            })
        else:
            issues.append("chromatogram counts differ beyond the mzXML source scope")

    spectrum_parity_passed = not issues
    complete_parity = spectrum_parity_passed and not availability_gaps

    return {
        "mzxml_source": mzxml.get("source_path"),
        "mzml_source": mzml.get("source_path"),
        "counts": {"mzxml_spectra": len(left), "mzml_spectra": len(right), "compared_spectra": shared_count},
        "retention_time": {
            "maximum_absolute_delta_seconds": maximum_rt_delta,
            "tolerance_seconds": rt_tolerance,
            "mismatches": rt_mismatches,
        },
        "header_fields": field_results,
        "arrays": arrays,
        "availability_gaps": availability_gaps,
        "format_scope_differences": format_scope_differences,
        "issues": issues,
        "spectrum_parity_passed": spectrum_parity_passed,
        "complete_parity": complete_parity,
        "passed": spectrum_parity_passed,
    }


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("mzxml_reference", type=Path)
    parser.add_argument("mzml_reference", type=Path)
    parser.add_argument("--report", type=Path, required=True)
    parser.add_argument("--rt-tolerance-seconds", type=float, default=0.006)
    args = parser.parse_args()
    result = compare(load(args.mzxml_reference), load(args.mzml_reference), args.rt_tolerance_seconds)
    args.report.parent.mkdir(parents=True, exist_ok=True)
    args.report.write_text(json.dumps(result, indent=2) + "\n", encoding="utf-8")
    print(
        f"mzXML/mzML spectrum parity passed={result['spectrum_parity_passed']}; "
        f"complete={result['complete_parity']}; "
        f"spectra={result['counts']['compared_spectra']}; "
        f"max RT delta={result['retention_time']['maximum_absolute_delta_seconds']:.6f}s; "
        f"selected arrays={len(result['arrays'])}"
    )
    print(f"Report: {args.report}")
    for issue in result["issues"]:
        print(f"ERROR: {issue}")
    for gap in result["availability_gaps"]:
        print(
            f"SOURCE GAP: {gap['field']} is missing in "
            f"mzXML={gap['mzxml_missing_count']} and mzML={gap['mzml_missing_count']} headers"
        )
    for difference in result["format_scope_differences"]:
        print(
            f"FORMAT SCOPE: chromatograms mzXML={difference['mzxml_count']} "
            f"mzML={difference['mzml_count']}"
        )
    return 0 if result["passed"] else 1


if __name__ == "__main__":
    raise SystemExit(main())
