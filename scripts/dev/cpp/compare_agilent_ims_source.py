"""Compare public Agilent IMS profile arrays with decoded native profile blocks."""

from __future__ import annotations

import argparse
from bisect import bisect_left
import json
import math
import struct
import sys
import xml.etree.ElementTree as ET
from pathlib import Path
from typing import Any


SCAN_HEADER_SIZE = 92
SCAN_RECORD_SIZE = 106
FRAME_HEADER_SIZE = 76
FRAME_RECORD_SIZE = 130
RT_MATCH_TOLERANCE_SECONDS = 1e-4
MOBILITY_MATCH_TOLERANCE_MS = 1e-4


def unpack_from(fmt: str, data: bytes, offset: int) -> Any:
    size = struct.calcsize(fmt)
    if offset < 0 or offset + size > len(data):
        raise ValueError(f"binary field {fmt!r} at offset {offset} is outside its buffer")
    return struct.unpack_from(fmt, data, offset)[0]


def f32(value: float) -> float:
    return struct.unpack("<f", struct.pack("<f", value))[0]


def parse_xml(path: Path) -> ET.Element:
    try:
        return ET.parse(path).getroot()
    except (OSError, ET.ParseError) as exc:
        raise ValueError(f"cannot parse {path}: {exc}") from exc


def load_frame_methods(path: Path) -> tuple[dict[int, dict[str, float | int]], dict[int, int]]:
    root = parse_xml(path / "AcqData" / "IMSFrameMeth.xml")
    methods: dict[int, dict[str, float | int]] = {}
    polarities: dict[int, int] = {}
    for node in root.findall("./FrameMethod"):
        method_id = int(node.attrib["FrameMethId"])
        methods[method_id] = {
            "default_calibration_id": int(node.findtext("DefMassCalId", "0")),
            "mass_bin_period": float(node.findtext("FrameMsXPeriod", "nan")),
            "minimum_mass_bin": int(node.findtext("MinMsBin", "0")),
            "maximum_mass_bin": int(node.findtext("MaxMsBin", "0")),
            "drift_period_ms": float(node.findtext("FrameDtPeriod", "nan")),
        }
        source_polarity = int(node.findtext("IonPolarity", "-1"))
        polarities[method_id] = 1 if source_polarity == 0 else (-1 if source_polarity == 1 else 0)
    if not methods:
        raise ValueError("IMSFrameMeth.xml contains no frame methods")
    return methods, polarities


def load_default_calibrations(path: Path) -> dict[int, dict[str, Any]]:
    root = parse_xml(path / "AcqData" / "DefaultMassCal.xml")
    calibrations: dict[int, dict[str, Any]] = {}
    for node in root.findall("./DefaultCalibrations/DefaultCalibration"):
        calibration_id = int(node.attrib["DefaultCalibrationID"])
        calibration: dict[str, Any] = {"use_flags": 0, "coefficients": []}
        saw_traditional = False
        saw_polynomial = False
        for step in node.findall("./Step"):
            formula = step.findtext("CalibrationFormula", "")
            values = [float(value.text or "nan") for value in step.findall("./Values/Value")]
            if formula == "Traditional":
                if len(values) < 2:
                    raise ValueError(f"default calibration {calibration_id} lacks traditional values")
                calibration["coeff"], calibration["base"] = values[:2]
                saw_traditional = True
            elif formula == "Polynomial":
                if len(values) < 2:
                    raise ValueError(f"default calibration {calibration_id} lacks polynomial values")
                calibration["left"], calibration["right"] = values[:2]
                calibration["coefficients"] = values[2:]
                calibration["use_flags"] = int(step.findtext("ValueUseFlags", "0"))
                saw_polynomial = True
        if not saw_traditional or not saw_polynomial:
            raise ValueError(f"default calibration {calibration_id} is incomplete")
        calibrations[calibration_id] = calibration
    if not calibrations:
        raise ValueError("DefaultMassCal.xml contains no calibrations")
    return calibrations


