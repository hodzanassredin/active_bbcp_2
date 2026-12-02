#!/usr/bin/env python3
"""Сводка отчёта Autobahn: число кейсов по поведению и список не-OK."""
import json, sys, collections
d = json.load(open(sys.argv[1] if len(sys.argv) > 1 else ".work/autobahn/reports/index.json"))
for agent, cases in d.items():
    c = collections.Counter(v["behavior"] for v in cases.values())
    print(agent, dict(c))
    for k, v in sorted(cases.items()):
        if v["behavior"] not in ("OK", "NON-STRICT", "INFORMATIONAL"):
            print("  ", k, v["behavior"], v.get("behaviorClose"))
