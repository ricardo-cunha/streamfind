#!/usr/bin/env python
"""Build and optionally execute the project-specific KARL MRM workflow."""

from __future__ import annotations

import argparse
import csv
import json
import re
import statistics
import subprocess
import time
from collections import Counter, defaultdict
from pathlib import Path
from typing import Any

from openpyxl import load_workbook


REPO_ROOT = Path(__file__).resolve().parents[4]
DEFAULT_PROJECT = REPO_ROOT / "tmp" / "projects" / "validation-mrm-karl.sf"
DEFAULT_WORK = REPO_ROOT / "tmp" / "scratch" / "validation-mrm-karl"
DEFAULT_PARAMETER_WORKBOOK = Path(
    r"\\10.89.11.34\Mitarbeitende\Schomers\Austauschordner Ricardo\Neue Daten tutti completti\Parameter-KARL.xlsx"
)
CLI = REPO_ROOT / "tmp" / "packaged_build" / "bin" / "streamfind.exe"
UNIT = "µg/L"
CONCENTRATION_FACTORS = {"methylbenzotriazole": 2.0}
# Provisional levels screened against corrected LCD peaks and held-out Wagner fits.
CALIBRATION_LEVEL_OVERRIDES = {
    ("benzotriazol", 45.0): True,
    ("clarithromycin", 45.0): True,
    ("diclofenac", 45.0): True,
    ("sulfamethoxazole", 90.0): True,
    ("candesartan", 45.0): True,
    ("venlafaxine", 90.0): True,
    ("hydrochlorothiazide", 45.0): True,
    ("methylbenzotriazole", 22.5): False,
    ("metoprolol", 90.0): False,
}


def calibration_level_allowed(target: str, level: float, vendor_point: str) -> bool:
    return CALIBRATION_LEVEL_OVERRIDES.get((target, level), vendor_point.casefold() == "yes")
MRM_CHROMATOGRAM_ID_REGEX = (
    r"^[0-9]+-[0-9]+MS\(E[+-]\)m/z [0-9]+(?:\.[0-9]+)?>[0-9]+(?:\.[0-9]+)?$"
)
# The TLM intensity high bit is a flag. A validated detector saturation
# threshold is unavailable, so calibration selection follows the vendor flags.
DETECTOR_SATURATION_CODE = None
DETECTOR_SATURATION_FRACTION = None
DETECTOR_SATURATION_THRESHOLD = None
QC_SEQUENCES = {21, 32, 45, 58, 71, 80}
ANALYSIS_SEQUENCE = re.compile(r"_(\d{3})$")

TARGETS = [
    ("benzotriazol", "1H-Benzotriazol", "1H-Benzotriazol_Quanti", "1H-Benzotriazol_Quali", 120.2),
    ("carbamazepin", "Carbamazepine", "Carbamazepin_Quanti", "Carbamazepin_Quali", 237.1),
    ("clarithromycin", "Clarithromycin", "Clarithromyin_Quanti", "Clarithromyin_Quali", 749.0),
    ("diclofenac", "Diclofenac", "Diclofenac_Quanti", "Diclofenac_Quali", 296.1),
    ("metoprolol", "Metoprolol", "Metoprolol_Quanti", "Metoprolol_Quali", 268.2),
    ("sulfamethoxazole", "Sulfamethoxazole", "Sulfamethoxazol_Quanti", "Sulfamethoxazol_Quali", 254.15),
    ("amisulpride", "Amisulpride", "Amisulprid_Quanti", "Amisulprid_Quali", 370.4),
    ("candesartan", "Candesartan", "Candesartan_Quanti", "Candesartan_Quali", 441.1),
    ("citalopram", "Citalopram", "Citalopram_Quanti", "Citalopram_Quali", 325.05),
    ("irbesartan", "Irbesartan", "Irbesartan_Quanti", "Irbesartan_Quali", 429.15),
    ("venlafaxine", "Venlafaxine", "Venlafaxin_Quanti", "Venlafaxin_Quali", 278.4),
    ("methylbenzotriazole", "4- and 5-Methylbenzotriazole", "4- und 5-Methylbenzotriazol_Quanti", "4- und 5-Methylbenzotriazol_Quali", 134.15),
    ("gabapentin", "Gabapentin", "Gabapentin_Quanti", "Gabapentin_Quali", 172.15),
    ("iopromide", "Iopromide", "Iopromid_Quanti", "Iopromid_Quali", 791.65),
    ("n4_acetyl_sulfamethoxazole", "N4-Acetylsulfamethoxazole", "N4-Acetylsulfamethoxazol_Quanti", "N4-Acetylsulfamethoxazol_Quali", 296.05),
    ("hydrochlorothiazide", "Hydrochlorothiazide", "Hydrochlorothiazid_Quanti", "Hydrochlorothiazid_Quali", 295.9),
]

PARAMETER_ROWS = {
    "benzotriazol": "1H-Benzotriazol",
    "carbamazepin": "Carbamazepin",
    "clarithromycin": "Clarithromycin",
    "diclofenac": "Diclofenac sodium salt",
    "metoprolol": "Metoprolol tartrate (2:1)",
    "sulfamethoxazole": "Sulfamethoxazol",
    "amisulpride": "Amisulprid",
    "candesartan": "Candesartan",
    "citalopram": "Citalopram hydrobromide",
    "irbesartan": "Irbesartan",
    "venlafaxine": "Venlafaxin hydrochlorid",
    "methylbenzotriazole": "4-Methylbenzotriazol",
    "gabapentin": "Gabapentin",
    "iopromide": "Iopromid",
    "n4_acetyl_sulfamethoxazole": "N4-Acetylsulfamethoxazol",
    "hydrochlorothiazide": "Hydrochlorothiazid",
}

