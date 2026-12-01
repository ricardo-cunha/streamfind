#!/usr/bin/env python3
"""Compare public Bruker reader results with mzML and raw SQLite trace data."""

from __future__ import annotations

import argparse
import json
import math
import re
import sqlite3
import struct
import bisect
import statistics
import sys
from pathlib import Path
from typing import Any


def float32(value: float) -> float:
    return struct.unpack("<f", struct.pack("<f", value))[0]


def read_traces(source: Path) -> list[dict[str, Any]]:
    database_path = source / "chromatography-data.sqlite"
    if not database_path.is_file():
        raise RuntimeError(f"Bruker trace database is missing: {database_path}")
    database = sqlite3.connect(f"file:{database_path.as_posix()}?mode=ro", uri=True)
    try:
        sources = database.execute(
            "SELECT Id,Description,Instrument,InstrumentId FROM TraceSources ORDER BY Id"
        ).fetchall()
        result: list[dict[str, Any]] = []
        for trace_id, description, instrument, instrument_id in sources:
            time_values: list[float] = []
            intensity_values: list[float] = []
            chunks = database.execute(
                "SELECT Times,Intensities FROM TraceChunks WHERE Trace=?", (trace_id,)
            )
            for time_blob, intensity_blob in chunks:
                if time_blob is None or intensity_blob is None:
                    raise RuntimeError(f"Trace {trace_id} contains a null array chunk")
                if len(time_blob) % 8 or len(intensity_blob) % 4 or len(time_blob) // 8 != len(intensity_blob) // 4:
                    raise RuntimeError(f"Trace {trace_id} has mismatched encoded point arrays")
                time_values.extend(struct.unpack_from(f"<{len(time_blob) // 8}d", time_blob))
                intensity_values.extend(struct.unpack_from(f"<{len(intensity_blob) // 4}f", intensity_blob))
            if len(time_values) != len(intensity_values):
                raise RuntimeError(f"Trace {trace_id} has mismatched point arrays")
            result.append(
                {
                    "source_id": trace_id,
                    "description": description or "",
                    "instrument": instrument or "",
                    "instrument_id": instrument_id or "",
                    "time": [float32(value) for value in time_values],
                    "intensity": intensity_values,
                }
            )
        return result
    finally:
        database.close()


def read_tsf_msms(source: Path) -> dict[int, dict[str, Any]]:
    database_path = source / "analysis.tsf"
    if not database_path.is_file():
        raise RuntimeError(f"Bruker TSF metadata database is missing: {database_path}")
    database = sqlite3.connect(f"file:{database_path.as_posix()}?mode=ro", uri=True)
    try:
        rows = database.execute(
            "SELECT Frame,Parent,TriggerMass,IsolationWidth,PrecursorCharge,CollisionEnergy "
            "FROM FrameMsMsInfo ORDER BY Frame"
        )
        return {
            int(frame): {
                "parent": None if parent is None else int(parent),
                "trigger_mass": None if trigger_mass is None else float(trigger_mass),
                "isolation_width": None if isolation_width is None else float(isolation_width),
                "precursor_charge": None if charge is None else int(charge),
                "collision_energy": None if collision_energy is None else float(collision_energy),
            }
            for frame, parent, trigger_mass, isolation_width, charge, collision_energy in rows
        }
    finally:
        database.close()


def expected_channel(description: str) -> str:
    prefix = description.find("DAD: ")
    if prefix >= 0:
        begin = prefix + 5
        end = description.find(",", begin)
        return description[begin:] if end < 0 else description[begin:end]
    unit = description.find(" - [")
    return description if unit < 0 else description[:unit]


def expected_units(description: str) -> str:
    match = re.search(r"\[([^\]]+)\]", description)
    if match:
        return match.group(1)
    return "counts" if description.startswith("BPC") else ""


def expected_wavelength(description: str) -> float | None:
    match = re.search(r",\s*([0-9]+(?:\.[0-9]+)?)\s+nm", description)
    return None if not match else float(match.group(1))


