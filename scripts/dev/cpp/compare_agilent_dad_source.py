#!/usr/bin/env python3
"""Compare public Agilent DAD traces with their native .cd/.cg source records."""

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


def unpack(fmt: str, data: bytes, offset: int) -> tuple[Any, ...]:
    return struct.unpack_from("<" + fmt, data, offset)


def pascal(data: bytes, offset: int) -> tuple[str, int] | None:
    if offset < 0 or offset >= len(data):
        return None
    end = offset + 1 + data[offset]
    if end > len(data):
        return None
    return data[offset + 1 : end].decode("utf-8", errors="replace"), end


def signal_candidate(data: bytes, offset: int, data_size: int) -> bool:
    first = pascal(data, offset)
    if first is None:
        return False
    letter, after_letter = first
    if len(letter) != 1 or not letter.isalnum():
        return False
    second = pascal(data, after_letter)
    if second is None:
        return False
    description, after_description = second
    if not description or after_description + 16 > len(data):
        return False
    record_type, value_offset, _, point_count = unpack("IIII", data, after_description)
    return (
        record_type in (1, 2)
        and value_offset >= 68
        and point_count > 0
        and value_offset + 16 + point_count * 8 <= data_size
    )


def read_descriptor(descriptor: Path, data_file: Path) -> list[dict[str, Any]]:
    data = descriptor.read_bytes()
    data_size = data_file.stat().st_size
    if len(data) < 80 or unpack("H", data, 0)[0] != 0x0200:
        raise ValueError(f"unsupported Agilent channel descriptor: {descriptor}")
    signal_count = unpack("I", data, 76)[0]
    signals: list[dict[str, Any]] = []
    position = 80
    for _ in range(signal_count):
        first = pascal(data, position)
        if first is None:
            break
        letter, after_letter = first
        second = pascal(data, after_letter)
        if second is None:
            break
        description, after_description = second
        if len(letter) != 1 or after_description + 16 > len(data):
            break
        record_type, value_offset, _, point_count = unpack("IIII", data, after_description)
        if (
            record_type not in (1, 2)
            or value_offset < 68
            or point_count <= 0
            or value_offset + 16 + point_count * 8 > data_size
        ):
            break

        fields_end = after_description + 16
        next_position = len(data)
        for candidate_offset in range(fields_end, max(fields_end, len(data) - 2)):
            if signal_candidate(data, candidate_offset, data_size):
                next_position = candidate_offset
                break
        units = ""
        for probe in range(fields_end, next_position):
            text = pascal(data, probe)
            if text is not None:
                value, _ = text
                if 1 <= len(value) <= 8 and all(32 <= ord(char) != 127 for char in value):
                    units = value

        channel_data = data_file.open("rb")
        try:
            channel_data.seek(value_offset)
            block = channel_data.read(16 + point_count * 8)
        finally:
            channel_data.close()
        if len(block) != 16 + point_count * 8:
            raise ValueError(f"truncated Agilent channel block: {data_file} offset={value_offset}")
        first_time, interval = unpack("dd", block, 0)
        values = list(unpack(f"{point_count}d", block, 16))
        wavelength_match = re.search(r"Sig=([0-9]+(?:\.[0-9]+)?)", description)
        wavelength = float(wavelength_match.group(1)) if wavelength_match else None
        absorbance = units == "mAU" or wavelength is not None
        signals.append(
            {
                "id": descriptor.stem + letter,
                "detector": descriptor.stem,
                "channel": letter,
                "description": description,
                "units": units,
                "type": "DAD" if absorbance else "AUX",
                "signal_type": "UV" if absorbance else "AUX",
                "wavelength_nm": wavelength,
                "interval_ms": interval * 60000.0,
                "start_time": first_time * 60.0,
                "end_time": (first_time + (point_count - 1) * interval) * 60.0,
                "time": [(first_time + index * interval) * 60.0 for index in range(point_count)],
                "intensity": values,
            }
        )
        position = next_position
        if position == len(data):
            break
    if len(signals) != signal_count:
        raise ValueError(
            f"{descriptor} declares {signal_count} channel records but {len(signals)} valid records were decoded"
        )
    return signals