SETTINGS_TARGET_PREFIXES = {
    "benzotriazol": "1H-Benzotriazol_",
    "carbamazepin": "Carbamazepin_",
    "clarithromycin": "Clarithromyin_",
    "diclofenac": "Diclofenac_",
    "metoprolol": "Metoprolol_",
    "sulfamethoxazole": "Sulfamethoxazol_",
    "amisulpride": "Amisulprid_",
    "candesartan": "Candesartan_",
    "citalopram": "Citalopram_",
    "irbesartan": "Irbesartan_",
    "venlafaxine": "Venlafaxin_",
    "methylbenzotriazole": "4- und 5-Methylbenzotriazol_",
    "gabapentin": "Gabapentin_",
    "iopromide": "Iopromid_",
    "n4_acetyl_sulfamethoxazole": "N4-Acetylsulfamethoxazol_",
    "hydrochlorothiazide": "Hydrochlorothiazid_",
}

INTERNAL_STANDARDS = [
    "1H-Benzotriazol-4,5,6,7-d4",
    "Carbamazepin-d2,15N",
    "Diclofenac-d4",
    "Metoprolol-d7",
    "Sulfamethoxazol-d4",
    "Amisulprid-d5",
    "Candesartan-d5",
    "Citalopram-d6",
    "Irbesartan-d4",
    "Venlafaxin-d6",
    "5-Methylbenzotriazol-d6",
    "Gabapentin-d4",
    "Iopromid-d3",
    "N4-Acetylsulfamethoxazol-d4",
    "Hydrochlorothiazid-13C,d2",
]

CORRESPONDING_STANDARDS = {
    "benzotriazol": "1H-Benzotriazol-4,5,6,7-d4",
    "carbamazepin": "Carbamazepin-d2,15N",
    "diclofenac": "Diclofenac-d4",
    "metoprolol": "Metoprolol-d7",
    "sulfamethoxazole": "Sulfamethoxazol-d4",
    "amisulpride": "Amisulprid-d5",
    "candesartan": "Candesartan-d5",
    "citalopram": "Citalopram-d6",
    "irbesartan": "Irbesartan-d4",
    "venlafaxine": "Venlafaxin-d6",
    "methylbenzotriazole": "5-Methylbenzotriazol-d6",
    "gabapentin": "Gabapentin-d4",
    "iopromide": "Iopromid-d3",
    "n4_acetyl_sulfamethoxazole": "N4-Acetylsulfamethoxazol-d4",
    "hydrochlorothiazide": "Hydrochlorothiazid-13C,d2",
}

STANDARD_WORKBOOK_NAMES = dict(zip(INTERNAL_STANDARDS, [
    "1H-Benzotriazol-4,5,6,7-d4", "Carbamazepin-d2,15N", "Diclofenac -d4",
    "Metoprolol -d7", "Sulfamethoxazol-d4", "Amisulprid-d5", "Candesartan-d5",
    "Citalopram-d6", "Irbesartan-d4", "Venlafaxin-d6 Hydrochlorid", "5-Methylbenzotriazol-d6",
    "Gabapentin-d4", "Iopromide-d3", "N-Acetylsulfamethoxazole-d4", "Hydrochlorothiazid-13C,d2",
]))

# The LCD method labels this transition Candesartan-d5. Its acquired precursor
# differs from the workbook's 448.1, and its sole product is 193.1.
STANDARD_LCD_OVERRIDES = {"Candesartan-d5": (446.0, 193.1)}


def load_standard_transitions(path: Path) -> tuple[dict[str, tuple[float, float]], list[dict[str, Any]]]:
    workbook = load_workbook(path, read_only=True, data_only=True)
    try:
        rows = workbook["Tabelle1"].iter_rows(values_only=True)
        header = next(row for row in rows if row and row[0] == "Parameter" and "Quantifier" in row)
        precursor_index = header.index("Precursor m/z (14.09.2026)")
        quantifier_index = header.index("Quantifier")
        qualifier_index = header.index("Qualifier")
        values = {str(row[0]).strip(): row for row in rows if row and row[0]}
        result = {}
        audit = []
        for standard, name in STANDARD_WORKBOOK_NAMES.items():
            row = values[name]
            workbook_q1, workbook_q3 = float(row[precursor_index]), float(row[quantifier_index])
            q1, q3 = STANDARD_LCD_OVERRIDES.get(standard, (workbook_q1, workbook_q3))
            result[standard] = (q1, q3)
            audit.append({
                "standard": standard, "workbook_name": name, "workbook_precursor_mz": workbook_q1,
                "workbook_quantifier_mz": workbook_q3, "workbook_qualifier_mz": row[qualifier_index],
                "lcd_precursor_mz": q1, "lcd_quantifier_mz": q3, "lcd_qualifier_mz": None,
                "note": "LCD method differs from workbook precursor" if standard in STANDARD_LCD_OVERRIDES else "Workbook quantifier matches LCD method",
            })
        return result, audit
    finally:
        workbook.close()


def run_cli(args: list[str], *, parse_json: bool = True) -> Any:
    completed = subprocess.run([str(CLI), *args], cwd=REPO_ROOT, capture_output=True, text=True, encoding="utf-8-sig", check=False)
    if completed.returncode:
        raise RuntimeError(f"CLI failed ({completed.returncode}): {' '.join(args)}\n{completed.stderr}\n{completed.stdout}")
    return json.loads(completed.stdout) if parse_json else completed.stdout


def read_csv(path: Path) -> list[dict[str, str]]:
    with path.open(encoding="utf-8-sig", newline="") as stream:
        return list(csv.DictReader(stream))


def float_or_none(value: Any) -> float | None:
    try:
        if value is None or value == "":
            return None
        number = float(value)
        return number if number == number else None
    except (TypeError, ValueError):
        return None


def near_mz(left: Any, right: float) -> bool:
    value = float_or_none(left)
    return value is not None and abs(value - right) <= max(abs(right) * 20e-6, 0.005)


