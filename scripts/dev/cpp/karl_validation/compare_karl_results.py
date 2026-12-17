#!/usr/bin/env python
"""Refresh Karl workflow results and build a vendor comparison report."""

from __future__ import annotations

import argparse
import csv
import html
import json
import math
import re
import statistics
import subprocess
from collections import Counter, defaultdict
from pathlib import Path
from typing import Any


REPO_ROOT = Path(__file__).resolve().parents[4]
DEFAULT_PROJECT = REPO_ROOT / "tmp" / "projects" / "validation-mrm-karl.sf"
DEFAULT_WORK = REPO_ROOT / "tmp" / "scratch" / "validation-mrm-karl"
DEFAULT_OUTPUT = DEFAULT_WORK / "report"
CLI = REPO_ROOT / "tmp" / "packaged_build" / "bin" / "streamfind.exe"
MRM_CHROMATOGRAM_ID_REGEX = (
    r"^[0-9]+-[0-9]+MS\(E[+-]\)m/z [0-9]+(?:\.[0-9]+)?>[0-9]+(?:\.[0-9]+)?$"
)
MRM_CHROMATOGRAM_ID = re.compile(MRM_CHROMATOGRAM_ID_REGEX)

MODEL_COLUMNS = [
    "calibration_id", "target_id", "model", "weighting", "intercept_mode",
    "coefficient_0", "coefficient_1", "coefficient_2", "coefficient_3",
    "r_squared", "adjusted_r_squared", "rmse", "n_points", "range_min", "range_max",
    "calibration_limit_min", "calibration_limit_max", "distinct_levels",
    "min_replicates_per_level", "max_replicates_per_level", "replicate_mode",
    "replicate_status", "calibration_acceptance_status", "plugin_status",
    "monotonicity_status", "fit_status",
]

CALIBRATION_COLUMNS = [
    "target_id", "analysis", "normalization", "internal_standard_id", "peak_id",
    "peak_rt", "peak_rt_start", "peak_rt_end", "peak_area", "peak_height",
    "qualifier_peak_rt", "qualifier_peak_area", "calibration_level",
    "nominal_concentration", "concentration_unit", "regression_concentration",
    "dilution_factor", "response", "internal_standard_response", "response_ratio",
    "included", "back_calculated_concentration", "residual", "relative_residual",
    "exclusion_reason", "calibration_replicate_count", "calibration_level_status",
    "qualifier_ratio", "quantifier_snr", "qualifier_snr", "internal_standard_snr",
    "qualifier_ratio_reference", "qualifier_ratio_sd", "qualifier_ratio_deviation_percent",
    "qualifier_ratio_reference_count", "internal_standard_response_reference", "internal_standard_fraction",
    "quality_status", "quality_flags",
    "calibration_id",
]

QUANTIFICATION_COLUMNS = [
    "analysis", "target_id", "sample_type", "nominal_concentration",
    "calculated_concentration", "final_concentration", "concentration_unit",
    "dilution_factor", "normalization", "internal_standard_id", "internal_standard_status",
    "response", "internal_standard_response", "internal_standard_concentration", "response_ratio",
    "peak_id", "peak_rt", "peak_rt_start", "peak_rt_end", "peak_area", "peak_height",
    "quantifier_status", "candidate_count", "qualifier_status", "qualifier_ratio", "rt_error",
    "qualifier_ratio_pass", "rt_error", "status", "qc_status", "calibration_range_status",
    "quantifier_snr", "qualifier_snr", "internal_standard_snr", "qualifier_ratio_reference",
    "qualifier_ratio_sd", "qualifier_ratio_deviation_percent", "qualifier_ratio_reference_count",
    "internal_standard_response_reference", "internal_standard_fraction", "quality_status", "quality_flags", "blank_status",
    "accuracy_percent", "flags",
]


def run_cli(arguments: list[str]) -> Any:
    completed = subprocess.run(
        [str(CLI), *arguments], cwd=REPO_ROOT, capture_output=True, text=True, encoding="utf-8-sig", check=False
    )
    if completed.returncode:
        raise RuntimeError(
            f"CLI failed ({completed.returncode}): {' '.join(arguments)}\n"
            f"{completed.stderr}\n{completed.stdout}"
        )
    return json.loads(completed.stdout)


