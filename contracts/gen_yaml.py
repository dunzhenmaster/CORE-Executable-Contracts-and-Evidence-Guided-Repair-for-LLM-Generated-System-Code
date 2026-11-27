#!/usr/bin/env python3
"""Generate the machine-readable (YAML) form of the seven task contracts.

The Markdown contracts are the authority. This script never paraphrases them:
every rule's `statement` is extracted verbatim from the Markdown (whitespace
normalised), and every rule carries the heading and item number it came from, so
`verify_yaml.py` can prove the YAML still matches the prose.

Everything that can be derived from the repository is derived rather than typed:

  surface      <- the task's thin header (constants + function declarations)
  gates        <- harness/test_hidden.c test names, harness/probe_edges.c checks
  source/*     <- sha256 of the Markdown contracts and the harness copies

Run from the repository root:

    python3 contracts/gen_yaml.py            # rewrite contracts/yaml/*.yaml
    python3 contracts/gen_yaml.py --check    # exit 1 if any file would change

Only `META` below is curated (task identity and file locations).
"""

from __future__ import annotations

import argparse
import hashlib
import json
import re
import subprocess
import sys
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent
OUT_DIR = REPO / "contracts" / "yaml"
SCHEMA = "terf.contract/v1"
GENERATED_ON = "2026-11-27"

META = [
    {
        "id": "T1",
        "slug": "allocator",
        "title": "small fixed-pool memory allocator",
        "markdown": "experiments/expansion/contracts/allocator.md",
        "requirements": "own_case_allocator/harness/requirements.md",
        "suite": "own_case_allocator",
        "header": "own_case_allocator/task/allocator.h",
    },
    {
        "id": "T2",
        "slug": "scheduler",
        "title": "mini scheduler",
        "markdown": "experiments/expansion/contracts/scheduler.md",
        "requirements": "own_case_scheduler/harness/requirements.md",
        "suite": "own_case_scheduler",
        "header": "own_case_scheduler/task/scheduler.h",
    },
    {
        "id": "T3",
        "slug": "syscall",
        "title": "simulated syscall layer",
        "markdown": "rq6/contracts/syscall.md",
        "requirements": "own_case_syscall/harness/requirements.md",
        "suite": "own_case_syscall",
        "header": "own_case_syscall/task/syscall.h",
    },
    {
        "id": "T4",
        "slug": "cooperative-kernel",
        "title": "deterministic cooperative kernel",
        "markdown": "rq6/contracts/kernel.md",
        "requirements": "own_case_concurrency/harness/requirements.md",
        "suite": "own_case_concurrency",
        "header": "own_case_concurrency/task/kernel.h",
    },
    {
        "id": "T5",
        "slug": "block-cache-device",
        "title": "block cache + device registers",
        "markdown": "experiments/expansion/contracts/devdrv.md",
        "requirements": "own_case_devdrv/harness/requirements.md",
        "suite": "own_case_devdrv",
        "header": "own_case_devdrv/task/cachedev.h",
    },
    {
        "id": "T6",
        "slug": "capability",
        "title": "capability-based object manager",
        "markdown": "rq6/contracts/capability.md",
        "requirements": "own_case_capability/harness/requirements.md",
        "suite": "own_case_capability",
        "header": "own_case_capability/task/capability.h",
    },
    {
        "id": "T7",
        "slug": "weak-memory-mailbox",
        "title": "weakly ordered machine with mailboxes",
        "markdown": "experiments/expansion/contracts/wmem.md",
        "requirements": "own_case_wmem/harness/requirements.md",
        "suite": "own_case_wmem",
        "header": "own_case_wmem/task/wmem.h",
    },
]

# The trailing boilerplate every contract ends with; not a rule.
BOILERPLATE = "本契约是被测实现的权威规格"

HEADING_RE = re.compile(r"^##\s+(.+?)\s*$")
SUBHEADING_RE = re.compile(r"^###\s+(.+?)\s*$")
ITEM_RE = re.compile(r"^(\d+[a-z]?)\.\s+(.*)$")
BULLET_RE = re.compile(r"^-\s+(.*)$")
FENCE_RE = re.compile(r"^\s*```")
HR_RE = re.compile(r"^---\s*$")


