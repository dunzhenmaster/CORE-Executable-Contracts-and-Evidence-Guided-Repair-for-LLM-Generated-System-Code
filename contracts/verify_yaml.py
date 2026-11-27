#!/usr/bin/env python3
"""Verify the machine-readable contracts against the repository.

Checks, for every contracts/yaml/T?-*.yaml:

  schema          required keys and value types
  provenance      sha256 of the Markdown contract, harness copy and thin header
  verbatim        every rule / model / narrative / non-goal statement appears
                  character-for-character (whitespace-normalised) in the source
                  Markdown, under the section the YAML claims it came from
  coverage        every numbered item in the Markdown is accounted for exactly
                  once, so nothing can be dropped from the machine form
  gates           the recorded hidden-suite and probe counts and name
                  fingerprints match the code in the tree
  surface         every constant and every API name in the YAML exists in the
                  thin header, with the same value / signature text
  links           rules reference API that the header actually declares

Exit status is 0 when all seven contracts pass, 1 otherwise.

    python3 contracts/verify_yaml.py
    python3 contracts/verify_yaml.py --json      # machine-readable report
"""

from __future__ import annotations

import argparse
import hashlib
import json
import re
import sys
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(REPO / "contracts"))
import gen_yaml  # noqa: E402  (same directory, shares the parsers)

try:
    import yaml
except ImportError:  # pragma: no cover
    sys.exit("PyYAML is required: pip install pyyaml")

REQUIRED_TOP = (
    "schema",
    "id",
    "slug",
    "title",
    "suite",
    "source",
    "surface",
    "model",
    "rules",
    "gates",
    "provenance",
)
REQUIRED_SOURCE = ("markdown", "sha256", "requirements_md", "requirements_sha256")
REQUIRED_SURFACE = ("header", "header_sha256", "constants", "api")


class Report:
    def __init__(self) -> None:
        self.failures: list[str] = []
        self.notes: list[str] = []

    def check(self, ok: bool, msg: str) -> bool:
        if not ok:
            self.failures.append(msg)
        return ok

    def note(self, msg: str) -> None:
        self.notes.append(msg)


