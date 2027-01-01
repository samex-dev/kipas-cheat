#!/usr/bin/env python3
"""Cross-check every member the ObjC++ / Logos sources touch against the real headers.

The sandbox has no iOS SDK, so menu.mm and Tweak.xm cannot be compiled here — which is how
`cfg.master` (a Config field that does not exist) reached a runner and killed the build.
This catches that class of mistake without a compiler: whatever struct/class the sources
reach into, the member must be declared in the header.
"""
import re
import sys

HEADERS = ["src/config.hpp", "src/cheat.hpp"]


def strip_comments(text):
    text = re.sub(r"/\*.*?\*/", "", text, flags=re.S)
    text = re.sub(r"//[^\n]*", "", text)
    return text


def struct_body(text, name):
    m = re.search(r"struct\s+" + name + r"\s*\{(.*?)\n\};", text, re.S)
    if not m:
        sys.exit(f"could not find struct {name} in headers")
    return m.group(1)


def class_body(text, name):
    m = re.search(r"class\s+" + name + r"\s*\{(.*?)\n\};", text, re.S)
    if not m:
        sys.exit(f"could not find class {name} in headers")
    return m.group(1)


def fields(body):
    names = set()
    for line in body.splitlines():
        line = line.strip()
        if not line or line.startswith("//"):
            continue
        # "std::string foo;" / "bool ok = true;" / "int tick_ms = 50;"
        m = re.match(r"(?:[\w:<>, ]+?)\s+(\w+)\s*(?:=[^;]*)?;", line)
        if m:
            names.add(m.group(1))
        # "struct Status {" nested — skip its interior
    return names


def members(body):
    names = set(re.findall(r"\b(\w+)\s*\(", body))
    names |= fields(body)
    return names


def main():
    hdr = strip_comments("\n".join(open(h).read() for h in HEADERS))
    config_fields = fields(struct_body(hdr, "Config"))
    status_fields = fields(struct_body(hdr, "Status"))
    engine_members = members(class_body(hdr, "Engine"))

    sources = {}
    for path in ["src/menu.mm", "Tweak.xm", "src/cheat.cpp", "src/config_json.mm"]:
        try:
            sources[path] = strip_comments(open(path).read())
        except FileNotFoundError:
            continue

    problems = []

    def check(path, text, varpattern, allowed, label):
        for m in re.finditer(varpattern + r"\s*(?:\.|->)\s*(\w+)", text):
            if m.group(1) not in allowed:
                line = text[: m.start()].count("\n") + 1
                problems.append(f"{path}:{line}: `{m.group(0)}` — {m.group(1)} is not a {label}")

    def scoped(text, decl_re):
        """Yield (varname, body) where body runs from the declaration to the end of its method."""
        for m in re.finditer(decl_re, text):
            var = m.group(1)
            tail = text[m.end():]
            cut = tail.find("\n}\n")
            yield var, (tail[: cut + 2] if cut != -1 else tail)

    for path, text in sources.items():
        # Engine: engine().member
        check(path, text, r"engine\(\)", engine_members, "Engine member")

        # Engine's own Config member — declared in the header, used anywhere in cheat.cpp.
        check(path, text, r"\bcfg_\b", config_fields, "Config field")

        # Local Config objects / parameters, scoped to their own method so that an unrelated
        # CGPoint named `c` in buildButton is never mistaken for one.
        for var, body in scoped(text, r"(?:const\s+)?(?:kipas::)?Config\s*&?\s*(\w+)\s*[=;)]"):
            check(path, body, r"\b" + var + r"\b", config_fields, "Config field")

        # Engine::Status members, same scoping rule.
        for var, body in scoped(text, r"Engine::Status\s+(\w+)"):
            check(path, body, r"\b" + var + r"\b", status_fields, "Engine::Status field")

    if problems:
        print("member check FAILED")
        for p in problems:
            print("   ", p)
        return 1

    print(f"member check ok  (Config {len(config_fields)} fields, "
          f"Status {len(status_fields)}, Engine {len(engine_members)})")
    return 0


if __name__ == "__main__":
    sys.exit(main())