def load_parameter_transitions(path: Path) -> dict[str, dict[str, Any]]:
    if not path.is_file():
        raise FileNotFoundError(f"Parameter workbook does not exist: {path}")
    workbook = load_workbook(path, read_only=True, data_only=True)
    try:
        sheet = workbook["Tabelle1"]
        rows = sheet.iter_rows(values_only=True)
        headers: tuple[Any, ...] | None = None
        for row in rows:
            if row and row[0] == "Parameter" and "Quantifier" in row:
                headers = row
                break
        if headers is None:
            raise RuntimeError("Could not find the MRM parameter header row in Tabelle1")
        indices = {str(value): index for index, value in enumerate(headers) if value is not None}
        required = {
            "Parameter", "Precursor m/z (14.09.2026)", "Product 1 m/z", "Product 2 m/z",
            "Product 3 m/z", "Quantifier", "Qualifier", "Ionisation",
        }
        missing = sorted(required - indices.keys())
        if missing:
            raise RuntimeError(f"Parameter workbook is missing required columns: {missing}")

        name_to_target = {name: target_id for target_id, name in PARAMETER_ROWS.items()}
        result: dict[str, dict[str, Any]] = {}
        for row in rows:
            if not row:
                continue
            compound = str(row[indices["Parameter"]] or "").strip()
            target_id = name_to_target.get(compound)
            if target_id is None:
                continue
            if target_id in result:
                raise RuntimeError(f"Parameter workbook contains duplicate analyte rows for {compound}")

            def number(column: str) -> float | None:
                value = row[indices[column]]
                return float(value) if isinstance(value, (int, float)) else None

            polarity_text = str(row[indices["Ionisation"]] or "").strip().casefold()
            if polarity_text not in {"pos", "neg"}:
                raise RuntimeError(f"Unknown ionisation mode for {compound}: {polarity_text!r}")
            quantifier = number("Quantifier")
            if quantifier is None:
                raise RuntimeError(f"No quantifier m/z is specified for {compound}")
            result[target_id] = {
                "parameter_name": compound,
                "precursor_mz": number("Precursor m/z (14.09.2026)"),
                "products": [number(f"Product {index} m/z") for index in (1, 2, 3)],
                "quantifier_product_mz": quantifier,
                "qualifier_product_mz": number("Qualifier"),
                "ionisation": polarity_text,
                "polarity": -1 if polarity_text == "neg" else 1,
            }

        settings_prefix_to_target = {
            prefix: target_id for target_id, prefix in SETTINGS_TARGET_PREFIXES.items()
        }
        settings_levels: dict[str, tuple[float, ...]] = {}
        settings_channels: dict[str, list[str]] = defaultdict(list)
        for row in workbook["Einstellungen"].iter_rows(values_only=True):
            if len(row) < 21 or row[2] != "Target" or not row[1]:
                continue
            channel_name = str(row[1]).strip()
            target_id = next(
                (target for prefix, target in settings_prefix_to_target.items() if channel_name.startswith(prefix)),
                None,
            )
            if target_id is None:
                continue
            values = tuple(float(value) for value in row[6:21] if isinstance(value, (int, float)))
            if len(values) != 15 or any(value <= 0 for value in values):
                raise RuntimeError(f"Expected 15 positive calibration levels in Einstellungen for {channel_name}")
            if target_id in settings_levels and settings_levels[target_id] != values:
                raise RuntimeError(f"Target channels for {target_id} have inconsistent calibration levels")
            settings_levels[target_id] = values
            settings_channels[target_id].append(channel_name)

        missing_settings = sorted(set(PARAMETER_ROWS) - settings_levels.keys())
        if missing_settings:
            raise RuntimeError(f"Parameter workbook Einstellungen has no target calibration series for: {missing_settings}")
        for target_id, levels in settings_levels.items():
            result[target_id]["calibration_concentrations"] = levels
            result[target_id]["settings_target_channels"] = sorted(settings_channels[target_id])

        missing_targets = sorted(set(PARAMETER_ROWS) - result.keys())
        if missing_targets:
            raise RuntimeError(f"Parameter workbook has no MRM row for targets: {missing_targets}")
        return result
    finally:
        workbook.close()


def extract_peak_data(project: Path, work: Path) -> list[dict[str, Any]]:
    columns = [
        "analysis", "chromatogram_id", "channel", "precursor_mz", "product_mz", "peak_id",
        "rt", "rt_start", "rt_end", "area", "height", "snr", "integration_status",
        "integration_algorithm", "width", "number_points",
    ]
    columns_path = work / "peak_cols.json"
    columns_path.write_text(json.dumps(columns, indent=2) + "\n", encoding="utf-8")
    inventory = run_cli([
        "result", "get", "--project-path", str(project), "--operation-instance", "3",
        "--output-port", "chromatogram_peaks_result",
    ])
    if not inventory:
        raise RuntimeError("No peak result found")
    result_id = max(inventory, key=lambda row: (int(row.get("workflow_revision") or 0), str(row.get("created_at") or "")))["result_id"]
    rows = []
    while True:
        descriptor = run_cli([
            "result", "get", "--project-path", str(project), "--result-id", str(result_id),
            "--include-data", "--columns-file", str(columns_path), "--limit", "10000",
            "--offset", str(len(rows)),
        ])
        if not descriptor or not descriptor[0].get("data"):
            raise RuntimeError("Peak result was unavailable; inspect its result descriptor.")
        rows.extend(descriptor[0]["data"])
        if not descriptor[0].get("has_more"):
            break
    descriptor[0]["data"] = rows
    output = work / "all_peaks.json"
    output.write_text(json.dumps(descriptor, indent=2) + "\n", encoding="utf-8")
    return rows


def peak_for(
    peaks_by_key: dict[tuple[str, float, float], list[dict[str, Any]]],
    analysis: str,
    precursor: float,
    product: float,
    target_rt_s: float,
) -> dict[str, Any] | None:
    candidates = [
        peak
        for (name, q1, q3), values in peaks_by_key.items()
        if name == analysis and near_mz(q1, precursor) and near_mz(q3, product)
        for peak in values
        if float_or_none(peak.get("rt")) is not None
    ]
    if not candidates:
        return None
    return min(candidates, key=lambda peak: (abs(float(peak["rt"]) - target_rt_s), -float_or_none(peak.get("area") or 0)))


