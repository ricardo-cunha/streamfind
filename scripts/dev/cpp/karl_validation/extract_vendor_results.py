#!/usr/bin/env python
"""Extract per-sample peak metrics from the Shimadzu Insight PDF tables."""

from __future__ import annotations

import argparse
import csv
import json
import re
import unicodedata
from collections import Counter
from pathlib import Path

import pymupdf


REPO_ROOT = Path(__file__).resolve().parents[4]
DEFAULT_PDF = Path(r"E:\example_files\raw_vendor_files\shimadzu\mrm_validation\20261111_KARL.pdf")
DEFAULT_WORK = REPO_ROOT / "tmp" / "scratch" / "validation-mrm-karl"
HEADING = re.compile(r"^Compound:\s*(.*?)\s*(?:\(continued\))?$")
SEQUENCE = re.compile(r"_(\d{3})$")


def as_number(value: str | None) -> float | None:
    if not value or value.strip(" -") == "":
        return None
    try:
        return float(value.replace(",", ""))
    except ValueError:
        return None


def column_value(words: list[tuple], low: float, high: float, y: float) -> str | None:
    matches = [
        word[4]
        for word in words
        if low <= word[0] < high and abs(word[1] - y) <= 1.5
    ]
    return "".join(matches) if matches else None


def normalize_filename(value: str) -> str:
    return "".join(unicodedata.normalize("NFKC", value).casefold().split())


def load_manifest(path: Path) -> dict[str, dict[str, str]]:
    with path.open(encoding="utf-8-sig", newline="") as stream:
        return {normalize_filename(row["original_analysis"]): row for row in csv.DictReader(stream)}


def extract(pdf_path: Path, manifest_path: Path, work: Path) -> list[dict[str, object]]:
    manifest = load_manifest(manifest_path)
    document = pymupdf.open(pdf_path)
    rows: list[dict[str, object]] = []
    current_compound = ""

    for page_number, page in enumerate(document, start=1):
        words = page.get_text("words")
        heading_events: list[tuple[float, str]] = []
        page_dict = page.get_text("dict")
        for block in page_dict["blocks"]:
            for line in block.get("lines", []):
                text = "".join(span["text"] for span in line["spans"]).strip()
                heading = HEADING.match(text)
                if heading:
                    heading_events.append((float(line["bbox"][1]), heading.group(1).strip()))

        row_ys = sorted({
            round(word[1], 1)
            for word in words
            if 30.0 <= word[0] < 60.0 and word[4].startswith("261111")
        })
        for y in row_ys:
            page_headings = [compound for heading_y, compound in heading_events if heading_y <= y]
            compound = page_headings[-1] if page_headings else current_compound
            compound = compound.removesuffix(" (continued)").strip()
            if not compound:
                continue
            filename_tokens = [
                word
                for word in words
                if word[0] < 310.0 and y - 1.5 <= word[1] <= y + 13.0
            ]
            filename = "".join(word[4] for word in sorted(filename_tokens, key=lambda word: (word[1], word[0])))
            sequence_match = SEQUENCE.search(filename)
            if not sequence_match:
                continue
            sequence = int(sequence_match.group(1))
            sample = manifest.get(normalize_filename(filename), {})

            vial = column_value(words, 300.0, 328.0, y)
            tray = column_value(words, 328.0, 352.0, y)
            concentration_found = column_value(words, 352.0, 390.0, y)
            found_rt = column_value(words, 405.0, 435.0, y)
            area = column_value(words, 430.0, 474.0, y)
            height = column_value(words, 474.0, 515.0, y)
            accuracy = column_value(words, 515.0, 555.0, y)
            cal_point = column_value(words, 555.0, 590.0, y)

            # Ignore page headings and partial rows that lack the characteristic
            # vial/tray fields; report pages repeat table headers on each page.
            if vial is None or tray is None:
                continue
            rows.append({
                "page": page_number,
                "compound": compound,
                "report_role": (
                    "quantifier" if compound.endswith("_Quanti")
                    else "qualifier" if compound.endswith("_Quali")
                    else "internal_standard"
                ),
                "sequence": sequence,
                "vendor_filename": filename,
                "analysis": sample.get("analysis", ""),
                "original_analysis": sample.get("original_analysis", ""),
                "sample_type": sample.get("sample_type", ""),
                "nominal_concentration": as_number(sample.get("nominal_concentration")),
                "vial": as_number(vial),
                "tray": as_number(tray),
                "vendor_concentration_found": as_number(concentration_found),
                "vendor_rt_min": as_number(found_rt),
                "vendor_area": as_number(area),
                "vendor_height": as_number(height),
                "vendor_accuracy_percent": as_number(accuracy),
                "vendor_cal_point": cal_point,
            })
        if heading_events:
            current_compound = heading_events[-1][1].removesuffix(" (continued)").strip()

    work.mkdir(parents=True, exist_ok=True)
    fields = list(rows[0]) if rows else []
    output = work / "vendor_results.csv"
    with output.open("w", encoding="utf-8-sig", newline="") as stream:
        writer = csv.DictWriter(stream, fieldnames=fields)
        writer.writeheader()
        writer.writerows(rows)

    summary = {
        "pdf": str(pdf_path.resolve()),
        "vendor_result_rows": len(rows),
        "compounds": dict(sorted(Counter(str(row["compound"]) for row in rows).items())),
        "rows_with_area": sum(row["vendor_area"] is not None for row in rows),
        "output": str(output.resolve()),
    }
    (work / "vendor_results_summary.json").write_text(json.dumps(summary, indent=2) + "\n", encoding="utf-8")
    return rows


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("--pdf", type=Path, default=DEFAULT_PDF)
    parser.add_argument("--manifest", type=Path, default=DEFAULT_WORK / "input_manifest.csv")
    parser.add_argument("--work", type=Path, default=DEFAULT_WORK)
    args = parser.parse_args()
    rows = extract(args.pdf, args.manifest, args.work)
    print(json.dumps({"rows": len(rows), "output": str(args.work / "vendor_results.csv")}, indent=2))


if __name__ == "__main__":
    main()
