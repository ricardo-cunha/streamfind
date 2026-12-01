#!/usr/bin/env python3
"""Decode mzXML independently for public reader parity checks."""

from __future__ import annotations

import argparse
import base64
import json
import math
import re
import struct
import zlib
from pathlib import Path
from typing import Any
from xml.etree import ElementTree as ET


_DURATION_PART = re.compile(r"(\d+(?:\.\d+)?)([HMS])")


def local_name(tag: str) -> str:
    return tag.rsplit("}", 1)[-1]


def number(value: str | None) -> float | None:
    if value in (None, ""):
        return None
    parsed = float(value)
    return parsed if math.isfinite(parsed) else None


def integer(value: str | None, default: int) -> int:
    if value is None or not value.strip():
        return default
    return int(value)


def duration_seconds(value: str | None) -> float | None:
    if not value:
        return None
    if not value.startswith("PT"):
        raise ValueError(f"Unsupported mzXML retention-time duration: {value}")
    remaining = value[2:]
    position = 0
    total = 0.0
    multipliers = {"H": 3600.0, "M": 60.0, "S": 1.0}
    for match in _DURATION_PART.finditer(remaining):
        if match.start() != position:
            raise ValueError(f"Invalid mzXML retention-time duration: {value}")
        total += float(match.group(1)) * multipliers[match.group(2)]
        position = match.end()
    if position != len(remaining) or position == 0:
        raise ValueError(f"Invalid mzXML retention-time duration: {value}")
    return total


def scan_polarity(scan: ET.Element) -> int:
    value = scan.attrib.get("polarity", "").casefold()
    if value in {"+", "positive", "1"}:
        return 1
    if value in {"-", "negative", "-1"}:
        return -1
    return 0


def decode_peaks(scan: ET.Element, index: int) -> tuple[list[float], list[float]]:
    peaks = next((node for node in list(scan) if local_name(node.tag) == "peaks"), None)
    if peaks is None or not (peaks.text or "").strip():
        declared = integer(scan.attrib.get("peaksCount"), 0)
        if declared:
            raise ValueError(f"scan index {index} declares {declared} peaks but has no binary payload")
        return [], []

    raw = base64.b64decode("".join((peaks.text or "").split()), validate=True)
    compression = peaks.attrib.get("compressionType", "none").casefold()
    if compression == "zlib":
        raw = zlib.decompress(raw)
    elif compression not in {"none", ""}:
        raise ValueError(f"unsupported mzXML compression {compression!r} at scan index {index}")

    precision = int(peaks.attrib.get("precision", "32"))
    if precision not in {32, 64}:
        raise ValueError(f"unsupported mzXML precision {precision} at scan index {index}")
    byte_order = peaks.attrib.get("byteOrder", "network").casefold()
    endian = ">" if byte_order in {"network", "big", "big endian"} else "<"
    if byte_order not in {"network", "big", "big endian", "little", "little endian"}:
        raise ValueError(f"unsupported mzXML byte order {byte_order!r} at scan index {index}")
    width = precision // 8
    if len(raw) % width:
        raise ValueError(f"mzXML binary payload has invalid byte length at scan index {index}")
    values = list(struct.unpack(f"{endian}{len(raw) // width}{'f' if precision == 32 else 'd'}", raw))
    if len(values) % 2:
        raise ValueError(f"mzXML peaks payload has an odd value count at scan index {index}")

    order = peaks.attrib.get("pairOrder") or peaks.attrib.get("contentType", "m/z-int")
    if order == "m/z-int":
        mz_values, intensity_values = values[0::2], values[1::2]
    elif order == "int-m/z":
        intensity_values, mz_values = values[0::2], values[1::2]
    else:
        raise ValueError(f"unsupported mzXML peak pair order {order!r} at scan index {index}")

    declared = integer(scan.attrib.get("peaksCount"), len(mz_values))
    if declared != len(mz_values):
        raise ValueError(
            f"scan index {index} declares {declared} peaks but decodes {len(mz_values)}"
        )
    return [float(value) for value in mz_values], [float(value) for value in intensity_values]


