#!/usr/bin/env python3
"""Backward/forward snowballing harvest from Semantic Scholar.

For every source in the bibliography, fetch its references (backward) and its
citations (forward), cache the raw JSON under snowballing/raw/, and write a
deduplicated candidate list snowballing/candidates.json.

Usage: python3 snowballing/harvest.py
"""
from __future__ import annotations

import json
import os
import re
import time
import urllib.parse
import urllib.request

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
RAW = os.path.join(ROOT, "snowballing", "raw")
FIELDS = "title,year,externalIds,abstract,venue,citationCount"
BASE = "https://api.semanticscholar.org/graph/v1/paper/arXiv:%s/%s?fields=" + FIELDS + "&limit=100"


def fetch(url: str, tries: int = 4) -> dict:
    for attempt in range(tries):
        try:
            req = urllib.request.Request(url, headers={"User-Agent": "terf-snowballing/1.0"})
            with urllib.request.urlopen(req, timeout=25) as r:
                return json.loads(r.read().decode())
        except Exception as exc:  # noqa: BLE001 - retry on any transport error
            if attempt == tries - 1:
                return {"_error": f"{type(exc).__name__}: {exc}"}
            time.sleep(2.0 * (attempt + 1))
    return {"_error": "unreachable"}


def norm(title: str) -> str:
    return re.sub(r"[^a-z0-9]+", " ", (title or "").lower()).strip()


def main() -> None:
    os.makedirs(RAW, exist_ok=True)
    sources = json.load(open(os.path.join(ROOT, "snowballing", "sources.json"), encoding="utf-8"))
    seen_titles = {norm(s["title"]) for s in sources}
    candidates: dict[str, dict] = {}
    log = []
    for i, src in enumerate(sources, 1):
        for direction in ("references", "citations"):
            url = BASE % (src["arxiv"], direction)
            path = os.path.join(RAW, f"{src['key']}.{direction}.json")
            if os.path.exists(path):
                data = json.load(open(path, encoding="utf-8"))
            else:
                data = fetch(url)
                json.dump(data, open(path, "w", encoding="utf-8"), ensure_ascii=False, indent=1)
                time.sleep(1.2)
            items = data.get("data", []) if isinstance(data, dict) else []
            name = "citedPaper" if direction == "references" else "citingPaper"
            got = 0
            for item in items:
                p = item.get(name) or item
                title = (p.get("title") or "").strip()
                if not title:
                    continue
                got += 1
                key = norm(title)
                if key in seen_titles:
                    continue
                rec = candidates.setdefault(key, {"title": title, "year": p.get("year"),
                                                  "arxiv": (p.get("externalIds") or {}).get("ArXiv"),
                                                  "venue": p.get("venue"), "abstract": p.get("abstract"),
                                                  "cited": p.get("citationCount"), "from": []})
                tag = f"{src['key']}:{direction}"
                if tag not in rec["from"]:
                    rec["from"].append(tag)
                if rec.get("abstract") is None and p.get("abstract"):
                    rec["abstract"] = p.get("abstract")
            log.append({"source": src["key"], "direction": direction,
                        "n": got, "error": data.get("_error") if isinstance(data, dict) else None})
            print(f"[{i}/{len(sources)}] {src['key']:<28} {direction:<10} {got:3d} entries"
                  + (f"  ERROR {data.get('_error')}" if isinstance(data, dict) and data.get("_error") else ""))
        # keep the citation graph cheap but reliable
    json.dump(list(candidates.values()), open(os.path.join(ROOT, "snowballing", "candidates.json"), "w"),
              ensure_ascii=False, indent=1)
    json.dump(log, open(os.path.join(ROOT, "snowballing", "harvest_log.json"), "w"), indent=1)
    print(f"\nunique new candidates: {len(candidates)}")


if __name__ == "__main__":
    main()