def write_json(path: Path, value: Any) -> None:
    path.write_text(json.dumps(value, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")


def read_csv(path: Path) -> list[dict[str, str]]:
    with path.open(encoding="utf-8-sig", newline="") as stream:
        return list(csv.DictReader(stream))


def fetch_result(project: Path, work: Path, operation: int, port: str, columns: list[str], name: str) -> list[dict[str, Any]]:
    columns_path = work / f"{name}_columns.json"
    columns_path.write_text(json.dumps(columns, indent=2) + "\n", encoding="utf-8")
    descriptors = run_cli([
        "result", "get", "--project-path", str(project),
        "--operation-instance", str(operation), "--output-port", port,
    ])
    if not descriptors:
        raise RuntimeError(f"No result descriptor found for operation {operation}, port {port}")
    descriptor = max(
        descriptors,
        key=lambda row: (int(row.get("workflow_revision") or 0), str(row.get("created_at") or "")),
    )
    result_id = descriptor.get("result_id")
    if not result_id:
        raise RuntimeError(f"Result descriptor for operation {operation}, port {port} has no result_id")
    rows = []
    while True:
        descriptor = run_cli([
            "result", "get", "--project-path", str(project), "--result-id", str(result_id),
            "--include-data", "--columns-file", str(columns_path), "--limit", "10000", "--offset", str(len(rows)),
        ])
        if not descriptor or not descriptor[0].get("data"):
            raise RuntimeError(f"Result {operation}/{port} was unavailable")
        rows.extend(descriptor[0]["data"])
        if not descriptor[0].get("has_more"):
            break
    descriptor[0]["data"] = rows
    write_json(work / f"{name}.json", descriptor)
    return rows


def number(value: Any) -> float | None:
    try:
        result = float(value)
        return result if math.isfinite(result) else None
    except (TypeError, ValueError):
        return None


def median(values: list[float]) -> float | None:
    usable = [value for value in values if math.isfinite(value)]
    return statistics.median(usable) if usable else None


def canonical_analysis(value: Any) -> str:
    return str(value or "").strip().casefold()


def write_csv(path: Path, rows: list[dict[str, Any]], columns: list[str] | None = None) -> None:
    if columns is None:
        columns = list(dict.fromkeys(key for row in rows for key in row))
    with path.open("w", encoding="utf-8-sig", newline="") as stream:
        writer = csv.DictWriter(stream, fieldnames=columns, extrasaction="ignore")
        writer.writeheader()
        writer.writerows(rows)


def fmt(value: Any, digits: int = 3) -> str:
    parsed = number(value)
    if parsed is None:
        return "—"
    return f"{parsed:,.{digits}f}"


def esc(value: Any) -> str:
    return html.escape(str(value if value is not None else "—"))


def table(headers: list[tuple[str, str]], rows: list[dict[str, Any]], *, row_class: str = "") -> str:
    head = "".join(f"<th>{esc(label)}</th>" for _, label in headers)
    body_rows = []
    for row in rows:
        cells = "".join(f"<td>{esc(row.get(key))}</td>" for key, _ in headers)
        klass = f' class="{row_class(row)}"' if callable(row_class) else (f' class="{row_class}"' if row_class else "")
        body_rows.append(f"<tr{klass}>{cells}</tr>")
    return f"<div class=\"table-scroll\"><table><thead><tr>{head}</tr></thead><tbody>{''.join(body_rows)}</tbody></table></div>"


def accuracy_chart(summaries: list[dict[str, Any]]) -> str:
    usable = [row for row in summaries if row["qc_median_accuracy_error_percent"] is not None]
    if not usable:
        return "<p>No QC concentration results were available for the chart.</p>"
    width = 900
    label_width = 220
    plot_width = 600
    row_height = 25
    height = 48 + len(usable) * row_height
    max_value = max(40.0, max(row["qc_median_accuracy_error_percent"] for row in usable))
    max_value = min(150.0, max_value)
    nodes = [f'<svg viewBox="0 0 {width} {height}" role="img" aria-label="Median absolute QC accuracy error by analyte">']
    for tick in (0, 20, 40, 60, 80, 100, 120):
        if tick > max_value:
            continue
        x = label_width + plot_width * tick / max_value
        nodes.append(f'<line x1="{x:.1f}" y1="24" x2="{x:.1f}" y2="{height - 12}" class="grid"/>')
        nodes.append(f'<text x="{x:.1f}" y="16" text-anchor="middle" class="axis">{tick}%</text>')
    threshold_x = label_width + plot_width * min(20.0, max_value) / max_value
    nodes.append(f'<line x1="{threshold_x:.1f}" y1="22" x2="{threshold_x:.1f}" y2="{height - 10}" class="threshold"/>')
    for index, row in enumerate(usable):
        y = 38 + index * row_height
        value = row["qc_median_accuracy_error_percent"]
        bar_width = plot_width * min(value, max_value) / max_value
        color = "#21865b" if value <= 20 else "#cf7a13"
        nodes.append(f'<text x="{label_width - 10}" y="{y + 4}" text-anchor="end" class="chart-label">{esc(row["compound"])}</text>')
        nodes.append(f'<rect x="{label_width}" y="{y - 8}" width="{bar_width:.1f}" height="14" rx="4" fill="{color}"/>')
        nodes.append(f'<text x="{label_width + bar_width + 7:.1f}" y="{y + 4}" class="chart-value">{value:.1f}%</text>')
    nodes.append("</svg>")
    return "".join(nodes)


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("--project", type=Path, default=DEFAULT_PROJECT)
    parser.add_argument("--work", type=Path, default=DEFAULT_WORK)
    parser.add_argument("--output", type=Path, default=DEFAULT_OUTPUT)
    args = parser.parse_args()
    if not args.project.exists():
        raise SystemExit(f"Project does not exist: {args.project}")
    args.output.mkdir(parents=True, exist_ok=True)

    workflow = run_cli(["workflow", "get", "--project-path", str(args.project)])
    if workflow.get("workflow"):
        workflow = workflow["workflow"]
    operations = {int(row["id"]): row for row in workflow.get("operations", [])}
    for operation_id in (2, 3):
        operation = operations.get(operation_id, {})
        parameters = operation.get("parameters", {})
        if parameters.get("chromatogram_id_regex") != [MRM_CHROMATOGRAM_ID_REGEX]:
            raise RuntimeError(f"Operation {operation_id} does not have the strict MRM transition filter")
        if parameters.get("analysis_name_regex") != [] or parameters.get("ignore_case") is not False:
            raise RuntimeError(f"Operation {operation_id} has unexpected analysis/case filters")

    peak_rows = fetch_result(
        args.project, args.work, 3, "chromatogram_peaks_result",
        ["analysis", "chromatogram_id", "channel", "precursor_mz", "product_mz", "peak_id", "rt", "rt_start", "rt_end", "area", "height"],
        "peaks_current",
    )
    peak_channel_ids = {
        str(row.get("chromatogram_id") or row.get("channel") or "") for row in peak_rows
    }
    invalid_peak_channels = sorted(channel for channel in peak_channel_ids if not MRM_CHROMATOGRAM_ID.fullmatch(channel))
    if invalid_peak_channels:
        raise RuntimeError(f"Non-MRM channel IDs remain in peak output: {invalid_peak_channels[:10]}")
    tic_bpc_peak_count = sum(
        " TIC" in str(row.get("chromatogram_id") or row.get("channel") or "")
        or " BPC" in str(row.get("chromatogram_id") or row.get("channel") or "")
        for row in peak_rows
    )
    if tic_bpc_peak_count:
        raise RuntimeError(f"Found {tic_bpc_peak_count} TIC/BPC peaks after channel filtering")

    header_rows = fetch_result(
        args.project, args.work, 1, "chromatograms_headers_result",
        ["analysis", "chromatogram_id", "precursor_mz", "product_mz", "polarity"], "loaded_mrm_headers",
    )
    header_channel_counts = Counter(str(row.get("chromatogram_id") or "") for row in header_rows)
    mrm_header_ids = sorted(channel for channel in header_channel_counts if MRM_CHROMATOGRAM_ID.fullmatch(channel))
    tic_bpc_header_count = sum(
        1 for channel in header_channel_counts if " TIC" in channel or " BPC" in channel
    )
    if len(mrm_header_ids) != 47 or any(header_channel_counts[channel] != len(read_csv(args.work / "input_manifest.csv")) for channel in mrm_header_ids):
        raise RuntimeError("Header audit did not confirm 47 MRM transition IDs in every manifest analysis")

    models = fetch_result(args.project, args.work, 4, "mrm_calibration_models_result", MODEL_COLUMNS, "models_current")
    calibration_points = fetch_result(args.project, args.work, 4, "mrm_calibration_observations_result", CALIBRATION_COLUMNS, "calibration_observations_current")
    quantifications = fetch_result(args.project, args.work, 5, "mrm_quantification_result", QUANTIFICATION_COLUMNS, "quantification_current")

    mapping = read_csv(args.work / "target_transition_mapping.csv")
    vendor_rows = read_csv(args.work / "vendor_results.csv")
    manifest = read_csv(args.work / "input_manifest.csv")
    filename_screen = read_csv(args.work / "filename_screen.csv")
    target_calibration_screen = read_csv(args.work / "target_calibration_screen.csv")
    saturation_screen = read_csv(args.work / "saturation_screen.csv")
    input_summary = json.loads((args.work / "input_summary.json").read_text(encoding="utf-8"))
    filename_screen_summary = input_summary.get("filename_concentration_screen", {})
    mapping_by_target = {row["target_id"]: row for row in mapping}
    manifest_by_analysis = {canonical_analysis(row["analysis"]): row for row in manifest}
    saturation_by_target_analysis = {
        (row["target_id"], canonical_analysis(row["analysis"])): row.get("trace_saturated", "").casefold() == "true"
        for row in saturation_screen
    }
    vendor_by_analysis_target: dict[tuple[str, str], dict[str, str]] = {}
    for row in vendor_rows:
        if row.get("report_role") == "quantifier":
            for target_id, method_row in mapping_by_target.items():
                if row.get("compound") == method_row.get("pdf_quantifier_section"):
                    vendor_by_analysis_target[(canonical_analysis(row.get("analysis")), target_id)] = row

    comparison: list[dict[str, Any]] = []
    for source in quantifications:
        target_id = str(source.get("target_id", ""))
        analysis = str(source.get("analysis", ""))
        vendor = vendor_by_analysis_target.get((canonical_analysis(analysis), target_id), {})
        area = number(source.get("peak_area"))
        vendor_area = number(vendor.get("vendor_area"))
        rt = number(source.get("peak_rt"))
        vendor_rt_seconds = (number(vendor.get("vendor_rt_min")) or 0.0) * 60.0 if vendor.get("vendor_rt_min") else None
        concentration = number(source.get("final_concentration"))
        vendor_concentration = number(vendor.get("vendor_concentration_found"))
        manifest_row = manifest_by_analysis.get(canonical_analysis(analysis), {})
        transition = mapping_by_target.get(target_id, {})
        comparison.append({
            "analysis": analysis,
            "sequence": manifest_row.get("sequence", ""),
            "sample_label": manifest_row.get("sample_label", ""),
            "sample_type": source.get("sample_type"),
            "target_id": target_id,
            "compound": transition.get("compound", target_id),
            "precursor_mz": transition.get("precursor_mz"),
            "quantifier_product_mz": transition.get("quantifier_product_mz"),
            "qualifier_product_mz": transition.get("qualifier_product_mz"),
            "nominal_concentration": source.get("nominal_concentration"),
            "streamfind_concentration": concentration,
            "reportable_concentration": (
                concentration if source.get("quality_status") == "pass"
                and source.get("qualifier_status") == "pass"
                and source.get("calibration_range_status") == "in_range"
                and source.get("sample_type") != "blank"
                and (source.get("sample_type") != "qc" or source.get("qc_status") == "pass") else None
            ),
            "vendor_concentration": vendor_concentration,
            "concentration_difference_percent_vs_vendor": ((concentration / vendor_concentration - 1.0) * 100.0 if concentration is not None and vendor_concentration not in (None, 0.0) else None),
            "streamfind_area": area,
            "normalization": source.get("normalization"),
            "internal_standard_id": source.get("internal_standard_id"),
            "internal_standard_status": source.get("internal_standard_status"),
            "internal_standard_response": source.get("internal_standard_response"),
            "internal_standard_concentration": source.get("internal_standard_concentration"),
            "response_ratio": source.get("response_ratio"),
            "vendor_area": vendor_area,
            "area_difference_percent_vs_vendor": ((area / vendor_area - 1.0) * 100.0 if area is not None and vendor_area not in (None, 0.0) else None),
            "streamfind_rt_seconds": rt,
            "vendor_rt_seconds": vendor_rt_seconds,
            "rt_difference_seconds_vs_vendor": (rt - vendor_rt_seconds if rt is not None and vendor_rt_seconds is not None else None),
            "accuracy_percent_vs_nominal": source.get("accuracy_percent"),
            "quantifier_status": source.get("quantifier_status"),
            "qualifier_status": source.get("qualifier_status"),
            "identification_status": (
                "unconfirmed" if source.get("qualifier_status") == "not_configured"
                else source.get("qualifier_status")
            ),
            "overall_status": source.get("status"),
            "qc_status": source.get("qc_status"),
            "detector_saturated": (
                True if saturation_by_target_analysis.get((target_id, canonical_analysis(analysis))) else None
            ),
            "calibration_range_status": source.get("calibration_range_status"),
            "flags": source.get("flags"),
            **{field: source.get(field) for field in (
                "quantifier_snr", "qualifier_snr", "internal_standard_snr", "qualifier_ratio",
                "qualifier_ratio_reference", "qualifier_ratio_sd", "qualifier_ratio_deviation_percent",
                "qualifier_ratio_reference_count", "qualifier_ratio_pass", "internal_standard_response_reference",
                "internal_standard_fraction", "quality_status", "quality_flags", "blank_status",
            )},
        })

    qc_by_target: dict[str, list[dict[str, Any]]] = defaultdict(list)
    for row in comparison:
        if row["sample_type"] == "qc":
            qc_by_target[row["target_id"]].append(row)
    models_by_target = {str(row.get("target_id")): row for row in models}
    summaries: list[dict[str, Any]] = []
    for target_id, transition in mapping_by_target.items():
        qc_rows = qc_by_target.get(target_id, [])
        acc_errors = [abs(float(value) - 100.0) for row in qc_rows if (value := number(row.get("accuracy_percent_vs_nominal"))) is not None]
        vendor_concentration_errors = [
            abs(float(row["concentration_difference_percent_vs_vendor"]))
            for row in qc_rows if number(row.get("concentration_difference_percent_vs_vendor")) is not None
        ]
        area_errors = [
            abs(float(row["area_difference_percent_vs_vendor"]))
            for row in qc_rows if number(row.get("area_difference_percent_vs_vendor")) is not None
        ]
        rt_errors = [
            abs(float(row["rt_difference_seconds_vs_vendor"]))
            for row in qc_rows if number(row.get("rt_difference_seconds_vs_vendor")) is not None
        ]
        model = models_by_target.get(target_id, {})
        blanks = [row for row in comparison if row["target_id"] == target_id and row["sample_type"] == "blank"]
        blank_values = [value for row in blanks if (value := number(row.get("streamfind_concentration"))) is not None]
        summaries.append({
            "target_id": target_id,
            "compound": transition["compound"],
            "precursor_mz": transition["precursor_mz"],
            "quantifier_product_mz": transition["quantifier_product_mz"],
            "qualifier_product_mz": transition.get("qualifier_product_mz") or "Unavailable in LCD traces" if transition.get("parameter_qualifier_product_mz") and not transition.get("qualifier_acquired") else transition.get("qualifier_product_mz"),
            "fit_status": model.get("fit_status"),
            "model": model.get("model"),
            "weighting": model.get("weighting"),
            "acceptance": model.get("calibration_acceptance_status"),
            "r_squared": number(model.get("r_squared")),
            "points": model.get("n_points"),
            "levels": model.get("distinct_levels"),
            "range": f"{fmt(model.get('range_min'), 4)}–{fmt(model.get('range_max'), 4)} µg/L",
            "qc_matched": sum(row.get("quantifier_status") == "matched" for row in qc_rows),
            "qc_pass": sum(row.get("qc_status") == "pass" for row in qc_rows),
            "qc_failed": sum(row.get("qc_status") in {"fail", "failed"} for row in qc_rows),
            "qc_not_evaluated": sum(row.get("qc_status") == "not_evaluated" for row in qc_rows),
            "qc_total": len(qc_rows),
            "blank_unreliable": sum(row.get("blank_status") == "unreliable" for row in blanks),
            "blank_not_evaluated": sum(row.get("blank_status") in (None, "", "not_evaluated") for row in blanks),
            "blank_above_lower_limit": sum(row.get("blank_status") == "above_calibration_lower_limit" for row in blanks),
            "blank_max_apparent_concentration": max(blank_values) if blank_values else None,
            "qc_median_accuracy_error_percent": median(acc_errors),
            "qc_median_vendor_concentration_error_percent": median(vendor_concentration_errors),
            "qc_median_vendor_area_error_percent": median(area_errors),
            "qc_median_vendor_rt_error_seconds": median(rt_errors),
            "internal_standard_transition_available": transition.get("internal_standard_transition_available_in_lcd"),
        })

    status_counts = Counter(str(row.get("overall_status") or "missing") for row in comparison)
    sample_type_counts = Counter(str(row.get("sample_type") or "missing") for row in comparison)
    saturated_calibrator_rows = [row for row in saturation_screen if row.get("sample_type") == "calibrator" and row.get("trace_saturated", "").casefold() == "true"]
    saturated_level_keys = {
        (row["target_id"], row["filename_concentration"])
        for row in saturation_screen
        if row.get("sample_type") == "calibrator" and row.get("calibration_level_saturated", "").casefold() == "true"
    }
    saturated_qc_rows = [row for row in saturation_screen if row.get("sample_type") == "qc" and row.get("trace_saturated", "").casefold() == "true"]
    saturation_excluded_vendor_points = sum(
        row.get("vendor_cal_point", "").casefold() == "yes"
        and row.get("calibration_level_saturated", "").casefold() == "true"
        for row in saturation_screen if row.get("sample_type") == "calibrator"
    )
    model_rows_for_export = [{key: value for key, value in row.items()} for row in models]
    write_csv(args.output / "vendor_comparison.csv", comparison)
    write_csv(args.output / "calibration_model_summary.csv", summaries)
    write_csv(args.output / "calibration_observations.csv", calibration_points)
    write_csv(args.output / "quantification_results.csv", comparison)

    status_html = table([("status", "Quantification status"), ("count", "Rows")], [
        {"status": key, "count": value} for key, value in sorted(status_counts.items())
    ])
    transition_html = table([
        ("compound", "Analyte"), ("precursor_mz", "Precursor m/z"),
        ("quantifier_product_mz", "Quantifier product m/z"),
        ("qualifier_product_mz", "Qualifier product m/z"), ("ionisation", "Ionisation"),
        ("acquired_polarity", "LCD polarity"),
        ("filename_calibration_range", "Filename calibration labels (µg/L)"),
        ("workbook_target_calibration_range", "Workbook target calibration (µg/L)"),
        ("assigned_concentration_factor", "Applied concentration factor"),
        ("filename_qc_concentration", "QC filename label (µg/L)"),
        ("assigned_qc_nominal_concentration", "Assigned QC nominal (µg/L)"),
        ("saturated_calibration_levels", "Saturated levels excluded (filename µg/L)"),
        ("target_rt_seconds", "Expected RT (s)"), ("selected_pdf_internal_standard", "Proposed IS"),
        ("internal_standard_selection", "Selection basis"),
        ("selected_internal_standard_delta_seconds", "IS RT difference (s)"),
    ], [{**row, "qualifier_product_mz": row.get("qualifier_product_mz") or "Not acquired"} for row in mapping])
    calibration_html = table([
        ("compound", "Analyte"), ("model", "Model"), ("weighting", "Weighting"), ("fit_status", "Fit"), ("acceptance", "Acceptance"),
        ("r_squared", "R²"), ("points", "Points"), ("levels", "Levels"), ("range", "Fit range"),
        ("qc_pass", "QC pass"), ("qc_failed", "QC failed"), ("qc_not_evaluated", "QC not evaluated"), ("qc_total", "QC total"),
        ("qc_median_accuracy_error_percent", "Median |QC error| vs nominal (%)"),
        ("qc_median_vendor_concentration_error_percent", "Median |concentration delta| vs vendor (%)"),
        ("qc_median_vendor_area_error_percent", "Median |area delta| vs vendor (%)"),
        ("qc_median_vendor_rt_error_seconds", "Median |RT delta| vs vendor (s)"),
    ], [{**row,
          "r_squared": fmt(row["r_squared"], 4),
          "qc_median_accuracy_error_percent": fmt(row["qc_median_accuracy_error_percent"], 1),
          "qc_median_vendor_concentration_error_percent": fmt(row["qc_median_vendor_concentration_error_percent"], 1),
          "qc_median_vendor_area_error_percent": fmt(row["qc_median_vendor_area_error_percent"], 1),
          "qc_median_vendor_rt_error_seconds": fmt(row["qc_median_vendor_rt_error_seconds"], 2),
    } for row in summaries], row_class=lambda row: "warning" if (number(row.get("qc_median_accuracy_error_percent")) or 0) > 20 or number(row.get("qc_failed")) or number(row.get("qc_not_evaluated")) else "")
    blank_html = table([
        ("compound", "Analyte"), ("blank_unreliable", "Unreliable"),
        ("blank_not_evaluated", "Not evaluated"), ("blank_above_lower_limit", "Confirmed above lower limit"),
        ("blank_max_apparent_concentration", "Maximum apparent concentration (µg/L)"),
    ], [{**row, "blank_max_apparent_concentration": fmt(row["blank_max_apparent_concentration"], 3)}
        for row in summaries])
    saturation_summary_html = table([
        ("compound", "Analyte"),
        ("saturated_calibration_levels", "Excluded filename levels (µg/L)"),
        ("saturated_calibration_level_count", "Excluded levels"),
    ], [{**row,
          "saturated_calibration_levels": row.get("saturated_calibration_levels") or "None detected",
    } for row in mapping])
    qc_html = table([
        ("sequence", "Seq"), ("compound", "Analyte"), ("nominal_concentration", "Nominal (µg/L)"),
        ("streamfind_concentration", "Calculated (µg/L)"), ("vendor_concentration", "Vendor (µg/L)"),
        ("concentration_difference_percent_vs_vendor", "Δ vs vendor (%)"),
        ("accuracy_percent_vs_nominal", "Accuracy (%)"), ("streamfind_area", "Area"),
        ("vendor_area", "Vendor area"), ("area_difference_percent_vs_vendor", "Area Δ (%)"),
        ("streamfind_rt_seconds", "RT (s)"), ("vendor_rt_seconds", "Vendor RT (s)"),
        ("rt_difference_seconds_vs_vendor", "RT Δ (s)"), ("overall_status", "Status"),
        ("qc_status", "QC"), ("detector_saturated", "Detector saturated"),
    ], [{**row,
          "nominal_concentration": fmt(row.get("nominal_concentration"), 4),
          "streamfind_concentration": fmt(row.get("streamfind_concentration"), 4),
          "vendor_concentration": fmt(row.get("vendor_concentration"), 4),
          "concentration_difference_percent_vs_vendor": fmt(row.get("concentration_difference_percent_vs_vendor"), 1),
          "accuracy_percent_vs_nominal": fmt(row.get("accuracy_percent_vs_nominal"), 1),
          "streamfind_area": fmt(row.get("streamfind_area"), 0), "vendor_area": fmt(row.get("vendor_area"), 0),
          "area_difference_percent_vs_vendor": fmt(row.get("area_difference_percent_vs_vendor"), 1),
          "streamfind_rt_seconds": fmt(row.get("streamfind_rt_seconds"), 2),
          "vendor_rt_seconds": fmt(row.get("vendor_rt_seconds"), 2),
          "rt_difference_seconds_vs_vendor": fmt(row.get("rt_difference_seconds_vs_vendor"), 2),
    } for row in comparison if row.get("sample_type") == "qc"])

    calibration_table_rows = []
    for row in calibration_points:
        item = dict(row)
        item["compound"] = mapping_by_target.get(str(row.get("target_id")), {}).get("compound", row.get("target_id"))
        for key in ("nominal_concentration", "response", "back_calculated_concentration", "relative_residual", "peak_rt", "peak_area"):
            item[key] = fmt(item.get(key), 4 if "concentration" in key else 3 if key == "relative_residual" else 2 if key == "peak_rt" else 0)
        calibration_table_rows.append(item)
    calibration_points_html = table([
        ("compound", "Analyte"), ("analysis", "Analysis"), ("calibration_level", "Level"),
        ("nominal_concentration", "Nominal (µg/L)"), ("peak_rt", "Peak RT (s)"),
        ("peak_area", "Integrated area"), ("response", "Fitted response"),
        ("included", "Included"), ("back_calculated_concentration", "Back-calculated (µg/L)"),
        ("quantifier_snr", "Quantifier S/N"), ("qualifier_snr", "Qualifier S/N"),
        ("internal_standard_snr", "IS S/N"), ("qualifier_ratio", "Ion ratio"),
        ("qualifier_ratio_reference", "Reference ratio"),
        ("qualifier_ratio_deviation_percent", "Ratio deviation (%)"),
        ("quality_status", "Quality"), ("quality_flags", "Quality flags"),
        ("relative_residual", "Relative residual"), ("exclusion_reason", "Exclusion reason"),
    ], calibration_table_rows)

    detail_rows = []
    for row in comparison:
        detail_rows.append({
            **row,
            "nominal_concentration": fmt(row.get("nominal_concentration"), 4),
            "streamfind_concentration": fmt(row.get("streamfind_concentration"), 4),
            "vendor_concentration": fmt(row.get("vendor_concentration"), 4),
            "concentration_difference_percent_vs_vendor": fmt(row.get("concentration_difference_percent_vs_vendor"), 1),
            "streamfind_area": fmt(row.get("streamfind_area"), 0),
            "vendor_area": fmt(row.get("vendor_area"), 0),
            "area_difference_percent_vs_vendor": fmt(row.get("area_difference_percent_vs_vendor"), 1),
            "streamfind_rt_seconds": fmt(row.get("streamfind_rt_seconds"), 2),
            "vendor_rt_seconds": fmt(row.get("vendor_rt_seconds"), 2),
            "rt_difference_seconds_vs_vendor": fmt(row.get("rt_difference_seconds_vs_vendor"), 2),
            "accuracy_percent_vs_nominal": fmt(row.get("accuracy_percent_vs_nominal"), 1),
        })
    detail_html = table([
        ("sequence", "Seq"), ("sample_type", "Type"), ("compound", "Analyte"),
        ("quantifier_product_mz", "Q3 quant"), ("nominal_concentration", "Nominal µg/L"),
        ("streamfind_concentration", "Calculated µg/L"), ("vendor_concentration", "Vendor µg/L"),
        ("reportable_concentration", "Reportable µg/L"),
        ("concentration_difference_percent_vs_vendor", "Δ vs vendor %"),
        ("streamfind_area", "Area"), ("vendor_area", "Vendor area"),
        ("area_difference_percent_vs_vendor", "Area Δ %"), ("streamfind_rt_seconds", "RT s"),
        ("vendor_rt_seconds", "Vendor RT s"), ("rt_difference_seconds_vs_vendor", "RT Δ s"),
        ("overall_status", "Status"), ("qc_status", "QC"), ("flags", "Flags"),
        ("quantifier_snr", "Quantifier S/N"), ("qualifier_snr", "Qualifier S/N"),
        ("internal_standard_snr", "IS S/N"), ("qualifier_ratio", "Ion ratio"),
        ("qualifier_ratio_reference", "Reference ratio"), ("qualifier_ratio_sd", "Ratio SD"),
        ("qualifier_ratio_deviation_percent", "Ratio deviation %"), ("internal_standard_fraction", "IS fraction"),
        ("quality_status", "Quality"), ("blank_status", "Blank"), ("quality_flags", "Quality flags"),
    ], detail_rows)

    summary = {
        "project": str(args.project),
        "vendor_pdf": str(Path(r"E:\example_files\raw_vendor_files\shimadzu\mrm_validation\20261111_KARL.pdf")),
        "parameter_workbook": r"\\10.89.11.34\Mitarbeitende\Schomers\Austauschordner Ricardo\Neue Daten tutti completti\Parameter-KARL.xlsx",
        "analyte_count": len(mapping),
        "manifest_analysis_count": len(manifest),
        "calibration_models": len(models),
        "calibration_observations": len(calibration_points),
        "quantification_rows": len(quantifications),
        "vendor_matched_quantification_rows": sum(row.get("vendor_area") is not None for row in comparison),
        "sample_type_counts": dict(sample_type_counts),
        "status_counts": dict(status_counts),
        "quality_status_counts": dict(Counter(str(row.get("quality_status") or "missing") for row in comparison)),
        "blank_status_counts": dict(Counter(str(row.get("blank_status") or "not_evaluated") for row in comparison if row["sample_type"] == "blank")),
        "calibration_quality_failures": sum(row.get("quality_status") == "failed" for row in calibration_points),
        "qc_rows": sum(row.get("sample_type") == "qc" for row in comparison),
        "qc_passed_rows": sum(row.get("qc_status") == "pass" for row in comparison),
        "qc_not_evaluated_rows": sum(row.get("qc_status") == "not_evaluated" for row in comparison),
        "qc_saturated_quantifier_rows": len(saturated_qc_rows),
        "filename_screen_rows": len(filename_screen),
        "filename_concentration_rows": sum(row.get("concentration_source") == "filename" for row in filename_screen),
        "filename_calibration_level_count": len(filename_screen_summary.get("calibrator_files_per_level", {})),
        "filename_calibrator_replicate_anomalies": filename_screen_summary.get("calibrator_levels_with_replicate_count_other_than_two", []),
        "duplicate_filename_sequence_numbers": filename_screen_summary.get("duplicate_sequence_numbers", {}),
        "target_calibration_screen_rows": len(target_calibration_screen),
        "detector_saturation_code": number(saturation_screen[0].get("detector_saturation_code")) if saturation_screen else None,
        "detector_saturation_assessment": "unassessed",
        "detector_saturation_fraction": number(saturation_screen[0].get("detector_saturation_fraction")) if saturation_screen else None,
        "detector_saturation_threshold": number(saturation_screen[0].get("detector_saturation_threshold")) if saturation_screen else None,
        "saturated_calibrator_trace_rows": len(saturated_calibrator_rows),
        "saturated_calibration_levels_by_target": {
            row["target_id"]: [
                value for value in (row.get("saturated_calibration_levels") or "").split(";") if value
            ] for row in mapping
        },
        "saturated_calibration_levels_excluded": len(saturated_level_keys),
        "vendor_accepted_calibrator_points_excluded_for_saturation": saturation_excluded_vendor_points,
        "workbook_filename_level_discrepancies": sorted({
            row["target_id"] for row in target_calibration_screen
            if row.get("screen_status") != "matches filename"
        }),
        "workbook_to_filename_concentration_factors_screen_only": {
            row["target_id"]: number(row.get("workbook_to_filename_concentration_factor"))
            for row in mapping
        },
        "calibration_concentration_source": "filename concentration token; doubled for combined methylbenzotriazole",
        "qc_concentration_source": "filename QC token; doubled for combined methylbenzotriazole",
        "internal_standard_transitions_available": True,
        "tic_bpc_loaded_for_peak_finding": False,
        "tic_bpc_header_id_count_excluded": tic_bpc_header_count,
        "mrm_transition_header_id_count": len(mrm_header_ids),
        "mrm_transition_peak_id_count": len(peak_channel_ids),
        "peak_row_count": len(peak_rows),
        "tic_bpc_peak_row_count": tic_bpc_peak_count,
        "channel_selection_basis": "strict chromatogram_id transition syntax; precursor m/z metadata is not used to select channels",
        "calibration_models_low_r_squared_count": sum(number(row.get("r_squared")) is not None and number(row.get("r_squared")) < 0.95 for row in models),
        "calibration_models_without_r_squared_count": sum(number(row.get("r_squared")) is None for row in models),
        "qc_failed_rows": sum(row.get("qc_status") in {"fail", "failed"} for row in comparison),
    }
    write_json(args.output / "report_summary.json", summary)

    qc_error_targets = [row for row in summaries if row["qc_median_vendor_area_error_percent"] is not None and row["qc_median_vendor_area_error_percent"] > 20]
    qc_fail_targets = [row for row in summaries if row["qc_failed"] > 0]
    qc_not_evaluated_targets = [row for row in summaries if row["qc_not_evaluated"] > 0]
    alert_items = []
    if qc_error_targets:
        alert_items.append("Area-integration differences greater than 20% for: " + ", ".join(
            f"{row['compound']} ({fmt(row['qc_median_vendor_area_error_percent'], 1)}% median absolute difference)" for row in qc_error_targets
        ) + ". Compare chromatograms and method settings before interpreting concentrations.")
    if qc_fail_targets:
        alert_items.append("QC accuracy checks failed for: " + ", ".join(
            f"{row['compound']} ({row['qc_pass']} pass, {row['qc_failed']} failed, {row['qc_not_evaluated']} not evaluated)" for row in qc_fail_targets
        ) + ".")
    if qc_not_evaluated_targets:
        alert_items.append("QC checks could not be evaluated because a usable calibration/result was unavailable for: " + ", ".join(
            f"{row['compound']} ({row['qc_not_evaluated']} of {row['qc_total']})" for row in qc_not_evaluated_targets
        ) + ".")
    if summary["saturated_calibration_levels_excluded"]:
        alert_items.append(
            f"Excluded {summary['saturated_calibration_levels_excluded']} analyte/concentration calibration levels ({summary['vendor_accepted_calibrator_points_excluded_for_saturation']} vendor-accepted replicate points) because a quantifier peak reached at least {fmt((summary['detector_saturation_fraction'] or 1) * 100, 1)}% of the detector ceiling ({fmt(summary['detector_saturation_threshold'], 0)} of {fmt(summary['detector_saturation_code'], 0)}). See the saturation screen for each analysis."
        )
    if saturated_qc_rows:
        qc_saturated_targets = sorted({row["compound"] for row in saturated_qc_rows})
        alert_items.append("QC quantifier traces also reached the saturation code for: " + ", ".join(qc_saturated_targets) + "; those QC rows are flagged in the QC table.")
    if summary["calibration_models_low_r_squared_count"]:
        alert_items.append(f"{summary['calibration_models_low_r_squared_count']} calibration models have R² below 0.95; see the model table and calibration point details.")
    if summary["calibration_models_without_r_squared_count"]:
        alert_items.append(f"{summary['calibration_models_without_r_squared_count']} calibration models have no R² value; their fit/acceptance status is shown separately.")
    alerts_html = "".join(f"<li>{esc(item)}</li>" for item in alert_items) if alert_items else "<li>No QC, saturation, or calibration-fit flags were identified.</li>"
    internal_standard_note = (
        "Calibration uses analyte area divided by the corresponding internal standard area. Clarithromycin uses the closest standard by vendor retention time. "
        "The spike is 10 ng/mL. Each standard has one acquired product ion. The LCD labels Candesartan-d5 as 446.0→193.1, while the workbook lists precursor 448.1."
    )
    concentration_note = (
        "Calibration and QC concentrations come from filename labels. For combined 4- and 5-methylbenzotriazole, "
        "the assigned concentration is twice the label (QC 9 = 18 ng/mL); other targets use the label directly."
    )
    sensitivity_html = ""
    sensitivity_path = args.output / "methylbenzotriazole_expansion_sensitivity.csv"
    if sensitivity_path.exists() and sum(
        p.get("target_id") == "methylbenzotriazole" and number(p.get("nominal_concentration")) == 45.0
        for p in calibration_points
    ) == 2:
        sensitivity = read_csv(sensitivity_path)
        current_qc = {r["analysis"]: number(r.get("streamfind_concentration")) for r in comparison
                      if r["target_id"] == "methylbenzotriazole" and r["sample_type"] == "qc"}
        if sensitivity and len(sensitivity) == len(current_qc) and all(
            number(r["accepted_fit_ug_L"]) is not None
            and current_qc.get(r["analysis"]) is not None
            and math.isclose(float(r["accepted_fit_ug_L"]), current_qc[r["analysis"]], rel_tol=1e-6)
            for r in sensitivity
        ):
            display = [{key: fmt(value, 3) if key != "analysis" else value for key, value in row.items()}
                       for row in sensitivity]
            accepted_error = statistics.median(float(r["accepted_abs_vendor_error_percent"]) for r in sensitivity)
            diagnostic_error = statistics.median(float(r["diagnostic_abs_vendor_error_percent"]) for r in sensitivity)
            sensitivity_html = (
                "<h2>Methylbenzotriazole expansion sensitivity</h2>"
                "<p>Diagnostic fit includes both flagged 45 µg/L combined points. The published fit excludes them "
                "because their qualifier ratios failed. Median absolute QC difference versus vendor changes from "
                f"{accepted_error:.2f}% to {diagnostic_error:.2f}% in the diagnostic fit.</p>"
                + table([("analysis", "Analysis"), ("nominal_ug_L", "Nominal µg/L"),
                         ("vendor_ug_L", "Vendor µg/L"), ("accepted_fit_ug_L", "Published µg/L"),
                         ("diagnostic_fit_ug_L", "Diagnostic µg/L")], display)
            )
    citalopram = mapping_by_target.get("citalopram", {})
    qualifier_note = (
        "Citalopram’s workbook qualifier is 192.05, which is not an acquired product ion in these LCD files. "
        "The 325.05→247.1 quantifier is retained for exploratory calibration. Results remain unconfirmed and are excluded from reportable concentrations."
        if citalopram and not citalopram.get("qualifier_acquired") else "All workbook qualifiers shown in the method table are present in the acquired LCD traces."
    )
    html_doc = f"""<!doctype html>
<html lang="en"><head><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1">
<title>KARL Shimadzu MRM validation</title><style>
:root{{--bg:#f4f6f8;--panel:#fff;--ink:#17212b;--muted:#586777;--line:#d9e0e7;--blue:#245b89;--teal:#138a8a;--warn:#fff2db;--warnline:#e9bd73;}}
*{{box-sizing:border-box}}body{{margin:0;background:var(--bg);color:var(--ink);font:14px/1.5 Segoe UI,Arial,sans-serif}}main{{max-width:1500px;margin:32px auto;padding:0 24px 60px}}h1{{font-size:30px;margin:0 0 8px}}h2{{font-size:21px;margin:28px 0 12px}}h3{{font-size:16px;margin:10px 0}}p{{margin:7px 0;color:var(--muted)}}.subtitle{{font-size:16px;margin-bottom:20px}}.cards{{display:grid;grid-template-columns:repeat(auto-fit,minmax(150px,1fr));gap:12px;margin:20px 0}}.card,.panel{{background:var(--panel);border:1px solid var(--line);border-radius:10px;padding:16px}}.card b{{display:block;font-size:26px;color:var(--blue)}}.card span{{color:var(--muted)}}.callout{{background:var(--warn);border:1px solid var(--warnline);border-radius:9px;padding:12px 16px;margin:12px 0}}.callout li{{margin:5px 0}}.table-scroll{{overflow:auto;max-height:650px;border:1px solid var(--line);border-radius:8px;background:#fff}}table{{border-collapse:collapse;width:100%;font-size:12px;white-space:nowrap}}th,td{{border-bottom:1px solid #e8edf1;padding:7px 9px;text-align:left}}th{{position:sticky;top:0;background:#eaf0f5;color:#23394d;z-index:1}}tr.warning td{{background:#fff5e8}}details{{margin:14px 0}}summary{{cursor:pointer;color:var(--blue);font-weight:600;padding:8px}}.chart{{overflow:auto;background:#fff;border:1px solid var(--line);border-radius:8px;padding:12px}}svg{{min-width:800px;width:100%;height:auto}}.grid{{stroke:#dbe3ea;stroke-width:1}}.threshold{{stroke:#c96424;stroke-width:2;stroke-dasharray:4 4}}.axis,.chart-label,.chart-value{{font:11px Segoe UI,Arial,sans-serif;fill:#34495e}}.chart-value{{font-weight:600}}.links a{{margin-right:16px;color:var(--blue)}}.foot{{font-size:12px;border-top:1px solid var(--line);margin-top:32px;padding-top:12px}}code{{background:#eef1f4;padding:1px 4px;border-radius:4px}}@media(max-width:700px){{main{{padding:0 12px}}h1{{font-size:24px}}}}
</style></head><body><main>
<h1>KARL Shimadzu MRM validation</h1>
<p class="subtitle">Streamfind peak integration and internal standard calibration compared with the Shimadzu Insight Report dated 11 November 2026.</p>
<div class="cards"><div class="card"><b>{len(manifest)}</b><span>LCD files in project</span></div><div class="card"><b>{len(mapping)}</b><span>Analytes</span></div><div class="card"><b>{len(calibration_points)}</b><span>Calibration observations</span></div><div class="card"><b>{len(quantifications):,}</b><span>Quantification rows</span></div><div class="card"><b>{sum(row.get('sample_type') == 'qc' for row in comparison)}</b><span>QC rows</span></div><div class="card"><b>{len(mrm_header_ids)}</b><span>MRM transition IDs per LCD</span></div><div class="card"><b>{tic_bpc_peak_count}</b><span>TIC/BPC peak rows</span></div></div>
<section class="callout"><h3>Items requiring review</h3><ul>{alerts_html}</ul><p>{esc(internal_standard_note)}</p><p>{esc(qualifier_note)}</p><p>{esc(concentration_note)}</p><p>The saved load and peak-finding operations select {len(mrm_header_ids)} MRM transition IDs by chromatogram ID syntax. No TIC/BPC peak rows are present in the current peak result.</p><p>Filename screening found {len(filename_screen)} classified inputs, {len(filename_screen_summary.get('duplicate_sequence_numbers', {}))} repeated sequence-number values, and {len(filename_screen_summary.get('calibrator_levels_with_replicate_count_other_than_two', []))} calibrator levels with a replicate count other than two. Repeated sequence numbers are listed in the filename screen summary and should not be confused with filename-based concentration parsing.</p></section>
<h2>MRM method from Parameter-KARL.xlsx</h2><p>Quantifier and qualifier choices below follow the workbook’s explicit columns. Retention-time targets were derived from the QC values in the vendor PDF. A workbook qualifier absent from the acquired LCD traces is left unconfigured.</p>
{transition_html}
<h2>Calibration point selection</h2><p>Calibration starts with the vendor's per-point Cal Point flag and a reported vendor area. Project overrides add screened levels for benzotriazole, clarithromycin, diclofenac, sulfamethoxazole, candesartan, venlafaxine and hydrochlorothiazide, and exclude metoprolol at 90 µg/L and methylbenzotriazole filename level 22.5 (45 µg/L combined). These overrides are provisional. Configured quality checks can exclude additional observations. Ion ratios use the accepted calibrators, with a provisional 30% relative tolerance. Quantifier S/N must be at least 10, qualifier and internal-standard S/N at least 3, and internal-standard response at least 20% of the calibrator median. A target without an acquired qualifier remains unconfirmed and its calibration is provisional. The LCD intensity high bit is masked during decoding. Saturation remains unassessed.</p>
<h2>Calibration and QC summary</h2><p>Calibration acceptance, regression diagnostics, QC accuracy, and same-transition peak-area/retention-time differences are shown side by side. R² alone is not treated as an acceptance decision.</p>
<div class="chart">{accuracy_chart(summaries)}</div>
{calibration_html}
<h2>Blank quality</h2><p>Apparent concentrations from failed quality checks are diagnostic only. Weak internal-standard signals can inflate normalized concentrations. Unreliable and unevaluated blanks require review before reporting results.</p>
{blank_html}
<h2>QC rows compared with the vendor report</h2>{qc_html}
{sensitivity_html}
<h2>Status counts</h2>{status_html}
<details><summary>Calibration observations ({len(calibration_points)} rows)</summary>{calibration_points_html}</details>
<details><summary>All quantification rows ({len(comparison)} rows)</summary>{detail_html}</details>
<p class="links"><a href="calibration_model_summary.csv">Download calibration/QC summary CSV</a><a href="vendor_comparison.csv">Download vendor comparison CSV</a><a href="calibration_observations.csv">Download calibration observations CSV</a><a href="../filename_screen.csv">Download filename screen CSV</a><a href="../target_calibration_screen.csv">Download target calibration screen CSV</a><a href="../saturation_screen.csv">Download per-trace saturation screen CSV</a><a href="report_summary.json">Download report counts JSON</a></p>
<p class="foot">Source records: project <code>{esc(args.project.name)}</code>; vendor PDF <code>20261111_KARL.pdf</code>; MRM transitions from <code>Parameter-KARL.xlsx</code>, sheet <code>Tabelle1</code>. <a href="../internal_standard_transition_audit.csv">Internal standard transition audit</a>. Blank vendor values mean no report result was printed for that transition/sample. Area values are compared only when both sides contain a positive value. QC range shown as 80–120% follows the configured ±20% QC criterion.</p>
</main></body></html>"""
    output_html = args.output / "validation-mrm-karl-vendor-comparison.html"
    output_html.write_text(html_doc, encoding="utf-8")

    print(json.dumps({
        "report": str(output_html),
        "summary": summary,
        "transition_map": [{
            "compound": row["compound"],
            "quantifier": f"{row['precursor_mz']}→{row['quantifier_product_mz']}",
            "qualifier": row.get("qualifier_product_mz") or "not acquired",
        } for row in mapping],
        "model_summaries": len(model_rows_for_export),
    }, ensure_ascii=True, indent=2))


if __name__ == "__main__":
    main()
