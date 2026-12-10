"""Static outlining inventory for real combined arithmetic modules.

This is a selection aid, not a frequency measurement or an IR transform.
"""
import collections
import hashlib
import json
import pathlib
import re

from compare_fmac_codegen import run

DEFINITION = re.compile(
    r"(?m)^define\b[^\n]*?@([\w.$-]+)\([^\n]*?"
    r"(?:\n[ \t]+[^\n]*?)*?\{[ \t]*\n([\s\S]*?)^\}[ \t]*$")
LABEL = re.compile(r"^([\w.$-]+):(?:\s*;.*)?$")
CALL = re.compile(r"\b(?:call|invoke|callbr)\s+[^@\n]*?@([\w.$-]+)\(")
INDIRECT = re.compile(r"\b(?:call|invoke|callbr)\s+[^@\n]*?%[\w.$-]+\(")
COLD_LABEL = re.compile(r"(?:^|[._-])(?:fallback|slow|cold|correct|strict|refuse|reject|fail)(?:$|[._-]|\d)", re.I)
ATTR = re.compile(r"\b(?:alwaysinline|noinline|cold)\b")


def inventory(text, root):
    functions = {}
    for match in DEFINITION.finditer(text):
        name, body = match.groups()
        if name in functions:
            raise RuntimeError(f"duplicate function: {name}")
        header = match.group(0)[:match.start(2) - match.start()]
        block = "entry"
        sites = []
        indirect = 0
        instructions = 0
        for raw in body.splitlines():
            line = raw.strip()
            if not line or line.startswith(";"):
                continue
            label = LABEL.fullmatch(line)
            if label:
                block = label[1]
                continue
            # Count IR instruction lines, not machine instructions.
            if not line.startswith(("]", "[", "}")):
                instructions += 1
            call = CALL.search(line)
            if call:
                sites.append(dict(callee=call[1], block=block,
                                  fallback_label=bool(COLD_LABEL.search(block)),
                                  attributes=sorted(set(ATTR.findall(line)))))
            elif INDIRECT.search(line):
                indirect += 1
        functions[name] = dict(attributes=sorted(set(ATTR.findall(header))),
                               ir_lines=instructions, sites=sites,
                               indirect_sites=indirect)
    if root not in functions:
        raise RuntimeError(f"missing emitted entry {root}")
    reachable = set()
    pending = [root]
    while pending:
        name = pending.pop()
        if name in reachable or name not in functions:
            continue
        reachable.add(name)
        pending.extend(site["callee"] for site in functions[name]["sites"])
    rows = []
    counts = collections.Counter()
    for caller in sorted(reachable):
        for site in functions[caller]["sites"]:
            callee = site["callee"]
            if callee.startswith("llvm."):
                continue
            outlined = ("noinline" in site["attributes"] or
                        "noinline" in functions.get(callee, {}).get("attributes", []))
            row = dict(caller=caller, **site, internal=callee in functions,
                       already_noinline=outlined)
            rows.append(row)
            if site["fallback_label"] and row["internal"] and not outlined:
                counts[callee] += 1
    return dict(root=root, reachable_definitions=len(reachable),
                unreachable_definitions=sorted(set(functions) - reachable),
                indirect_sites=sum(functions[n]["indirect_sites"] for n in reachable),
                direct_sites=rows,
                repeated_fallback_candidates=[
                    dict(callee=n, static_sites=count,
                         callee_ir_lines=functions[n]["ir_lines"])
                    for n, count in sorted(counts.items(), key=lambda kv: (-kv[1], kv[0]))
                    if count > 1],
                reachable_functions={n: functions[n] for n in sorted(reachable)})


def self_check():
    sample = """
define void @entry(ptr %p) {
entry:
  call void @shared()
  br label %fallback
fallback:
  call void @candidate()
  call void @candidate()
  call void @shared() noinline
  call void %p()
  ret void
}
define internal void @candidate(
    ) alwaysinline {
entry:
  ret void
}
define internal void @shared() noinline {
  ret void
}
define internal void @unused() {
fallback:
  call void @candidate()
  ret void
}
"""
    assert [m[1] for m in DEFINITION.finditer(sample)] == [
        "entry", "candidate", "shared", "unused"]
    aggregate = """
define internal { i32, i1 } @aggregate(i32 %x,
    i1 %y) alwaysinline {
entry:
  ret { i32, i1 } zeroinitializer
}
define dso_local i32 @guest(ptr %a) {
entry:
  ret i32 0
}
"""
    assert [m[1] for m in DEFINITION.finditer(aggregate)] == ["aggregate", "guest"]
    result = inventory(sample, "entry")
    assert result["reachable_definitions"] == 3
    assert result["unreachable_definitions"] == ["unused"]
    assert result["indirect_sites"] == 1
    assert result["repeated_fallback_candidates"] == [
        dict(callee="candidate", static_sites=2, callee_ir_lines=1)]
    assert sum(s["already_noinline"] for s in result["direct_sites"]) == 2


def native_symbols(path):
    result = {}
    # Keep named native text symbols only; compiler may clone or erase
    # helpers. Do not equate a missing helper symbol with zero body cost.
    for line in run(["nm", "-S", "--defined-only", str(path)]).splitlines():
        match = re.fullmatch(r"\s*[0-9a-fA-F]+\s+([0-9a-fA-F]+)\s+[tT]\s+(\S+)", line)
        if match:
            result[match[2]] = int(match[1], 16)
    if not result:
        raise RuntimeError(f"no native text symbols in {path}")
    return result


def capture_census(path):
    self_check()
    path = pathlib.Path(path)
    data = path.read_bytes()
    root = ("guest_vu0_transfer_test" if path.name == "combined-ee.ll"
            else "ee_vu1_program")
    result = inventory(data.decode("utf-8"), root)
    result["ir_sha256"] = hashlib.sha256(data).hexdigest()
    result["native"] = {}
    for opt in (0, 3):
        obj = path.with_suffix(f".O{opt}.o")
        symbols = native_symbols(obj)
        result["native"][str(opt)] = dict(
            object_sha256=hashlib.sha256(obj.read_bytes()).hexdigest(),
            text_symbols=symbols, text_symbol_bytes=sum(symbols.values()))
    path.with_suffix(".cold-census.json").write_text(
        json.dumps(result, indent=2, sort_keys=True), encoding="utf-8")
    print(json.dumps(dict(module=path.name,
                          reachable_definitions=result["reachable_definitions"],
                          indirect_sites=result["indirect_sites"],
                          direct_sites=len(result["direct_sites"]),
                          candidates=result["repeated_fallback_candidates"]),
                     sort_keys=True))