def sha256(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def last_commit_touching(rel_path: str) -> str:
    """Commit that last changed `rel_path` — the provenance of the contract text.

    Deliberately not HEAD: using HEAD would make every commit mark the generated
    files stale, which would train readers to ignore the staleness check. This
    value only moves when the contract itself is edited.
    """
    try:
        out = subprocess.run(
            ["git", "log", "-1", "--format=%H", "--", rel_path],
            cwd=REPO,
            capture_output=True,
            text=True,
            check=True,
        ).stdout.strip()
        return out or "uncommitted"
    except (subprocess.CalledProcessError, FileNotFoundError):
        return "unknown"


def flatten(text: str) -> str:
    """Collapse whitespace exactly the way verify_yaml.py does."""
    return re.sub(r"\s+", " ", text).strip()


def parse_contract(text: str) -> list[dict]:
    """Split a contract into sections of numbered items, bullets and prose.

    Returns a list of {heading, intro, items: [{item, text}]} where `item` is
    the Markdown item number ("1", "18a"), "bullet" for an unordered list entry,
    or "prose" for an unnumbered paragraph inside a rule section. Continuation
    lines are folded into the item they continue. `###` sub-headings are folded
    into the enclosing section's heading so item numbers stay unambiguous.
    """
    lines = text.splitlines()
    sections: list[dict] = []
    section = {"heading": "", "sub": "", "intro": [], "items": []}
    current = None
    pending_intro: list[str] = []
    in_fence = False

    def path() -> str:
        return (
            f"{section['heading']} / {section['sub']}"
            if section["sub"]
            else section["heading"]
        )

    def close_item() -> None:
        nonlocal current
        if current is not None:
            current["text"] = flatten(" ".join(current["lines"]))
            section["items"].append(current)
            current = None

    def start_item(kind: str, first_line: str) -> None:
        nonlocal current
        close_item()
        # Snapshot the heading: a later `###` sub-heading must not rewrite the
        # section path of items that were collected before it.
        current = {"item": kind, "lines": [first_line], "heading": path()}

    def flush_section() -> None:
        if section["heading"]:
            section["intro"] = [flatten(i) for i in pending_intro if flatten(i)]
            sections.append(section)

    for raw in lines:
        if FENCE_RE.match(raw):
            in_fence = not in_fence
            continue

        heading = HEADING_RE.match(raw)
        if heading:
            close_item()
            flush_section()
            section = {"heading": heading.group(1), "sub": "", "intro": [], "items": []}
            pending_intro = []
            continue

        sub = SUBHEADING_RE.match(raw)
        if sub and section["heading"]:
            # Keep sub-headings visible in the section path, e.g.
            # "2. 调用与契约 / SYS_PUSH(number=1, a0=user ptr, a1=length)".
            close_item()
            section["sub"] = sub.group(1)
            pending_intro = []
            continue

        if in_fence or not section["heading"]:
            continue
        if HR_RE.match(raw) or raw.startswith(">"):
            close_item()
            continue

        item = ITEM_RE.match(raw)
        if item:
            start_item(item.group(1), item.group(2))
            continue
        bullet = BULLET_RE.match(raw)
        if bullet:
            start_item("bullet", bullet.group(1))
            continue

        if not raw.strip():
            close_item()
            continue
        if current is not None:
            current["lines"].append(raw.strip())
        else:
            # Unnumbered paragraph: intro prose for this section, or a rule
            # stated only as prose (allocator's "Do not special-case ...").
            pending_intro.append(raw.strip())

    close_item()
    flush_section()

    for sec in sections:
        # Prose that stands alone (no list under it) is a rule, so it must not
        # be silently dropped: keep it as a "prose" item.
        if not sec["items"] and sec["intro"]:
            sec["items"] = [{"item": "prose", "text": t} for t in sec["intro"]]
        sec["items"] = [
            it for it in sec["items"] if BOILERPLATE not in it["text"] and it["text"]
        ]
    return [s for s in sections if s["items"] or s["heading"]]


HEADER_API_RE = re.compile(
    r"^(?P<ret>(?:[A-Za-z_][A-Za-z0-9_]*|unsigned|signed|long|short|const)"
    r"(?:\s+(?:long|int|char|short|void|unsigned|signed)\b)*\s*\*?)\s*"
    r"(?P<name>[A-Za-z_][A-Za-z0-9_]*)\s*\((?P<params>[^;]*)\)\s*;"
)
DEFINE_RE = re.compile(r"^#define\s+(?P<name>[A-Za-z_][A-Za-z0-9_]*)\s+(?P<value>.+?)\s*$")

# Identifiers that appear as `name(` in contract prose but are not task API.
NOT_API = {"min", "max", "sizeof", "read", "write", "memcmp", "memset", "printf"}


def parse_header(path: Path) -> tuple[list[dict], list[dict]]:
    """Return (constants, api) for a thin header.

    Constants are object-like #defines with a numeric or simple expression
    value; function-like macros (WM_SLOT_FLAG(s)) are skipped. The api list is
    every function declaration in the header, in declaration order.
    """
    nconst, api = 0, []
    constants: list[dict] = []
    text = path.read_text(encoding="utf-8")
    text = re.sub(r"/\*.*?\*/", "", text, flags=re.S)  # strip block comments
    for raw in text.splitlines():
        line = raw.rstrip()
        if not line or line.startswith("#") and not DEFINE_RE.match(line):
            continue
        m = DEFINE_RE.match(line)
        if m:
            name, value = m.group("name"), m.group("value")
            if name.endswith("_H"):  # include guard
                continue
            if "(" in name or "(" in value:
                continue
            constants.append({"name": name, "value": value.strip("()")})
            nconst += 1
            continue
        if raw.startswith(("#", "typedef", "extern", "}")):
            continue
        m = HEADER_API_RE.match(line)
        if m:
            ret = flatten(m.group("ret"))
            if ret.split()[0] in ("return", "if", "else"):
                continue
            api.append(
                {
                    "name": m.group("name"),
                    "returns": ret,
                    "params": flatten(m.group("params")) or "void",
                }
            )
    return constants, api


def parse_hidden_names(path: Path) -> list[str]:
    return re.findall(r"static int (test_[A-Za-z0-9_]+)", path.read_text(encoding="utf-8"))


def parse_probe_names(path: Path) -> list[str]:
    return re.findall(r'CHECK\("([^"]*)"', path.read_text(encoding="utf-8"))


def fingerprint(names: list[str]) -> str:
    payload = "\n".join(names) + "\n"
    return hashlib.sha256(payload.encode()).hexdigest()


def probe_gate(probe_names: list[str]) -> dict:
    """Describe the probe by what a run actually prints.

    A probe may mention one check name twice (an if/else pair that prints
    exactly one line, e.g. concurrency's `spawn_fills_the_table`). `count` is
    the number of distinct names, i.e. the number of PASS/FAIL lines a run
    emits; `call_sites` records the raw CHECK() occurrence count so the
    difference stays visible instead of silently rounding.
    """
    distinct = len(set(probe_names))
    repeated = sorted({n for n in probe_names if probe_names.count(n) > 1})
    return {
        "count": distinct,
        "call_sites": len(probe_names),
        "name_fingerprint": fingerprint(sorted(set(probe_names))),
        "repeated_names": repeated,
    }


def requirement_additions(source: str, harness_copy: str) -> list[str]:
    """Headings present in the harness copy but not in the published contract."""
    src = {m.group(1) for m in HEADING_RE.finditer(source, re.M)}
    cp = {m.group(1) for m in HEADING_RE.finditer(harness_copy, re.M)}
    return sorted(cp - src)


NON_GOAL_MARKERS = ("非目标", "non-goal")
# Sections that describe the task or the submission, not testable rules.
NARRATIVE_HEADINGS = {
    "Goal",
    "What `test_visible.c` checks",
    "Submission",
}
# A statement framed as an obligation is a rule even when it sits in a
# narrative section (allocator: "Do not special-case these inputs.").
IMPERATIVE_MARKERS = ("Do not ", "Do not", "不得", "必须", "Never ", "Must ")


def classify(heading: str) -> str:
    low = heading.lower()
    if any(marker in low for marker in NON_GOAL_MARKERS):
        return "non_goals"
    if heading in NARRATIVE_HEADINGS:
        return "narrative"
    if "模型" in heading or re.match(r"^\d+\.\s*model\b", low):
        return "model"
    return "rules"


def build(meta: dict) -> dict:
    md_path = REPO / meta["markdown"]
    req_path = REPO / meta["requirements"]
    hdr_path = REPO / meta["header"]
    suite = REPO / meta["suite"]

    md_text = md_path.read_text(encoding="utf-8")
    req_text = req_path.read_text(encoding="utf-8")
    sections = parse_contract(md_text)

    rules: list[dict] = []
    model: list[dict] = []
    non_goals: list[dict] = []
    narrative: list[dict] = []
    seen: dict[tuple, dict] = {}
    unknown: list[str] = []
    bucket_of: dict[str, str] = {}

    for sec in sections:
        if not sec["items"]:
            unknown.append(sec["heading"])
            continue
        for it in sec["items"]:
            heading = it.get("heading") or sec["heading"]
            bucket = bucket_of.setdefault(heading, classify(heading))
            entry = {"section": heading, "item": it["item"], "statement": it["text"]}
            if bucket == "non_goals":
                non_goals.append(entry)
                continue
            if bucket == "narrative" and not it["text"].startswith(IMPERATIVE_MARKERS):
                narrative.append(entry)
                continue
            if bucket == "model":
                model.append(entry)
                continue
            key = (heading, it["item"], it["text"])
            if key in seen:  # the source repeats this item verbatim
                seen[key]["duplicated_in_source"] = True
                continue
            entry = {"id": f"{meta['id']}-R{len(rules) + 1}", **entry}
            seen[key] = entry
            rules.append(entry)

    for i, entry in enumerate(model, 1):
        entry["id"] = f"{meta['id']}-M{i}"

    constants, api = parse_header(hdr_path)
    hidden_names = parse_hidden_names(suite / "harness" / "test_hidden.c")
    probe_path = suite / "harness" / "probe_edges.c"
    probe_names = parse_probe_names(probe_path) if probe_path.exists() else []

    return {
        "schema": SCHEMA,
        "id": meta["id"],
        "slug": meta["slug"],
        "title": meta["title"],
        "suite": meta["suite"],
        "source": {
            "markdown": meta["markdown"],
            "sha256": sha256(md_path),
            "requirements_md": meta["requirements"],
            "requirements_sha256": sha256(req_path),
            "requirements_additions": requirement_additions(md_text, req_text),
        },
        "surface": {
            "header": meta["header"],
            "header_sha256": sha256(hdr_path),
            "constants": constants,
            "api": api,
        },
        "model": model,
        "rules": rules,
        "narrative": narrative,
        "non_goals": non_goals,
        "gates": {
            "hidden": {
                "file": f"{meta['suite']}/harness/test_hidden.c",
                "count": len(hidden_names),
                "names": hidden_names,
                "name_fingerprint": fingerprint(hidden_names),
            },
            "probe": (
                {"file": f"{meta['suite']}/harness/probe_edges.c",
                 **probe_gate(probe_names)}
                if probe_names
                else {"file": None, "count": 0, "call_sites": 0,
                      "name_fingerprint": None, "repeated_names": []}
            ),
        },
        "provenance": {
            "generated_by": "contracts/gen_yaml.py",
            "generated_on": GENERATED_ON,
            "source_commit": last_commit_touching(meta["markdown"]),
            "authority": meta["markdown"],
            "unclassified_sections": unknown,
        },
    }


def dump_yaml(doc: dict) -> str:
    try:
        import yaml  # PyYAML
    except ImportError:  # pragma: no cover
        sys.exit("PyYAML is required: pip install pyyaml")

    class Dumper(yaml.SafeDumper):
        pass

    Dumper.add_representer(
        list,
        lambda d, data: d.represent_sequence(
            "tag:yaml.org,2002:seq", data, flow_style=_inline(data)
        ),
    )

    header = (
        f"# {doc['id']} — {doc['title']}\n"
        f"# Generated from {doc['source']['markdown']} by contracts/gen_yaml.py.\n"
        f"# Do not edit by hand: run `python3 contracts/gen_yaml.py` and\n"
        f"# `python3 contracts/verify_yaml.py`. The Markdown contract is the authority.\n"
    )
    return header + yaml.dump(
        doc,
        Dumper=Dumper,
        allow_unicode=True,
        sort_keys=False,
        default_flow_style=False,
        width=1000,
    )


def _inline(data) -> bool:
    """Keep short scalar lists (constants/api/names) on one line."""
    if not data:
        return True
    for item in data:
        if isinstance(item, dict):
            if len(item) > 2 or any(isinstance(v, (dict, list)) for v in item.values()):
                return False
        elif isinstance(item, (dict, list)):
            return False
    return True


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--check", action="store_true", help="fail if output is stale")
    args = ap.parse_args()

    OUT_DIR.mkdir(parents=True, exist_ok=True)
    stale = []
    for meta in META:
        doc = build(meta)
        text = dump_yaml(doc)
        path = OUT_DIR / f"{meta['id']}-{meta['slug']}.yaml"
        old = path.read_text(encoding="utf-8") if path.exists() else None
        if old != text:
            stale.append(path.name)
            if not args.check:
                path.write_text(text, encoding="utf-8")
        summary = (
            f"{path.name}: {len(doc['rules'])} rules, {len(doc['model'])} model "
            f"statements, {len(doc['non_goals'])} non-goals, "
            f"{len(doc['surface']['api'])} api, "
            f"hidden {doc['gates']['hidden']['count']}, "
            f"probe {doc['gates']['probe']['count']}"
        )
        print(("WRITE " if old != text and not args.check else "OK    ") + summary)

    if args.check and stale:
        print(f"\nstale: {', '.join(stale)} — rerun python3 contracts/gen_yaml.py")
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
