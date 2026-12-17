#!/usr/bin/env python
"""Compare the accepted Wagner fit with a diagnostic fit including flagged points."""

import argparse
import csv
import math
import statistics
from pathlib import Path

import numpy as np

from build_karl_workflow import DEFAULT_WORK, read_csv

TARGET = "methylbenzotriazole"


def fit(rows):
    x = np.log([float(row["regression_concentration"]) for row in rows])
    y = np.log([float(row["response_ratio"]) for row in rows])
    return np.linalg.lstsq(np.column_stack([np.ones(len(x)), x, x * x]), y, rcond=None)[0]


def inverse(coefficients, response):
    c, b, a = coefficients
    d = c - math.log(response)
    if abs(a) < 1e-12:
        return math.exp(-d / b)
    return math.exp((-b + math.sqrt(b * b - 4 * a * d)) / (2 * a))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--work", type=Path, default=DEFAULT_WORK)
    args = parser.parse_args()
    report = args.work / "report"
    observations = [r for r in read_csv(report / "calibration_observations.csv") if r["target_id"] == TARGET]
    accepted = [r for r in observations if r["included"] == "True"]
    added = [r for r in observations if float(r["nominal_concentration"]) == 45.0]
    if len(added) != 2 or any(r["included"] == "True" for r in added):
        raise RuntimeError("Expected two excluded 45 µg/L observations")
    current, expanded = fit(accepted), fit(accepted + added)
    rows = []
    for row in read_csv(report / "vendor_comparison.csv"):
        if row["target_id"] != TARGET or row["sample_type"] != "qc":
            continue
        response, vendor = float(row["response_ratio"]), float(row["vendor_concentration"])
        baseline = float(row["streamfind_concentration"])
        if not math.isclose(inverse(current, response), baseline, rel_tol=1e-6):
            raise RuntimeError("Reconstructed Wagner fit differs from the published result")
        diagnostic = inverse(expanded, response)
        rows.append({
            "analysis": row["analysis"], "nominal_ug_L": row["nominal_concentration"],
            "vendor_ug_L": vendor, "accepted_fit_ug_L": baseline, "diagnostic_fit_ug_L": diagnostic,
            "accepted_abs_vendor_error_percent": abs(baseline / vendor - 1) * 100,
            "diagnostic_abs_vendor_error_percent": abs(diagnostic / vendor - 1) * 100,
        })
    with (report / "methylbenzotriazole_expansion_sensitivity.csv").open("w", encoding="utf-8-sig", newline="") as stream:
        writer = csv.DictWriter(stream, fieldnames=list(rows[0]))
        writer.writeheader()
        writer.writerows(rows)
    print("Median absolute vendor error (%)",
          round(statistics.median(r["accepted_abs_vendor_error_percent"] for r in rows), 2),
          "accepted /", round(statistics.median(r["diagnostic_abs_vendor_error_percent"] for r in rows), 2),
          "diagnostic")
    for row in added:
        print(row["analysis"], "diagnostic back-calculation", round(inverse(expanded, float(row["response_ratio"])), 2))


if __name__ == "__main__":
    main()
