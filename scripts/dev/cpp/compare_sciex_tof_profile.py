#!/usr/bin/env python3
"""Compare selected public SCIEX TOF arrays with matched MSConvert profiles."""

from __future__ import annotations

import argparse
import json
import math
from pathlib import Path
from typing import Any


RT_TOLERANCE_SECONDS = 0.001
MZ_TOLERANCE_DA = 1e-4
INTENSITY_ABSOLUTE_TOLERANCE = 1e-5
INTENSITY_RELATIVE_TOLERANCE = 1e-7


def read_json(path: Path) -> dict[str, Any]:
    value = json.loads(path.read_text(encoding="utf-8-sig"))
    if not isinstance(value, dict):
        raise ValueError(f"Expected a JSON object in {path}")
    return value


def number(value: Any) -> float | None:
    if value is None or isinstance(value, bool):
        return None
    try:
        result = float(value)
    except (TypeError, ValueError):
        return None
    return result if math.isfinite(result) else None


def reference_key(header: dict[str, Any]) -> tuple[int, int]:
    rt = number(header.get("rt_seconds"))
    if rt is None:
        raise ValueError(f"Reference spectrum {header.get('index')} has no finite RT")
    return int(header.get("level", 0)), round(rt * 1000)


def public_header_key(header: dict[str, Any]) -> tuple[int, int]:
    rt = number(header.get("rt"))
    if rt is None:
        raise ValueError(f"Public spectrum {header.get('index')} has no finite RT")
    return int(header.get("level", 0)), round(rt * 1000)


def crosswalk_headers(
    public_headers: list[dict[str, Any]], reference_headers: list[dict[str, Any]]
) -> tuple[dict[int, dict[str, Any]], list[int]]:
    by_key: dict[tuple[int, int], list[dict[str, Any]]] = {}
    for header in reference_headers:
        by_key.setdefault(reference_key(header), []).append(header)

    mapping: dict[int, dict[str, Any]] = {}
    used_reference_indices: set[int] = set()
    unmatched_public: list[int] = []
    for public in public_headers:
        level, millis = public_header_key(public)
        candidates: list[tuple[float, dict[str, Any]]] = []
        for delta_ms in (-1, 0, 1):
            for reference in by_key.get((level, millis + delta_ms), []):
                reference_index = int(reference["index"])
                if reference_index in used_reference_indices:
                    continue
                public_rt = number(public.get("rt"))
                reference_rt = number(reference.get("rt_seconds"))
                assert public_rt is not None and reference_rt is not None
                delta = abs(public_rt - reference_rt)
                if delta <= RT_TOLERANCE_SECONDS:
                    candidates.append((delta, reference))
        if not candidates:
            unmatched_public.append(int(public["index"]))
            continue
        candidates.sort(key=lambda item: item[0])
        if len(candidates) > 1 and math.isclose(candidates[0][0], candidates[1][0], abs_tol=1e-9):
            raise ValueError(f"Public spectrum {public['index']} has an ambiguous RT crosswalk")
        reference = candidates[0][1]
        reference_index = int(reference["index"])
        mapping[int(public["index"])] = reference
        used_reference_indices.add(reference_index)
    return mapping, unmatched_public


def reference_arrays(header: dict[str, Any]) -> tuple[list[float], list[float]]:
    arrays = {str(row.get("role")): row.get("values", []) for row in header.get("arrays", [])}
    mz = arrays.get("m/z", [])
    intensity = arrays.get("intensity", [])
    if not mz or not intensity or len(mz) != len(intensity):
        raise ValueError(f"Reference arrays were not decoded for spectrum {header.get('index')}")
    return [float(value) for value in mz], [float(value) for value in intensity]


