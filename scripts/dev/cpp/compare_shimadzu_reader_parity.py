#!/usr/bin/env python3
"""Compare public Shimadzu LCD and TXT chromatogram exports by trace ID."""

from __future__ import annotations

import argparse
import json
from collections import Counter
from pathlib import Path
from typing import Any


def load_export(path: Path) -> dict[str, Any]:
    with path.open("r", encoding="utf-8") as stream:
        value = json.load(stream)
    if not isinstance(value, dict) or not isinstance(value.get("chromatograms"), list):
        raise ValueError(f"Invalid chromatogram export: {path}")
    return value


def index_by_id(export: dict[str, Any], path: Path) -> dict[str, dict[str, Any]]:
    result: dict[str, dict[str, Any]] = {}
    for trace in export["chromatograms"]:
        trace_id = str(trace.get("id", ""))
        if not trace_id:
            raise ValueError(f"Trace without an ID in {path}")
        if trace_id in result:
            raise ValueError(f"Duplicate trace ID {trace_id!r} in {path}")
        result[trace_id] = trace
    return result


def compare_trace(
    left: dict[str, Any],
    right: dict[str, Any],
    time_tolerance: float,
    intensity_absolute_tolerance: float,
    intensity_relative_tolerance: float,
) -> dict[str, Any]:
    left_points = left.get("points", [])
    right_points = right.get("points", [])
    result: dict[str, Any] = {
        "id": left["id"],
        "left_index": left.get("index"),
        "right_index": right.get("index"),
        "left_type": left.get("chromatogram_type"),
        "right_type": right.get("chromatogram_type"),
        "left_points": len(left_points),
        "right_points": len(right_points),
        "units_match": left.get("units") == right.get("units"),
        "types_match": left.get("chromatogram_type") == right.get("chromatogram_type"),
        "passed": False,
    }
    if len(left_points) != len(right_points):
        result["reason"] = "point-count mismatch"
        return result

    max_time_delta = 0.0
    max_intensity_delta = 0.0
    intensity_mismatches = 0
    for left_point, right_point in zip(left_points, right_points):
        time_delta = abs(float(left_point["rt"]) - float(right_point["rt"]))
        intensity_delta = abs(float(left_point["intensity"]) - float(right_point["intensity"]))
        intensity_tolerance = max(
            intensity_absolute_tolerance,
            abs(float(left_point["intensity"])) * intensity_relative_tolerance,
        )
        max_time_delta = max(max_time_delta, time_delta)
        max_intensity_delta = max(max_intensity_delta, intensity_delta)
        if intensity_delta > intensity_tolerance:
            intensity_mismatches += 1

    result.update(
        {
            "max_time_delta_seconds": max_time_delta,
            "max_intensity_delta": max_intensity_delta,
            "intensity_mismatch_points": intensity_mismatches,
            "passed": (
                max_time_delta <= time_tolerance
                and intensity_mismatches == 0
                and result["units_match"]
                and result["types_match"]
            ),
        }
    )
    return result


