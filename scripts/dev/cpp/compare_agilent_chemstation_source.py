"""Compare public ChemStation outputs with independently decoded native records."""

from __future__ import annotations

import argparse
import json
import math
import re
import struct
import sys
from pathlib import Path
from typing import Any


TIME_TOLERANCE_SECONDS = 2e-4


def be_i16(data: bytes, offset: int) -> int:
    return struct.unpack_from(">h", data, offset)[0]


def be_u16(data: bytes, offset: int) -> int:
    return struct.unpack_from(">H", data, offset)[0]


def be_i32(data: bytes, offset: int) -> int:
    return struct.unpack_from(">i", data, offset)[0]


def be_f64(data: bytes, offset: int) -> float:
    return struct.unpack_from(">d", data, offset)[0]


def le_u16(data: bytes, offset: int) -> int:
    return struct.unpack_from("<H", data, offset)[0]


def le_i32(data: bytes, offset: int) -> int:
    return struct.unpack_from("<i", data, offset)[0]


def le_f64(data: bytes, offset: int) -> float:
    return struct.unpack_from("<d", data, offset)[0]


def pascal_ascii(data: bytes, offset: int) -> str:
    if offset >= len(data):
        return ""
    length = data[offset]
    return data[offset + 1 : offset + 1 + length].decode("ascii", errors="replace")


def pascal_utf16le(data: bytes, offset: int) -> str:
    if offset >= len(data):
        return ""
    length = data[offset]
    end = offset + 1 + 2 * length
    if end > len(data):
        return ""
    return data[offset + 1 : end].decode("utf-16le", errors="replace")


def read_fixed_text(data: bytes, offset: int, length: int, skip_extra: bool) -> tuple[str, int]:
    end = offset + length
    if end + int(skip_extra) > len(data):
        raise ValueError("truncated ChemStation MS header field")
    value = data[offset:end].split(b"\0", 1)[0].decode("ascii", errors="replace").rstrip(" \t")
    return value, end + int(skip_extra)


def decode_ms(path: Path) -> dict[str, Any]:
    data = path.read_bytes()
    if len(data) < 300:
        raise ValueError(f"ChemStation MS file is too short: {path}")
    cursor = 1
    for length, skip in ((3, True), (19, True), (61, True), (61, True), (29, True), (29, True), (9, True), (9, True), (19, False)):
        _, cursor = read_fixed_text(data, cursor, length, skip)
    file_type = be_i32(data, cursor)
    cursor += 4 + 8
    directory_words = be_i32(data, cursor)
    cursor += 4 + 12 + 2
    record_count = be_i32(data, cursor)
    retention_start_ms = be_i32(data, cursor + 4)
    retention_end_ms = be_i32(data, cursor + 8)
    if file_type < -1 or directory_words <= 0 or record_count < 0:
        raise ValueError(f"invalid ChemStation MS header in {path}")
    directory_offset = (directory_words - 1) * 2
    if directory_offset + record_count * 12 > len(data):
        raise ValueError(f"ChemStation MS index exceeds file bounds: {path}")

    scans: list[dict[str, Any]] = []
    for index in range(record_count):
        entry = directory_offset + index * 12
        offset_words, directory_rt_ms, _ = struct.unpack_from(">iii", data, entry)
        if offset_words <= 0:
            raise ValueError(f"invalid scan offset at index {index} in {path}")
        record_offset = (offset_words - 1) * 2
        if record_offset + 18 > len(data):
            raise ValueError(f"truncated scan record at index {index} in {path}")
        words = be_i16(data, record_offset)
        rt_ms = be_i32(data, record_offset + 2)
        peak_count = be_i16(data, record_offset + 12)
        if words <= 0 or peak_count < 0 or record_offset + words * 2 > len(data):
            raise ValueError(f"invalid scan record at index {index} in {path}")
        if record_offset + 18 + peak_count * 4 > len(data):
            raise ValueError(f"truncated scan peaks at index {index} in {path}")
        points: list[tuple[float, int]] = []
        point_offset = record_offset + 18
        for _ in range(peak_count):
            mz = be_u16(data, point_offset) / 20.0
            abundance_word = be_u16(data, point_offset + 2)
            scale = data[point_offset + 2] >> 6
            intensity = (abundance_word & 0x3FFF) * (1 << (3 * scale))
            points.append((mz, intensity))
            point_offset += 4
        points.sort()
        scans.append(
            {
                "index": index,
                "scan": index + 1,
                "rt": rt_ms / 1000.0,
                "directory_rt": directory_rt_ms / 1000.0,
                "mz": [point[0] for point in points],
                "intensity": [point[1] for point in points],
            }
        )
    return {
        "file": path.name,
        "record_count": record_count,
        "retention_start": retention_start_ms / 1000.0,
        "retention_end": retention_end_ms / 1000.0,
        "scans": scans,
    }


