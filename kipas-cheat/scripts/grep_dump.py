#!/usr/bin/env python3
"""Turn an Il2CppDumper dump.cs into a short list of things worth wiring into the config.

usage: python3 scripts/grep_dump.py dump.cs > docs/dump_report.txt
"""

import json
import re
import sys

CLASS_RE = re.compile(r"^(?:public|internal|private|protected).*?\b(class|struct)\s+([A-Za-z_][\w`]*)")
FIELD_RE = re.compile(r"^\s*(?:public|private|internal|protected|static|readonly|volatile|\s)*([\w\.<>\[\],]+)\s+([A-Za-z_]\w*)\s*;")
METHOD_RE = re.compile(r"^\s*(?:public|private|internal|protected|static|\s)*[\w<>\[\],\.\s]+?\s+([A-Za-z_]\w*)\s*\(([^)]*)\)")

CLASS_HINTS = ("player", "ball", "dribbl", "stamina", "speed", "sprint", "skill", "match", "athlete",
               "footballer", "soccer", "kick", "shoot", "keeper", "team", "control", "movement", "input")
FIELD_HINTS = ("speed", "stamina", "endurance", "energy", "dribbl", "skill", "power", "accel", "control",
               "boost", "cooldown", "radius", "magnet", "ball", "possess")
METHOD_HINTS = ("dribbl", "skill", "sprint", "shoot", "kick", "pass", "tackle", "move", "boost",
                "stamina", "control", "possess")


def hits(text, hints):
    low = text.lower()
    return [h for h in hints if h in low]


def main():
    path = sys.argv[1] if len(sys.argv) > 1 else "dump.cs"
    out = sys.stdout

    cur_ns = ""
    cur_class = None
    class_hit = []
    fields, methods = [], []
    stats = {"classes": 0, "matched": 0}

    def flush():
        nonlocal fields, methods, cur_class, class_hit
        if cur_class and class_hit:
            stats["matched"] += 1
            out.write(f"\n=== {cur_ns}{cur_class[1]}  ({cur_class[0]})  [matched: {', '.join(class_hit)}]\n")
            # A static singleton (PlayerController Instance) is the cheapest way to reach a live
            # object, so statics are always shown even when their name says nothing.
            interesting = [f for f in fields if hits(f[1], FIELD_HINTS) or hits(f[0], CLASS_HINTS) or f[2]]
            for (ftype, fname, is_static) in interesting:
                tag = "static" if is_static else "field "
                out.write(f"    {tag}  {ftype} {fname}\n")
            if not interesting and fields:
                for (ftype, fname, is_static) in fields[:12]:
                    tag = "static" if is_static else "field?"
                    out.write(f"    {tag}  {ftype} {fname}\n")
            m = [x for x in methods if hits(x, METHOD_HINTS)]
            for x in m:
                out.write(f"    method  {x}\n")
        fields, methods, cur_class, class_hit = [], [], None, []

    with open(path, "r", encoding="utf-8", errors="replace") as fh:
        for line in fh:
            if line.startswith("// Namespace:"):
                flush()
                cur_ns = line.split(":", 1)[1].strip()
                if cur_ns:
                    cur_ns += "."
                continue
            m = CLASS_RE.match(line)
            if m and "{" not in line:
                flush()
                stats["classes"] += 1
                cur_class = (m.group(1), m.group(2))
                class_hit = hits(m.group(2), CLASS_HINTS)
                continue
            if cur_class:
                fm = FIELD_RE.match(line)
                if fm:
                    fields.append((fm.group(1), fm.group(2), " static " in line))
                    continue
                mm = METHOD_RE.match(line)
                if mm:
                    args = mm.group(2).strip()
                    argc = 0 if not args else args.count(",") + 1
                    methods.append(f"{mm.group(1)}/{argc}")

    flush()

    out.write("\n\n--- candidate config skeleton (fill the empties from the sections above) ---\n")
    skeleton = {
        "assembly": "Assembly-CSharp.dll",
        "player_namespace": "",
        "player_class": "",
        "player_instance_field": "",
        "ball_namespace": "",
        "ball_class": "",
        "ball_instance_field": "",
        "defender_namespace": "",
        "defender_class": "",
        "dribble_enabled": True,
        "dribble_method": "",
        "dribble_argc": 0,
        "dribble_cooldown_ms": 350,
        "dribble_range": 6.5,
        "magnet_enabled": False,
        "rules": [
            {"target": "player", "field": "", "type": "float", "mode": "mul", "value": 1.0, "enabled": True},
            {"target": "player", "field": "", "type": "float", "mode": "set", "value": 100.0, "enabled": True},
        ],
        "tick_ms": 50,
    }
    out.write(json.dumps(skeleton, indent=2) + "\n")
    out.write(f"\n[stats] classes seen: {stats['classes']}, interesting: {stats['matched']}\n")


if __name__ == "__main__":
    main()
