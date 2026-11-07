#!/usr/bin/env python3
"""Verify generated compatibility summary and family plan against the ledger."""
import csv
import json
from collections import Counter
from pathlib import Path
import sys

root = Path(sys.argv[1]) if len(sys.argv) > 1 else Path(__file__).resolve().parents[1]
rows = list(csv.DictReader((root / "compat/cuda-api-ledger.csv").open(newline="")))
summary = json.loads((root / "compat/summary.json").read_text())
plan = json.loads((root / "compat/family-plan.json").read_text())
allowed = ["IMPLEMENTED", "PARTIAL_IMPLEMENTED", "GROUND_TRUTH_BLOCKED", "BACKEND_UNSUPPORTED", "OUT_OF_SCOPE"]
counts = Counter(row["current_status"] for row in rows)
expected = {key: counts.get(key, 0) for key in allowed}
if summary.get("ledger_rows") != len(rows) or summary.get("status_counts") != expected:
    raise SystemExit("compat summary counts do not match ledger")
if summary.get("ground_truth_required", 0) != counts.get("GROUND_TRUTH_REQUIRED", 0):
    raise SystemExit("compat summary ground-truth count does not match ledger")
families = {row["family"] for row in rows}
plan_families = {item.get("family") for item in plan.get("families", [])}
if families != plan_families:
    raise SystemExit("family plan does not cover ledger families")
for item in plan["families"]:
    family_rows = [row for row in rows if row["family"] == item["family"]]
    family_counts = Counter(row["current_status"] for row in family_rows)
    expected_family = {key: family_counts.get(key, 0) for key in allowed}
    if item.get("api_count") != len(family_rows) or item.get("status_counts") != expected_family:
        raise SystemExit(f"family plan counts do not match ledger: {item['family']}")
    if item.get("partial_api_count") != expected_family["PARTIAL_IMPLEMENTED"]:
        raise SystemExit(f"family plan partial count does not match ledger: {item['family']}")
print("COMPAT_SUMMARY=PASS")
