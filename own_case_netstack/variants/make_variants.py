#!/usr/bin/env python3
"""Generate single-point-break variants of reference/net.c."""
from pathlib import Path
src = (Path(__file__).resolve().parents[1] / "reference/net.c").read_text()
variants = {}
variants["skip_checksum"] = src.replace(
    "if (!ip_checksum_ok(frame, ihl)) return -NET_ECHECKSUM;",
    "if (0 && !ip_checksum_ok(frame, ihl)) return -NET_ECHECKSUM;")
variants["accept_overlap"] = src.replace(
    """        for (size_t i = 0; i < plen; i++)
            if (s->got[off + i]) { free_slot(s); return -NET_EOVERLAP; }
""", "")
variants["no_mf_alignment"] = src.replace(
    "if ((plen % 8) != 0 || plen > udp_len) return -NET_EINVAL;",
    "if (plen > udp_len) return -NET_EINVAL;").replace(
    "        if (mf && (plen % 8) != 0) { free_slot(s); return -NET_EINVAL; }\n", "")
variants["no_total_check"] = src.replace(
    "        if (off + plen > s->total) { free_slot(s); return -NET_EINVAL; }\n", "").replace(
    "        if (!mf && off + plen != s->total) { free_slot(s); return -NET_EINVAL; }\n", "")
variants["leak_slot"] = src.replace(
    """    memcpy(out->data, s->buf + 8, out->len);
    free_slot(s);
    return 1;""",
    """    memcpy(out->data, s->buf + 8, out->len);
    return 1;""")
for name, text in variants.items():
    if text == src:
        raise SystemExit(f"{name} did not change the source")
    p = Path(__file__).resolve().parent / f"{name}.c"
    p.write_text(text)
    print("wrote", p.name)