def expected_classification(description: str, instrument: str) -> tuple[str, str, str]:
    if description.startswith("DAD:"):
        return "UV", "UV Trace", "DAD"
    if description.startswith("BPC"):
        return "MS", "BPC", instrument
    return "Analog", "Analog Trace", instrument


def max_delta(left: list[float], right: list[float]) -> float:
    if len(left) != len(right):
        return math.inf
    return max((abs(a - b) for a, b in zip(left, right)), default=0.0)


def nullable_numeric_match(native: Any, reference: Any, tolerance: float = 0.01) -> bool:
    if native is None or reference is None:
        return native is None and reference is None
    native_value = float(native)
    reference_value = float(reference)
    return math.isfinite(native_value) and math.isfinite(reference_value) and abs(native_value - reference_value) <= tolerance


def arrays_by_role(record: dict[str, Any]) -> dict[str, list[float]]:
    return {str(array.get("role")): array.get("values", []) for array in record.get("arrays", [])}


def representation_name(value: Any) -> str | None:
    if value in (0, "0", "profile"):
        return "profile"
    if value in (1, "1", "centroid"):
        return "centroid"
    return None


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--source", required=True, type=Path)
    parser.add_argument("--reference", required=True, type=Path)
    parser.add_argument("--public", required=True, type=Path)
    parser.add_argument("--output", required=True, type=Path)
    args = parser.parse_args()

    reference = json.loads(args.reference.read_text(encoding="utf-8"))
    public = json.loads(args.public.read_text(encoding="utf-8-sig"))
    traces = read_traces(args.source)
    issues: list[str] = []
    warnings: list[str] = []
    checks: dict[str, Any] = {}
    mz_tolerance_da = 0.005

    summary = public["summary"]
    if len(summary) != 1:
        issues.append(f"Expected one native summary row, got {len(summary)}")
        native_summary: dict[str, Any] = {}
    else:
        native_summary = summary[0]
    public_headers = public["spectra_headers"]
    reference_spectra = reference["spectra"]
    reference_arrays_complete = bool(reference.get("spectrum_arrays_complete", True))
    decoded_reference_indices = reference.get("spectrum_arrays_decoded_indices")
    checks["spectra_count"] = {
        "public": int(native_summary.get("number_spectra", -1)),
        "mzml": int(reference.get("summary", {}).get("number_spectra", len(reference_spectra))),
        "public_header_rows": len(public_headers),
    }
    if len(public_headers) != checks["spectra_count"]["mzml"] or len(reference_spectra) != checks["spectra_count"]["mzml"]:
        issues.append(
            f"Spectrum header count differs: public={len(public_headers)}, "
            f"mzML summary={checks['spectra_count']['mzml']}, decoded={len(reference_spectra)}"
        )
    if int(native_summary.get("number_spectra", -1)) != len(public_headers):
        issues.append("Native summary spectrum count differs from public spectrum-header rows")

    header_by_index = {int(row["index"]): row for row in public_headers}
    header_count_mismatches = 0
    max_rt_delta = 0.0
    representation_mismatches: list[dict[str, Any]] = []
    for reference_spectrum in reference_spectra:
        index = int(reference_spectrum["index"])
        native = header_by_index.get(index)
        if native is None:
            header_count_mismatches += 1
            continue
        native_representation = representation_name(native.get("mode"))
        reference_representation = representation_name(reference_spectrum.get("representation"))
        representation_compatible = (
            native_representation is None
            or reference_representation is None
            or native_representation == reference_representation
        )
        if not representation_compatible:
            representation_mismatches.append(
                {
                    "index": index,
                    "public": native_representation,
                    "mzml": reference_representation,
                }
            )
        elif int(native.get("array_length", -1)) != int(reference_spectrum.get("array_length", -2)):
            header_count_mismatches += 1
        expected_level = int(float(reference_spectrum.get("level") or 0))
        if int(native.get("level") or 0) != expected_level:
            header_count_mismatches += 1
        expected_polarity = reference_spectrum.get("polarity")
        if expected_polarity is not None and int(native.get("polarity") or 0) != int(expected_polarity):
            header_count_mismatches += 1
        rt_delta = abs(float(native.get("rt") or 0.0) - float(reference_spectrum.get("rt_seconds") or 0.0))
        max_rt_delta = max(max_rt_delta, rt_delta)
    checks["spectrum_headers"] = {
        "comparable_array_length_level_polarity_mismatches": header_count_mismatches,
        "maximum_retention_time_delta_seconds": max_rt_delta,
        "retention_time_tolerance_seconds": 0.01,
        "representation_mismatch_count": len(representation_mismatches),
        "representation_mismatches_sample": representation_mismatches[:10],
    }
    if header_count_mismatches:
        issues.append(f"{header_count_mismatches} native spectrum headers differ in length, level, polarity, or index")
    if max_rt_delta > 0.01:
        issues.append(f"Maximum native/mzML spectrum RT delta is {max_rt_delta:.6g} seconds")
    if representation_mismatches:
        warnings.append(
            f"{len(representation_mismatches)} spectra use different native and mzML representations; "
            "their point counts and arrays are reported but not compared as equivalent data"
        )

    bruker_format = str(native_summary.get("format", ""))
    if bruker_format in {"BrukerBAF", "BrukerTSF"}:
        precursor_fields = [
            ("precursor_mz", "selected_precursor_mz"),
            ("window_mz", "isolation_target_mz"),
            ("window_mzlow", "isolation_lower_mz"),
            ("window_mzhigh", "isolation_upper_mz"),
            ("precursor_charge", "precursor_charge"),
            ("precursor_intensity", "precursor_intensity"),
        ]
        if bruker_format == "BrukerBAF":
            precursor_fields.append(("activation_ce", "collision_energy"))
        precursor_metadata_mismatches: list[dict[str, Any]] = []
        tsf_ms1_collision_energy_mismatches = 0
        tsf_ms2_collision_energy_present = 0
        tsf_raw_metadata_mismatches: list[dict[str, Any]] = []
        tsf_msms_by_frame = read_tsf_msms(args.source) if bruker_format == "BrukerTSF" else {}
        for reference_spectrum in reference_spectra:
            index = int(reference_spectrum["index"])
            native = header_by_index.get(index)
            if native is None:
                continue
            level = int(native.get("level") or 0)
            for native_field, reference_field in precursor_fields:
                native_value = native.get(native_field)
                reference_value = reference_spectrum.get(reference_field)
                if not nullable_numeric_match(native_value, reference_value):
                    precursor_metadata_mismatches.append(
                        {
                            "index": index,
                            "level": native.get("level"),
                            "field": native_field,
                            "public": native_value,
                            "mzml": reference_value,
                        }
                    )
            if bruker_format == "BrukerTSF":
                native_ce = native.get("activation_ce")
                if level == 1 and not nullable_numeric_match(native_ce, None):
                    tsf_ms1_collision_energy_mismatches += 1
                elif level > 1 and native_ce is not None and math.isfinite(float(native_ce)):
                    # TSF's native CollisionEnergy is source metadata that the
                    # matched mzML export omits; retain and count it separately.
                    tsf_ms2_collision_energy_present += 1
                elif level > 1:
                    precursor_metadata_mismatches.append(
                        {
                            "index": index,
                            "level": level,
                            "field": "activation_ce",
                            "public": native_ce,
                            "mzml": reference_spectrum.get("collision_energy"),
                            "reason": "Native TSF MS/MS collision energy is missing",
                        }
                    )
                if level > 1:
                    frame = int(native.get("scan", -1))
                    source_metadata = tsf_msms_by_frame.get(frame)
                    if source_metadata is None:
                        tsf_raw_metadata_mismatches.append(
                            {"index": index, "scan": frame, "reason": "No FrameMsMsInfo row exists for this MS/MS frame"}
                        )
                    else:
                        raw_charge = source_metadata["precursor_charge"]
                        expected_charge = None if raw_charge in (None, 0) else raw_charge
                        raw_fields = (
                            ("precursor_mz", source_metadata["trigger_mass"]),
                            ("window_mz", source_metadata["trigger_mass"]),
                            ("window_mzlow", source_metadata["trigger_mass"] - source_metadata["isolation_width"] / 2.0),
                            ("window_mzhigh", source_metadata["trigger_mass"] + source_metadata["isolation_width"] / 2.0),
                            ("activation_ce", source_metadata["collision_energy"]),
                            ("precursor_charge", expected_charge),
                            ("precursor_intensity", None),
                        )
                        for native_field, source_value in raw_fields:
                            native_value = native.get(native_field)
                            if not nullable_numeric_match(native_value, source_value):
                                tsf_raw_metadata_mismatches.append(
                                    {
                                        "index": index,
                                        "scan": frame,
                                        "field": native_field,
                                        "public": native_value,
                                        "analysis.tsf": source_value,
                                    }
                                )
        checks["precursor_metadata"] = {
            "checked_headers": len(reference_spectra),
            "mismatch_count": len(precursor_metadata_mismatches),
            "mismatches_sample": precursor_metadata_mismatches[:10],
            "numeric_tolerance": 0.01,
        }
        if bruker_format == "BrukerTSF":
            checks["precursor_metadata"]["ms1_collision_energy_mismatch_count"] = tsf_ms1_collision_energy_mismatches
            checks["precursor_metadata"]["ms2_native_collision_energy_preserved_count"] = tsf_ms2_collision_energy_present
            checks["precursor_metadata"]["ms2_raw_frame_metadata_rows"] = len(tsf_msms_by_frame)
            checks["precursor_metadata"]["ms2_raw_frame_metadata_mismatch_count"] = len(tsf_raw_metadata_mismatches)
            checks["precursor_metadata"]["ms2_raw_frame_metadata_mismatches_sample"] = tsf_raw_metadata_mismatches[:10]
            expected_ms2 = sum(int(float(item.get("level") or 0)) > 1 for item in reference_spectra)
            if tsf_ms1_collision_energy_mismatches:
                issues.append(
                    f"{tsf_ms1_collision_energy_mismatches} Bruker TSF MS1 headers contain unavailable collision energy"
                )
            if tsf_ms2_collision_energy_present != expected_ms2:
                issues.append(
                    f"Bruker TSF preserved native collision energy for {tsf_ms2_collision_energy_present} of {expected_ms2} MS/MS headers"
                )
            if len(tsf_msms_by_frame) != expected_ms2:
                issues.append(
                    f"Bruker TSF analysis.tsf has {len(tsf_msms_by_frame)} FrameMsMsInfo rows for {expected_ms2} MS/MS headers"
                )
            if tsf_raw_metadata_mismatches:
                issues.append(
                    f"{len(tsf_raw_metadata_mismatches)} Bruker TSF public header fields differ from raw FrameMsMsInfo values"
                )
        if precursor_metadata_mismatches:
            issues.append(
                f"{len(precursor_metadata_mismatches)} Bruker {bruker_format.removeprefix('Bruker')} precursor/isolation header values differ from mzML or have inconsistent missingness"
            )

    if not reference_arrays_complete:
        expected_decoded = sorted(int(index) for index in (decoded_reference_indices or []))
        public_selected = sorted(int(index) for index in public["spectra_points"])
        if expected_decoded != public_selected:
            issues.append(
                f"Selective mzML arrays were decoded for {expected_decoded}, "
                f"but public spectra were selected for {public_selected}"
            )

    selected_array_results: list[dict[str, Any]] = []
    for index_text, native_points in public["spectra_points"].items():
        index = int(index_text)
        while native_points and isinstance(native_points[0], list):
            native_points = [point for page in native_points for point in page]
        reference_spectrum = next((item for item in reference_spectra if int(item["index"]) == index), None)
        if reference_spectrum is None:
            issues.append(f"Selected public spectrum index {index} is absent from mzML")
            continue
        reference_arrays = arrays_by_role(reference_spectrum)
        reference_mz = reference_arrays.get("m/z", [])
        reference_intensity = reference_arrays.get("intensity", [])
        native_mz = [float(point["mz"]) for point in native_points]
        native_intensity = [float(point["intensity"]) for point in native_points]
        native_header = header_by_index.get(index, {})
        native_representation = representation_name(native_header.get("mode"))
        reference_representation = representation_name(reference_spectrum.get("representation"))
        representation_compatible = (
            native_representation is None
            or reference_representation is None
            or native_representation == reference_representation
        )
        if not reference_arrays_complete and not reference_arrays:
            issues.append(f"Selected mzML spectrum {index} has no decoded arrays")
            continue
        if not representation_compatible:
            selected_array_results.append(
                {
                    "index": index,
                    "public_representation": native_representation,
                    "mzml_representation": reference_representation,
                    "point_arrays_comparable": False,
                    "public_points": len(native_mz),
                    "mzml_points": len(reference_mz),
                }
            )
            continue
        mz_delta = max_delta(native_mz, reference_mz)
        intensity_delta = max_delta(native_intensity, reference_intensity)
        lengths_match = len(native_mz) == len(reference_mz) and len(native_intensity) == len(reference_intensity)
        point_metadata_mismatches: list[dict[str, Any]] = []
        if bruker_format in {"BrukerBAF", "BrukerTSF"}:
            for point_index, point in enumerate(native_points):
                if bruker_format == "BrukerBAF":
                    metadata_fields = (
                        ("pre_mz", reference_spectrum.get("selected_precursor_mz")),
                        ("pre_mzlow", reference_spectrum.get("isolation_lower_mz")),
                        ("pre_mzhigh", reference_spectrum.get("isolation_upper_mz")),
                        ("pre_ce", reference_spectrum.get("collision_energy")),
                    )
                else:
                    metadata_fields = (
                        ("pre_mz", native_header.get("precursor_mz")),
                        ("pre_mzlow", native_header.get("window_mzlow")),
                        ("pre_mzhigh", native_header.get("window_mzhigh")),
                        ("pre_ce", native_header.get("activation_ce")),
                    )
                for public_field, reference_value in metadata_fields:
                    public_value = point.get(public_field)
                    if not nullable_numeric_match(public_value, reference_value):
                        point_metadata_mismatches.append(
                            {
                                "point_index": point_index,
                                "field": public_field,
                                "public": public_value,
                                "expected": reference_value,
                            }
                        )
        paired_mz_deltas = [native - ref for native, ref in zip(native_mz, reference_mz)]
        selected_array_results.append(
            {
                "index": index,
                "public_representation": native_representation,
                "mzml_representation": reference_representation,
                "point_arrays_comparable": True,
                "public_points": len(native_mz),
                "mzml_points": len(reference_mz),
                "lengths_match": lengths_match,
                "maximum_mz_delta_da": mz_delta,
                "median_signed_mz_delta_da": statistics.median(paired_mz_deltas) if paired_mz_deltas else None,
                "mz_points_within_0_005_da": sum(abs(delta) <= mz_tolerance_da for delta in paired_mz_deltas),
                "matches_mzml_within_0_005_da": mz_delta <= mz_tolerance_da,
                "maximum_intensity_delta": intensity_delta,
                "precursor_point_metadata_mismatch_count": len(point_metadata_mismatches),
                "precursor_point_metadata_mismatches_sample": point_metadata_mismatches[:5],
            }
        )
        if point_metadata_mismatches:
            issues.append(
                f"Selected Bruker {bruker_format.removeprefix('Bruker')} spectrum {index} point metadata differs from its validated header metadata"
            )
        if not lengths_match:
            issues.append(f"Selected spectrum {index} has different public and mzML point counts")
        if mz_delta > mz_tolerance_da:
            warnings.append(
                f"Selected Bruker spectrum {index} m/z differs from mzML by up to {mz_delta:.6g} Da "
                f"(comparison tolerance {mz_tolerance_da:g} Da); check calibration state and export settings"
            )
    checks["selected_spectrum_arrays"] = selected_array_results
    checks["spectrum_mz_tolerance_da"] = mz_tolerance_da

    public_chrom_headers = sorted(public["chromatogram_headers"], key=lambda row: int(row["index"]))
    public_chrom_points: dict[int, list[dict[str, Any]]] = {}
    public_point_count = 0
    for index_text, point_path in public["chromatogram_point_files"].items():
        index = int(index_text)
        points: list[dict[str, Any]] = []
        with Path(point_path).open(encoding="utf-8-sig") as point_file:
            for page_line in point_file:
                if page_line.strip():
                    page = json.loads(page_line)
                    points.extend(page if isinstance(page, list) else [page])
        points.sort(key=lambda row: float(row["rt"]))
        public_point_count += len(points)
        public_chrom_points[index] = points
    checks["chromatogram_counts"] = {
        "public_summary": int(native_summary.get("number_chromatograms", -1)),
        "public_headers": len(public_chrom_headers),
        "raw_trace_sources": len(traces),
        "mzml": len(reference.get("chromatograms", [])),
        "public_points": public_point_count,
    }
    if int(native_summary.get("number_chromatograms", -1)) != len(public_chrom_headers):
        issues.append("Native summary chromatogram count differs from public chromatogram headers")
    if len(public_chrom_headers) != len(traces):
        issues.append(f"Public chromatogram header count {len(public_chrom_headers)} differs from raw TraceSources {len(traces)}")

    trace_checks: list[dict[str, Any]] = []
    for expected_index, trace in enumerate(traces):
        header = next((row for row in public_chrom_headers if int(row["index"]) == expected_index), None)
        if header is None:
            issues.append(f"Missing public header for raw Bruker trace index {expected_index}")
            continue
        points = public_chrom_points.get(expected_index, [])
        expected_type, expected_chrom_type, expected_detector = expected_classification(trace["description"], trace["instrument"])
        wavelength = expected_wavelength(trace["description"])
        identity_ok = (
            str(header.get("chromatogram_id") or "") == trace["description"]
            and str(header.get("signal_type") or "") == expected_type
            and str(header.get("chromatogram_type") or "") == expected_chrom_type
            and str(header.get("detector") or "") == expected_detector
            and str(header.get("channel") or "") == expected_channel(trace["description"])
            and str(header.get("units") or "") == expected_units(trace["description"])
        )
        if wavelength is None:
            wavelength_ok = header.get("wavelength_nm") is None
        else:
            wavelength_ok = header.get("wavelength_nm") is not None and abs(float(header["wavelength_nm"]) - wavelength) < 1e-4
        if int(header.get("array_length", -1)) != len(trace["time"]):
            identity_ok = False
        if not identity_ok or not wavelength_ok:
            issues.append(f"Public metadata differs from raw TraceSources for chromatogram {expected_index}: {trace['description']}")

        if len(points) != len(trace["time"]):
            issues.append(f"Public point count differs from raw SQLite trace {expected_index}: {len(points)} vs {len(trace['time'])}")
            time_delta = intensity_delta = math.inf
        else:
            time_delta = max_delta([float(row["rt"]) for row in points], trace["time"])
            intensity_delta = max_delta([float(row["raw_intensity"]) for row in points], trace["intensity"])
            if time_delta > 1e-6 or intensity_delta > 1e-6:
                issues.append(f"Public chromatogram values differ from raw SQLite trace {expected_index}")
        trace_checks.append(
            {
                "index": expected_index,
                "description": trace["description"],
                "signal_type": expected_type,
                "chromatogram_type": expected_chrom_type,
                "units": expected_units(trace["description"]),
                "wavelength_nm": wavelength,
                "points": len(points),
                "header_and_identity_match": identity_ok and wavelength_ok,
                "maximum_time_delta_seconds": time_delta,
                "maximum_intensity_delta": intensity_delta,
            }
        )
    checks["raw_trace_integrity"] = trace_checks

    reference_chromatograms = reference.get("chromatograms", [])
    reference_bpc = next((item for item in reference_chromatograms if str(item.get("type", "")).upper() == "BPC"), None)
    native_bpc_header = next((row for row in public_chrom_headers if str(row.get("chromatogram_type", "")).upper() == "BPC"), None)
    bpc_check: dict[str, Any] | None = None
    if reference_bpc is not None and native_bpc_header is not None:
        native_bpc_points = public_chrom_points.get(int(native_bpc_header["index"]), [])
        ref_arrays = arrays_by_role(reference_bpc)
        ref_time = ref_arrays.get("time", [])
        ref_intensity = ref_arrays.get("intensity", [])
        native_time = [float(point["rt"]) for point in native_bpc_points]
        native_intensity = [float(point["raw_intensity"]) for point in native_bpc_points]
        nearest_pairs: list[tuple[float, float]] = []
        if ref_time and len(ref_time) == len(ref_intensity):
            for native_rt, native_value in zip(native_time, native_intensity):
                position = bisect.bisect_left(ref_time, native_rt)
                candidates = [candidate for candidate in (position - 1, position) if 0 <= candidate < len(ref_time)]
                nearest = min(candidates, key=lambda candidate: abs(float(ref_time[candidate]) - native_rt))
                nearest_pairs.append(
                    (
                        abs(float(ref_time[nearest]) - native_rt),
                        abs(float(ref_intensity[nearest]) - native_value),
                    )
                )
        bpc_check = {
            "public_points": len(native_time),
            "mzml_points": len(ref_time),
            "native_trace_is_sparse_relative_to_mzml": len(native_time) < len(ref_time),
            "matched_native_points": len(nearest_pairs),
            "unmatched_native_points": sum(time_delta > 0.01 for time_delta, _ in nearest_pairs),
            "maximum_nearest_time_delta_seconds": max((time_delta for time_delta, _ in nearest_pairs), default=None),
            "maximum_nearest_intensity_delta": max((intensity_delta for _, intensity_delta in nearest_pairs), default=None),
        }
        if bpc_check["unmatched_native_points"]:
            issues.append("Some sparse native BPC points do not match a nearby mzML BPC point")
        if bpc_check["matched_native_points"] != len(native_time):
            issues.append("Native Bruker BPC and mzML BPC arrays could not be compared")
    else:
        issues.append("No uniquely identifiable BPC exists in both native Bruker traces and matched mzML")
    checks["bpc_mzml_comparison"] = bpc_check

    raw_only = [
        {
            "index": int(header["index"]),
            "chromatogram_id": header.get("chromatogram_id"),
            "signal_type": header.get("signal_type"),
            "chromatogram_type": header.get("chromatogram_type"),
            "channel": header.get("channel"),
            "units": header.get("units"),
            "wavelength_nm": header.get("wavelength_nm"),
        }
        for header in public_chrom_headers
        if str(header.get("chromatogram_type", "")).upper() != "BPC"
    ]
    checks["native_traces_without_mzml_equivalent"] = raw_only

    report = {
        "source": str(args.source),
        "mzml_reference": str(args.reference),
        "mzml_format": reference.get("format"),
        "selected_spectrum_indices": sorted(int(key) for key in public["spectra_points"]),
        "checks": checks,
        "issues": issues,
        "warnings": warnings,
        "passed": not issues,
    }
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(json.dumps(report, indent=2, ensure_ascii=False), encoding="utf-8")
    print(
        f"Bruker reader integrity {'passed' if not issues else 'failed'}: "
        f"{len(public_headers)} spectra, {len(public_chrom_headers)} chromatograms, "
        f"{public_point_count} chromatogram points; "
        f"{len(warnings)} warning(s). Report: {args.output}"
    )
    return 1 if issues else 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except Exception as error:
        print(f"Bruker parity comparison error: {error}", file=sys.stderr)
        raise