def source_ms_files(directory: Path) -> list[Path]:
    return sorted(
        (path for path in directory.iterdir() if path.is_file() and path.suffix.casefold() == ".ms"),
        key=lambda path: path.name.casefold(),
    )


def decode_ch(path: Path) -> list[dict[str, Any]]:
    data = path.read_bytes()
    if pascal_ascii(data, 0) != "130":
        raise ValueError(f"unsupported ChemStation .CH version: {path}")
    body_offset = 0x1800
    if len(data) <= body_offset:
        raise ValueError(f"ChemStation .CH file has no signal body: {path}")
    scale = be_f64(data, 0x127C)
    start_ms = be_i32(data, 0x11A)
    end_ms = be_i32(data, 0x11E)
    values: list[int] = []
    cursor = body_offset
    while cursor + 2 <= len(data) and data[cursor] == 16 and data[cursor + 1] != 0:
        count = data[cursor + 1]
        cursor += 2
        for _ in range(count):
            delta = be_i16(data, cursor)
            cursor += 2
            if delta == -32768:
                if cursor + 4 > len(data):
                    raise ValueError(f"truncated .CH absolute-value escape: {path}")
                values.append(be_i32(data, cursor))
                cursor += 4
            else:
                values.append((values[-1] if values else 0) + delta)
    if not values:
        raise ValueError(f"ChemStation .CH contains no decoded signal points: {path}")
    step_ms = (end_ms - start_ms) / (len(values) - 1) if len(values) > 1 else 0.0
    signal = pascal_utf16le(data, 0x1075)
    wavelength_match = re.search(r"Sig=([0-9]+(?:\.[0-9]+)?)", signal)
    wavelength = float(wavelength_match.group(1)) if wavelength_match else None
    return [
        {
            "id": path.name,
            "detector": "UV",
            "channel": path.name,
            "signal_type": "UV",
            "chromatogram_type": "UV",
            "units": pascal_utf16le(data, 0x104C),
            "wavelength_nm": wavelength,
            "interval_ms": step_ms,
            "start_time": start_ms / 1000.0,
            "end_time": end_ms / 1000.0,
            "time": [(start_ms + i * step_ms) / 1000.0 for i in range(len(values))],
            "intensity": [value * scale for value in values],
        }
    ]


def decode_uv(path: Path) -> list[dict[str, Any]]:
    data = path.read_bytes()
    if pascal_ascii(data, 0) != "131":
        raise ValueError(f"unsupported ChemStation .UV version: {path}")
    scale = be_f64(data, 0x0C0D)
    time_count = be_i32(data, 0x116)
    if time_count <= 0:
        return []
    cursor = 0x1000
    times: list[float] = []
    rows: list[list[float]] = []
    wavelengths: list[float] = []
    for _ in range(time_count):
        if cursor + 22 > len(data):
            raise ValueError(f"truncated ChemStation .UV segment header: {path}")
        label = le_u16(data, cursor)
        segment_length = le_u16(data, cursor + 2)
        time_ms = le_i32(data, cursor + 4)
        low = le_u16(data, cursor + 8)
        high = le_u16(data, cursor + 10)
        step = le_u16(data, cursor + 12)
        if step == 0 or high < low:
            raise ValueError(f"invalid ChemStation .UV wavelength grid: {path}")
        channel_count = (high - low) // step + 1
        if not wavelengths:
            wavelengths = [(low + channel * step) / 20.0 for channel in range(channel_count)]
        if len(wavelengths) != channel_count:
            raise ValueError(f"ChemStation .UV wavelength grid changes between segments: {path}")
        body = cursor + 22
        if label == 70:
            row = [le_f64(data, body + channel * 8) * scale for channel in range(channel_count)]
        else:
            row = []
            accumulated = 0
            position = body
            for _channel in range(channel_count):
                delta = struct.unpack_from("<h", data, position)[0]
                position += 2
                if delta == -32768:
                    accumulated = le_i32(data, position)
                    position += 4
                else:
                    accumulated += delta
                row.append(accumulated * scale)
        times.append(time_ms / 1000.0)
        rows.append(row)
        cursor += segment_length if segment_length > 0 else 22
    units = pascal_utf16le(data, 0x0C15)
    traces: list[dict[str, Any]] = []
    for channel, wavelength in enumerate(wavelengths):
        # C++ std::to_string(float) uses six digits after the decimal point.
        wavelength_id = f"{wavelength:.6f}"
        traces.append(
            {
                "id": f"{path.name}:{wavelength_id}",
                "detector": "UV",
                "channel": path.name,
                "signal_type": "UV",
                "chromatogram_type": "UV",
                "units": units,
                "wavelength_nm": wavelength,
                "interval_ms": (times[1] - times[0]) * 1000.0 if len(times) > 1 else 0.0,
                "start_time": times[0] if times else 0.0,
                "end_time": times[-1] if times else 0.0,
                "time": times,
                "intensity": [row[channel] for row in rows],
            }
        )
    return traces


