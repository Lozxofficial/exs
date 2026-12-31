#!/usr/bin/env python3
"""Traceability and verification report (make verify-report).

Joins the requirements (cert/requirements/*.toml), the tests that name them
(the system checks in tools/qemu_test.py and the TEST() lines in
tests/unit/test_*.c), the code they name (file:function), the test results
and the structural coverage measured by tools/covreport.py, and writes:

  <out>/trace.json   everything, for other tools
  <out>/index.html   the verification report: summary, traceability matrix,
                     coverage, and every trace or test problem found
  <out>/summary.md   a short Markdown summary, also printed

Exits non-zero when the trace is broken (a test names a requirement that does
not exist, a requirement names a check that does not exist, a requirement's
code does not exist), when a test failed, or with --strict when a requirement
has no passing test. Usage:

  trace.py --cert cert --results build/verify --out build/verify/report
"""
import argparse
import ast
import datetime
import glob
import hashlib
import html
import json
import os
import re
import subprocess
import sys
import tomllib

ID = re.compile(r"^(HLR|LLR)-[A-Z0-9]+(-[A-Z0-9]+)*-\d{3}$")


def load_reqs(cert):
    reqs = {}
    problems = []
    for level in ("hlr", "llr"):
        path = os.path.join(cert, "requirements", f"{level}.toml")
        with open(path, "rb") as f:
            for r in tomllib.load(f)["req"]:
                r["level"] = level.upper()
                r["file"] = path
                if not ID.match(r["id"]) or not r["id"].startswith(level.upper()):
                    problems.append(f"{r['id']}: malformed id for {path}")
                if r["id"] in reqs:
                    problems.append(f"{r['id']}: defined twice")
                reqs[r["id"]] = r
    return reqs, problems


def system_checks(path="tools/qemu_test.py"):
    """Labels of the checks in the boot test, found without running it: the
    third element of each (typed, expected, label[, timeout]) tuple, the
    label of each java_program or js_program(name, label, ...) and every passed.append("...")."""
    with open(path) as f:
        src = f.read()
    labels = {}
    for node in ast.walk(ast.parse(src)):
        if isinstance(node, ast.Tuple) and len(node.elts) in (3, 4):
            label = node.elts[2]
            first = node.elts[0]
            typed = isinstance(first, ast.JoinedStr) or (
                isinstance(first, ast.Constant) and isinstance(first.value, str) and first.value.endswith("\n"))
            if isinstance(label, ast.Constant) and isinstance(label.value, str) and typed:
                labels.setdefault(label.value, f"{path}:{node.lineno}")
        if (isinstance(node, ast.Call) and isinstance(node.func, ast.Attribute) and node.func.attr == "append"
                and isinstance(node.func.value, ast.Name) and node.func.value.id == "passed" and node.args
                and isinstance(node.args[0], ast.Constant)):
            labels.setdefault(node.args[0].value, f"{path}:{node.lineno}")
        if (isinstance(node, ast.Call) and isinstance(node.func, ast.Name) and node.func.id in ("java_program", "js_program")
                and len(node.args) >= 2 and isinstance(node.args[1], ast.Constant)):
            labels.setdefault(node.args[1].value, f"{path}:{node.lineno}")
    return labels


TEST_RE = re.compile(r'^TEST\((\w+),\s*"([^"]*)"\)', re.M)


def unit_tests(pattern="tests/unit/test_*.c"):
    tests = {}
    for path in sorted(glob.glob(pattern)):
        with open(path) as f:
            src = f.read()
        for m in TEST_RE.finditer(src):
            line = src.count("\n", 0, m.start()) + 1
            reqs = [r.strip() for r in m.group(2).split(",") if r.strip()]
            tests[m.group(1)] = {"source": f"{path}:{line}", "reqs": reqs}
    return tests


