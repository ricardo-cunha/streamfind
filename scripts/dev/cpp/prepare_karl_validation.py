#!/usr/bin/env python
"""Inventory the Shimadzu KARL batch and prepare project input manifests."""

from __future__ import annotations

import argparse
import csv
import json
import re
import shutil
import unicodedata
from collections import Counter
from pathlib import Path

import pymupdf


REPO_ROOT = Path(__file__).resolve().parents[3]
DEFAULT_SOURCE = Path(r"E:\example_files\raw_vendor_files\shimadzu\mrm_validation")
DEFAULT_WORK = REPO_ROOT / "tmp" / "scratch" / "validation-mrm-karl"
ASCII_TRANSLATION = str.maketrans({"ä": "ae", "ö": "oe", "ü": "ue", "Ä": "Ae", "Ö": "Oe", "Ü": "Ue", "ß": "ss"})
CALIBRATOR = re.compile(r"_(?P<concentration>\d+(?:\.\d+)?)_(?P<sequence>\d{3})$")
QC = re.compile(r"_QC\s+(?P<concentration>\d+(?:\.\d+)?)_(?P<sequence>\d{3})$", re.I)
BLANK = re.compile(r"_Blank_(?P<sequence>\d{3})$", re.I)
UNKNOWN = re.compile(r"_(?P<sample>\d{6}-\d+)_(?P<sequence>\d{3})$")


def classify(stem: str) -> dict[str, object]:
    if match := BLANK.search(stem):
        return {
            "sample_type": "blank", "nominal_concentration": "",
            "filename_concentration_token": "", "sequence": int(match["sequence"]),
        }
    if match := QC.search(stem):
        return {
            "sample_type": "qc",
            "nominal_concentration": float(match["concentration"]),
            "filename_concentration_token": match["concentration"],
            "sequence": int(match["sequence"]),
        }
    if match := CALIBRATOR.search(stem):
        return {
            "sample_type": "calibrator",
            "nominal_concentration": float(match["concentration"]),
            "filename_concentration_token": match["concentration"],
            "sequence": int(match["sequence"]),
        }
    if match := UNKNOWN.search(stem):
        return {
            "sample_type": "unknown",
            "nominal_concentration": "",
            "filename_concentration_token": "",
            "sequence": int(match["sequence"]),
            "sample_label": match["sample"],
        }
    raise ValueError(f"Unclassified LCD filename: {stem}")


def ascii_filename(name: str) -> str:
    translated = name.translate(ASCII_TRANSLATION)
    normalized = unicodedata.normalize("NFKD", translated).encode("ascii", "ignore").decode("ascii")
    if not normalized or not normalized.isascii():
        raise ValueError(f"Could not make an ASCII staging filename from {name!r}")
    return normalized


