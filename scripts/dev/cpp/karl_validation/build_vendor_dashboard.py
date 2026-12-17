#!/usr/bin/env python
"""Build the standalone Karl vendor/project comparison dashboard."""

from __future__ import annotations

import argparse
import html
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import compare_mrm_vendor_results as reference

from compare_karl_results import (
    CALIBRATION_COLUMNS, MODEL_COLUMNS, QUANTIFICATION_COLUMNS, DEFAULT_PROJECT,
    DEFAULT_WORK, REPO_ROOT, canonical_analysis, fetch_result, number, read_csv,
)
from extract_vendor_results import DEFAULT_PDF, extract

DEFAULT_OUTPUT = DEFAULT_WORK / "report" / "mrm_vendor_project_comparison.html"


def build_dashboard(project: Path, work: Path) -> dict:
    models = fetch_result(project, work, 4, "mrm_calibration_models_result", MODEL_COLUMNS, "models_current")
    calibration = fetch_result(project, work, 4, "mrm_calibration_observations_result", CALIBRATION_COLUMNS, "calibration_observations_current")
    quantification = fetch_result(project, work, 5, "mrm_quantification_result", QUANTIFICATION_COLUMNS, "quantification_current")
    mapping = read_csv(work / "target_transition_mapping.csv")
    vendor = read_csv(work / "vendor_results.csv")
    by_section = {row["pdf_quantifier_section"]: row for row in mapping}
    by_target = {row["target_id"]: row for row in mapping}
    manifest = {canonical_analysis(row["analysis"]): row for row in read_csv(work / "input_manifest.csv")}
    project_rows = {}
    for row in calibration:
        project_rows[(row["target_id"], canonical_analysis(row["analysis"]))] = (row, "calibration")
    for row in quantification:
        project_rows[(row["target_id"], canonical_analysis(row["analysis"]))] = (
            row, "qc" if row["sample_type"] == "qc" else "blank" if row["sample_type"] == "blank" else "samples")
    seen = set()
    rows = []

    def append(target: dict, analysis: str, vendor_row: dict | None) -> None:
        key = (target["target_id"], canonical_analysis(analysis))
        source, category = project_rows.get(key, ({}, None))
        sample = manifest.get(key[1], {})
        if category is None:
            category = ("calibration" if sample.get("sample_type") == "calibrator" else
                        "qc" if sample.get("sample_type") == "qc" else
                        "blank" if sample.get("sample_type") == "blank" else "samples")
        v = vendor_row or {}
        va, pa = number(v.get("vendor_area")), number(source.get("peak_area"))
        vrt, prt = number(v.get("vendor_rt_min")), number(source.get("peak_rt"))
        vrt = vrt * 60 if vrt is not None else None
        vc = number(v.get("vendor_concentration_found"))
        pc = number(source.get("back_calculated_concentration") if category == "calibration" else source.get("final_concentration"))
        nominal = number(source.get("nominal_concentration"))
        if nominal is None and (sample_nominal := number(sample.get("nominal_concentration"))) is not None:
            nominal = sample_nominal * (number(target.get("assigned_concentration_factor")) or 1)
        rows.append({
            "row_id": len(rows) + 1, "branch": "KARL", "target_id": target["target_id"],
            "compound": target["compound"], "category": category, "analysis": analysis,
            "sample_name": v.get("vendor_filename") or analysis, "sample_type": sample.get("sample_type"),
            "actual_concentration": nominal,
            "concentration_unit": source.get("concentration_unit") or "µg/L",
            "vendor_area": va, "project_area": pa, "vendor_rt_seconds": vrt, "project_rt_seconds": prt,
            "vendor_concentration": vc, "project_concentration": pc,
            "area_difference_percent": reference.percent_difference(pa, va),
            "rt_difference_seconds": prt - vrt if prt is not None and vrt is not None else None,
            "concentration_difference_percent": reference.percent_difference(pc, vc),
            "vendor_acceptance": v.get("vendor_cal_point"), "vendor_used": str(v.get("vendor_cal_point", "")).casefold() == "yes",
            "vendor_index": v.get("page"), "project_matched": bool(source),
            "project_status": source.get("status") or source.get("calibration_level_status") or ("No project result" if not source else ""),
            "project_qc_status": source.get("qc_status"), "project_accuracy_percent": source.get("accuracy_percent"),
            "project_quality_status": source.get("quality_status"),
            "project_quality_flags": source.get("quality_flags"),
            "project_included": source.get("included") if category == "calibration" else None,
            "project_quantifier_snr": source.get("quantifier_snr"),
            "project_rt_error_seconds": source.get("rt_error"),
            "project_reportable_concentration": (
                pc if category == "calibration" and source.get("included") is True
                else pc if category not in ("calibration", "blank")
                and source.get("quality_status") == "pass" and source.get("qualifier_status") == "pass"
                and source.get("calibration_range_status") == "in_range"
                and (category != "qc" or source.get("qc_status") == "pass") else None
            ),
        })

    for v in vendor:
        target = by_section.get(v["compound"])
        if not target or not v.get("analysis"):
            continue
        key = (target["target_id"], canonical_analysis(v["analysis"]))
        if key in seen:
            raise ValueError(f"Duplicate vendor quantifier row: {key}")
        seen.add(key)
        append(target, v["analysis"], v)
    for key in sorted(project_rows.keys() - seen):
        if key[0] in by_target:
            append(by_target[key[0]], project_rows[key][0]["analysis"], None)

    points = []
    for p in calibration:
        points.append({**p, "branch": "KARL", "model_response": number(p.get("response_ratio") if p.get("normalization") == "internal_standard" else p.get("response"))})
    summaries = []
    for m in models:
        target = by_target[m["target_id"]]
        summaries.append({**m, "branch": "KARL", "compound": target["compound"], "concentration_unit": "µg/L", "normalization": "internal_standard"})
    # Normalize vendor areas using the vendor-reported area of the same
    # internal standard selected in the project for that target.
    standards = {(v["compound"], canonical_analysis(v["analysis"])): number(v["vendor_area"])
                 for v in vendor if v["report_role"] == "internal_standard" and v.get("analysis")}
    for r in rows:
        target = by_target[r["target_id"]]
        standard = standards.get((target["selected_pdf_internal_standard"], canonical_analysis(r["analysis"])))
        r["vendor_response_ratio"] = r["vendor_area"] / standard if r["vendor_area"] is not None and standard and standard > 0 else None
    return {"rows": rows, "models": summaries, "calibration_points": points}


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--project", type=Path, default=DEFAULT_PROJECT)
    parser.add_argument("--work", type=Path, default=DEFAULT_WORK)
    parser.add_argument("--pdf", type=Path, default=DEFAULT_PDF)
    parser.add_argument("--output", type=Path, default=DEFAULT_OUTPUT)
    args = parser.parse_args()
    extract(args.pdf.resolve(), args.work / "input_manifest.csv", args.work)
    dashboard = build_dashboard(args.project.resolve(), args.work.resolve())
    template = reference.HTML_TEMPLATE
    start = template.index(' const vendorPoints=rows.filter(')
    end = template.index(' let xMin=', start)
    vendor_plot = r"""
 const vendorPoints=rows.filter(r=>r.category==="calibration"&&r.branch===m.branch&&r.target_id===m.target_id)
  .map(r=>({r,x:num(r.actual_concentration),y:num(r.vendor_response_ratio)}))
  .filter(p=>p.x!==null&&p.y!==null&&p.x>0&&p.y>0);
 for(const group of [{used:true,name:"Vendor calibrators (used)",symbol:"square"},
                     {used:false,name:"Vendor calibrators (not used)",symbol:"square-open"}]){
  const subset=vendorPoints.filter(p=>p.r.vendor_used===group.used);
  if(!subset.length)continue;
  traces.push({type:"scatter",mode:"markers",name:group.name,x:subset.map(p=>p.x),y:subset.map(p=>p.y),
   customdata:subset.map(p=>[p.r.sample_name,fmt(p.r.vendor_area,6),fmt(p.r.vendor_concentration,6)].map(esc)),
   marker:{color:theme.vendor,size:8,symbol:group.symbol},
   hovertemplate:"Vendor: %{customdata[0]}<br>Nominal concentration: %{x:.6g}<br>Vendor calculated: %{customdata[2]}<br>Area: %{customdata[1]}<br>Area / selected IS area: %{y:.6g}<extra></extra>"});
 }
"""
    template = template[:start] + vendor_plot + template[end:]
    template = template.replace("MRM vendor and project comparison", "KARL MRM vendor and project comparison")
    template = template.replace(
        '<main>', '<main><p>Project: ' + html.escape(args.project.name)
        + ' · Vendor PDF: ' + html.escape(args.pdf.name) + '</p>',
    )
    template = template.replace(
        "Vendor markers use nominal concentration and reported area. The dashed line connects medians of vendor-used calibrators at each nominal level. Hover for calculated concentrations and acceptance. Vendor model coefficients are unavailable.",
        "Vendor markers use nominal concentration and quantifier area divided by the area of the project-selected internal standard. The PDF does not provide fitted model coefficients.",
    )
    reference.HTML_TEMPLATE = template
    reference.write_dashboard(args.output.resolve(), dashboard, reference.DEFAULT_PLOTLY_JS)
    print(f"Dashboard: {args.output.resolve()}")
    print(f"Comparison rows: {len(dashboard['rows'])}, models: {len(dashboard['models'])}, calibration points: {len(dashboard['calibration_points'])}")


if __name__ == "__main__":
    main()