def finite_number(value: Any) -> float | None:
    try:
        number = float(value)
    except (TypeError, ValueError):
        return None
    return number if math.isfinite(number) else None


def append_issue(issues: list[str], message: str) -> None:
    if len(issues) < 100:
        issues.append(message)
    elif len(issues) == 100:
        issues.append("additional mismatches omitted after 100 details")


def json_safe(value: Any) -> Any:
    if isinstance(value, float) and not math.isfinite(value):
        return None
    if isinstance(value, dict):
        return {key: json_safe(item) for key, item in value.items()}
    if isinstance(value, list):
        return [json_safe(item) for item in value]
    return value


def compare_number(actual: Any, expected: float, tolerance: float, label: str, issues: list[str]) -> float:
    value = finite_number(actual)
    if value is None:
        append_issue(issues, f"{label}: public value is missing or non-finite")
        return math.inf
    delta = abs(value - expected)
    if delta > tolerance:
        append_issue(issues, f"{label}: source={expected:.12g}, public={value:.12g}, delta={delta:.6g}")
    return delta


def compare_spectrum_stream(source: dict[str, Any], public: dict[str, Any]) -> dict[str, Any]:
    issues: list[str] = []
    summary_rows = public.get("summary", [])
    if len(summary_rows) != 1:
        issues.append(f"expected one selected public summary row, found {len(summary_rows)}")
    else:
        summary = summary_rows[0]
        if int(summary.get("number_spectra", -1)) != source["record_count"]:
            issues.append(
                f"summary spectrum count: source={source['record_count']}, "
                f"public={summary.get('number_spectra')}"
            )
        compare_number(summary.get("start_rt"), source["retention_start"], TIME_TOLERANCE_SECONDS,
                       "summary start RT", issues)
        compare_number(summary.get("end_rt"), source["retention_end"], TIME_TOLERANCE_SECONDS,
                       "summary end RT", issues)

    public_headers = public.get("selected_spectrum_headers", [])
    headers_by_index = {int(row["index"]): row for row in public_headers}
    if len(headers_by_index) != len(public_headers):
        issues.append("public spectrum headers contain duplicate indices")
    source_indices = {scan["index"] for scan in source["scans"]}
    if source_indices != set(headers_by_index):
        issues.append(
            "spectrum index sets differ: "
            f"source-only={sorted(source_indices - set(headers_by_index))}, "
            f"public-only={sorted(set(headers_by_index) - source_indices)}"
        )
    public_arrays = public.get("spectra_points", {})
    matched_scans = 0
    compared_points = 0
    max_rt_delta = 0.0
    max_mz_delta = 0.0
    max_intensity_delta = 0.0
    for scan in source["scans"]:
        index = scan["index"]
        header = headers_by_index.get(index)
        if header is None:
            continue
        matched_scans += 1
        if int(header.get("scan", -1)) != scan["scan"]:
            issues.append(f"scan {index}: source scan={scan['scan']}, public scan={header.get('scan')}")
        if int(header.get("array_length", -1)) != len(scan["mz"]):
            issues.append(f"scan {index}: source point count={len(scan['mz'])}, public header={header.get('array_length')}")
        max_rt_delta = max(max_rt_delta, compare_number(header.get("rt"), scan["rt"], TIME_TOLERANCE_SECONDS, f"scan {index} RT", issues))
        if scan["mz"]:
            compare_number(header.get("lowmz"), scan["mz"][0], 1e-4, f"scan {index} low m/z", issues)
            compare_number(header.get("highmz"), scan["mz"][-1], 1e-4, f"scan {index} high m/z", issues)
        tic = sum(scan["intensity"])
        max_intensity = max(scan["intensity"], default=0)
        base_index = scan["intensity"].index(max_intensity) if scan["intensity"] else -1
        for key, expected in (("tic", tic), ("bpint", max_intensity)):
            tolerance = max(0.5, abs(expected) * 2e-7)
            delta = compare_number(header.get(key), expected, tolerance, f"scan {index} {key}", issues)
            max_intensity_delta = max(max_intensity_delta, delta)
        if base_index >= 0:
            compare_number(header.get("bpmz"), scan["mz"][base_index], 1e-4, f"scan {index} bpmz", issues)
        actual_points = public_arrays.get(str(index), [])
        if len(actual_points) != len(scan["mz"]):
            issues.append(f"scan {index}: source array length={len(scan['mz'])}, public array length={len(actual_points)}")
            continue
        for point_index, (expected_mz, expected_intensity, actual) in enumerate(
            zip(scan["mz"], scan["intensity"], actual_points, strict=True)
        ):
            mz_delta = compare_number(actual.get("mz"), expected_mz, 1e-4, f"scan {index} point {point_index} m/z", issues)
            intensity_delta = compare_number(
                actual.get("intensity"), expected_intensity, max(0.5, abs(expected_intensity) * 2e-7),
                f"scan {index} point {point_index} intensity", issues,
            )
            max_mz_delta = max(max_mz_delta, mz_delta)
            max_intensity_delta = max(max_intensity_delta, intensity_delta)
        compared_points += len(scan["mz"])
    return {
        "source_file": source["file"],
        "source_scans": source["record_count"],
        "matched_public_scans": matched_scans,
        "compared_points": compared_points,
        "maximum_rt_delta_seconds": max_rt_delta,
        "maximum_mz_delta": max_mz_delta,
        "maximum_intensity_delta": max_intensity_delta,
        "issues": issues,
    }


