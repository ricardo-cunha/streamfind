#!/usr/bin/env python3
"""Decode mzML independently for reader parity investigations.

This reference path intentionally uses only the Python standard library. It
streams mzML records, resolves referenceable parameter groups, decodes common
IEEE and integer array encodings with optional zlib compression, and converts
declared chromatogram time units to seconds. Large files can retain all headers
while decoding spectrum arrays only for selected indices. Unsupported binary
encodings fail with their CV term.
"""

from __future__ import annotations

import argparse
import base64
import json
import math
import re
import struct
import sys
import zlib
from pathlib import Path
from typing import Any, Iterable
from xml.etree import ElementTree as ET


CV = {
    "ms_level": "MS:1000511",
    "centroid": "MS:1000127",
    "profile": "MS:1000128",
    "positive": "MS:1000130",
    "negative": "MS:1000129",
    "mz_array": "MS:1000514",
    "intensity_array": "MS:1000515",
    "time_array": "MS:1000595",
    "mobility_array": "MS:1003008",
    "scan_start_time": "MS:1000016",
    "ion_mobility_drift_time": "MS:1002476",
    "inverse_reduced_mobility": "MS:1002815",
    "selected_ion_mz": "MS:1000744",
    "peak_intensity": "MS:1000042",
    "charge_state": "MS:1000041",
    "collision_energy": "MS:1000045",
    "isolation_target": "MS:1000827",
    "isolation_lower_offset": "MS:1000828",
    "isolation_upper_offset": "MS:1000829",
    "tic": "MS:1000235",
    "sic": "MS:1000627",
    "bpc": "MS:1000628",
    "sim": "MS:1001472",
    "srm": "MS:1001473",
    "no_compression": "MS:1000576",
    "zlib": "MS:1000574",
    "big_endian": "MS:1000140",
    "little_endian": "MS:1000141",
    "int8": "MS:1000517",
    "int16": "MS:1000518",
    "int32": "MS:1000519",
    "int64": "MS:1000522",
    "float32": "MS:1000521",
    "float64": "MS:1000523",
    "unit_second": "UO:0000010",
    "unit_millisecond": "UO:0000028",
    "unit_minute": "UO:0000031",
}

ARRAY_ROLES = {
    CV["mz_array"]: "m/z",
    CV["intensity_array"]: "intensity",
    CV["time_array"]: "time",
    CV["mobility_array"]: "ion_mobility",
}

NUMERIC_TYPES = {
    CV["int8"]: ("b", 1),
    CV["int16"]: ("h", 2),
    CV["int32"]: ("i", 4),
    CV["int64"]: ("q", 8),
    CV["float32"]: ("f", 4),
    CV["float64"]: ("d", 8),
}

NUMPRESS_ACCESSIONS = {
    "MS:1002312",  # MS-Numpress linear prediction
    "MS:1002313",  # MS-Numpress positive integer compression
    "MS:1002314",  # MS-Numpress short logged float compression
    "MS:1002746",  # linear prediction followed by zlib
    "MS:1002747",  # positive integer compression followed by zlib
    "MS:1002748",  # short logged float compression followed by zlib
}


def local_name(tag: str) -> str:
    return tag.rsplit("}", 1)[-1]


def children(node: ET.Element | None, name: str) -> list[ET.Element]:
    if node is None:
        return []
    return [child for child in list(node) if local_name(child.tag) == name]


def child(node: ET.Element | None, name: str) -> ET.Element | None:
    if node is None:
        return None
    return next((item for item in list(node) if local_name(item.tag) == name), None)