def read_frames(path: Path) -> dict[int, dict[str, Any]]:
    data = (path / "AcqData" / "IMSFrame.bin").read_bytes()
    if len(data) < FRAME_HEADER_SIZE or (len(data) - FRAME_HEADER_SIZE) % FRAME_RECORD_SIZE:
        raise ValueError("IMSFrame.bin has an unsupported record layout")
    frames: dict[int, dict[str, Any]] = {}
    for offset in range(FRAME_HEADER_SIZE, len(data), FRAME_RECORD_SIZE):
        frame_id = unpack_from("<h", data, offset)
        frames[frame_id] = {
            "method_id": unpack_from("<h", data, offset + 2),
            "frag_class": unpack_from("<h", data, offset + 18),
            "frag_energy": unpack_from("<f", data, offset + 20),
            "scan_time_minutes": unpack_from("<d", data, offset + 38),
            "mass_cal_offset": unpack_from("<Q", data, offset + 120),
        }
    if not frames:
        raise ValueError("IMSFrame.bin contains no frame records")
    return frames


def read_scan_record(stream: Any, index: int, header_size: int, file_size: int) -> dict[str, Any]:
    offset = header_size + index * SCAN_RECORD_SIZE
    if offset < header_size or offset + SCAN_RECORD_SIZE > file_size:
        raise ValueError(f"spectrum index {index} is outside MSScan.bin")
    stream.seek(offset)
    data = stream.read(SCAN_RECORD_SIZE)
    if len(data) != SCAN_RECORD_SIZE:
        raise ValueError(f"MSScan.bin row {index} is truncated")
    return {
        "scan_id": unpack_from("<I", data, 0),
        "frame_id": unpack_from("<h", data, 4),
        "drift_bin": unpack_from("<h", data, 16),
        "tic": unpack_from("<d", data, 26),
        "base_peak_abundance": unpack_from("<d", data, 34),
        "base_peak_mz": unpack_from("<d", data, 42),
        "profile_format_id": unpack_from("<h", data, 50),
        "profile_byte_count": unpack_from("<I", data, 52),
        "profile_offset": unpack_from("<Q", data, 56),
        "profile_point_count": unpack_from("<I", data, 64),
    }


def read_mass_calibration(path: Path, frame: dict[str, Any], method: dict[str, Any], default_calibrations: dict[int, dict[str, Any]]) -> tuple[dict[str, Any], dict[str, Any]]:
    default_id = int(method["default_calibration_id"])
    if default_id not in default_calibrations:
        raise ValueError(f"frame method refers to missing default calibration {default_id}")
    calibration = dict(default_calibrations[default_id])
    source = {"kind": "default", "default_calibration_id": default_id, "offset": 0}
    offset = int(frame["mass_cal_offset"])
    if offset:
        data_path = path / "AcqData" / "MSMassCal.bin"
        with data_path.open("rb") as stream:
            stream.seek(offset)
            count_bytes = stream.read(4)
            if len(count_bytes) != 4:
                raise ValueError(f"MSMassCal.bin calibration at {offset} is truncated")
            count = struct.unpack("<I", count_bytes)[0]
            if count < 4 or count > 16:
                raise ValueError(f"MSMassCal.bin calibration at {offset} has invalid value count {count}")
            packed_values = stream.read(count * 8)
            if len(packed_values) != count * 8:
                raise ValueError(f"MSMassCal.bin calibration at {offset} is truncated")
        values = list(struct.unpack(f"<{count}d", packed_values))
        calibration.update(
            coeff=values[0],
            base=values[1],
            left=values[2],
            right=values[3],
            coefficients=values[4:],
        )
        source = {"kind": "frame", "default_calibration_id": default_id, "offset": offset, "value_count": count}
    return calibration, source


def calibrate(calibration: dict[str, Any], tof: float) -> float:
    clipped = min(float(calibration["right"]), max(float(calibration["left"]), tof))
    mz = (float(calibration["coeff"]) * (tof - float(calibration["base"]))) ** 2
    flags = int(calibration["use_flags"])
    if flags == 0:
        return mz
    coefficients = calibration["coefficients"]
    coefficient_index = flags.bit_count()
    correction = 0.0
    for order in range(flags.bit_length() - 1, -1, -1):
        term = 0.0
        if flags & (1 << order):
            coefficient_index -= 1
            term = float(coefficients[coefficient_index])
        correction = correction * clipped + term
    return mz - correction