def read_scan_summary_signals(scan_file: Path) -> list[dict[str, Any]]:
    if not scan_file.is_file():
        return []
    data = scan_file.read_bytes()
    if len(data) < 92 or unpack("I", data, 0)[0] != 0x101:
        return []
    version = unpack("I", data, 72)[0]
    block_count = unpack("I", data, 76)[0]
    first_record = unpack("I", data, 88)[0]
    record_size = {1: 220, 2: 284}.get(block_count)
    if version != 6 or first_record != 228 or record_size is None:
        return []
    record_bytes = len(data) - first_record
    if record_bytes <= 0 or record_bytes % record_size:
        raise ValueError(f"unsupported MassHunter MSScan.bin record layout: {scan_file}")

    times: list[float] = []
    tic_values: list[float] = []
    bpc_values: list[float] = []
    for offset in range(first_record, len(data), record_size):
        scan_time_minutes = unpack("d", data, offset + 12)[0]
        tic = unpack("d", data, offset + 28)[0]
        base_peak_intensity = unpack("d", data, offset + 44)[0]
        if not all(math.isfinite(value) for value in (scan_time_minutes, tic, base_peak_intensity)):
            raise ValueError(f"non-finite MassHunter scan summary value: {scan_file} offset={offset}")
        times.append(scan_time_minutes * 60.0)
        tic_values.append(tic)
        bpc_values.append(base_peak_intensity)

    signals: list[dict[str, Any]] = []
    for identifier, kind, values in (("TIC", "TIC", tic_values), ("BPC", "BPC", bpc_values)):
        signals.append(
            {
                "id": identifier,
                "detector": "MS",
                "channel": identifier,
                "description": kind,
                "units": "number of detector counts",
                "type": kind,
                "signal_type": "MS",
                "wavelength_nm": None,
                "interval_ms": None,
                "start_time": times[0],
                "end_time": times[-1],
                "time": times,
                "intensity": values,
            }
        )
    return signals


def finite_number(value: Any) -> float | None:
    if value is None:
        return None
    try:
        result = float(value)
    except (TypeError, ValueError):
        return None
    return result if math.isfinite(result) else None