def spectrum_record(scan: ET.Element, index: int, decode_arrays: bool) -> dict[str, Any]:
    precursor = next((node for node in list(scan) if local_name(node.tag) == "precursorMz"), None)
    precursor_mz = number((precursor.text or "").strip()) if precursor is not None else None
    precursor_scan = None
    precursor_intensity = None
    precursor_charge = None
    collision_energy = number(scan.attrib.get("collisionEnergy"))
    if precursor is not None:
        precursor_scan = int(precursor.attrib["precursorScanNum"]) if precursor.attrib.get("precursorScanNum") else None
        precursor_intensity = number(precursor.attrib.get("precursorIntensity"))
        precursor_charge = integer(precursor.attrib.get("precursorCharge"), 0)
        if "collisionEnergy" in precursor.attrib:
            collision_energy = number(precursor.attrib["collisionEnergy"])

    peaks_count = integer(scan.attrib.get("peaksCount"), 0)
    raw_level = scan.attrib.get("msLevel")
    level = 1 if raw_level is None else integer(raw_level, 0)
    arrays: list[dict[str, Any]] = []
    if decode_arrays:
        mz_values, intensities = decode_peaks(scan, index)
        arrays = [
            {"role": "m/z", "values": mz_values},
            {"role": "intensity", "values": intensities},
        ]

    mode_value = scan.attrib.get("centroided", "").casefold()
    mode = 1 if mode_value in {"1", "true"} else 0
    window_width = number(precursor.attrib.get("windowWideness")) if precursor is not None else None
    isolation_target = precursor_mz if window_width is not None and window_width > 0 else None
    return {
        "index": index,
        "scan": integer(scan.attrib.get("num"), index + 1),
        "array_length": peaks_count,
        "level": level,
        "mode": mode,
        "polarity": scan_polarity(scan),
        "low_mz": number(scan.attrib.get("lowMz")),
        "high_mz": number(scan.attrib.get("highMz")),
        "base_peak_mz": number(scan.attrib.get("basePeakMz")),
        "base_peak_intensity": number(scan.attrib.get("basePeakIntensity")),
        "tic": number(scan.attrib.get("totIonCurrent")),
        "rt_seconds": duration_seconds(scan.attrib.get("retentionTime")),
        "mobility": None,
        "isolation_target_mz": isolation_target,
        "isolation_lower_mz": (precursor_mz - window_width / 2) if isolation_target is not None else None,
        "isolation_upper_mz": (precursor_mz + window_width / 2) if isolation_target is not None else None,
        "selected_precursor_mz": precursor_mz,
        "precursor_intensity": precursor_intensity,
        "precursor_charge": precursor_charge,
        "collision_energy": collision_energy,
        "precursor_scan": precursor_scan,
        "arrays": arrays,
    }


def decode(path: Path, selected_indices: set[int]) -> dict[str, Any]:
    def scan_count_hint() -> int | None:
        with path.open("rb") as source:
            for event, element in ET.iterparse(source, events=("start",)):
                if local_name(element.tag) == "msRun":
                    value = element.attrib.get("scanCount")
                    return int(value) if value else None
        return None

    def stream_spectra(arrays_for: set[int]) -> tuple[list[dict[str, Any]], int]:
        records: list[dict[str, Any]] = []
        count = 0
        stack: list[ET.Element] = []
        scan_indices: dict[int, int] = {}
        with path.open("rb") as source:
            for event, element in ET.iterparse(source, events=("start", "end")):
                name = local_name(element.tag)
                if event == "start":
                    if name == "scan":
                        scan_indices[id(element)] = count
                        count += 1
                    stack.append(element)
                    continue

                if not stack or stack[-1] is not element:
                    raise ValueError("mzXML parser encountered an inconsistent element stack")
                if name == "scan":
                    index = scan_indices.pop(id(element))
                    records.append(spectrum_record(element, index, index in arrays_for))
                    if len(stack) > 1:
                        stack[-2].remove(element)
                    element.clear()
                elif len(stack) > 1:
                    parent = stack[-2]
                    # Retain only the direct scan payload needed for its record.
                    # Removing completed siblings bounds memory for large scans.
                    if not (local_name(parent.tag) == "scan" and name in {"peaks", "precursorMz"}):
                        try:
                            parent.remove(element)
                        except ValueError:
                            pass
                        if name not in {"scan"}:
                            element.clear()
                stack.pop()
        records.sort(key=lambda spectrum: int(spectrum["index"]))
        return records, count

    if not selected_indices:
        count_hint = scan_count_hint()
        if count_hint:
            selected_indices = {0, count_hint // 2, count_hint - 1}

    spectra, scan_count = stream_spectra(selected_indices)
    if not selected_indices and spectra:
        selected_indices = {0, len(spectra) // 2, len(spectra) - 1}
        spectra, scan_count = stream_spectra(selected_indices)
    if selected_indices - set(range(scan_count)):
        raise ValueError("a requested spectrum index is outside the mzXML scan list")

    low_values = [spectrum["low_mz"] for spectrum in spectra if spectrum["low_mz"] is not None and spectrum["low_mz"] > 0]
    high_values = [spectrum["high_mz"] for spectrum in spectra if spectrum["high_mz"] is not None and spectrum["high_mz"] > 0]
    times = [spectrum["rt_seconds"] for spectrum in spectra if spectrum["rt_seconds"] is not None]
    return {
        "source_path": str(path.resolve()),
        "summary": {
            "file_name": path.name,
            "file_path": str(path.resolve()),
            "file_dir": str(path.resolve().parent),
            "file_extension": path.suffix,
            "format": "mzXML",
            "type": "MS",
            "number_spectra": len(spectra),
            "number_chromatograms": 0,
            "number_spectra_binary_arrays": 2 * len(spectra),
            "start_rt": min(times) if times else None,
            "end_rt": max(times) if times else None,
            "min_mz": min(low_values) if low_values else 0.0,
            "max_mz": max(high_values) if high_values else 0.0,
            "has_ion_mobility": False,
        },
        "spectra": spectra,
        "spectrum_arrays_decoded_indices": sorted(selected_indices),
        "chromatograms": [],
    }


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("input", type=Path)
    parser.add_argument("--spectrum-indices", default="")
    parser.add_argument("--output", required=True, type=Path)
    args = parser.parse_args()
    indices = {int(value) for value in re.split(r"[,; ]+", args.spectrum_indices.strip()) if value}
    reference = decode(args.input, indices)
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(json.dumps(reference, indent=2) + "\n", encoding="utf-8")
    print(
        f"Decoded {reference['summary']['number_spectra']} mzXML spectrum headers; "
        f"decoded arrays for indices {reference['spectrum_arrays_decoded_indices']}."
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