def compare_selected_arrays(
    public_documents: list[dict[str, Any]],
    mapping: dict[int, dict[str, Any]],
    reference_by_index: dict[int, dict[str, Any]],
) -> tuple[list[dict[str, Any]], list[str]]:
    comparisons: list[dict[str, Any]] = []
    issues: list[str] = []
    seen_public_indices: set[int] = set()

    for document in public_documents:
        point_arrays = document.get("spectra_points", {})
        selected = document.get("selected_spectrum_headers", [])
        if not isinstance(point_arrays, dict) or not isinstance(selected, list):
            issues.append(f"{document.get('source_path')}: missing selected public arrays or headers")
            continue
        if not point_arrays:
            issues.append(f"{document.get('source_path')}: no selected public spectrum arrays")
            continue
        for key, public_points in point_arrays.items():
            index = int(key)
            if index in seen_public_indices:
                issues.append(f"duplicate public array selection for index {index}")
                continue
            seen_public_indices.add(index)
            header_matches = [row for row in selected if int(row.get("index", -1)) == index]
            if len(header_matches) != 1:
                issues.append(f"public spectrum {index}: expected one selected header, got {len(header_matches)}")
                continue
            reference = mapping.get(index)
            if reference is None:
                issues.append(f"public spectrum {index}: no matched profile reference header")
                continue
            reference_index = int(reference["index"])
            decoded_reference = reference_by_index.get(reference_index)
            if decoded_reference is None:
                issues.append(f"reference spectrum {reference_index}: selected profile array was not decoded")
                continue

            public_polarity = number(header_matches[0].get("polarity"))
            reference_polarity = number(reference.get("polarity"))
            if public_polarity != reference_polarity:
                issues.append(
                    f"public spectrum {index}/reference {reference_index}: polarity differs "
                    f"({public_polarity} versus {reference_polarity})"
                )

            public_pairs = sorted(
                ((float(point["mz"]), float(point["intensity"])) for point in public_points),
                key=lambda point: point[0],
            )
            reference_mz, reference_intensity = reference_arrays(decoded_reference)
            nonzero_pairs = sorted(
                ((mz, intensity) for mz, intensity in zip(reference_mz, reference_intensity) if intensity != 0.0),
                key=lambda point: point[0],
            )
            if len(public_pairs) != len(nonzero_pairs):
                issues.append(
                    f"public spectrum {index}/reference {reference_index}: nonzero point counts differ "
                    f"({len(public_pairs)} versus {len(nonzero_pairs)})"
                )

            mz_deltas: list[float] = []
            intensity_deltas: list[float] = []
            mismatched_mz = 0
            mismatched_intensity = 0
            for position, (public_mz, public_intensity) in enumerate(public_pairs):
                if position >= len(nonzero_pairs):
                    break
                reference_mz_value, reference_intensity_value = nonzero_pairs[position]
                mz_delta = abs(public_mz - reference_mz_value)
                intensity_delta = abs(public_intensity - reference_intensity_value)
                mz_deltas.append(mz_delta)
                intensity_deltas.append(intensity_delta)
                if mz_delta > MZ_TOLERANCE_DA:
                    mismatched_mz += 1
                if intensity_delta > max(
                    INTENSITY_ABSOLUTE_TOLERANCE,
                    abs(reference_intensity_value) * INTENSITY_RELATIVE_TOLERANCE,
                ):
                    mismatched_intensity += 1
            if mismatched_mz or mismatched_intensity:
                issues.append(
                    f"public spectrum {index}/reference {reference_index}: point differences "
                    f"m/z={mismatched_mz}, intensity={mismatched_intensity}"
                )
            comparisons.append(
                {
                    "public_index": index,
                    "public_scan": header_matches[0].get("scan"),
                    "level": int(header_matches[0].get("level", 0)),
                    "polarity": public_polarity,
                    "public_rt_seconds": number(header_matches[0].get("rt")),
                    "reference_index": reference_index,
                    "reference_scan": reference.get("scan"),
                    "reference_polarity": reference_polarity,
                    "reference_rt_seconds": number(reference.get("rt_seconds")),
                    "rt_delta_seconds": abs(
                        float(header_matches[0]["rt"]) - float(reference["rt_seconds"])
                    ),
                    "public_nonzero_points": len(public_pairs),
                    "reference_profile_points": len(reference_mz),
                    "reference_nonzero_points": len(nonzero_pairs),
                    "mismatched_mz_points": mismatched_mz,
                    "mismatched_intensity_points": mismatched_intensity,
                    "max_mz_delta_da": max(mz_deltas, default=0.0),
                    "max_intensity_delta": max(intensity_deltas, default=0.0),
                }
            )
    return comparisons, issues


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--public-headers", required=True, type=Path)
    parser.add_argument("--public-array", required=True, action="append", type=Path)
    parser.add_argument("--reference", required=True, type=Path)
    parser.add_argument("--output", required=True, type=Path)
    args = parser.parse_args()

    public = read_json(args.public_headers)
    reference = read_json(args.reference)
    public_headers = public.get("spectra_headers", [])
    reference_headers = reference.get("spectra", [])
    if not isinstance(public_headers, list) or not isinstance(reference_headers, list):
        raise ValueError("Public and reference documents must contain full spectrum-header arrays")
    mapping, unmatched_public = crosswalk_headers(public_headers, reference_headers)
    reference_by_index = {int(row["index"]): row for row in reference_headers}
    public_documents = [read_json(path) for path in args.public_array]
    comparisons, array_issues = compare_selected_arrays(public_documents, mapping, reference_by_index)
    issues = list(array_issues)
    public_polarity_mismatches = []
    for public_header in public_headers:
        reference_header = mapping.get(int(public_header["index"]))
        if reference_header is None:
            continue
        public_polarity = number(public_header.get("polarity"))
        reference_polarity = number(reference_header.get("polarity"))
        if public_polarity != reference_polarity:
            public_polarity_mismatches.append(
                {
                    "public_index": int(public_header["index"]),
                    "reference_index": int(reference_header["index"]),
                    "public_polarity": public_polarity,
                    "reference_polarity": reference_polarity,
                }
            )
    if public_polarity_mismatches:
        issues.extend(
            f"public spectrum {row['public_index']}/reference {row['reference_index']}: polarity differs "
            f"({row['public_polarity']} versus {row['reference_polarity']})"
            for row in public_polarity_mismatches
        )
    expected_array_count = sum(
        len(document.get("spectra_points", {})) for document in public_documents
    )
    report = {
        "public_source": public.get("source_path"),
        "reference_source": reference.get("source_files", [None])[0],
        "public_spectrum_headers": len(public_headers),
        "reference_spectrum_headers": len(reference_headers),
        "matched_headers": len(mapping),
        "unmatched_public_indices": unmatched_public,
        "polarity_mismatches": public_polarity_mismatches,
        "selected_arrays": comparisons,
        "issues": issues,
        "passed": not issues and len(comparisons) == expected_array_count,
    }
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    print(
        f"headers={len(mapping)}/{len(public_headers)} selected_arrays={len(comparisons)} "
        f"array_issues={len(issues)}"
    )
    for item in comparisons:
        print(
            f"public={item['public_index']} reference={item['reference_index']} "
            f"level={item['level']} points={item['public_nonzero_points']}/"
            f"{item['reference_nonzero_points']} nonzero "
            f"({item['reference_profile_points']} profile) "
            f"max_mz_delta={item['max_mz_delta_da']:.9g} "
            f"max_intensity_delta={item['max_intensity_delta']:.9g}"
        )
    if unmatched_public:
        print(f"unmatched_public_headers={len(unmatched_public)}")
    print(f"Report: {args.output}")
    return 0 if report["passed"] else 1


if __name__ == "__main__":
    raise SystemExit(main())
