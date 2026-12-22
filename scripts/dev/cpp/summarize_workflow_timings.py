"""Summarize opt-in workflow timing JSONL records without double-counting stages."""

import argparse
import collections
import json
from pathlib import Path


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("log", type=Path)
    parser.add_argument("--session", help="Select one workflow session")
    parser.add_argument("--run", type=int, help="Select a completed run (1-based, default latest)")
    args = parser.parse_args()
    with args.log.open(encoding="utf-8-sig") as source:
        records = [json.loads(line) for line in source if line.strip()]
    sessions = sorted({r["session_id"] for r in records if r.get("event") == "workflow.run"})
    session = args.session or (sessions[0] if len(sessions) == 1 else None)
    if not session or session not in sessions:
        parser.error("select a completed session with --session")
    records = [r for r in records if r.get("session_id") == session]
    ends = [i for i, r in enumerate(records) if r.get("event") == "workflow.run"]
    run_number = args.run if args.run is not None else len(ends)
    if not 1 <= run_number <= len(ends):
        parser.error("--run must select a completed run in the session")
    start = ends[run_number - 2] + 1 if run_number > 1 else 0
    records = records[start:ends[run_number - 1] + 1]
    steps = [r for r in records if r.get("event") == "workflow.step"]
    step_ids = {r["run_id"] for r in steps}
    publications = [r for r in records if r.get("event") == "workflow.result_publish" and r.get("run_id") in step_ids]
    allocations = [r for r in records if r.get("event") == "workflow.result_allocate" and r.get("run_id") in step_ids]
    run = records[-1]
    print(f"Session {session}, run {run_number}: {len(steps)} worker steps, {len(publications)} publications")
    for name, stat in run["timings"].items():
        print(f"{name}: {stat['duration_ns'] / 1e9:.3f} s")
    if allocations:
        print(f"\nAllocation stages ({len(allocations)} results)")
        for field in ("duration_ns", "lock_wait_ns", "store_allocate_ns", "handle_transfer_and_setup_ns"):
            total = sum(r[field] for r in allocations)
            print(f"{field:28} {total / 1e9:9.3f} s  {total / len(allocations) / 1e6:9.2f} ms/call")
    for group in ("service", "worker", "publish"):
        totals = collections.defaultdict(lambda: [0, 0])
        for record in publications if group == "publish" else steps:
            for name, stat in record.get("timings" if group == "publish" else group, {}).items():
                totals[name][0] += stat["count"]
                totals[name][1] += stat["duration_ns"]
        print(f"\n{group} stages (nested durations may overlap)")
        for name, (count, ns) in sorted(totals.items(), key=lambda item: -item[1][1]):
            print(f"{name:28} {count:6}  {ns / 1e9:9.3f} s  {ns / count / 1e6:9.2f} ms/call")
    operations = collections.defaultdict(list)
    for step in steps:
        operations[step["operation"]].append(step["duration_ns"])
    print("\nOperations (worker round trip plus registration)")
    for name, durations in sorted(operations.items(), key=lambda item: -sum(item[1])):
        print(f"{name:48} {len(durations):4}  {sum(durations) / 1e9:8.3f} s  "
              f"{sum(durations) / len(durations) / 1e6:8.2f} ms/step")


if __name__ == "__main__":
    main()