def compare_lcd_to_mzml(
    lcd_traces: dict[str, dict[str, Any]], reference_path: Path
) -> dict[str, Any]:
    with reference_path.open("r", encoding="utf-8") as stream:
        reference = json.load(stream)
    reference_traces = reference.get("chromatograms", [])
    results: list[dict[str, Any]] = []
    for trace_type in ("TIC", "BPC"):
        candidates = [trace for trace in reference_traces if trace.get("type") == trace_type]
        native = [trace for trace in lcd_traces.values() if trace.get("chromatogram_type") == trace_type]
        for trace in native:
            matches: list[str] = []
            closest: dict[str, Any] | None = None
            closest_score = float("inf")
            for candidate in candidates:
                arrays = {array.get("role"): array.get("values", []) for array in candidate.get("arrays", [])}
                times = arrays.get("time", [])
                intensities = arrays.get("intensity", [])
                points = trace.get("points", [])
                if len(points) != len(times) or len(times) != len(intensities):
                    continue
                max_time_delta = max(
                    (abs(float(points[index]["rt"]) - float(times[index])) for index in range(len(times))),
                    default=0.0,
                )
                max_intensity_delta = max(
                    (abs(float(points[index]["intensity"]) - float(intensities[index])) for index in range(len(times))),
                    default=0.0,
                )
                score = max_time_delta + max_intensity_delta
                if score < closest_score:
                    closest_score = score
                    closest = {
                        "reference_id": candidate.get("id"),
                        "max_time_delta_seconds": max_time_delta,
                        "max_intensity_delta": max_intensity_delta,
                    }
                if max_time_delta <= 1e-5 and max_intensity_delta == 0.0:
                    matches.append(str(candidate.get("id", "")))
            results.append(
                {
                    "reader_id": trace["id"],
                    "type": trace_type,
                    "matched_reference_ids": matches,
                    "closest_reference": closest,
                    "exact_match": len(matches) == 1,
                }
            )

    by_type: dict[str, dict[str, int]] = {}
    for trace_type in ("TIC", "BPC"):
        selected = [item for item in results if item["type"] == trace_type]
        by_type[trace_type] = {
            "reader_trace_count": len(selected),
            "exact_match_count": sum(1 for item in selected if item["exact_match"]),
        }
    return {
        "reference_path": str(reference_path),
        "time_tolerance_seconds": 1e-5,
        "intensity_tolerance": 0.0,
        "by_type": by_type,
        "exact_match_count": sum(1 for item in results if item["exact_match"]),
        "reader_trace_count": len(results),
        "traces": results,
    }


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("lcd_export", type=Path)
    parser.add_argument("txt_export", type=Path)
    parser.add_argument("--report", type=Path, required=True)
    parser.add_argument("--mzml-reference", type=Path)
    parser.add_argument("--time-tolerance-seconds", type=float, default=0.031)
    parser.add_argument("--intensity-absolute-tolerance", type=float, default=0.001)
    parser.add_argument("--intensity-relative-tolerance", type=float, default=1e-7)
    args = parser.parse_args()

    lcd = load_export(args.lcd_export)
    txt = load_export(args.txt_export)
    lcd_traces = index_by_id(lcd, args.lcd_export)
    txt_traces = index_by_id(txt, args.txt_export)
    common_ids = sorted(lcd_traces.keys() & txt_traces.keys())
    trace_results = [
        compare_trace(
            lcd_traces[trace_id],
            txt_traces[trace_id],
            args.time_tolerance_seconds,
            args.intensity_absolute_tolerance,
            args.intensity_relative_tolerance,
        )
        for trace_id in common_ids
    ]
    failed = [trace for trace in trace_results if not trace["passed"]]
    mzml_comparison = compare_lcd_to_mzml(lcd_traces, args.mzml_reference) if args.mzml_reference else None
    mzml_passed = (
        mzml_comparison is None
        or (
            mzml_comparison["reader_trace_count"] > 0
            and mzml_comparison["exact_match_count"] == mzml_comparison["reader_trace_count"]
        )
    )
    report = {
        "lcd_source": lcd.get("source_path"),
        "txt_source": txt.get("source_path"),
        "lcd_trace_count": len(lcd_traces),
        "txt_trace_count": len(txt_traces),
        "lcd_types": dict(Counter(str(trace.get("chromatogram_type")) for trace in lcd_traces.values())),
        "txt_types": dict(Counter(str(trace.get("chromatogram_type")) for trace in txt_traces.values())),
        "matched_trace_count": len(common_ids),
        "lcd_only_trace_ids": sorted(lcd_traces.keys() - txt_traces.keys()),
        "txt_only_trace_ids": sorted(txt_traces.keys() - lcd_traces.keys()),
        "tolerances": {
            "time_seconds": args.time_tolerance_seconds,
            "intensity_absolute": args.intensity_absolute_tolerance,
            "intensity_relative": args.intensity_relative_tolerance,
        },
        "passed": bool(common_ids) and not failed and mzml_passed,
        "mzml_reference_passed": mzml_passed,
        "traces": trace_results,
        "lcd_mzml_comparison": mzml_comparison,
    }
    args.report.parent.mkdir(parents=True, exist_ok=True)
    args.report.write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    max_time = max((float(trace.get("max_time_delta_seconds", 0.0)) for trace in trace_results), default=0.0)
    max_intensity = max((float(trace.get("max_intensity_delta", 0.0)) for trace in trace_results), default=0.0)
    print(
        f"matched={len(common_ids)} passed={len(trace_results) - len(failed)} failed={len(failed)} "
        f"LCD-only={len(report['lcd_only_trace_ids'])} TXT-only={len(report['txt_only_trace_ids'])} "
        f"max-time-delta={max_time:.9f}s max-intensity-delta={max_intensity:.9g}"
    )
    print(f"Report: {args.report}")
    if mzml_comparison:
        print(
            "LCD-to-mzML exact TIC/BPC matches="
            f"{mzml_comparison['exact_match_count']}/{mzml_comparison['reader_trace_count']} "
            f"by type={mzml_comparison['by_type']}"
        )
    if failed:
        print("Failed trace IDs: " + ", ".join(str(trace["id"]) for trace in failed))
    return 0 if report["passed"] else 1


if __name__ == "__main__":
    raise SystemExit(main())