def decode_profile(path: Path, record: dict[str, Any], calibration: dict[str, Any]) -> tuple[list[float], list[int]]:
    profile_path = path / "AcqData" / "MSProfile.bin"
    offset = int(record["profile_offset"])
    byte_count = int(record["profile_byte_count"])
    with profile_path.open("rb") as stream:
        stream.seek(0, 2)
        file_size = stream.tell()
        if offset < 0 or byte_count < 24 or offset + byte_count > file_size:
            raise ValueError("scan profile block is outside MSProfile.bin")
        stream.seek(offset)
        block = stream.read(byte_count)
    point_count = int(record["profile_point_count"])
    marker = unpack_from("<I", block, 16)
    if marker >> 24 != 0x90 or marker & 0x00FFFFFF != point_count:
        raise ValueError("profile block does not have the validated IMS RLE marker/count")
    initial = unpack_from("<i", block, 20)
    if initial > 0:
        raise ValueError("profile block has a positive leading-zero count")
    intensities = [0] * point_count
    output = -initial
    cursor = 24
    width = 4
    formats = {1: "<b", 2: "<h", 4: "<i"}
    while cursor < len(block):
        fmt = formats[width]
        value = unpack_from(fmt, block, cursor)
        cursor += width
        if value >= 0:
            if output >= point_count:
                raise ValueError("profile RLE data exceeds its declared point count")
            intensities[output] = value
            output += 1
            continue
        encoded = -value
        zero_count, width_flag = divmod(encoded, 4)
        next_width = {1: 1, 2: 2, 3: 4}.get(width_flag)
        if next_width is None:
            raise ValueError("profile RLE token has an invalid value-width flag")
        if zero_count > point_count - output:
            raise ValueError("profile RLE zero run exceeds its declared point count")
        output += zero_count
        width = next_width
    if output > point_count:
        raise ValueError("profile RLE output exceeds its declared point count")
    start = unpack_from("<d", block, 0)
    step = unpack_from("<d", block, 8)
    mz = [f32(calibrate(calibration, start + (index - 1) * step)) for index in range(point_count)]
    return mz, intensities


def finite_number(value: Any) -> float | None:
    try:
        number = float(value)
    except (TypeError, ValueError):
        return None
    return number if math.isfinite(number) else None


def add_issue(issues: list[str], message: str) -> None:
    if len(issues) < 100:
        issues.append(message)
    elif len(issues) == 100:
        issues.append("additional issues omitted after 100 details")


def numbers_match(left: Any, right: Any, tolerance: float) -> bool:
    a, b = finite_number(left), finite_number(right)
    if a is None or b is None:
        return a is None and b is None
    return abs(a - b) <= tolerance