def function_defined(path, name):
    """Whether path defines a function called name (a definition starts at
    column 0, as in all exs code)."""
    try:
        with open(path) as f:
            src = f.read()
    except OSError:
        return False
    pat = re.compile(r"^[A-Za-z_][\w \t\*]*?\b" + re.escape(name) + r"\s*\([^;]*?\)\s*(\{|$)", re.M | re.S)
    return bool(pat.search(src))


def load_json(path):
    try:
        with open(path) as f:
            return json.load(f)
    except (OSError, ValueError):
        return None


def tool_version(cmd):
    try:
        out = subprocess.run(cmd, capture_output=True, text=True, timeout=10)
        return (out.stdout or out.stderr).strip().splitlines()[0]
    except (OSError, IndexError, subprocess.TimeoutExpired):
        return "not found"


def sha256_file(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def configuration():
    """What was verified: the source revision, the tools and the built files."""
    def git(*a):
        r = subprocess.run(["git", *a], capture_output=True, text=True)
        return r.stdout.strip() if r.returncode == 0 else ""
    cfg = {
        "commit": git("rev-parse", "HEAD") or "unknown",
        "describe": git("describe", "--always", "--dirty"),
        "modified_files": [l[3:] for l in git("status", "--porcelain").splitlines() if l and not l.startswith("??")],
        "date": datetime.datetime.now(datetime.timezone.utc).strftime("%Y-%m-%d %H:%M UTC"),
        "tools": {
            "clang": tool_version(["clang", "--version"]),
            "ld.lld": tool_version(["ld.lld", "--version"]),
            "llvm-cov": next((l.strip() for l in subprocess.run(
                ["sh", "-c", "llvm-cov --version || llvm-cov-18 --version"], capture_output=True,
                text=True).stdout.splitlines() if "version" in l), "not found"),
            "qemu": tool_version(["qemu-system-x86_64", "--version"]),
            "python": sys.version.split()[0],
        },
        "artifacts": {},
    }
    for p in ("build/esp/EFI/BOOT/BOOTX64.EFI", "build/esp/kernel.elf", "build/esp/initrd.tar",
              "build/cov/esp/kernel.elf", "build/cov/esp/initrd.tar"):
        if os.path.exists(p):
            cfg["artifacts"][p] = sha256_file(p)
    return cfg


def build(args):
    reqs, problems = load_reqs(args.cert)
    checks = system_checks()
    units = unit_tests()
    sys_res = load_json(os.path.join(args.results, "system", "results.json"))
    unit_res = load_json(os.path.join(args.results, "unit", "results.json"))
    cov_all = load_json(os.path.join(args.results, "coverage", "summary.json"))
    cov_sys = load_json(os.path.join(args.results, "system", "coverage", "summary.json"))
    cov_unit = load_json(os.path.join(args.results, "unit", "coverage", "summary.json"))
    static = load_json(os.path.join(args.results, "static", "results.json"))
    funcs = load_json(os.path.join(args.results, "coverage", "functions.json")) or \
        load_json(os.path.join(args.results, "unit", "coverage", "functions.json")) or {}

    for res, name in ((sys_res, "system/results.json"), (unit_res, "unit/results.json")):
        if res is None:
            problems.append(f"no test results in {os.path.join(args.results, name)}: did that stage run?")
    # results of each test, by name
    results = {}
    for res, kind in ((sys_res, "system"), (unit_res, "unit")):
        for c in (res or {}).get("checks", []):
            results[(kind, c["name"])] = c
    ran_only = (sys_res or {}).get("only")

    tests = []
    for label, where in sorted(checks.items(), key=lambda kv: kv[1]):
        r = results.get(("system", label))
        tests.append({"kind": "system", "name": label, "source": where, "reqs": [],
                      "result": r["result"] if r else "not run", "detail": (r or {}).get("detail")})
    for name, t in units.items():
        r = results.get(("unit", name))
        tests.append({"kind": "unit", "name": name, "source": t["source"], "reqs": t["reqs"],
                      "result": r["result"] if r else "not run", "detail": (r or {}).get("detail")})
    for (kind, name), r in results.items():  # a failure in a setup step has no label of its own
        if r["result"] == "fail" and not any(t["kind"] == kind and t["name"] == name for t in tests):
            tests.append({"kind": kind, "name": name, "source": "", "reqs": [], "result": "fail",
                          "detail": r.get("detail")})
    by_name = {(t["kind"], t["name"]): t for t in tests}

    # system checks name no requirement: the requirements name them
    for r in reqs.values():
        r.setdefault("tests", [])
        r["children"] = []
        for label in r["tests"]:
            t = by_name.get(("system", label))
            if not t:
                problems.append(f"{r['id']}: names system check \"{label}\", which tools/qemu_test.py does not have")
                continue
            t["reqs"].append(r["id"])
    for t in tests:
        if t["kind"] == "unit":
            for rid in t["reqs"]:
                if rid not in reqs:
                    problems.append(f"unit test {t['name']} ({t['source']}) names {rid}, which is not a requirement")
                elif reqs[rid]["level"] != "LLR":
                    problems.append(f"unit test {t['name']} names {rid}: unit tests verify low-level requirements")
        if not t["reqs"] and t["source"]:
            problems.append(f"{t['kind']} test \"{t['name']}\" ({t['source']}) traces to no requirement")
        if t["result"] == "fail":
            problems.append(f"{t['kind']} test \"{t['name']}\" FAILED: {t.get('detail') or ''}"[:600])

    # LLR -> HLR, LLR -> code
    for r in reqs.values():
        if r["level"] != "LLR":
            continue
        if not r.get("parents") and not r.get("derived"):
            problems.append(f"{r['id']}: no parent HLR and not marked derived")
        for p in r.get("parents", []):
            if p not in reqs or reqs[p]["level"] != "HLR":
                problems.append(f"{r['id']}: parent {p} is not a high-level requirement")
            else:
                reqs[p]["children"].append(r["id"])
        r["code_status"] = []
        for ref in r.get("code", []):
            path, _, fn = ref.partition(":")
            ok = function_defined(path, fn)
            count = funcs.get(path, {}).get(fn)
            r["code_status"].append({"ref": ref, "exists": ok, "count": count})
            if not ok:
                problems.append(f"{r['id']}: code {ref} not found")

    # each requirement's verification status
    for r in reqs.values():
        mine = [t for t in tests if r["id"] in t["reqs"]]
        r["verified_by"] = [f"{t['kind']}:{t['name']}" for t in mine]
        res = [t["result"] for t in mine]
        if "fail" in res:
            r["status"] = "failed"
        elif res and all(x == "pass" for x in res):
            r["status"] = "verified"
        elif "pass" in res:
            r["status"] = "partly run"
        elif mine:
            r["status"] = "not run"
        else:
            r["status"] = "no test"
        if r["level"] == "HLR" and r["status"] in ("no test", "not run") and r.get("verification"):
            r["status"] = "verified elsewhere"
    for r in reqs.values():
        if r["level"] == "HLR" and r["children"]:
            kids = [reqs[c]["status"] for c in r["children"]]
            r["llr_status"] = "failed" if "failed" in kids else "verified" if all(
                k == "verified" for k in kids) else "incomplete"

    # code in the unit-tested files that no LLR names
    named = {(c.split(":")[0], c.split(":")[1]) for r in reqs.values() for c in r.get("code", [])}
    llr_files = sorted({p for p, _ in named})
    untraced_code = []
    for path in llr_files:
        for fn in sorted(funcs.get(path, {})):
            if (path, fn) not in named:
                untraced_code.append(f"{path}:{fn}")

    return {
        "configuration": configuration(),
        "requirements": reqs,
        "tests": tests,
        "problems": problems,
        "untraced_code": untraced_code,
        "coverage": {"combined": cov_all, "system": cov_sys, "unit": cov_unit},
        "system_run_only": ran_only,
        "static": static,
    }


def pct(c):
    return f"{c['covered']}/{c['count']} ({100.0 * c['covered'] / c['count']:.1f}%)" if c and c["count"] else "n/a"


def summary_md(t, dal):
    reqs = t["requirements"].values()
    lines = [f"# exs verification summary ({t['configuration']['date']})", "",
             f"Source: `{t['configuration']['describe'] or t['configuration']['commit']}`. "
             f"Target: DO-178C {dal}-aligned process (see cert/README.md).", ""]
    for level in ("HLR", "LLR"):
        rs = [r for r in reqs if r["level"] == level]
        counts = {}
        for r in rs:
            counts[r["status"]] = counts.get(r["status"], 0) + 1
        lines.append(f"- {level}: {len(rs)} requirements; " + ", ".join(f"{v} {k}" for k, v in sorted(counts.items())))
    for kind in ("system", "unit"):
        ts = [x for x in t["tests"] if x["kind"] == kind]
        p = sum(x["result"] == "pass" for x in ts)
        f = sum(x["result"] == "fail" for x in ts)
        lines.append(f"- {kind} tests: {len(ts)}, {p} passed, {f} failed, {len(ts) - p - f} not run")
    lines.append("")
    lines.append("| Coverage | statements (lines) | decisions (branches) | MC/DC conditions | functions |")
    lines.append("|---|---|---|---|---|")
    for name in ("unit", "system", "combined"):
        c = t["coverage"].get(name)
        if c:
            tt = c["totals"]
            lines.append(f"| {name} | {pct(tt['lines'])} | {pct(tt['branches'])} | {pct(tt['mcdc'])} | {pct(tt['functions'])} |")
    lines.append("")
    if t["problems"]:
        lines.append(f"{len(t['problems'])} trace or test problems:")
        lines += [f"- {p}" for p in t["problems"]]
    else:
        lines.append("Trace complete: no trace or test problems.")
    if t["untraced_code"]:
        lines.append("")
        lines.append(f"{len(t['untraced_code'])} functions in LLR-covered files are named by no LLR "
                     "(listed in the report).")
    st = t.get("static")
    lines.append("")
    if st:
        by = {}
        for f in st["findings"]:
            by[f["status"]] = by.get(f["status"], 0) + 1
        nf = sum(fr["status"] == "new" for fr in st["frames"])
        lines.append(f"Static analysis (make verify-static): {st['files']} C files, {len(st['findings'])} analyzer findings ("
                     + (", ".join(f"{v} {k}" for k, v in sorted(by.items())) or "none")
                     + f"); {len(st['frames'])} kernel stack frames over {st['frame_limit']} bytes, {nf} not reviewed.")
    else:
        lines.append("Static analysis: not run (make verify-static).")
    return "\n".join(lines) + "\n"


CSS = """
:root{--bg:#fff;--fg:#1b1d21;--muted:#5d6470;--line:#d9dde3;--ok:#1a7f37;--bad:#c62828;--warn:#9a6700;--head:#f3f5f8}
@media (prefers-color-scheme:dark){:root{--bg:#15171a;--fg:#e6e8eb;--muted:#9aa3ad;--line:#30353b;--ok:#4cc26a;--bad:#ff6b6b;--warn:#e3b341;--head:#1d2025}}
body{background:var(--bg);color:var(--fg);font:14px/1.5 system-ui,sans-serif;margin:0 auto;max-width:1200px;padding:16px}
h1{font-size:22px}h2{font-size:18px;margin-top:32px;border-bottom:1px solid var(--line)}
table{border-collapse:collapse;width:100%;margin:8px 0}td,th{border:1px solid var(--line);padding:4px 6px;text-align:left;vertical-align:top}
th{background:var(--head)}td:first-child code{white-space:nowrap}code{font-size:12px}.muted{color:var(--muted)}
.verified,.pass{color:var(--ok)}.failed,.fail{color:var(--bad);font-weight:600}
.no-test,.not-run,.partly-run,.incomplete{color:var(--warn)}.wrap{overflow-x:auto}
"""


def report_html(t, dal):
    e = html.escape
    cfg = t["configuration"]
    reqs = t["requirements"]
    out = [f"<!doctype html><meta charset=utf-8><meta name=viewport content='width=device-width,initial-scale=1'>"
           f"<title>exs verification report</title><style>{CSS}</style>",
           f"<h1>exs verification report</h1><p class=muted>{e(cfg['date'])} · source {e(cfg['describe'] or cfg['commit'])}"
           f" · DO-178C {e(dal)}-aligned process (cert/README.md)</p>"]
    out.append("<h2>Summary</h2><pre>" + e(summary_md(t, dal)) + "</pre>")

    out.append("<h2>High-level requirements</h2><div class=wrap><table><tr><th>Id</th><th>Requirement</th>"
               "<th>Kind</th><th>Verified by</th><th>Status</th><th>LLRs</th></tr>")
    for r in sorted((r for r in reqs.values() if r["level"] == "HLR"), key=lambda r: r["id"]):
        status = r["status"]
        out.append(f"<tr><td><code>{e(r['id'])}</code></td><td><b>{e(r['title'])}</b><br>{e(r['text'])}"
                   + (f"<br><span class=muted>{e(r['note'])}</span>" if r.get("note") else "")
                   + f"</td><td>{e(r['kind'])}</td><td>{'<br>'.join(e(v) for v in r['verified_by']) or '—'}"
                   + (f"<br><span class=muted>{e(', '.join(r['verification']))}</span>" if r.get("verification") else "")
                   + f"</td><td class='{status.replace(' ', '-')}'>{e(status)}</td><td>"
                   + ("<br>".join(f"<code>{e(c)}</code>" for c in r["children"]) or "—")
                   + (f"<br><span class='{r['llr_status']}'>{e(r['llr_status'])}</span>" if r.get("llr_status") else "")
                   + "</td></tr>")
    out.append("</table></div>")

    out.append("<h2>Low-level requirements</h2><div class=wrap><table><tr><th>Id</th><th>Requirement</th>"
               "<th>Parents</th><th>Unit tests</th><th>Status</th><th>Code (calls during tests)</th></tr>")
    for r in sorted((r for r in reqs.values() if r["level"] == "LLR"), key=lambda r: r["id"]):
        code = "<br>".join(
            f"<code>{e(c['ref'])}</code> " + ("<span class=fail>missing</span>" if not c["exists"] else
                                               "<span class=fail>0</span>" if c["count"] == 0 else
                                               e(str(c["count"])) if c["count"] is not None else "")
            for c in r["code_status"])
        parents = ", ".join(r.get("parents", [])) or ("derived" if r.get("derived") else "—")
        out.append(f"<tr><td><code>{e(r['id'])}</code></td><td>{e(r['text'])}</td><td>{e(parents)}</td>"
                   f"<td>{'<br>'.join(e(v.split(':', 1)[1]) for v in r['verified_by']) or '—'}</td>"
                   f"<td class='{r['status'].replace(' ', '-')}'>{e(r['status'])}</td><td>{code}</td></tr>")
    out.append("</table></div>")

    out.append("<h2>Tests</h2><div class=wrap><table><tr><th>Kind</th><th>Test</th><th>Source</th>"
               "<th>Requirements</th><th>Result</th></tr>")
    for x in t["tests"]:
        out.append(f"<tr><td>{x['kind']}</td><td>{e(x['name'])}"
                   + (f"<br><span class=fail>{e(x['detail'] or '')}</span>" if x["result"] == "fail" else "")
                   + f"</td><td><code>{e(x['source'])}</code></td><td>{e(', '.join(x['reqs'])) or '—'}</td>"
                   f"<td class='{x['result'].replace(' ', '-')}'>{e(x['result'])}</td></tr>")
    out.append("</table></div>")

    out.append("<h2>Structural coverage by file</h2><p class=muted>Statement coverage is line coverage, decision "
               "coverage is branch coverage, MC/DC as measured by clang (-fcoverage-mcdc; expressions with more "
               "than six conditions are not measured). Combined merges the host unit tests and the boot test; "
               "details per line are in build/verify/*/coverage/html.</p>")
    comb, syst, unit = (t["coverage"].get(k) for k in ("combined", "system", "unit"))
    files = sorted(set((comb or {}).get("files", {})) | set((unit or {}).get("files", {})))
    out.append("<div class=wrap><table><tr><th>File</th><th>Statements</th><th>Decisions</th><th>MC/DC</th>"
               "<th>Unit statements</th><th>System statements</th></tr>")
    for f in files:
        c = (comb or {}).get("files", {}).get(f, {})
        u = (unit or {}).get("files", {}).get(f, {})
        s = (syst or {}).get("files", {}).get(f, {})
        out.append(f"<tr><td><code>{e(f)}</code></td><td>{pct(c.get('lines'))}</td><td>{pct(c.get('branches'))}</td>"
                   f"<td>{pct(c.get('mcdc'))}</td><td>{pct(u.get('lines'))}</td><td>{pct(s.get('lines'))}</td></tr>")
    out.append("</table></div>")

    out.append("<h2>Problems</h2>")
    out.append("<ul>" + "".join(f"<li>{e(p)}</li>" for p in t["problems"]) + "</ul>" if t["problems"]
               else "<p class=verified>None.</p>")
    if t["untraced_code"]:
        out.append("<h2>Functions in LLR-covered files named by no LLR</h2><p>"
                   + ", ".join(f"<code>{e(c)}</code>" for c in t["untraced_code"]) + "</p>")

    out.append("<h2>Configuration</h2><table>")
    out.append(f"<tr><th>Commit</th><td><code>{e(cfg['commit'])}</code> ({e(cfg['describe'])})</td></tr>")
    if cfg["modified_files"]:
        out.append(f"<tr><th>Uncommitted changes</th><td>{e(', '.join(cfg['modified_files']))}</td></tr>")
    for k, v in cfg["tools"].items():
        out.append(f"<tr><th>{e(k)}</th><td>{e(v)}</td></tr>")
    for k, v in cfg["artifacts"].items():
        out.append(f"<tr><th><code>{e(k)}</code></th><td><code>sha256 {e(v)}</code></td></tr>")
    out.append("</table>")
    return "\n".join(out)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--cert", default="cert")
    ap.add_argument("--results", default="build/verify")
    ap.add_argument("--out", default="build/verify/report")
    ap.add_argument("--dal", default="DAL C")
    ap.add_argument("--strict", action="store_true", help="also fail when a requirement has no passing test")
    ap.add_argument("--record", help="also write the Markdown summary here (a verification record to commit)")
    args = ap.parse_args()
    t = build(args)
    os.makedirs(args.out, exist_ok=True)
    with open(os.path.join(args.out, "trace.json"), "w") as f:
        json.dump(t, f, indent=1, default=str)
    md = summary_md(t, args.dal)
    with open(os.path.join(args.out, "summary.md"), "w") as f:
        f.write(md)
    with open(os.path.join(args.out, "index.html"), "w") as f:
        f.write(report_html(t, args.dal))
    if args.record:
        with open(args.record, "w") as f:
            f.write(md)
    print(md)
    print(f"report: {os.path.join(args.out, 'index.html')}")
    unverified = [r["id"] for r in t["requirements"].values()
                  if r["status"] not in ("verified", "verified elsewhere")]
    if t["problems"] or (args.strict and unverified):
        sys.exit(1)


if __name__ == "__main__":
    main()
