#!/usr/bin/env python3
"""Compare public Shimadzu LCD spectra with selected paired mzML arrays."""

from __future__ import annotations

import argparse
import json
import math
from pathlib import Path
from typing import Any


HEADER_FIELDS = {
    "index": ("index", "index", 0.0),
    "scan": ("scan", "scan", 0.0),
    "array_length": ("array_length", "array_length", 0.0),
    "level": ("level", "level", 0.0),
    "mode": ("mode", "mode", 0.0),
    "polarity": ("polarity", "polarity", 0.0),
    "rt_seconds": ("rt", "rt_seconds", 1e-5),
    "low_mz": ("lowmz", "low_mz", 1e-4),
    "high_mz": ("highmz", "high_mz", 1e-4),
    "base_peak_mz": ("bpmz", "base_peak_mz", 1e-4),
    "base_peak_intensity": ("bpint", "base_peak_intensity", 1e-3),
    "tic": ("tic", "tic", 1e-3),
    "precursor_mz": ("precursor_mz", "selected_precursor_mz", 1e-4),
    "precursor_intensity": ("precursor_intensity", "precursor_intensity", 1e-3),
    "precursor_charge": ("precursor_charge", "precursor_charge", 0.0),
    "isolation_target_mz": ("window_mz", "isolation_target_mz", 1e-4),
    "activation_ce": ("activation_ce", "collision_energy", 0.01),
}


def finite_number(value: Any) -> float | None:
    if value is None or isinstance(value, bool):
        return None
    try:
        result = float(value)
    except (TypeError, ValueError):
        return None
    return result if math.isfinite(result) else None


def compare_value(left: Any, right: Any, tolerance: float) -> tuple[bool, float | None]:
    a, b = finite_number(left), finite_number(right)
    if a is None or b is None:
        return a is None and b is None, None
    delta = abs(a - b)
    return delta <= tolerance, delta


def read_json(path: Path) -> dict[str, Any]:
    value = json.loads(path.read_text(encoding="utf-8-sig"))
    if not isinstance(value, dict):
        raise ValueError(f"Expected a JSON object in {path}")
    return value


def compare_headers(public: dict[str, Any], reference: dict[str, Any]) -> dict[str, Any]:
    left_headers = public.get("spectra_headers", [])
    right_headers = reference.get("spectra", [])
    fields: dict[str, dict[str, Any]] = {
        name: {"mismatches": 0, "max_delta": 0.0, "examples": []}
        for name in HEADER_FIELDS
    }
    issues: list[str] = []
    if len(left_headers) != len(right_headers):
        issues.append(f"spectrum header counts differ: public={len(left_headers)} reference={len(right_headers)}")

    left_by_index = {int(row["index"]): row for row in left_headers}
    right_by_index = {int(row["index"]): row for row in right_headers}
    if set(left_by_index) != set(right_by_index):
        issues.append("public and reference spectrum indices differ")

    for index in sorted(left_by_index.keys() & right_by_index.keys()):
        left, right = left_by_index[index], right_by_index[index]
        for name, (left_key, right_key, tolerance) in HEADER_FIELDS.items():
            matches, delta = compare_value(left.get(left_key), right.get(right_key), tolerance)
            entry = fields[name]
            if delta is not None:
                entry["max_delta"] = max(entry["max_delta"], delta)
            if not matches:
                entry["mismatches"] += 1
                if len(entry["examples"]) < 5:
                    entry["examples"].append(
                        {"index": index, "public": left.get(left_key), "reference": right.get(right_key), "delta": delta}
                    )

    core_fields = ("index", "array_length", "level", "mode", "polarity", "rt_seconds")
    for name in core_fields:
        if fields[name]["mismatches"]:
            issues.append(f"{fields[name]['mismatches']} spectrum header mismatches in {name}")
    return {"public_headers": len(left_headers), "reference_headers": len(right_headers), "fields": fields, "issues": issues}