def transition_score(
    compound: str,
    product: float,
    vendor_rows: list[dict[str, str]],
    peaks_by_key: dict[tuple[str, float, float], list[dict[str, Any]]],
    analysis_by_sequence: dict[int, str],
    precursor: float,
) -> dict[str, Any]:
    errors: list[float] = []
    rt_errors: list[float] = []
    matched = 0
    for row in vendor_rows:
        sequence = int(row["sequence"])
        analysis = analysis_by_sequence.get(sequence)
        area = float_or_none(row.get("vendor_area"))
        rt_min = float_or_none(row.get("vendor_rt_min"))
        if not analysis or area is None or area <= 0 or rt_min is None:
            continue
        peak = peak_for(peaks_by_key, analysis, precursor, product, rt_min * 60.0)
        if peak is None:
            continue
        stream_area = float_or_none(peak.get("area"))
        stream_rt = float_or_none(peak.get("rt"))
        if stream_area is None or stream_area <= 0 or stream_rt is None:
            continue
        errors.append(abs(stream_area / area - 1.0) * 100.0)
        rt_errors.append(abs(stream_rt - rt_min * 60.0))
        matched += 1
    return {
        "compound": compound,
        "product_mz": product,
        "match_count": matched,
        "median_area_error_percent": statistics.median(errors) if errors else None,
        "median_rt_error_seconds": statistics.median(rt_errors) if rt_errors else None,
    }


