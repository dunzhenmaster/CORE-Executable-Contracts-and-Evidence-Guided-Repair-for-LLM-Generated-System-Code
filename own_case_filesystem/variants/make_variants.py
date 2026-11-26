#!/usr/bin/env python3
"""Generate single-point-break variants of reference/fs.c.

Each variant is a minimal, plausible implementation slip; the calibration table in
CALIBRATION.md records which hidden test and which probe checks catch it.
"""
from pathlib import Path

src = (Path(__file__).resolve().parents[1] / "reference/fs.c").read_text()
variants = {}

# 1. Free the inode at unlink even when handles are still open.
variants["free_on_unlink"] = src.replace(
    """        node->unlinked = 1;
        if (node->opencnt == 0) free_inode(f, ino);""",
    """        free_inode(f, ino);""")

# 2. Reuse an unlinked inode that still has open handles (identity aliasing).
variants["reuse_unlinked_inode"] = src.replace(
    """        if (!f->inodes[i].used) {
            memset(&f->inodes[i], 0, sizeof f->inodes[i]);""",
    """        if (!f->inodes[i].used ||
            (f->inodes[i].unlinked && f->inodes[i].opencnt > 0)) {
            memset(&f->inodes[i], 0, sizeof f->inodes[i]);""")

# 3. Newly exposed bytes are not zeroed (write gap and truncate extension).
no_write_zero = src.replace(
    "    if (off > node->size) zero_range(f, node, node->size, off);\n",
    "    /* gap not zeroed */\n")
variants["no_gap_zero"] = no_write_zero.replace(
    "        zero_range(f, node, node->size, size);\n",
    "        /* extension not zeroed */\n")

# 4. Truncating down drops block references without freeing the blocks.
variants["leak_truncate"] = src.replace(
    """        int keep = blocks_for(size);
        for (int i = keep; i < node->nblocks; i++) f->block_used[node->blocks[i]] = 0;
        node->nblocks = (uint16_t)keep;""",
    """        int keep = blocks_for(size);
        node->nblocks = (uint16_t)keep;""")

# 5. ENOSPC is discovered after some blocks were already claimed.
variants["partial_enospc"] = src.replace(
    """    int need = want - have;
    if (count_free(f) < need) return -FS_ENOSPC;
    for (int i = 0; i < FS_MAX_BLOCKS && need > 0; i++) {""",
    """    int need = want - have;
    for (int i = 0; i < FS_MAX_BLOCKS && need > 0; i++) {""").replace(
    """            need--;
        }
    }
    return 0;
}""",
    """            need--;
        }
    }
    return need > 0 ? -FS_ENOSPC : 0;
}""")

# 6. Unlinking a directory reports the wrong error code.
variants["unlink_dir_einval"] = src.replace(
    "        if (node->type == FS_DIR) return -FS_EISDIR;",
    "        if (node->type == FS_DIR) return -FS_EINVAL;")

# 7. mount() does not refuse an image with open handles.
variants["mount_ignores_handles"] = src.replace(
    """    if (f->magic != FS_MAGIC) return -FS_EINVAL;
    for (int i = 0; i < FS_MAX_OPEN; i++)
        if (f->handles[i].used) return -FS_EBUSY;
    return 0;
}

int fs_unmount""",
    """    if (f->magic != FS_MAGIC) return -FS_EINVAL;
    return 0;
}

int fs_unmount""")


# 6-10. rename variants.
variants["rename_frees_open_target"] = src.replace(
    """        if (t->type == FS_FILE) {
            t->unlinked = 1;
            if (t->opencnt == 0) free_inode(f, nino);""",
    """        if (t->type == FS_FILE) {
            free_inode(f, nino);""")
variants["rename_into_subtree"] = src.replace(
    "        if (prefix) return -FS_EINVAL; /* directory into its own subtree */",
    "        (void)prefix;")
variants["rename_replaces_nonempty"] = src.replace(
    "        if (t->type == FS_DIR && t->nents != 0) return -FS_ENOTEMPTY;",
    "        (void)t;")
variants["rename_partial_enospc"] = src.replace(
    """    } else if (np != op && f->inodes[np].nents >= FS_MAX_DIRENTS) {
        return -FS_ENOSPC;""",
    """    } else if (np != op && f->inodes[np].nents >= FS_MAX_DIRENTS) {
        remove_child(f, op, oino, oc[on - 1]);
        return -FS_ENOSPC;""")
variants["rename_type_swap"] = src.replace(
    "        if (o->type == FS_FILE && t->type == FS_DIR) return -FS_EISDIR;",
    "        (void)t;")

for name, text in variants.items():
    if text == src:
        raise SystemExit(f"variant {name} did not change the source")
    p = Path(__file__).resolve().parent / f"{name}.c"
    p.write_text(text)
    print("wrote", p.name)