def compare_selected_arrays(public: dict[str, Any], reference: dict[str, Any]) -> dict[str, Any]:
    public_arrays = public.get("spectra_points", {})
    decoded_indices = reference.get("spectrum_arrays_decoded_indices")
    reference_indices = (
        {int(row["index"]) for row in reference.get("spectra", [])}
        if decoded_indices is None
        else {int(index) for index in decoded_indices}
    )
    public_indices = {int(row["index"]) for row in public.get("selected_spectrum_headers", [])}
    selected = sorted(reference_indices & public_indices)
    issues: list[str] = []
    comparisons: list[dict[str, Any]] = []
    if reference_indices != public_indices:
        issues.append(f"selected array indices differ: public={sorted(public_indices)} reference={sorted(reference_indices)}")

    reference_by_index = {int(row["index"]): row for row in reference.get("spectra", [])}
    for index in selected:
        public_points = public_arrays.get(str(index), [])
        reference_scan = reference_by_index.get(index, {})
        arrays = {array.get("role"): array.get("values", []) for array in reference_scan.get("arrays", [])}
        reference_mz = arrays.get("m/z", [])
        reference_intensity = arrays.get("intensity", [])
        public_bins = sorted(
            ((float(point["mz"]), float(point["intensity"])) for point in public_points),
            key=lambda point: point[0],
        )
        reference_bins = sorted(
            ((float(mz), float(intensity)) for mz, intensity in zip(reference_mz, reference_intensity)),
            key=lambda point: point[0],
        )
        mz_deltas: list[float] = []
        intensity_deltas: list[float] = []
        mz_mismatches = 0
        intensity_mismatches = 0
        if len(public_bins) != len(reference_bins) or len(reference_mz) != len(reference_intensity):
            issues.append(
                f"index {index} point count differs: public={len(public_bins)} reference={len(reference_bins)}"
            )
        for point_index, (public_mz, public_intensity) in enumerate(public_bins):
            if point_index >= len(reference_bins):
                break
            reference_mz_value, reference_intensity_value = reference_bins[point_index]
            mz_delta = abs(public_mz - reference_mz_value)
            intensity_delta = abs(public_intensity - reference_intensity_value)
            mz_deltas.append(mz_delta)
            intensity_deltas.append(intensity_delta)
            if mz_delta > 1e-4:
                mz_mismatches += 1
            if intensity_delta > max(1e-5, abs(reference_intensity_value) * 1e-7):
                intensity_mismatches += 1
        if mz_mismatches or intensity_mismatches:
            issues.append(f"index {index} array differences: m/z={mz_mismatches}, intensity={intensity_mismatches}")
        comparisons.append(
            {
                "index": index,
                "public_points": len(public_points),
                "reference_points": len(reference_mz),
                "mismatched_mz_points": mz_mismatches,
                "mismatched_intensity_points": intensity_mismatches,
                "max_mz_delta_da": max(mz_deltas, default=0.0),
                "max_intensity_delta": max(intensity_deltas, default=0.0),
            }
        )
    return {"selected_indices": selected, "spectra": comparisons, "issues": issues}


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--public", required=True, type=Path)
    parser.add_argument("--reference", required=True, type=Path)
    parser.add_argument("--output", required=True, type=Path)
    args = parser.parse_args()

    public = read_json(args.public)
    reference = read_json(args.reference)
    headers = compare_headers(public, reference)
    arrays = compare_selected_arrays(public, reference)
    report = {
        "public_source": public.get("source_path"),
        "reference_source": reference.get("source_path"),
        "public_summary": public.get("summary", [{}])[0],
        "reference_summary": {
            "number_spectra": reference.get("summary", {}).get("number_spectra"),
            "representations": reference.get("summary", {}).get("representations"),
        },
        "header_comparison": headers,
        "selected_array_comparison": arrays,
        "passed": not headers["issues"] and not arrays["issues"],
    }
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    print(
        f"headers={headers['public_headers']}/{headers['reference_headers']} "
        f"selected_arrays={len(arrays['spectra'])} header_issues={len(headers['issues'])} "
        f"array_issues={len(arrays['issues'])}"
    )
    print(
        "array_points="
        f"{sum(item['public_points'] for item in arrays['spectra'])}/"
        f"{sum(item['reference_points'] for item in arrays['spectra'])}"
    )
    for name, field in headers["fields"].items():
        if field["mismatches"]:
            print(f"{name}: mismatches={field['mismatches']} max_delta={field['max_delta']} examples={field['examples'][:2]}")
    for item in arrays["spectra"]:
        if not item["mismatched_mz_points"] and not item["mismatched_intensity_points"] and (
            item["public_points"] == item["reference_points"]
        ):
            continue
        print(
            f"index={item['index']} points={item['public_points']}/{item['reference_points']} "
            f"max_mz_delta={item['max_mz_delta_da']:.9g} "
            f"max_intensity_delta={item['max_intensity_delta']:.9g} "
            f"mismatches={item['mismatched_mz_points']}/{item['mismatched_intensity_points']}"
        )
    print(f"Report: {args.output}")
    return 0 if report["passed"] else 1


if __name__ == "__main__":
    raise SystemExit(main())