def compare(source: dict[str, Any], public: dict[str, Any]) -> dict[str, Any]:
    issues: list[str] = []
    for source_key, public_key in (
        ("id", "id"),
        ("detector", "detector"),
        ("channel", "channel"),
        ("units", "units"),
        ("type", "chromatogram_type"),
        ("signal_type", "signal_type"),
    ):
        if source.get(source_key) != public.get(public_key):
            issues.append(
                f"{source_key}: source={source.get(source_key)!r}, public={public.get(public_key)!r}"
            )
    for key in ("array_length",):
        if int(public.get(key, -1)) != len(source["time"]):
            issues.append(f"{key}: source={len(source['time'])}, public={public.get(key)!r}")
    for key, tolerance in (
        ("wavelength_nm", 1e-3),
        ("interval_ms", 0.02),
        ("start_time", TIME_TOLERANCE_SECONDS),
        ("end_time", TIME_TOLERANCE_SECONDS),
    ):
        if source.get("type") in ("TIC", "BPC") and key == "interval_ms":
            continue
        expected = source.get(key)
        actual = finite_number(public.get(key))
        if expected is None:
            if actual is not None:
                issues.append(f"{key}: source unavailable, public={actual!r}")
        elif actual is None or abs(actual - expected) > tolerance:
            issues.append(f"{key}: source={expected!r}, public={actual!r}")

    public_points = public.get("points", [])
    if len(public_points) != len(source["time"]):
        issues.append(f"point count: source={len(source['time'])}, public={len(public_points)}")
    maximum_time_delta = 0.0
    maximum_intensity_delta = 0.0
    first_mismatch: int | None = None
    for index, point in enumerate(public_points[: len(source["time"])]):
        actual_time = finite_number(point.get("rt"))
        actual_intensity = finite_number(point.get("intensity"))
        time_delta = math.inf if actual_time is None else abs(actual_time - source["time"][index])
        intensity_delta = (
            math.inf
            if actual_intensity is None
            else abs(actual_intensity - source["intensity"][index])
        )
        maximum_time_delta = max(maximum_time_delta, time_delta)
        maximum_intensity_delta = max(maximum_intensity_delta, intensity_delta)
        intensity_tolerance = max(1e-5, abs(source["intensity"][index]) * 1e-6)
        if (time_delta > TIME_TOLERANCE_SECONDS or intensity_delta > intensity_tolerance) and first_mismatch is None:
            first_mismatch = index
    if first_mismatch is not None:
        issues.append(f"point arrays first differ at point {first_mismatch}")
    return {
        "id": source["id"],
        "source_points": len(source["time"]),
        "public_points": len(public_points),
        "maximum_time_delta_seconds": maximum_time_delta,
        "maximum_intensity_delta": maximum_intensity_delta,
        "issues": issues,
    }


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path, help="Agilent .d acquisition directory")
    parser.add_argument("public_json", type=Path, help="public chromatogram export from test-vendor-readers.ps1")
    parser.add_argument("--output", type=Path, required=True, help="write comparison JSON report")
    args = parser.parse_args()

    try:
        acq = args.source / "AcqData"
        sources: dict[str, dict[str, Any]] = {}
        for descriptor in sorted(acq.glob("*.cd"), key=lambda item: item.name.casefold()):
            data_file = descriptor.with_suffix(".cg")
            if not data_file.is_file():
                continue
            for signal in read_descriptor(descriptor, data_file):
                key = signal["id"].casefold()
                if key in sources:
                    raise ValueError(f"duplicate source chromatogram ID: {signal['id']}")
                sources[key] = signal
        for signal in read_scan_summary_signals(acq / "MSScan.bin"):
            key = signal["id"].casefold()
            if key in sources:
                raise ValueError(f"duplicate source chromatogram ID: {signal['id']}")
            sources[key] = signal

        public_root = json.loads(args.public_json.read_text(encoding="utf-8-sig"))
        public_rows = public_root.get("chromatograms", [])
        public_by_id = {str(row.get("id", "")).casefold(): row for row in public_rows}
        issues: list[str] = []
        if len(public_by_id) != len(public_rows):
            issues.append("public export contains duplicate chromatogram IDs")
        if set(sources) != set(public_by_id):
            issues.append(
                "source/public chromatogram IDs differ: "
                f"source-only={sorted(set(sources) - set(public_by_id))}; "
                f"public-only={sorted(set(public_by_id) - set(sources))}"
            )
        traces = [compare(source, public_by_id[key]) for key, source in sources.items() if key in public_by_id]
        for trace in traces:
            issues.extend(f"{trace['id']}: {issue}" for issue in trace["issues"])
        report = {
            "source_path": str(args.source.resolve()),
            "public_export": str(args.public_json.resolve()),
            "source_trace_count": len(sources),
            "public_trace_count": len(public_rows),
            "source_point_count": sum(len(signal["time"]) for signal in sources.values()),
            "public_point_count": sum(len(row.get("points", [])) for row in public_rows),
            "trace_results": traces,
            "issues": issues,
            "passed": not issues,
        }
        args.output.parent.mkdir(parents=True, exist_ok=True)
        args.output.write_text(json.dumps(report, indent=2, allow_nan=False) + "\n", encoding="utf-8")
        print(json.dumps({key: value for key, value in report.items() if key not in ("trace_results",)}, indent=2))
        return 0 if report["passed"] else 1
    except (OSError, ValueError, json.JSONDecodeError, struct.error) as exc:
        print(f"compare_agilent_dad_source: {exc}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    raise SystemExit(main())