def compare_chromatograms(source_traces: list[dict[str, Any]], public_path: Path) -> dict[str, Any]:
    public_root = json.loads(public_path.read_text(encoding="utf-8-sig"))
    public_rows = public_root.get("chromatograms", [])
    source_by_id = {trace["id"].casefold(): trace for trace in source_traces}
    public_by_id = {str(trace.get("id", "")).casefold(): trace for trace in public_rows}
    issues: list[str] = []
    if len(source_by_id) != len(source_traces):
        issues.append("source decoder produced duplicate chromatogram IDs")
    if len(public_by_id) != len(public_rows):
        issues.append("public export contains duplicate chromatogram IDs")
    if set(source_by_id) != set(public_by_id):
        issues.append(
            "chromatogram ID sets differ: "
            f"source-only={sorted(set(source_by_id) - set(public_by_id))}; "
            f"public-only={sorted(set(public_by_id) - set(source_by_id))}"
        )
    compared_points = 0
    max_time_delta = 0.0
    max_intensity_delta = 0.0
    trace_results: list[dict[str, Any]] = []
    for key, source in source_by_id.items():
        public = public_by_id.get(key)
        if public is None:
            continue
        trace_issues: list[str] = []
        trace_time_deltas: list[float] = []
        for field in ("detector", "channel", "units", "signal_type", "chromatogram_type"):
            if source[field] != public.get(field):
                trace_issues.append(f"{field}: source={source[field]!r}, public={public.get(field)!r}")
        if int(public.get("array_length", -1)) != len(source["time"]):
            trace_issues.append(f"header point count: source={len(source['time'])}, public={public.get('array_length')}")
        for field, tolerance in (("wavelength_nm", 1e-3), ("interval_ms", 0.05), ("start_time", TIME_TOLERANCE_SECONDS), ("end_time", TIME_TOLERANCE_SECONDS)):
            expected = source[field]
            actual = finite_number(public.get(field))
            if expected is None:
                if actual is not None:
                    trace_issues.append(f"{field}: source unavailable, public={actual}")
            elif actual is None or abs(actual - expected) > tolerance:
                trace_issues.append(f"{field}: source={expected!r}, public={actual!r}")
        points = public.get("points", [])
        if len(points) != len(source["time"]):
            trace_issues.append(f"point array length: source={len(source['time'])}, public={len(points)}")
        for point_index, (expected_time, expected_intensity, actual) in enumerate(
            zip(source["time"], source["intensity"], points)
        ):
            time_delta = compare_number(actual.get("rt"), expected_time, TIME_TOLERANCE_SECONDS,
                                        f"{source['id']} point {point_index} time", trace_issues)
            intensity_delta = compare_number(actual.get("intensity"), expected_intensity,
                                             max(1e-4, abs(expected_intensity) * 1e-6),
                                             f"{source['id']} point {point_index} intensity", trace_issues)
            max_time_delta = max(max_time_delta, time_delta)
            max_intensity_delta = max(max_intensity_delta, intensity_delta)
            trace_time_deltas.append(time_delta)
        compared_points += min(len(source["time"]), len(points))
        issues.extend(f"{source['id']}: {issue}" for issue in trace_issues)
        trace_results.append(
            {
                "id": source["id"],
                "source_points": len(source["time"]),
                "public_points": len(points),
                "maximum_time_delta_seconds": max(trace_time_deltas, default=0.0),
                "issues": trace_issues,
            }
        )
    return {
        "source_trace_count": len(source_traces),
        "public_trace_count": len(public_rows),
        "compared_points": compared_points,
        "maximum_time_delta_seconds": max_time_delta,
        "maximum_intensity_delta": max_intensity_delta,
        "trace_results": trace_results,
        "issues": issues,
    }


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source_directory", type=Path, help="ChemStation .D directory")
    parser.add_argument("public_chromatograms", type=Path, help="public chromatogram export for that analysis")
    parser.add_argument("--public-spectra", type=Path, help="public spectrum export for one selected MS stream")
    parser.add_argument("--output", type=Path, required=True, help="write JSON comparison report")
    args = parser.parse_args()
    try:
        analysis = ""
        spectra_result: dict[str, Any] = {
            "source_file": None,
            "source_scans": 0,
            "matched_public_scans": 0,
            "compared_points": 0,
            "maximum_rt_delta_seconds": 0.0,
            "maximum_mz_delta": 0.0,
            "maximum_intensity_delta": 0.0,
            "issues": [],
        }
        if args.public_spectra is not None:
            spectra_export = json.loads(args.public_spectra.read_text(encoding="utf-8-sig"))
            analysis = str(spectra_export.get("analysis", ""))
            selected_name = analysis.rsplit("_", 1)[-1]
            source_ms_path = next(
                (path for path in source_ms_files(args.source_directory)
                 if path.stem.casefold() == selected_name.casefold()),
                None,
            )
            if source_ms_path is None:
                raise ValueError(f"analysis {analysis!r} does not map to an MS source file in {args.source_directory}")
            source_spectra = decode_ms(source_ms_path)
            spectra_result = compare_spectrum_stream(source_spectra, spectra_export)
        elif source_ms_files(args.source_directory):
            raise ValueError("a ChemStation MS source stream exists; provide --public-spectra to verify it")
        source_traces: list[dict[str, Any]] = []
        for path in sorted(args.source_directory.iterdir(), key=lambda item: item.name.casefold()):
            if not path.is_file():
                continue
            if path.suffix.casefold() == ".ch":
                source_traces.extend(decode_ch(path))
            elif path.suffix.casefold() == ".uv":
                source_traces.extend(decode_uv(path))
        chromatogram_result = compare_chromatograms(source_traces, args.public_chromatograms)
        issues = spectra_result["issues"] + chromatogram_result["issues"]
        report = {
            "source_directory": str(args.source_directory.resolve()),
            "analysis": analysis,
            "source_spectra": spectra_result,
            "source_chromatograms": chromatogram_result,
            "issues": issues,
            "passed": not issues,
        }
        args.output.parent.mkdir(parents=True, exist_ok=True)
        args.output.write_text(json.dumps(json_safe(report), indent=2, allow_nan=False) + "\n", encoding="utf-8")
        print(json.dumps({key: value for key, value in report.items() if key not in ("source_spectra", "source_chromatograms")}, indent=2))
        print(json.dumps({"source_spectra": spectra_result, "source_chromatograms": {key: value for key, value in chromatogram_result.items() if key != "trace_results"}}, indent=2))
        return 0 if report["passed"] else 1
    except (OSError, TypeError, ValueError, struct.error, json.JSONDecodeError) as exc:
        print(f"compare_agilent_chemstation_source: {exc}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    raise SystemExit(main())
