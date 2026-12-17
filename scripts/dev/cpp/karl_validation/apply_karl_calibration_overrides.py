#!/usr/bin/env python
"""Apply the screened Karl calibration level overrides to the saved workflow."""

import argparse
import csv
import json
from pathlib import Path

from build_karl_workflow import (
    CALIBRATION_LEVEL_OVERRIDES, DEFAULT_PROJECT, DEFAULT_WORK, run_cli, read_csv,
)


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--project", type=Path, default=DEFAULT_PROJECT)
    parser.add_argument("--work", type=Path, default=DEFAULT_WORK)
    parser.add_argument("--apply", action="store_true")
    args = parser.parse_args()
    project, work = args.project.resolve(), args.work.resolve()
    workflow = run_cli(["workflow", "get", "--project-path", str(project)])
    workflow = workflow.get("workflow", workflow)
    operation = next(node for node in workflow["operations"] if int(node["id"]) == 4)
    if operation["operation"] != "mass_spec.chromatograms.mrm_calibration":
        raise RuntimeError("Operation 4 is not the expected MRM calibration")
    parameters = operation["parameters"]
    assignments = parameters["mrm_calibration_analyses_assignments"]
    for row in assignments:
        if row.get("concentration_unit") not in {"µg/L", "μg/L", "Âµg/L"}:
            raise RuntimeError(f"Unexpected concentration unit: {row.get('concentration_unit')!r}")
        row["concentration_unit"] = "µg/L"
    manifest = [r for r in read_csv(work / "input_manifest.csv") if r["sample_type"] == "calibrator"]
    concentrations = sorted({float(r["nominal_concentration"]) for r in manifest})
    mapping = {r["target_id"]: r for r in read_csv(work / "target_transition_mapping.csv")}
    vendor = {(r["analysis"], r["compound"]): r for r in read_csv(work / "vendor_results.csv")
              if r["report_role"] == "quantifier"}
    updated = list(assignments)
    for (target, level), include in CALIBRATION_LEVEL_OVERRIDES.items():
        samples = [r for r in manifest if float(r["nominal_concentration"]) == level]
        if len(samples) != 2:
            raise RuntimeError(f"Expected two injections for {target} at {level}")
        analyses = {r["analysis"] for r in samples}
        updated = [r for r in updated if not (r["target_id"] == target and r["analysis"] in analyses)]
        if include:
            factor = float(mapping[target]["assigned_concentration_factor"])
            for analysis in sorted(analyses):
                row = vendor.get((analysis, mapping[target]["pdf_quantifier_section"]))
                if not row or not row.get("vendor_area"):
                    raise RuntimeError(f"Missing vendor quantifier for {target}: {analysis}")
                updated.append({
                    "analysis": analysis, "target_id": target,
                    "calibration_level": concentrations.index(level) + 1,
                    "nominal_concentration": level * factor, "dilution_factor": 1.0,
                    "concentration_unit": "µg/L",
                })
    updated.sort(key=lambda row: (row["target_id"], row["calibration_level"], row["analysis"]))
    print(f"Calibration assignments: {len(assignments)} -> {len(updated)}")
    if not args.apply:
        return
    backup = work / "calibration_parameters_before_expansion.json"
    if not backup.exists():
        backup.write_text(json.dumps(parameters, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
    parameters = {**parameters, "mrm_calibration_analyses_assignments": updated}
    patch = work / "calibration_expansion_patch.json"
    patch.write_text(json.dumps({"parameters": parameters}, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
    run_cli(["workflow", "operation", "update", "--project-path", str(project),
             "--operation-id", "4", "--patch-file", str(patch)])
    validation = run_cli(["workflow", "validate", "--project-path", str(project)])
    if not validation.get("valid"):
        raise RuntimeError(f"Workflow validation failed: {validation.get('diagnostics')}")
    (work / "calibration_parameters.json").write_text(
        json.dumps(parameters, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
    (work / "calibration_assignments.json").write_text(
        json.dumps(updated, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
    screen_path = work / "saturation_screen.csv"
    screen = read_csv(screen_path)
    for row in screen:
        key = (row["target_id"], float(row["filename_concentration"])) if row.get("filename_concentration") else None
        if key in CALIBRATION_LEVEL_OVERRIDES:
            row["calibration_action"] = ("eligible by project override" if CALIBRATION_LEVEL_OVERRIDES[key]
                                         else "excluded by project override")
    with screen_path.open("w", encoding="utf-8-sig", newline="") as stream:
        writer = csv.DictWriter(stream, fieldnames=list(screen[0]))
        writer.writeheader()
        writer.writerows(screen)
    print("Workflow updated and validated.")


if __name__ == "__main__":
    main()