def compare_mzml_headers(reference: dict[str, Any], public: dict[str, Any]) -> dict[str, Any]:
    reference_rows = reference.get("spectra", [])
    public_rows = public.get("spectra_headers", [])
    issues: list[str] = []
    if not public_rows:
        issues.append("public export has no full spectrum header list for mzML crosswalk")
    native_rows: list[tuple[float, dict[str, Any]]] = []
    for row in public_rows:
        rt = finite_number(row.get("rt"))
        if rt is None:
            add_issue(issues, f"public raw spectrum index {row.get('index')} has no finite RT")
            continue
        native_rows.append((rt, row))
    native_rows.sort(key=lambda item: (item[0], int(item[1].get("index", -1))))
    native_times = [item[0] for item in native_rows]
    used_indices: set[int] = set()
    matched = 0
    maximum_rt_delta = 0.0
    maximum_mobility_delta = 0.0
    level_mismatches = 0
    polarity_mismatches = 0
    collision_energy_mismatches = 0
    point_count_mismatches = 0
    maximum_tic_delta = 0.0
    for row in reference_rows:
        reference_rt = finite_number(row.get("rt_seconds"))
        reference_mobility = finite_number(row.get("mobility"))
        if reference_rt is None:
            add_issue(issues, f"mzML spectrum index {row.get('index')} has no finite RT")
            continue
        begin = bisect_left(native_times, reference_rt - RT_MATCH_TOLERANCE_SECONDS)
        candidates: list[dict[str, Any]] = []
        for raw_rt, raw_row in native_rows[begin:]:
            if raw_rt > reference_rt + RT_MATCH_TOLERANCE_SECONDS:
                break
            raw_mobility = finite_number(raw_row.get("mobility"))
            if reference_mobility is None:
                if raw_mobility is None:
                    candidates.append(raw_row)
            elif raw_mobility is not None and abs(raw_mobility - reference_mobility) <= MOBILITY_MATCH_TOLERANCE_MS:
                candidates.append(raw_row)
        if len(candidates) != 1:
            add_issue(issues, f"mzML spectrum index {row.get('index')} has {len(candidates)} raw RT/mobility matches")
            continue
        raw_row = candidates[0]
        raw_index = int(raw_row["index"])
        if raw_index in used_indices:
            add_issue(issues, f"multiple mzML rows crosswalk to raw spectrum index {raw_index}")
            continue
        used_indices.add(raw_index)
        matched += 1
        rt_delta = abs(float(raw_row["rt"]) - reference_rt)
        maximum_rt_delta = max(maximum_rt_delta, rt_delta)
        raw_mobility = finite_number(raw_row.get("mobility"))
        if reference_mobility is not None and raw_mobility is not None:
            maximum_mobility_delta = max(maximum_mobility_delta, abs(raw_mobility - reference_mobility))
        if int(raw_row.get("level", -1)) != int(float(row.get("level", -1))):
            level_mismatches += 1
        if int(raw_row.get("polarity", 0)) != int(row.get("polarity", 0)):
            polarity_mismatches += 1
        if not numbers_match(raw_row.get("activation_ce"), row.get("collision_energy"), 1e-4):
            collision_energy_mismatches += 1
        if int(raw_row.get("array_length", -1)) != int(row.get("array_length", -1)):
            point_count_mismatches += 1
        native_tic = finite_number(raw_row.get("tic"))
        reference_tic = finite_number(row.get("tic"))
        if native_tic is not None and reference_tic is not None:
            maximum_tic_delta = max(maximum_tic_delta, abs(native_tic - reference_tic))

    raw_only = len(public_rows) - len(used_indices)
    if matched != len(reference_rows):
        add_issue(issues, f"only {matched} of {len(reference_rows)} mzML spectra crosswalk to a unique raw row")
    if level_mismatches:
        add_issue(issues, f"{level_mismatches} matched rows have different MS levels")
    if polarity_mismatches:
        add_issue(issues, f"{polarity_mismatches} matched rows have different polarities")
    if collision_energy_mismatches:
        add_issue(issues, f"{collision_energy_mismatches} matched rows have different collision-energy availability/values")
    return {
        "passed": not issues,
        "reference_spectra": len(reference_rows),
        "public_raw_spectra": len(public_rows),
        "uniquely_matched_spectra": matched,
        "mzml_rows_without_unique_match": len(reference_rows) - matched,
        "raw_only_rows": raw_only,
        "maximum_rt_delta_seconds": maximum_rt_delta,
        "maximum_mobility_delta_ms": maximum_mobility_delta,
        "level_mismatches": level_mismatches,
        "polarity_mismatches": polarity_mismatches,
        "collision_energy_mismatches": collision_energy_mismatches,
        "profile_point_count_mismatches": point_count_mismatches,
        "maximum_tic_delta": maximum_tic_delta,
        "arrays_compared": False,
        "array_note": "mzML and native profile point arrays are not compared across these representations",
        "rt_tolerance_seconds": RT_MATCH_TOLERANCE_SECONDS,
        "mobility_tolerance_ms": MOBILITY_MATCH_TOLERANCE_MS,
        "issues": issues,
    }


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source_directory", type=Path, help="Agilent IMS .d acquisition directory")
    parser.add_argument("public_spectra", type=Path, help="selected spectrum export from the public reader")
    parser.add_argument("--mzml-reference", type=Path, help="decoded reference JSON from reader_mzml_reference.py")
    parser.add_argument("--output", type=Path, required=True, help="write comparison report JSON")
    args = parser.parse_args()

    try:
        path = args.source_directory
        public = json.loads(args.public_spectra.read_text(encoding="utf-8-sig"))
        methods, polarities = load_frame_methods(path)
        default_calibrations = load_default_calibrations(path)
        frames = read_frames(path)
        scan_path = path / "AcqData" / "MSScan.bin"
        with scan_path.open("rb") as stream:
            header = stream.read(SCAN_HEADER_SIZE)
            if len(header) != SCAN_HEADER_SIZE or unpack_from("<I", header, 0) != 257:
                raise ValueError("MSScan.bin does not have the supported IMS version-5 header")
            header_size = unpack_from("<I", header, 88)
            stream.seek(0, 2)
            scan_file_size = stream.tell()
            if header_size < SCAN_HEADER_SIZE or (scan_file_size - header_size) % SCAN_RECORD_SIZE:
                raise ValueError("MSScan.bin has an unsupported IMS record layout")
            source_scan_count = (scan_file_size - header_size) // SCAN_RECORD_SIZE

            headers = public.get("selected_spectrum_headers", [])
            arrays = public.get("spectra_points", {})
            if not headers:
                raise ValueError("public export contains no selected spectrum headers")
            results: list[dict[str, Any]] = []
            issues: list[str] = []
            total_points = 0
            for public_header in headers:
                index = int(public_header["index"])
                record = read_scan_record(stream, index, header_size, scan_file_size)
                frame = frames.get(int(record["frame_id"]))
                if frame is None:
                    raise ValueError(f"scan index {index} refers to missing frame {record['frame_id']}")
                method_id = int(frame["method_id"])
                method = methods.get(method_id)
                if method is None:
                    raise ValueError(f"frame {record['frame_id']} refers to missing method {method_id}")
                calibration, calibration_source = read_mass_calibration(path, frame, method, default_calibrations)
                source_mz, source_intensity = decode_profile(path, record, calibration)
                public_points = arrays.get(str(index))
                scan_issues: list[str] = []
                if public_points is None:
                    public_points = []
                    add_issue(scan_issues, f"index {index}: public point array is missing")
                if len(public_points) != len(source_intensity):
                    add_issue(scan_issues, f"index {index}: public points={len(public_points)}, source points={len(source_intensity)}")

                rt_seconds = float(frame["scan_time_minutes"]) * 60.0
                expected_mobility = int(record["drift_bin"]) * float(method["drift_period_ms"])
                level = 1 if int(frame["frag_class"]) == 1 else (2 if int(frame["frag_class"]) == 2 else 0)
                expected_fields = {
                    "scan": (int(record["scan_id"]), 0.0),
                    "array_length": (len(source_intensity), 0.0),
                    "level": (level, 0.0),
                    "polarity": (polarities.get(method_id, 0), 0.0),
                    "rt": (rt_seconds, 1e-4),
                    "mobility": (expected_mobility, 1e-4),
                    "activation_ce": (float(frame["frag_energy"]) if level >= 2 else None, 1e-4),
                    "tic": (float(record["tic"]), max(0.5, abs(float(record["tic"])) * 2e-7)),
                    "bpint": (float(record["base_peak_abundance"]), max(0.5, abs(float(record["base_peak_abundance"])) * 2e-7)),
                    "bpmz": (float(record["base_peak_mz"]), 1e-4),
                }
                for field, (expected, tolerance) in expected_fields.items():
                    actual = finite_number(public_header.get(field))
                    expected_value = finite_number(expected)
                    if expected_value is None:
                        if actual is not None:
                            add_issue(scan_issues, f"index {index} header {field}: source unavailable, public={actual!r}")
                    elif actual is None or abs(actual - expected_value) > tolerance:
                        add_issue(scan_issues, f"index {index} header {field}: source={expected!r}, public={actual!r}")
                source_tic = sum(source_intensity)
                tic_tolerance = max(0.5, abs(float(record["tic"])) * 2e-7)
                if abs(source_tic - float(record["tic"])) > tic_tolerance:
                    add_issue(scan_issues, f"index {index} decoded intensity sum={source_tic}, MSScan.bin TIC={record['tic']}")

                max_mz_delta = 0.0
                max_intensity_delta = 0.0
                compared_points = min(len(source_intensity), len(public_points))
                for point_index in range(compared_points):
                    actual = public_points[point_index]
                    actual_mz = finite_number(actual.get("mz"))
                    actual_intensity = finite_number(actual.get("intensity"))
                    if actual_mz is None:
                        add_issue(scan_issues, f"index {index} point {point_index}: public m/z missing")
                    else:
                        delta = abs(actual_mz - source_mz[point_index])
                        max_mz_delta = max(max_mz_delta, delta)
                        if delta > 1e-4:
                            add_issue(scan_issues, f"index {index} point {point_index} m/z delta {delta:.9g} Da")
                    if actual_intensity is None:
                        add_issue(scan_issues, f"index {index} point {point_index}: public intensity missing")
                    else:
                        delta = abs(actual_intensity - source_intensity[point_index])
                        max_intensity_delta = max(max_intensity_delta, delta)
                        if delta > max(0.5, abs(source_intensity[point_index]) * 2e-7):
                            add_issue(scan_issues, f"index {index} point {point_index} intensity delta {delta:.9g}")
                total_points += compared_points
                issues.extend(scan_issues)
                results.append(
                    {
                        "index": index,
                        "scan": int(record["scan_id"]),
                        "frame_id": int(record["frame_id"]),
                        "frame_method_id": method_id,
                        "profile_format_id": int(record["profile_format_id"]),
                        "profile_byte_count": int(record["profile_byte_count"]),
                        "source_point_count": len(source_intensity),
                        "public_point_count": len(public_points),
                        "compared_points": compared_points,
                        "nonzero_source_intensities": sum(value != 0 for value in source_intensity),
                        "source_tic": source_tic,
                        "scan_header_tic": float(record["tic"]),
                        "maximum_mz_delta_da": max_mz_delta,
                        "maximum_intensity_delta": max_intensity_delta,
                        "rt_seconds": rt_seconds,
                        "mobility_ms": expected_mobility,
                        "calibration": calibration_source,
                        "issues": scan_issues,
                    }
                )

        report = {
            "source_directory": str(path.resolve()),
            "public_export": str(args.public_spectra.resolve()),
            "source_scan_count": source_scan_count,
            "public_summary_scan_count": int(public.get("summary", [{}])[0].get("number_spectra", -1)) if public.get("summary") else -1,
            "selected_scan_count": len(results),
            "compared_points": total_points,
            "scans": results,
        }
        if report["public_summary_scan_count"] != source_scan_count:
            add_issue(issues, f"public summary scan count {report['public_summary_scan_count']} differs from MSScan.bin count {source_scan_count}")
        if args.mzml_reference:
            reference = json.loads(args.mzml_reference.read_text(encoding="utf-8-sig"))
            crosswalk = compare_mzml_headers(reference, public)
            report["mzml_crosswalk"] = crosswalk
            issues.extend(crosswalk["issues"])
        report["passed"] = not issues
        report["issues"] = issues[:101]
        args.output.parent.mkdir(parents=True, exist_ok=True)
        args.output.write_text(json.dumps(report, indent=2, allow_nan=False) + "\n", encoding="utf-8")
        printable = {key: value for key, value in report.items() if key != "scans"}
        printable["scans"] = results
        print(json.dumps(printable, indent=2))
        return 0 if report["passed"] else 1
    except (OSError, TypeError, ValueError, KeyError, struct.error, json.JSONDecodeError) as exc:
        print(f"compare_agilent_ims_source: {exc}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    raise SystemExit(main())
