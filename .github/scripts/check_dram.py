"""Fail if static DRAM use in an esp_idf_size JSON report exceeds a byte budget.

Accepts both the json2 format (IDF >= 5.3 refactored tool) and the legacy json format.
"""
import json
import sys

report, budget = sys.argv[1], int(sys.argv[2])
d = json.load(open(report))
if "layout" in d:                                   # json2
    used = sum(x["used"] for x in d["layout"] if x["name"] == "DRAM")
elif "used_diram" in d or "used_dram" in d:         # legacy
    # C3: IRAM and DRAM share one SRAM, reported as "diram"
    used = d.get("used_diram", 0) or d.get("used_dram", 0) + d.get("used_iram", 0)
else:
    sys.exit(f"unknown esp_idf_size format, keys: {sorted(d)[:20]}")
print(f"static DRAM {used} bytes, budget {budget}")
if used > budget:
    sys.exit("static DRAM over budget")