class MzMLReferenceDecoder:
    def __init__(self, source: Path):
        self.source = source
        self.groups: dict[str, ET.Element] = {}
        self._active_groups: set[str] = set()

    def params(self, node: ET.Element | None) -> list[ET.Element]:
        if node is None:
            return []
        result: list[ET.Element] = []
        for item in list(node):
            name = local_name(item.tag)
            if name == "cvParam":
                result.append(item)
            elif name == "referenceableParamGroupRef":
                group_id = item.get("ref", "")
                group = self.groups.get(group_id)
                if group is None:
                    raise ValueError(f"unresolved referenceableParamGroupRef '{group_id}'")
                if group_id in self._active_groups:
                    raise ValueError(f"cyclic referenceableParamGroupRef '{group_id}'")
                self._active_groups.add(group_id)
                result.extend(self.params(group))
                self._active_groups.remove(group_id)
        return result

    @staticmethod
    def accession(param: ET.Element) -> str:
        return param.get("accession", "")

    @staticmethod
    def param_name(param: ET.Element) -> str:
        return param.get("name", "")

    def find_param(
        self,
        node: ET.Element | None,
        accessions: Iterable[str] = (),
        name_fragments: Iterable[str] = (),
    ) -> ET.Element | None:
        wanted = set(accessions)
        fragments = tuple(part.casefold() for part in name_fragments)
        for param in self.params(node):
            if self.accession(param) in wanted:
                return param
            name = self.param_name(param).casefold()
            if fragments and any(fragment in name for fragment in fragments):
                return param
        return None

    def value(
        self,
        node: ET.Element | None,
        accessions: Iterable[str] = (),
        name_fragments: Iterable[str] = (),
    ) -> float | None:
        param = self.find_param(node, accessions, name_fragments)
        if param is None or param.get("value") in (None, ""):
            return None
        try:
            parsed = float(param.attrib["value"])
        except ValueError as exc:
            raise ValueError(f"invalid numeric value for {param.get('accession', param.get('name'))}") from exc
        return parsed if math.isfinite(parsed) else None

    def decode_array(self, array_node: ET.Element, context: str) -> dict[str, Any]:
        params = self.params(array_node)
        by_accession = {self.accession(param): param for param in params}
        role = next((ARRAY_ROLES[key] for key in ARRAY_ROLES if key in by_accession), None)
        if role is None:
            role_param = next(
                (param for param in params if " array" in self.param_name(param).casefold()), None
            )
            role = (
                f"unknown:{role_param.get('accession') or role_param.get('name')}"
                if role_param is not None
                else "unknown"
            )

        numpress = next(
            (accession for accession in by_accession if accession in NUMPRESS_ACCESSIONS), None
        )
        if numpress:
            raise ValueError(f"{context}: unsupported binary encoding {numpress}")
        numeric = [(accession, NUMERIC_TYPES[accession]) for accession in by_accession if accession in NUMERIC_TYPES]
        if len(numeric) != 1:
            terms = ", ".join(by_accession) or "no CV terms"
            raise ValueError(f"{context}: expected one supported numeric type; found {terms}")
        numeric_accession, (format_char, width) = numeric[0]
        if CV["zlib"] in by_accession:
            compression = "zlib"
        elif CV["no_compression"] in by_accession:
            compression = "none"
        else:
            compression_terms = [
                accession for accession in by_accession
                if "compression" in self.param_name(by_accession[accession]).casefold()
            ]
            if compression_terms:
                raise ValueError(f"{context}: unsupported compression {compression_terms[0]}")
            compression = "none"

        binary = child(array_node, "binary")
        encoded_text = "" if binary is None or binary.text is None else "".join(binary.text.split())
        expected = int(array_node.get("arrayLength", "0") or 0)
        if not encoded_text:
            if expected:
                raise ValueError(f"{context}: missing binary payload for {expected} declared values")
            payload = b""
        else:
            try:
                payload = base64.b64decode(encoded_text, validate=True)
            except ValueError as exc:
                raise ValueError(f"{context}: invalid base64 binary payload") from exc
        if compression == "zlib" and payload:
            try:
                payload = zlib.decompress(payload)
            except zlib.error as exc:
                raise ValueError(f"{context}: invalid zlib payload ({exc})") from exc
        if len(payload) % width:
            raise ValueError(
                f"{context}: decoded byte length {len(payload)} is not divisible by {width}"
            )
        count = len(payload) // width
        endian = ">" if CV["big_endian"] in by_accession else "<"
        values = list(struct.unpack(f"{endian}{count}{format_char}", payload)) if count else []
        if expected and count != expected:
            raise ValueError(f"{context}: decoded {count} values; arrayLength declares {expected}")

        time_param = by_accession.get(CV["time_array"])
        input_unit = None
        normalized_unit = None
        if time_param is not None:
            input_unit = time_param.get("unitAccession") or time_param.get("unitName")
            if input_unit == CV["unit_minute"] or (input_unit or "").casefold() == "minute":
                values = [float(value) * 60.0 for value in values]
                normalized_unit = "seconds"
            elif input_unit == CV["unit_millisecond"] or (input_unit or "").casefold() in {"millisecond", "milliseconds"}:
                values = [float(value) / 1000.0 for value in values]
                normalized_unit = "seconds"
            elif input_unit == CV["unit_second"] or (input_unit or "").casefold() in {"second", "seconds"}:
                normalized_unit = "seconds"
            elif input_unit:
                raise ValueError(f"{context}: unsupported time unit {input_unit}")

        values = [
            value if not isinstance(value, float) or math.isfinite(value) else None
            for value in values
        ]

        unit_name = next((p.get("unitName") for p in params if p.get("unitName")), None)
        unit_accession = next((p.get("unitAccession") for p in params if p.get("unitAccession")), None)
        return {
            "role": role,
            "unit": normalized_unit or unit_name,
            "unit_accession": unit_accession,
            "input_time_unit": input_unit,
            "numeric_type": numeric_accession,
            "compression": compression,
            "values": values,
        }

    @staticmethod
    def _selected_scan_number(identifier: str, fallback: int) -> int:
        match = re.search(r"(?:^|\s)(?:scanId|scan)=(\d+)", identifier)
        return int(match.group(1)) if match else fallback

    @staticmethod
    def _user_params(node: ET.Element) -> list[dict[str, str | None]]:
        return [
            {
                "name": item.get("name"),
                "value": item.get("value"),
                "type": item.get("type"),
                "unit_name": item.get("unitName"),
                "unit_accession": item.get("unitAccession"),
            }
            for item in node.iter()
            if local_name(item.tag) == "userParam"
        ]

    def _spectrum(
        self,
        node: ET.Element,
        fallback_index: int,
        decode_arrays: bool = True,
    ) -> dict[str, Any]:
        identifier = node.get("id", "")
        scan_list = child(node, "scanList")
        scan = child(scan_list, "scan")
        precursor_node = child(node, "precursorList")
        precursor = child(precursor_node, "precursor")
        isolation = child(precursor, "isolationWindow")
        selected_ions = child(precursor, "selectedIonList")
        selected_ion = child(selected_ions, "selectedIon")
        activation = child(precursor, "activation")

        target = self.value(isolation, (CV["isolation_target"],), ("isolation window target m/z",))
        lower_offset = self.value(isolation, (CV["isolation_lower_offset"],), ("isolation window lower offset",))
        upper_offset = self.value(isolation, (CV["isolation_upper_offset"],), ("isolation window upper offset",))
        is_positive = self.find_param(node, (CV["positive"],)) is not None
        is_negative = self.find_param(node, (CV["negative"],)) is not None
        is_profile = self.find_param(node, (CV["profile"],)) is not None
        is_centroid = self.find_param(node, (CV["centroid"],)) is not None
        polarity = 1 if is_positive else -1 if is_negative else None
        mode = "profile" if is_profile else "centroid" if is_centroid else None
        binary_arrays = children(child(node, "binaryDataArrayList"), "binaryDataArray")
        has_mobility_array = any(
            self.find_param(array, (CV["mobility_array"],)) is not None
            for array in binary_arrays
        )
        arrays = (
            [
                self.decode_array(array, f"spectrum index={node.get('index', fallback_index)} array {position}")
                for position, array in enumerate(binary_arrays)
            ]
            if decode_arrays
            else []
        )
        declared = int(node.get("defaultArrayLength", "0") or 0)
        for array in arrays:
            if declared and len(array["values"]) != declared:
                raise ValueError(
                    f"spectrum index={node.get('index', fallback_index)} {array['role']} length "
                    f"{len(array['values'])} differs from defaultArrayLength {declared}"
                )
        rt = self._scan_time(scan)
        mobility = self._scan_mobility(scan)
        return {
            "index": int(node.get("index", fallback_index)),
            "id": identifier,
            "scan": self._selected_scan_number(identifier, int(node.get("index", fallback_index))),
            "array_length": declared,
            "level": self.value(node, (CV["ms_level"],), ("ms level",)),
            "representation": mode,
            "mode": 0 if mode == "profile" else 1 if mode == "centroid" else None,
            "polarity": polarity,
            "rt_seconds": rt["seconds"],
            "rt_value": rt["value"],
            "rt_unit": rt["unit"],
            "mobility": mobility["value"],
            "mobility_kind": mobility["kind"],
            "mobility_unit": mobility["unit"],
            "has_mobility_array": has_mobility_array,
            "low_mz": self.value(node, ("MS:1000528",), ("lowest observed m/z",)),
            "high_mz": self.value(node, ("MS:1000527",), ("highest observed m/z",)),
            "base_peak_mz": self.value(node, ("MS:1000504",), ("base peak m/z",)),
            "base_peak_intensity": self.value(node, ("MS:1000505",), ("base peak intensity",)),
            "tic": self.value(node, ("MS:1000285",), ("total ion current",)),
            "precursor_spectrum_ref": None if precursor is None else precursor.get("spectrumRef"),
            "selected_precursor_mz": self.value(selected_ion, (CV["selected_ion_mz"],), ("selected ion m/z",)),
            "precursor_intensity": self.value(selected_ion, (CV["peak_intensity"],), ("peak intensity",)),
            "precursor_charge": self.value(selected_ion, (CV["charge_state"],), ("charge state",)),
            "isolation_target_mz": target,
            "isolation_lower_offset": lower_offset,
            "isolation_upper_offset": upper_offset,
            "isolation_lower_mz": target - lower_offset if target is not None and lower_offset is not None else None,
            "isolation_upper_mz": target + upper_offset if target is not None and upper_offset is not None else None,
            "collision_energy": self.value(activation, (CV["collision_energy"],), ("collision energy",)),
            "user_params": self._user_params(node),
            "arrays": arrays,
        }

    def _scan_time(self, scan: ET.Element | None) -> dict[str, Any]:
        param = self.find_param(scan, (CV["scan_start_time"],), ("scan start time",))
        if param is None or param.get("value") in (None, ""):
            return {"seconds": None, "value": None, "unit": None}
        value = float(param.attrib["value"])
        unit = param.get("unitAccession") or param.get("unitName")
        if unit == CV["unit_minute"] or (unit or "").casefold() == "minute":
            return {"seconds": value * 60.0, "value": value, "unit": unit}
        if unit == CV["unit_millisecond"] or (unit or "").casefold() in {"millisecond", "milliseconds"}:
            return {"seconds": value / 1000.0, "value": value, "unit": unit}
        if unit == CV["unit_second"] or (unit or "").casefold() in {"second", "seconds"}:
            return {"seconds": value, "value": value, "unit": unit}
        if unit:
            raise ValueError(f"scan start time has unsupported unit {unit}")
        return {"seconds": None, "value": value, "unit": None}

    def _scan_mobility(self, scan: ET.Element | None) -> dict[str, Any]:
        drift = self.find_param(scan, (CV["ion_mobility_drift_time"],), ("ion mobility drift time",))
        inverse = self.find_param(scan, (CV["inverse_reduced_mobility"],), ("inverse reduced ion mobility",))
        param = drift if drift is not None else inverse
        if param is None or param.get("value") in (None, ""):
            return {"value": None, "kind": None, "unit": None}
        value = float(param.attrib["value"])
        unit = param.get("unitAccession") or param.get("unitName")
        kind = "drift_time" if drift is not None else "inverse_reduced_mobility"
        if unit == CV["unit_second"] or (unit or "").casefold() in {"second", "seconds"}:
            return {"value": value * 1000.0, "kind": kind, "unit": "milliseconds"}
        if unit == CV["unit_minute"] or (unit or "").casefold() == "minute":
            return {"value": value * 60000.0, "kind": kind, "unit": "milliseconds"}
        return {"value": value, "kind": kind, "unit": unit}

    def _chromatogram(self, node: ET.Element, fallback_index: int) -> dict[str, Any]:
        identifier = node.get("id", "")
        precursor = child(node, "precursor")
        product = child(node, "product")
        precursor_isolation = child(precursor, "isolationWindow")
        product_isolation = child(product, "isolationWindow")
        target = self.value(precursor_isolation, (CV["isolation_target"],), ("isolation window target m/z",))
        lower = self.value(precursor_isolation, (CV["isolation_lower_offset"],), ("isolation window lower offset",))
        upper = self.value(precursor_isolation, (CV["isolation_upper_offset"],), ("isolation window upper offset",))
        activation = child(precursor, "activation")
        type_terms = {
            CV["tic"]: "TIC",
            CV["bpc"]: "BPC",
            CV["sic"]: "SIC",
            CV["sim"]: "SIM",
            CV["srm"]: "SRM",
        }
        chromatogram_params = self.params(node)
        chrom_type = next(
            (type_terms[self.accession(param)] for param in chromatogram_params if self.accession(param) in type_terms),
            "MS Chromatogram",
        )
        is_positive = self.find_param(node, (CV["positive"],)) is not None
        is_negative = self.find_param(node, (CV["negative"],)) is not None
        polarity = 1 if is_positive else -1 if is_negative else None
        arrays = [
            self.decode_array(array, f"chromatogram index={node.get('index', fallback_index)} array {position}")
            for position, array in enumerate(children(child(node, "binaryDataArrayList"), "binaryDataArray"))
        ]
        declared = int(node.get("defaultArrayLength", "0") or 0)
        for array in arrays:
            if declared and len(array["values"]) != declared:
                raise ValueError(
                    f"chromatogram index={node.get('index', fallback_index)} {array['role']} length "
                    f"{len(array['values'])} differs from defaultArrayLength {declared}"
                )
        intensity = next((array for array in arrays if array["role"] == "intensity"), None)
        time = next((array for array in arrays if array["role"] == "time"), None)
        is_ms_chromatogram = chrom_type in {"TIC", "BPC", "SIC", "SIM", "SRM"}
        return {
            "index": int(node.get("index", fallback_index)),
            "id": identifier,
            "array_length": declared,
            "type": chrom_type,
            "signal_type": "MS" if is_ms_chromatogram else None,
            "detector": "MS" if is_ms_chromatogram else None,
            "channel": identifier,
            "polarity": polarity,
            "precursor_mz": target,
            "precursor_lower_mz": target - lower if target is not None and lower is not None else None,
            "precursor_upper_mz": target + upper if target is not None and upper is not None else None,
            "collision_energy": self.value(activation, (CV["collision_energy"],), ("collision energy",)),
            "product_mz": self.value(product_isolation, (CV["isolation_target"],), ("isolation window target m/z",)),
            "intensity_unit": None if intensity is None else intensity["unit"],
            "start_time_seconds": (
                None if not time or time["unit"] != "seconds" or not time["values"] else time["values"][0]
            ),
            "end_time_seconds": (
                None if not time or time["unit"] != "seconds" or not time["values"] else time["values"][-1]
            ),
            "user_params": self._user_params(node),
            "arrays": arrays,
        }

    def decode(self, selected_spectrum_indices: set[int] | None = None) -> dict[str, Any]:
        spectra: list[dict[str, Any]] = []
        chromatograms: list[dict[str, Any]] = []
        source_files: list[dict[str, str | None]] = []
        scan_times: list[float] = []
        polarity_values: list[int | None] = []
        mode_values: list[int | None] = []
        level_values: list[float | None] = []
        representations: set[str] = set()
        decoded_indices: set[int] = set()
        min_mz: float | None = None
        max_mz: float | None = None
        has_mobility = False
        mzml_seen = False
        root_name: str | None = None
        timestamp: str | None = None
        declared_spectrum_count: int | None = None
        declared_chromatogram_count: int | None = None
        spectrum_count = 0
        chromatogram_count = 0

        try:
            with self.source.open("rb") as source:
                events = ET.iterparse(source, events=("start", "end"))
                stack: list[ET.Element] = []
                for event, node in events:
                    name = local_name(node.tag)
                    if event == "start":
                        stack.append(node)
                        if len(stack) == 1:
                            root_name = name
                        if name == "mzML":
                            mzml_seen = True
                        elif name == "run":
                            timestamp = node.get("startTimeStamp")
                        elif name == "spectrumList":
                            value = node.get("count")
                            declared_spectrum_count = None if value is None else int(value)
                        elif name == "chromatogramList":
                            value = node.get("count")
                            declared_chromatogram_count = None if value is None else int(value)
                        continue

                    parent = stack[-2] if len(stack) > 1 else None
                    parent_name = None if parent is None else local_name(parent.tag)
                    if name == "referenceableParamGroup":
                        group_id = node.get("id")
                        if group_id:
                            self.groups[group_id] = node
                        if parent is not None:
                            parent.remove(node)
                    elif name == "fileDescription":
                        source_file_list = child(node, "sourceFileList")
                        for source_file in children(source_file_list, "sourceFile"):
                            source_files.append(
                                {
                                    "id": source_file.get("id"),
                                    "name": source_file.get("name"),
                                    "location": source_file.get("location"),
                                }
                            )
                        if parent is not None:
                            parent.remove(node)
                        node.clear()
                    elif name == "spectrum" and parent_name == "spectrumList":
                        index = int(node.get("index", spectrum_count))
                        include_arrays = (
                            selected_spectrum_indices is None
                            or index in selected_spectrum_indices
                        )
                        spectrum = self._spectrum(node, spectrum_count, include_arrays)
                        spectra.append(spectrum)
                        spectrum_count += 1
                        if include_arrays:
                            decoded_indices.add(index)
                        polarity_values.append(spectrum["polarity"])
                        mode_values.append(spectrum["mode"])
                        level_values.append(spectrum["level"])
                        if spectrum["rt_seconds"] is not None:
                            scan_times.append(float(spectrum["rt_seconds"]))
                        if spectrum["representation"]:
                            representations.add(str(spectrum["representation"]))
                        has_mobility = has_mobility or spectrum["mobility"] is not None or spectrum["has_mobility_array"]
                        mz_arrays = [array for array in spectrum["arrays"] if array["role"] == "m/z"]
                        for array in mz_arrays:
                            for value in array["values"]:
                                if value is None:
                                    continue
                                numeric_value = float(value)
                                min_mz = numeric_value if min_mz is None else min(min_mz, numeric_value)
                                max_mz = numeric_value if max_mz is None else max(max_mz, numeric_value)
                        if not include_arrays:
                            low = spectrum["low_mz"]
                            high = spectrum["high_mz"]
                            if low is not None:
                                numeric_low = float(low)
                                min_mz = numeric_low if min_mz is None else min(min_mz, numeric_low)
                            if high is not None:
                                numeric_high = float(high)
                                max_mz = numeric_high if max_mz is None else max(max_mz, numeric_high)
                        if parent is not None:
                            parent.remove(node)
                        node.clear()
                    elif name == "chromatogram" and parent_name == "chromatogramList":
                        chromatograms.append(self._chromatogram(node, chromatogram_count))
                        chromatogram_count += 1
                        if parent is not None:
                            parent.remove(node)
                        node.clear()
                    elif name == "index" and parent_name == "indexList":
                        if parent is not None:
                            parent.remove(node)
                        node.clear()
                    stack.pop()
        except (ET.ParseError, OSError) as exc:
            raise ValueError(f"cannot parse mzML {self.source}: {exc}") from exc

        if root_name not in {"mzML", "indexedmzML"} or not mzml_seen:
            raise ValueError("document root is neither mzML nor indexedmzML containing mzML")
        if declared_spectrum_count is not None and declared_spectrum_count != spectrum_count:
            raise ValueError(
                f"spectrumList declares {declared_spectrum_count} spectra but contains {spectrum_count}"
            )
        if declared_chromatogram_count is not None and declared_chromatogram_count != chromatogram_count:
            raise ValueError(
                f"chromatogramList declares {declared_chromatogram_count} chromatograms but contains {chromatogram_count}"
            )
        if selected_spectrum_indices is not None:
            missing_indices = sorted(selected_spectrum_indices - decoded_indices)
            if missing_indices:
                raise ValueError(f"selected spectrum indices are absent from mzML: {missing_indices}")

        return {
            "decoder": "reader_mzml_reference",
            "contract_schema_version": 1,
            "source_path": str(self.source),
            "format": "mzML",
            "analyses": [{"analysis_index": 0, "source_analysis_number": 0, "name": self.source.stem}],
            "summary": {
                "file_name": self.source.name,
                "file_path": str(self.source),
                "file_dir": str(self.source.parent),
                "file_extension": self.source.suffix,
                "number_spectra": spectrum_count,
                "number_chromatograms": chromatogram_count,
                "number_spectra_binary_arrays": spectrum_count * 2,
                "format": "mzML",
                "time_stamp": timestamp,
                "polarity": polarity_values,
                "mode": mode_values,
                "level": level_values,
                "configuration": [None for _ in spectra],
                "type": "MS",
                "min_mz": min_mz,
                "max_mz": max_mz,
                "start_rt": min(scan_times) if scan_times else None,
                "end_rt": max(scan_times) if scan_times else None,
                "has_ion_mobility": has_mobility,
                "representations": sorted(representations),
            },
            "source_files": source_files,
            "spectra": spectra,
            "chromatograms": chromatograms,
            "spectrum_arrays_complete": selected_spectrum_indices is None,
            "spectrum_arrays_decoded_indices": (
                None if selected_spectrum_indices is None else sorted(decoded_indices)
            ),
        }


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("mzml", type=Path, help="mzML or indexed mzML file to decode")
    parser.add_argument("--output", type=Path, help="write JSON to a file instead of stdout")
    parser.add_argument("--compact", action="store_true", help="emit compact JSON")
    parser.add_argument(
        "--spectrum-indices",
        help="decode arrays only for these comma-separated zero-based indices while retaining all spectrum headers",
    )
    args = parser.parse_args()
    try:
        selected_indices = None
        if args.spectrum_indices is not None:
            try:
                selected_indices = {
                    int(token)
                    for token in re.split(r"[,; ]+", args.spectrum_indices.strip())
                    if token
                }
            except ValueError as exc:
                raise ValueError("--spectrum-indices must contain non-negative integers") from exc
            if not selected_indices or min(selected_indices) < 0:
                raise ValueError("--spectrum-indices must contain one or more non-negative integers")
        decoded = MzMLReferenceDecoder(args.mzml).decode(selected_indices)
        text = json.dumps(decoded, ensure_ascii=False, indent=None if args.compact else 2, allow_nan=False)
        if args.output:
            args.output.parent.mkdir(parents=True, exist_ok=True)
            args.output.write_text(text + "\n", encoding="utf-8")
        else:
            print(text)
    except (ValueError, OSError, ET.ParseError, zlib.error, struct.error) as exc:
        print(f"reader_mzml_reference: {exc}", file=sys.stderr)
        return 2
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