def write_json(path: Path, value: Any) -> None:
    path.write_text(json.dumps(value, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")


def build_plan(project: Path, work: Path, parameter_workbook: Path) -> tuple[list[dict[str, Any]], list[dict[str, Any]], list[dict[str, Any]], list[dict[str, Any]]]:
    manifest_rows = read_csv(work / "input_manifest.csv")
    vendor_rows = read_csv(work / "vendor_results.csv")
    parameter_transitions = load_parameter_transitions(parameter_workbook)
    manifest_by_sequence = {int(row["sequence"]): row for row in manifest_rows}
    analysis_by_sequence = {sequence: row["analysis"] for sequence, row in manifest_by_sequence.items()}
    peaks = extract_peak_data(project, work)
    polarities_by_transition: dict[tuple[float, float], set[int]] = defaultdict(set)
    peaks_by_key: dict[tuple[str, float, float], list[dict[str, Any]]] = defaultdict(list)
    products_by_precursor: dict[float, set[float]] = defaultdict(set)
    for peak in peaks:
        q1 = float_or_none(peak.get("precursor_mz"))
        q3 = float_or_none(peak.get("product_mz"))
        if q1 is None or q3 is None or q1 <= 0 or q3 <= 0:
            continue
        peaks_by_key[(str(peak["analysis"]), q1, q3)].append(peak)
        products_by_precursor[q1].add(q3)
        polarity = re.match(r"^\d+-\d+MS\(E([+-])\)m/z ", str(peak.get("chromatogram_id", "")))
        if polarity:
            polarities_by_transition[(q1, q3)].add(1 if polarity[1] == "+" else -1)

    method: list[dict[str, Any]] = []
    mapping: list[dict[str, Any]] = []
    calibration_assignments: list[dict[str, Any]] = []
    quantification_assignments: list[dict[str, Any]] = []
    calibration_screen_rows: list[dict[str, Any]] = []
    saturation_screen_rows: list[dict[str, Any]] = []
    standard_transitions, standard_audit = load_standard_transitions(parameter_workbook)
    standard_ids = {name: "is_" + target for target, name in CORRESPONDING_STANDARDS.items()}
    for standard_name, (q1, q3) in standard_transitions.items():
        acquired = [(a, b) for a, b in polarities_by_transition if near_mz(a, q1) and near_mz(b, q3)]
        if len(acquired) != 1 or len(polarities_by_transition[acquired[0]]) != 1:
            raise RuntimeError(f"Internal standard transition not uniquely found in peaks: {standard_name} {q1}→{q3}")
        q1, q3 = acquired[0]
        polarity = next(iter(polarities_by_transition[(q1, q3)]))
        rt_values = [float(row["vendor_rt_min"]) * 60 for row in vendor_rows
                     if row["compound"] == standard_name and int(row["sequence"]) in QC_SEQUENCES
                     and float_or_none(row.get("vendor_rt_min")) is not None]
        if not rt_values:
            raise RuntimeError(f"No QC retention time for internal standard {standard_name}")
        method.append({
            "target_id": standard_ids[standard_name], "role": "internal_standard",
            "internal_standard_id": None, "normalization": "none", "response_metric": "area",
            "enabled": True,
            "quantifier_polarity": polarity, "quantifier_precursor_mz": q1, "quantifier_product_mz": q3,
            "quantifier_mz_tolerance_ppm": 20.0, "qualifier_polarity": None,
            "qualifier_precursor_mz": None, "qualifier_product_mz": None, "qualifier_mz_tolerance_ppm": None,
            "rt": statistics.median(rt_values), "rt_tolerance": 15.0,
        })
    filename_concentrations = sorted({
        float(row["nominal_concentration"])
        for row in manifest_rows if row["sample_type"] == "calibrator"
    })
    if len(filename_concentrations) != 15:
        raise RuntimeError(f"Expected 15 calibrator concentrations parsed from filenames; found {len(filename_concentrations)}")
    level_by_concentration = {value: index for index, value in enumerate(filename_concentrations, start=1)}

    for target_id, display, quantifier_report, qualifier_report, expected_q1 in TARGETS:
        concentration_factor = CONCENTRATION_FACTORS.get(target_id, 1.0)
        transition = parameter_transitions[target_id]
        target_concentrations = list(transition["calibration_concentrations"])
        if len(target_concentrations) != len(filename_concentrations):
            raise RuntimeError(f"Filename and workbook calibration series differ in length for {display}")
        concentration_ratios = [
            target_value / filename_value
            for target_value, filename_value in zip(target_concentrations, filename_concentrations)
        ]
        workbook_to_filename_factor = statistics.median(concentration_ratios)
        if any(abs(ratio - workbook_to_filename_factor) > max(abs(workbook_to_filename_factor) * 1e-6, 1e-9) for ratio in concentration_ratios):
            raise RuntimeError(f"Workbook calibration series is not a constant scale of filename levels for {display}")
        for level, (filename_value, target_value, ratio) in enumerate(
            zip(filename_concentrations, target_concentrations, concentration_ratios), start=1
        ):
            calibration_screen_rows.append({
                "target_id": target_id,
                "compound": display,
                "level": level,
                "filename_concentration": filename_value,
                "workbook_target_concentration": target_value,
                "target_to_filename_multiplier": ratio,
                "assigned_concentration": filename_value * concentration_factor,
                "screen_status": "combined concentration applied" if concentration_factor != 1.0 else "matches filename",
            })
        filename_qc_concentration = 9.0
        qc_nominal_concentration = filename_qc_concentration * concentration_factor
        q1 = transition["precursor_mz"]
        if q1 is None or not near_mz(q1, expected_q1):
            raise RuntimeError(f"Parameter workbook precursor for {display} differs from its expected precursor: {q1}")
        products = sorted(products_by_precursor.get(q1, set()))
        if len(products) != 2:
            raise RuntimeError(f"Expected two transitions for {display} at precursor {q1}; found {products}")
        quant_vendor = [row for row in vendor_rows if row["compound"] == quantifier_report]
        qc_vendor = [row for row in quant_vendor if int(row["sequence"]) in QC_SEQUENCES]
        rt_values = [float(row["vendor_rt_min"]) * 60.0 for row in qc_vendor if float_or_none(row.get("vendor_rt_min")) is not None and float_or_none(row.get("vendor_area")) is not None]
        if not rt_values:
            rt_values = [float(row["vendor_rt_min"]) * 60.0 for row in quant_vendor if float_or_none(row.get("vendor_rt_min")) is not None and float_or_none(row.get("vendor_area")) is not None]
        if not rt_values:
            raise RuntimeError(f"No usable vendor RT values for {display}")
        target_rt = statistics.median(rt_values)

        quantifier_product = transition["quantifier_product_mz"]
        acquired_polarities = polarities_by_transition.get((q1, quantifier_product), set())
        if len(acquired_polarities) != 1:
            raise RuntimeError(f"Ambiguous acquired polarity for {display}: {acquired_polarities}")
        acquired_polarity = next(iter(acquired_polarities))
        if not any(near_mz(product, quantifier_product) for product in products):
            raise RuntimeError(f"Workbook quantifier {quantifier_product} is not present in the acquired traces for {display}: {products}")
        quantifier_score = transition_score(display, quantifier_product, qc_vendor, peaks_by_key, analysis_by_sequence, q1)

        quantifier_rows_by_sequence = {
            int(row["sequence"]): row for row in quant_vendor
        }
        calibrator_saturation: list[dict[str, Any]] = []
        for sample in manifest_rows:
            if sample["sample_type"] != "calibrator":
                continue
            sample_peak = peak_for(
                peaks_by_key, str(sample["analysis"]), q1, quantifier_product, target_rt
            )
            height = float_or_none(sample_peak.get("height")) if sample_peak else None
            filename_concentration = float(sample["nominal_concentration"])
            calibrator_saturation.append({
                "target_id": target_id,
                "compound": display,
                "sample_type": "calibrator",
                "analysis": sample["analysis"],
                "sequence": sample["sequence"],
                "filename_concentration": filename_concentration,
                "calibration_level": level_by_concentration[filename_concentration],
                "quantifier_peak_rt": sample_peak.get("rt") if sample_peak else None,
                "quantifier_peak_height": height,
                "detector_saturation_code": DETECTOR_SATURATION_CODE,
                "detector_saturation_fraction": DETECTOR_SATURATION_FRACTION,
                "detector_saturation_threshold": DETECTOR_SATURATION_THRESHOLD,
                "peak_height_percent_of_ceiling": None,
                "trace_saturated": None,
                "vendor_cal_point": quantifier_rows_by_sequence.get(int(sample["sequence"]), {}).get("vendor_cal_point", ""),
            })
        saturated_levels: set[int] = set()
        for row in calibrator_saturation:
            row["calibration_level_saturated"] = None
            allowed = calibration_level_allowed(target_id, row["filename_concentration"], str(row["vendor_cal_point"]))
            if not allowed:
                row["calibration_action"] = ("excluded by project override" if (target_id, row["filename_concentration"]) in CALIBRATION_LEVEL_OVERRIDES
                                             else "excluded by vendor calibration-point flag")
            else:
                row["calibration_action"] = "eligible by project override" if (target_id, row["filename_concentration"]) in CALIBRATION_LEVEL_OVERRIDES else "eligible"
            saturation_screen_rows.append(row)

        for sample in manifest_rows:
            if sample["sample_type"] != "qc":
                continue
            sample_peak = peak_for(
                peaks_by_key, str(sample["analysis"]), q1, quantifier_product, target_rt
            )
            height = float_or_none(sample_peak.get("height")) if sample_peak else None
            saturation_screen_rows.append({
                "target_id": target_id,
                "compound": display,
                "sample_type": "qc",
                "analysis": sample["analysis"],
                "sequence": sample["sequence"],
                "filename_concentration": sample["nominal_concentration"],
                "calibration_level": "",
                "quantifier_peak_rt": sample_peak.get("rt") if sample_peak else None,
                "quantifier_peak_height": height,
                "detector_saturation_code": DETECTOR_SATURATION_CODE,
                "detector_saturation_fraction": DETECTOR_SATURATION_FRACTION,
                "detector_saturation_threshold": DETECTOR_SATURATION_THRESHOLD,
                "peak_height_percent_of_ceiling": None,
                "trace_saturated": None,
                "vendor_cal_point": "",
                "calibration_level_saturated": "",
                "calibration_action": "QC only; saturation not assessed",
            })

        qualifier_vendor = [row for row in vendor_rows if row["compound"] == qualifier_report]
        qualifier_vendor = [row for row in qualifier_vendor if float_or_none(row.get("vendor_area")) is not None and float_or_none(row.get("vendor_rt_min")) is not None]
        parameter_qualifier_product = transition["qualifier_product_mz"]
        qualifier_product = parameter_qualifier_product if parameter_qualifier_product is not None and any(
            near_mz(product, parameter_qualifier_product) for product in products
        ) else None
        qualifier_score = transition_score(display, qualifier_product, qualifier_vendor, peaks_by_key, analysis_by_sequence, q1) if qualifier_product is not None else None

        standard_candidates = []
        for standard_name in INTERNAL_STANDARDS:
            rows = [row for row in vendor_rows if row["compound"] == standard_name and int(row["sequence"]) in QC_SEQUENCES and float_or_none(row.get("vendor_rt_min")) is not None]
            if rows:
                standard_rt = statistics.median(float(row["vendor_rt_min"]) * 60.0 for row in rows)
                standard_candidates.append((abs(standard_rt - target_rt), standard_name, standard_rt))
        if not standard_candidates:
            raise RuntimeError("No internal-standard RTs could be read from the vendor PDF")
        corresponding = CORRESPONDING_STANDARDS.get(target_id)
        selected = next((item for item in standard_candidates if item[1] == corresponding), None)
        if corresponding and selected is None:
            raise RuntimeError(f"No vendor QC retention time for corresponding standard {corresponding}")
        _, closest_standard, standard_rt = selected or min(standard_candidates)

        method.append({
            "target_id": target_id,
            "role": "analyte",
            "internal_standard_id": standard_ids[closest_standard],
            "normalization": "internal_standard",
            "response_metric": "area",
            "regression_model": "wagner",
            "weighting": "none",
            "intercept_mode": "free",
            "replicate_mode": "individual",
            "enabled": True,
            "quantifier_polarity": acquired_polarity,
            "quantifier_precursor_mz": q1,
            "quantifier_product_mz": quantifier_product,
            "quantifier_mz_tolerance_ppm": 20.0,
            "qualifier_polarity": acquired_polarity if qualifier_product is not None else None,
            "qualifier_precursor_mz": q1 if qualifier_product is not None else None,
            "qualifier_product_mz": qualifier_product,
            "qualifier_mz_tolerance_ppm": 20.0 if qualifier_product is not None else None,
            "rt": target_rt,
            # The 0.045 venlafaxine calibrator has a later unrelated candidate
            # outside the vendor retention-time window.
            "rt_tolerance": 10.0 if target_id == "venlafaxine" else 15.0,
        })

        mapping.append({
            "target_id": target_id,
            "compound": display,
            "parameter_workbook_row": transition["parameter_name"],
            "parameter_products_mz": ";".join(str(value) for value in transition["products"] if value is not None),
            "settings_target_channels": ";".join(transition["settings_target_channels"]),
            "filename_calibration_range": f"{filename_concentrations[0]}–{filename_concentrations[-1]}",
            "workbook_target_calibration_range": f"{target_concentrations[0]}–{target_concentrations[-1]}",
            "workbook_to_filename_concentration_factor": workbook_to_filename_factor,
            "assigned_concentration_factor": concentration_factor,
            "filename_qc_concentration": filename_qc_concentration,
            "assigned_qc_nominal_concentration": qc_nominal_concentration,
            "ionisation": transition["ionisation"],
            "acquired_polarity": acquired_polarity,
            "pdf_quantifier_section": quantifier_report,
            "precursor_mz": q1,
            "quantifier_product_mz": quantifier_product,
            "quantifier_vendor_qc_median_area_error_percent": quantifier_score["median_area_error_percent"],
            "quantifier_vendor_qc_matches": quantifier_score["match_count"],
            "parameter_qualifier_product_mz": parameter_qualifier_product,
            "qualifier_product_mz": qualifier_product,
            "qualifier_acquired": qualifier_product is not None,
            "detector_saturation_code": DETECTOR_SATURATION_CODE,
            "saturated_calibration_levels": ";".join(
                str(filename_concentrations[level - 1]) for level in sorted(saturated_levels)
            ),
            "saturated_calibration_level_count": len(saturated_levels),
            "qualifier_vendor_matches": qualifier_score["match_count"] if qualifier_score else 0,
            "target_rt_seconds": target_rt,
            "target_rt_minutes": target_rt / 60.0,
            "selected_pdf_internal_standard": closest_standard,
            "internal_standard_selection": "corresponding" if selected else "closest retention time",
            "internal_standard_spike_concentration": 10.0,
            "selected_internal_standard_rt_seconds": standard_rt,
            "selected_internal_standard_delta_seconds": abs(standard_rt - target_rt),
            "internal_standard_transition_available_in_lcd": True,
            "internal_standard_precursor_mz": standard_transitions[closest_standard][0],
            "internal_standard_quantifier_mz": standard_transitions[closest_standard][1],
        })

        for sample in manifest_rows:
            sequence = int(sample["sequence"])
            if sample["sample_type"] == "calibrator":
                calibration_level = level_by_concentration[float(sample["nominal_concentration"])]
                if calibration_level in saturated_levels:
                    continue
                vendor_point = quantifier_rows_by_sequence.get(sequence, {}).get("vendor_cal_point", "")
                vendor_area = quantifier_rows_by_sequence.get(sequence, {}).get("vendor_area", "")
                if not calibration_level_allowed(target_id, float(sample["nominal_concentration"]), vendor_point) or not vendor_area:
                    continue
                filename_concentration = float(sample["nominal_concentration"])
                calibration_level = level_by_concentration[filename_concentration]
                concentration = filename_concentration * concentration_factor
                calibration_assignments.append({
                    "analysis": sample["analysis"],
                    "target_id": target_id,
                    "calibration_level": calibration_level,
                    "nominal_concentration": concentration,
                    "dilution_factor": 1.0,
                    "concentration_unit": UNIT,
                })
            else:
                sample_type = sample["sample_type"]
                if sample_type not in {"blank", "qc", "unknown"}:
                    continue
                assignment = {
                    "analysis": sample["analysis"],
                    "target_id": target_id,
                    "sample_type": sample_type,
                    "dilution_factor": 1.0,
                    "concentration_unit": UNIT,
                }
                if sample_type == "qc":
                    assignment["nominal_concentration"] = float(sample["nominal_concentration"]) * concentration_factor
                quantification_assignments.append(assignment)

    for sample in manifest_rows:
        for standard_id in standard_ids.values():
            assignment = {
                "analysis": sample["analysis"], "target_id": standard_id,
                "nominal_concentration": 10.0, "dilution_factor": 1.0, "concentration_unit": UNIT,
            }
            if sample["sample_type"] == "calibrator":
                assignment["calibration_level"] = level_by_concentration[float(sample["nominal_concentration"])]
                calibration_assignments.append(assignment)
            elif sample["sample_type"] in {"blank", "qc", "unknown"}:
                assignment["sample_type"] = sample["sample_type"]
                quantification_assignments.append(assignment)

    with (work / "internal_standard_transition_audit.csv").open("w", encoding="utf-8-sig", newline="") as stream:
        writer = csv.DictWriter(stream, fieldnames=list(standard_audit[0]))
        writer.writeheader()
        writer.writerows(standard_audit)

    calibration_counts = Counter(row["target_id"] for row in calibration_assignments)
    for item in mapping:
        count = calibration_counts[item["target_id"]]
        if count < 3:
            raise RuntimeError(f"Only {count} vendor-accepted calibrators for {item['compound']}")

    write_json(work / "mrm_method.json", method)
    write_json(work / "calibration_assignments.json", calibration_assignments)
    write_json(work / "quantification_assignments.json", quantification_assignments)
    quality_limits = {
        "require_qualifier": True,
        "min_quantifier_snr": 10.0,
        "min_qualifier_snr": 3.0,
        "min_internal_standard_snr": 3.0,
        "qualifier_ratio_tolerance_percent": 30.0,
        "min_internal_standard_fraction": 0.2,
    }
    write_json(work / "calibration_parameters.json", {
        "mrm_quantification_method": method,
        "mrm_calibration_analyses_assignments": calibration_assignments,
        "transition_tolerance_ppm": 20.0,
        "minimum_calibration_points": 3,
        **quality_limits,
    })
    write_json(work / "quantification_parameters.json", {
        "mrm_quantification_analyses_assignments": quantification_assignments,
        **quality_limits,
        "qc_max_relative_error": 20.0,
    })
    with (work / "target_transition_mapping.csv").open("w", encoding="utf-8-sig", newline="") as stream:
        writer = csv.DictWriter(stream, fieldnames=list(mapping[0]))
        writer.writeheader()
        writer.writerows(mapping)
    with (work / "target_calibration_screen.csv").open("w", encoding="utf-8-sig", newline="") as stream:
        writer = csv.DictWriter(stream, fieldnames=list(calibration_screen_rows[0]))
        writer.writeheader()
        writer.writerows(calibration_screen_rows)
    with (work / "saturation_screen.csv").open("w", encoding="utf-8-sig", newline="") as stream:
        writer = csv.DictWriter(stream, fieldnames=list(saturation_screen_rows[0]))
        writer.writeheader()
        writer.writerows(saturation_screen_rows)
    write_json(work / "workflow_plan_summary.json", {
        "target_count": len(method),
        "calibration_assignment_rows": len(calibration_assignments),
        "quantification_assignment_rows": len(quantification_assignments),
        "calibration_counts_per_target": dict(calibration_counts),
        "sample_type_counts": dict(Counter(row["sample_type"] for row in quantification_assignments)),
        "filename_calibration_concentrations": filename_concentrations,
        "target_calibration_screen": str(work / "target_calibration_screen.csv"),
        "saturation_screen": str(work / "saturation_screen.csv"),
        "detector_saturation_code": DETECTOR_SATURATION_CODE,
        "detector_saturation_fraction": DETECTOR_SATURATION_FRACTION,
        "detector_saturation_threshold": DETECTOR_SATURATION_THRESHOLD,
        "saturated_calibration_level_count_by_target": {
            row["target_id"]: row["saturated_calibration_level_count"] for row in mapping
        },
        "workbook_to_filename_concentration_factors_screen_only": {
            row["target_id"]: row["workbook_to_filename_concentration_factor"] for row in mapping
        },
        "calibration_concentration_source": "filename concentration token; doubled for combined methylbenzotriazole",
        "qc_concentration_source": "filename QC token; doubled for combined methylbenzotriazole",
        "parameter_source": str(parameter_workbook),
        "parameter_sheet": "Tabelle1",
        "internal_standard_transitions_available": True,
        "normalization": "internal standard area ratio; 10 ng/mL spike in all samples",
    })
    return method, calibration_assignments, quantification_assignments, mapping


def add_or_update_operation(project: Path, operation_id: int, operation: str, parameters_path: Path, workflow: dict[str, Any]) -> None:
    existing = next((node for node in workflow["operations"] if int(node["id"]) == operation_id), None)
    if existing is None:
        run_cli([
            "workflow", "operation", "add", "--project-path", str(project), "--operation", operation,
            "--parameters-file", str(parameters_path),
        ])
    else:
        patch_path = parameters_path.with_name(f"operation-{operation_id}-patch.json")
        patch_path.write_text(json.dumps({"parameters": json.loads(parameters_path.read_text(encoding="utf-8"))}, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
        run_cli([
            "workflow", "operation", "update", "--project-path", str(project), "--operation-id", str(operation_id),
            "--patch-file", str(patch_path),
        ])


def apply_workflow(project: Path, work: Path, should_run: bool) -> None:
    workflow = run_cli(["workflow", "get", "--project-path", str(project)])
    if workflow.get("workflow"):
        workflow = workflow["workflow"]

    # TIC and BPC headers can carry a precursor m/z in Shimadzu LCD metadata.
    # Select channels by the vendor's explicit transition-ID form so those
    # summary traces never enter peak detection or downstream quantification.
    for operation_id, operation in (
        (2, "mass_spec.chromatograms.load_chromatograms"),
        (3, "mass_spec.chromatograms.find_chromatogram_peaks"),
    ):
        existing = next(
            (node for node in workflow["operations"] if int(node["id"]) == operation_id),
            None,
        )
        if existing is None or existing.get("operation") != operation:
            raise RuntimeError(f"Expected saved workflow operation {operation_id}: {operation}")
        parameters = dict(existing.get("parameters", {}))
        parameters.update({
            "analysis_name_regex": [],
            "chromatogram_id_regex": [MRM_CHROMATOGRAM_ID_REGEX],
            "ignore_case": False,
        })
        filter_parameters_path = work / f"mrm-channel-filter-operation-{operation_id}.json"
        write_json(filter_parameters_path, parameters)
        add_or_update_operation(project, operation_id, operation, filter_parameters_path, workflow)
        workflow = run_cli(["workflow", "get", "--project-path", str(project)])
        if workflow.get("workflow"):
            workflow = workflow["workflow"]

    add_or_update_operation(project, 4, "mass_spec.chromatograms.mrm_calibration", work / "calibration_parameters.json", workflow)
    workflow = run_cli(["workflow", "get", "--project-path", str(project)])
    if workflow.get("workflow"):
        workflow = workflow["workflow"]
    add_or_update_operation(project, 5, "mass_spec.chromatograms.mrm_quantification", work / "quantification_parameters.json", workflow)

    expected_connections = [
        (3, "chromatogram_peaks_result", 4, "chromatogram_peaks_result"),
        (3, "chromatogram_peaks_result", 5, "chromatogram_peaks_result"),
        (4, "mrm_quantification_method_result", 5, "mrm_quantification_method_result"),
        (4, "mrm_calibration_observations_result", 5, "mrm_calibration_observations_result"),
        (4, "mrm_calibration_models_result", 5, "mrm_calibration_models_result"),
    ]
    workflow = run_cli(["workflow", "get", "--project-path", str(project)])
    if workflow.get("workflow"):
        workflow = workflow["workflow"]
    existing = {
        (int(item["source_operation"]), item["source_port"], int(item["target_operation"]), item["target_port"])
        for item in workflow.get("connections", [])
    }
    for source, source_port, target, target_port in expected_connections:
        if (source, source_port, target, target_port) not in existing:
            run_cli([
                "workflow", "connection", "add", "--project-path", str(project),
                "--source-operation", str(source), "--source-port", source_port,
                "--target-operation", str(target), "--target-port", target_port,
            ])

    metadata = {
        "name": "KARL Shimadzu MRM validation",
        "description": "Shimadzu LCD extraction, chromatographic peak detection, MRM quantification with internal standard area ratios, and comparison with the 2026-11-11 vendor Insight report.",
        "schema_version": 3,
        "workflow_id": "validation-mrm-karl",
        "version": 1,
    }
    workflow = run_cli(["workflow", "get", "--project-path", str(project)])
    if workflow.get("workflow"):
        workflow = workflow["workflow"]
    revision = workflow["metadata"]["definition_revision"]
    metadata_path = work / "workflow_metadata.json"
    write_json(metadata_path, metadata)
    run_cli([
        "workflow", "metadata", "set", "--project-path", str(project), "--metadata-file", str(metadata_path),
        "--revision", str(revision),
    ])
    validation = run_cli(["workflow", "validate", "--project-path", str(project)])
    if not validation.get("valid"):
        raise RuntimeError("Workflow validation failed: " + json.dumps(validation.get("diagnostics", []), ensure_ascii=False))
    if not should_run:
        return

    run = run_cli(["workflow", "run", "--project-path", str(project), "--execution-mode", "pipeline"])
    state = run.get("result", {}).get("state")
    deadline = time.monotonic() + 1800
    poll_connection_failures = 0
    while state in {"queued", "running"}:
        if time.monotonic() > deadline:
            raise TimeoutError("KARL workflow did not finish within 30 minutes")
        time.sleep(2)
        try:
            execution = run_cli(["workflow", "execution", "get", "--project-path", str(project)])
        except RuntimeError as error:
            if "service connection failed while receiving a response" not in str(error):
                raise
            poll_connection_failures += 1
            if poll_connection_failures >= 5:
                raise RuntimeError("Workflow execution polling failed repeatedly after the run was accepted") from error
            continue
        poll_connection_failures = 0
        state = execution.get("state")
    if state != "completed":
        raise RuntimeError(f"KARL workflow ended in state {state!r}")


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("--project", type=Path, default=DEFAULT_PROJECT)
    parser.add_argument("--work", type=Path, default=DEFAULT_WORK)
    parser.add_argument("--parameter-workbook", type=Path, default=DEFAULT_PARAMETER_WORKBOOK)
    parser.add_argument("--apply", action="store_true", help="Add or update calibration and quantification operations")
    parser.add_argument("--run", action="store_true", help="Run the saved workflow after applying it")
    args = parser.parse_args()
    if not args.project.exists():
        raise SystemExit(f"Project does not exist: {args.project}")
    plan = build_plan(args.project, args.work, args.parameter_workbook)
    if args.apply:
        apply_workflow(args.project, args.work, args.run)
    mapping = plan[3]
    print(json.dumps({
        "targets": len(mapping),
        "calibration_assignments": len(plan[1]),
        "quantification_assignments": len(plan[2]),
        "mapping": [
            {
                "compound": row["compound"],
                "quantifier": f"{row['precursor_mz']}->{row['quantifier_product_mz']}",
                "area_error_percent": row["quantifier_vendor_qc_median_area_error_percent"],
                "qualifier": row["qualifier_product_mz"],
                "qualifier_available": row["qualifier_acquired"],
                "rt_min": row["target_rt_minutes"],
            }
            for row in mapping
        ],
        "applied": args.apply,
        "run_requested": args.run,
    }, ensure_ascii=False, indent=2))


if __name__ == "__main__":
    main()
