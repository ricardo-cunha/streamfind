#!/usr/bin/env python
"""Inspect selected pages of the Shimadzu KARL vendor report."""

from __future__ import annotations

import argparse
from pathlib import Path

import pymupdf


REPO_ROOT = Path(__file__).resolve().parents[4]
DEFAULT_PDF = Path(r"E:\example_files\raw_vendor_files\shimadzu\mrm_validation\20261111_KARL.pdf")


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("--pdf", type=Path, default=DEFAULT_PDF)
    parser.add_argument("--pages", default="1", help="Comma-separated 1-based page numbers")
    parser.add_argument("--tables", action="store_true", help="Also print PyMuPDF's extracted tables")
    parser.add_argument("--table-only", action="store_true", help="Print tables without page text")
    parser.add_argument("--words", action="store_true", help="Print word bounding boxes and tokens")
    parser.add_argument("--word-y-range", help="Optional inclusive page-coordinate range such as 140-240")
    args = parser.parse_args()

    pages = [int(value) for value in args.pages.split(",") if value.strip()]
    document = pymupdf.open(args.pdf)
    for page_number in pages:
        if not 1 <= page_number <= len(document):
            raise SystemExit(f"Page {page_number} is outside 1..{len(document)}")
        page = document[page_number - 1]
        print(f"===== PAGE {page_number} =====")
        if not args.table_only:
            print(page.get_text("text"))
        if args.tables or args.table_only:
            for table_number, table in enumerate(page.find_tables().tables, start=1):
                print(f"===== PAGE {page_number} TABLE {table_number} =====")
                for row in table.extract():
                    print("\t".join("" if value is None else str(value) for value in row))
        if args.words:
            print(f"===== PAGE {page_number} WORDS =====")
            y_limits = (
                tuple(float(value) for value in args.word_y_range.split("-", maxsplit=1))
                if args.word_y_range
                else (float("-inf"), float("inf"))
            )
            for x0, y0, x1, y1, word, *_ in page.get_text("words"):
                if not y_limits[0] <= y0 <= y_limits[1]:
                    continue
                print(f"{y0:.1f}\t{x0:.1f}\t{x1:.1f}\t{word}")


if __name__ == "__main__":
    main()