def sha256(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def flatten(text: str) -> str:
    return re.sub(r"\s+", " ", text).strip()


def section_spans(md_text: str) -> list[tuple[str, str]]:
    """Return [(path, body_text)] for each heading in the Markdown."""
    spans: list[tuple[str, str]] = []
    current_path = ""
    current_sub = ""
    buf: list[str] = []
    body: list[str] = []

    def commit() -> None:
        if current_path:
            spans.append(
                (f"{current_path} / {current_sub}" if current_sub else current_path,
                 "\n".join(body))
            )

    for raw in md_text.splitlines():
        h2 = re.match(r"^##\s+(.+?)\s*$", raw)
        h3 = re.match(r"^###\s+(.+?)\s*$", raw)
        if h2 or h3:
            commit()
            buf = []
            body = []
            if h2:
                current_path = h2.group(1)
                current_sub = ""
            else:
                current_sub = h3.group(1)
            continue
        body.append(raw)
    commit()
    return spans


def body_for(md_text: str, path: str) -> str | None:
    """Text of the section named `path`, or None if there is no such section."""
    spans = section_spans(md_text)
    for name, body in spans:
        if name == path:
            return body
    # Fall back to the parent section when a rule cites the `##` heading only.
    head = path.split(" / ")[0]
    for name, body in spans:
        if name == head:
            return body
    return None


def check_contract(path: Path, rep: Report) -> dict:
    doc = yaml.safe_load(path.read_text(encoding="utf-8"))
    name = path.name
    result = {"file": name, "id": None, "rules": 0, "checks": []}

    def fail(msg: str) -> None:
        rep.failures.append(f"{name}: {msg}")
        result["checks"].append({"check": "fail", "detail": msg})

    def ok(msg: str) -> None:
        result["checks"].append({"check": "ok", "detail": msg})

    # --- schema ----------------------------------------------------------
    for key in REQUIRED_TOP:
        if key not in doc:
            fail(f"missing top-level key {key!r}")
    if doc.get("schema") != gen_yaml.SCHEMA:
        fail(f"schema is {doc.get('schema')!r}, expected {gen_yaml.SCHEMA!r}")
    if not isinstance(doc.get("rules"), list) or not doc.get("rules"):
        fail("rules must be a non-empty list")
    result["id"] = doc.get("id")

    # --- provenance --------------------------------------------------------
    md_rel = doc["source"]["markdown"]
    md_path = REPO / md_rel
    if not md_path.exists():
        fail(f"source Markdown {md_rel} is missing")
        return result
    if sha256(md_path) != doc["source"]["sha256"]:
        fail(f"{md_rel} changed since the YAML was generated (sha256 mismatch)")
    else:
        ok("Markdown sha256 matches")

    req_rel = doc["source"]["requirements_md"]
    req_path = REPO / req_rel
    if req_path.exists():
        if sha256(req_path) != doc["source"]["requirements_sha256"]:
            fail(f"{req_rel} changed since the YAML was generated")
        else:
            ok("harness requirements sha256 matches")
    else:
        fail(f"harness copy {req_rel} is missing")

    hdr_rel = doc["surface"]["header"]
    hdr_path = REPO / hdr_rel
    if not hdr_path.exists():
        fail(f"thin header {hdr_rel} is missing")
        return result
    if sha256(hdr_path) != doc["surface"]["header_sha256"]:
        fail(f"{hdr_rel} changed since the YAML was generated")
    else:
        ok("thin header sha256 matches")

    md_text = md_path.read_text(encoding="utf-8")
    norm_md = flatten(md_text)

    # --- verbatim statements ---------------------------------------------
    def verify(entries: list[dict], kind: str) -> int:
        count = 0
        for entry in entries:
            statement = flatten(entry.get("statement", ""))
            section = entry.get("section", "")
            if not statement:
                fail(f"{kind} {entry.get('id', entry.get('item'))} has no statement")
                continue
            body = body_for(md_text, section)
            where = f"{kind} {entry.get('id') or entry.get('item')}"
            if body is None:
                fail(f"{where}: no section named {section!r} in {md_rel}")
                continue
            if flatten(body).find(statement) >= 0:
                count += 1
                continue
            # The statement may be split across the section boundary only if it
            # is genuinely present in the whole document (guard against a
            # mis-attributed section path rather than a paraphrase).
            if norm_md.find(statement) >= 0:
                fail(f"{where}: found in {md_rel} but not under section {section!r}")
            else:
                fail(f"{where}: statement not found verbatim in {md_rel}")
        return count

    verbatim = (
        verify(doc["rules"], "rule")
        + verify(doc.get("model", []), "model")
        + verify(doc.get("narrative", []), "narrative")
        + verify(doc.get("non_goals", []), "non-goal")
    )
    total_entries = (
        len(doc["rules"])
        + len(doc.get("model", []))
        + len(doc.get("narrative", []))
        + len(doc.get("non_goals", []))
    )
    result["rules"] = len(doc["rules"])
    ok(f"{verbatim}/{total_entries} statements found verbatim in {md_rel}")

    # --- coverage: every numbered item accounted for ---------------------
    sections = gen_yaml.parse_contract(md_text)
    expected: set[tuple[str, str]] = set()
    for sec in sections:
        for it in sec["items"]:
            expected.add((it.get("heading") or sec["heading"], it["item"]))
    accounted: set[tuple[str, str]] = set()
    for key in ("rules", "model", "narrative", "non_goals"):
        for entry in doc.get(key, []):
            accounted.add((entry["section"], entry["item"]))
    missing = sorted(expected - accounted)
    extra = sorted(accounted - expected)
    if missing:
        fail(f"{len(missing)} Markdown item(s) absent from the YAML: {missing[:5]}")
    if extra:
        fail(f"{len(extra)} YAML item(s) with no Markdown counterpart: {extra[:5]}")
    if not missing and not extra:
        ok(f"all {len(expected)} Markdown items accounted for")

    # --- gates -------------------------------------------------------------
    hidden_file = doc["gates"]["hidden"]["file"]
    hp = REPO / hidden_file
    if not hp.exists():
        fail(f"hidden suite {hidden_file} is missing")
    else:
        names = gen_yaml.parse_hidden_names(hp)
        if len(names) != doc["gates"]["hidden"]["count"]:
            fail(
                f"hidden suite has {len(names)} tests, YAML records "
                f"{doc['gates']['hidden']['count']}"
            )
        elif gen_yaml.fingerprint(names) != doc["gates"]["hidden"]["name_fingerprint"]:
            fail("hidden suite test names changed since the YAML was generated")
        elif names != doc["gates"]["hidden"]["names"]:
            fail("hidden suite test names differ from the YAML record")
        else:
            ok(f"hidden suite matches: {len(names)} tests")

    probe = doc["gates"]["probe"]
    if probe.get("file"):
        pp = REPO / probe["file"]
        if not pp.exists():
            fail(f"probe {probe['file']} is missing")
        else:
            pnames = gen_yaml.parse_probe_names(pp)
            distinct = sorted(set(pnames))
            if probe.get("call_sites") is not None and probe["call_sites"] != len(pnames):
                fail(
                    f"probe has {len(pnames)} CHECK() call sites, YAML records "
                    f"{probe['call_sites']}"
                )
            elif len(distinct) != probe["count"]:
                fail(
                    f"probe emits {len(distinct)} distinct check names, YAML records "
                    f"{probe['count']}"
                )
            elif gen_yaml.fingerprint(distinct) != probe["name_fingerprint"]:
                fail("probe check names changed since the YAML was generated")
            else:
                extra = f", {len(pnames) - len(distinct)} repeated" if len(pnames) != len(distinct) else ""
                ok(f"probe matches: {len(distinct)} checks{extra}")
            # A renaming or an added/removed repeated pair must be caught.
            recorded_repeats = probe.get("repeated_names") or []
            actual_repeats = sorted({n for n in pnames if pnames.count(n) > 1})
            if recorded_repeats != actual_repeats:
                fail(
                    f"probe repeated check names changed: YAML {recorded_repeats}, "
                    f"code {actual_repeats}"
                )
    elif probe.get("count"):
        fail("probe count recorded without a probe file")
    else:
        ok("no probe for this suite (hidden suite is the gate)")

    # --- surface -----------------------------------------------------------
    constants, api = gen_yaml.parse_header(hdr_path)
    const_map = {c["name"]: c["value"] for c in constants}
    api_map = {a["name"]: a for a in api}
    for c in doc["surface"]["constants"]:
        actual = const_map.get(c["name"])
        if actual is None:
            fail(f"constant {c['name']} is not in {hdr_rel}")
        elif actual != c["value"]:
            fail(f"constant {c['name']}: YAML {c['value']!r}, header {actual!r}")
    if len(doc["surface"]["constants"]) != len(const_map):
        fail(
            f"YAML records {len(doc['surface']['constants'])} constants, "
            f"header has {len(const_map)}"
        )
    for a in doc["surface"]["api"]:
        actual = api_map.get(a["name"])
        if actual is None:
            fail(f"function {a['name']} is not declared in {hdr_rel}")
            continue
        if actual["returns"] != a["returns"] or actual["params"] != a["params"]:
            fail(
                f"{a['name']}: YAML ({a['returns']})/({a['params']}) != "
                f"header ({actual['returns']})/({actual['params']})"
            )
    if len(doc["surface"]["api"]) != len(api_map):
        fail(
            f"YAML records {len(doc['surface']['api'])} functions, "
            f"header declares {len(api_map)}"
        )
    if not rep.failures or all(not f.startswith(f"{name}: ") for f in rep.failures[-3:]):
        ok(f"surface matches {hdr_rel}: {len(const_map)} constants, {len(api_map)} functions")

    # --- links: rules should only talk about declared API ------------------
    declared = set(api_map) | set(const_map)
    mentioned = set()
    for entry in doc["rules"] + doc.get("model", []):
        mentioned.update(
            re.findall(r"`([a-z][a-z0-9_]+)\s*\(", entry["statement"])
        )
    undeclared = sorted(
        m for m in mentioned if m not in declared and m not in gen_yaml.NOT_API
    )
    if undeclared:
        fail(f"rules mention functions not declared in the header: {undeclared}")
    else:
        ok(f"all {len(mentioned)} function names used by rules are declared in the header")

    return result


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--json", action="store_true", help="emit a JSON report")
    args = ap.parse_args()

    rep = Report()
    files = sorted((REPO / "contracts" / "yaml").glob("T?-*.yaml"))
    if len(files) != len(gen_yaml.META):
        rep.failures.append(
            f"found {len(files)} contract files, expected {len(gen_yaml.META)}"
        )

    results = [check_contract(f, rep) for f in files]

    if args.json:
        print(json.dumps({"ok": not rep.failures, "results": results,
                          "failures": rep.failures}, ensure_ascii=False, indent=2))
    else:
        for r in results:
            status = "PASS" if not any(c["check"] == "fail" for c in r["checks"]) else "FAIL"
            print(f"{status} {r['file']}  ({r['rules']} rules)")
            for c in r["checks"]:
                if c["check"] == "fail":
                    print(f"   ! {c['detail']}")
        print()
        if rep.failures:
            print(f"FAILED: {len(rep.failures)} problem(s)")
            for f in rep.failures:
                print(f"  - {f}")
            return 1
        print(f"OK: {len(files)} contracts verified against the repository")

    return 0 if not rep.failures else 1


if __name__ == "__main__":
    raise SystemExit(main())