def write_manifest(source: Path, work: Path) -> list[dict[str, object]]:
    files = sorted(source.glob("*.lcd"), key=lambda path: int(re.search(r"_(\d{3})$", path.stem)[1]))
    if not files:
        raise FileNotFoundError(f"No .lcd files found in {source}")

    staging = work / "lcd_ascii"
    staging.mkdir(parents=True, exist_ok=True)
    rows = []
    for path in files:
        staged_path = staging / ascii_filename(path.name)
        if staged_path.exists() and staged_path.stat().st_size != path.stat().st_size:
            staged_path.unlink()
        if not staged_path.exists():
            shutil.copy2(path, staged_path)
        rows.append({
            "analysis": staged_path.stem,
            "original_analysis": path.stem,
            "file_path": str(staged_path.resolve()),
            "original_file_path": str(path.resolve()),
            **classify(path.stem),
        })

    concentrations = sorted(
        {float(row["nominal_concentration"]) for row in rows if row["sample_type"] == "calibrator"}
    )
    calibrator_counts = Counter(
        float(row["nominal_concentration"])
        for row in rows if row["sample_type"] == "calibrator"
    )
    qc_concentrations = Counter(
        float(row["nominal_concentration"])
        for row in rows if row["sample_type"] == "qc"
    )
    sequence_counts = Counter(int(row["sequence"]) for row in rows)
    filename_screen_rows = []
    for row in rows:
        sample_type = str(row["sample_type"])
        has_filename_concentration = sample_type in {"calibrator", "qc"}
        filename_screen_rows.append({
            "analysis": row["analysis"],
            "original_filename": Path(str(row["original_file_path"])).name,
            "sequence": row["sequence"],
            "sample_type": sample_type,
            "filename_concentration_token": row.get("filename_concentration_token", ""),
            "nominal_concentration": row["nominal_concentration"],
            "concentration_source": "filename" if has_filename_concentration else "none",
            "screen_status": "concentration parsed from filename" if has_filename_concentration else "no concentration assigned",
        })
    filename_screen_path = work / "filename_screen.csv"
    with filename_screen_path.open("w", encoding="utf-8-sig", newline="") as stream:
        writer = csv.DictWriter(stream, fieldnames=list(filename_screen_rows[0]))
        writer.writeheader()
        writer.writerows(filename_screen_rows)

    level_by_concentration = {value: index + 1 for index, value in enumerate(concentrations)}
    for row in rows:
        row["calibration_level"] = (
            level_by_concentration[float(row["nominal_concentration"])]
            if row["sample_type"] == "calibrator"
            else ""
        )

    fields = [
        "analysis",
        "original_analysis",
        "file_path",
        "original_file_path",
        "sample_type",
        "nominal_concentration",
        "filename_concentration_token",
        "calibration_level",
        "sequence",
        "sample_label",
    ]
    with (work / "input_manifest.csv").open("w", encoding="utf-8-sig", newline="") as stream:
        writer = csv.DictWriter(stream, fieldnames=fields, extrasaction="ignore")
        writer.writeheader()
        writer.writerows(rows)

    (work / "source_paths.json").write_text(
        json.dumps({"source_paths": [row["file_path"] for row in rows]}, ensure_ascii=False, indent=2) + "\n",
        encoding="utf-8",
    )

    counts = Counter(str(row["sample_type"]) for row in rows)
    summary = {
        "source_directory": str(source.resolve()),
        "ascii_staging_directory": str(staging.resolve()),
        "lcd_file_count": len(rows),
        "sample_type_counts": dict(sorted(counts.items())),
        "calibration_concentrations": concentrations,
        "calibration_level_count": len(concentrations),
        "filename_concentration_screen": {
            "screen_file": str(filename_screen_path.resolve()),
            "concentration_source": "filename suffix only for calibrators and QC samples",
            "calibrator_files_per_level": {str(key): value for key, value in sorted(calibrator_counts.items())},
            "qc_concentrations_and_file_counts": {str(key): value for key, value in sorted(qc_concentrations.items())},
            "calibrator_levels_with_replicate_count_other_than_two": [
                concentration for concentration, count in sorted(calibrator_counts.items()) if count != 2
            ],
            "duplicate_sequence_numbers": {
                str(sequence): count for sequence, count in sorted(sequence_counts.items()) if count > 1
            },
            "filename_classification_counts": dict(sorted(counts.items())),
        },
    }
    (work / "input_summary.json").write_text(json.dumps(summary, indent=2) + "\n", encoding="utf-8")
    return rows


def write_pdf_index(pdf_path: Path, work: Path) -> list[dict[str, object]]:
    document = pymupdf.open(pdf_path)
    headings: dict[str, list[int]] = {}
    for page_number, page in enumerate(document, start=1):
        for line in page.get_text().splitlines():
            if line.startswith("Compound:"):
                name = line.partition(":")[2].strip().removesuffix(" (continued)")
                headings.setdefault(name, []).append(page_number)
                break

    rows = [
        {"compound": name, "first_page": pages[0], "last_page": pages[-1], "page_count": len(pages)}
        for name, pages in headings.items()
    ]
    with (work / "pdf_compound_index.csv").open("w", encoding="utf-8-sig", newline="") as stream:
        writer = csv.DictWriter(stream, fieldnames=["compound", "first_page", "last_page", "page_count"])
        writer.writeheader()
        writer.writerows(rows)
    return rows


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("--source", type=Path, default=DEFAULT_SOURCE)
    parser.add_argument("--pdf", type=Path, default=DEFAULT_SOURCE / "20261111_KARL.pdf")
    parser.add_argument("--work", type=Path, default=DEFAULT_WORK)
    args = parser.parse_args()
    args.work.mkdir(parents=True, exist_ok=True)
    input_rows = write_manifest(args.source, args.work)
    compounds = write_pdf_index(args.pdf, args.work)
    print(json.dumps({
        "input_manifest": str(args.work / "input_manifest.csv"),
        "source_paths": str(args.work / "source_paths.json"),
        "filename_screen": str(args.work / "filename_screen.csv"),
        "ascii_staging_directory": str(args.work / "lcd_ascii"),
        "pdf_compound_index": str(args.work / "pdf_compound_index.csv"),
        "files": len(input_rows),
        "pdf_compound_headings": len(compounds),
        "sample_types": dict(Counter(str(row["sample_type"]) for row in input_rows)),
    }, ensure_ascii=False, indent=2))


if __name__ == "__main__":
    main()
