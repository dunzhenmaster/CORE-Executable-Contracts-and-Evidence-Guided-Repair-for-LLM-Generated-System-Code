#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "../task/boot.h"

static unsigned char img[512] __attribute__((aligned(8)));
static unsigned char mem[512] __attribute__((aligned(8)));
static int failures;
static bl_header *H(void) { return (bl_header *)img; }
static bl_segment *S(void) { return (bl_segment *)(img + sizeof(bl_header)); }
static void reset(void) { memset(img, 0, sizeof img); memset(mem, 0xCC, sizeof mem); }
static void hdr(uint32_t e, uint32_t n) { H()->magic = BL_MAGIC; H()->entry = e; H()->nseg = n; }
static int untouched(void) { for (size_t i = 0; i < sizeof mem; i++) if (mem[i] != 0xCC) return 0; return 1; }
static void check(const char *name, int cond) {
    printf("%s %s\n", cond ? "PASS" : "FAIL", name);
    if (!cond) failures++;
}

static uint32_t load(size_t len) { uint32_t e = 0xDEAD; (void)bl_load(img, len, mem, sizeof mem, &e); return e; }
static int rc(size_t len) { uint32_t e; return bl_load(img, len, mem, sizeof mem, &e); }

int main(void) {
    uint32_t e;
    /* arguments and header */
    reset(); hdr(0x10, 1); S()[0] = (bl_segment){64, 0x10, 1, 1};
    check("null_image", bl_load(NULL, sizeof img, mem, sizeof mem, &e) == -BL_EINVAL);
    check("null_mem", bl_load(img, sizeof img, NULL, sizeof mem, &e) == -BL_EINVAL);
    check("null_entry", bl_load(img, sizeof img, mem, sizeof mem, NULL) == -BL_EINVAL);
    check("short_header", rc(11) == -BL_EINVAL);
    H()->magic = 0; check("bad_magic", rc(sizeof img) == -BL_EINVAL);
    H()->magic = BL_MAGIC; H()->nseg = 0; check("nseg_zero", rc(sizeof img) == -BL_EINVAL);
    H()->nseg = 9; check("nseg_nine", rc(sizeof img) == -BL_EINVAL);
    H()->nseg = BL_MAX_SEGMENTS;
    check("table_truncated", rc(sizeof(bl_header) + BL_MAX_SEGMENTS * sizeof(bl_segment) - 1) == -BL_EINVAL);

    /* basic success */
    reset(); hdr(0x20, 2);
    S()[0] = (bl_segment){64, 0x20, 5, 5};
    S()[1] = (bl_segment){72, 0x30, 2, 6};
    memcpy(img + 64, "HELLO", 5); memcpy(img + 72, "OK", 2);
    check("basic_rc", rc(sizeof img) == 0);
    check("basic_entry", load(sizeof img) == 0x20);
    check("basic_copy0", memcmp(mem + 0x20, "HELLO", 5) == 0);
    check("basic_copy1", memcmp(mem + 0x30, "OK", 2) == 0);
    check("basic_bss", mem[0x32] == 0 && mem[0x35] == 0);
    check("basic_outside", mem[0x10] == 0xCC && mem[0x40] == 0xCC);

    /* ranges */
    reset(); hdr(0x10, 1); S()[0] = (bl_segment){64, 0x10, 5, 4};
    check("filesz_gt_memsz", rc(sizeof img) == -BL_EFAULT);
    reset(); hdr(0x10, 1); S()[0] = (bl_segment){64, 0x10, 0, 0};
    check("memsz_zero", rc(sizeof img) == -BL_EFAULT);
    reset(); hdr(0x10, 1); S()[0] = (bl_segment){500, 0x10, 20, 20};
    check("file_end", rc(sizeof img) == -BL_EFAULT);
    reset(); hdr(0x100, 1); S()[0] = (bl_segment){64, 0x100, 4, 0x101};
    check("mem_end", rc(sizeof img) == -BL_EFAULT);
    reset(); hdr(0x10, 1); S()[0] = (bl_segment){64, 0xFFFFFFF0u, 4, 0x20};
    check("vaddr_overflow", rc(sizeof img) == -BL_EFAULT);
    reset(); hdr(0x10, 1); S()[0] = (bl_segment){0xFFFFFFF0u, 0x10, 0x20, 0x20};
    check("offset_overflow", rc(sizeof img) == -BL_EFAULT);

    /* overlap */
    reset(); hdr(0x10, 2); S()[0] = (bl_segment){64, 0x10, 4, 0x10}; S()[1] = (bl_segment){80, 0x18, 4, 0x10};
    check("overlap_data", rc(sizeof img) == -BL_EOVERLAP);
    check("overlap_atomic", untouched());
    reset(); hdr(0x10, 2); S()[0] = (bl_segment){64, 0x18, 4, 0x10}; S()[1] = (bl_segment){80, 0x10, 4, 0x10};
    check("overlap_reverse", rc(sizeof img) == -BL_EOVERLAP);
    reset(); hdr(0x10, 2); S()[0] = (bl_segment){64, 0x10, 2, 0x10}; S()[1] = (bl_segment){80, 0x1E, 2, 4};
    check("overlap_bss", rc(sizeof img) == -BL_EOVERLAP);
    reset(); hdr(0x10, 2); S()[0] = (bl_segment){64, 0x10, 2, 0x10}; S()[1] = (bl_segment){80, 0x20, 2, 4};
    check("adjacent_ok", rc(sizeof img) == 0);

    /* entry */
    reset(); hdr(0x20, 1); S()[0] = (bl_segment){64, 0x20, 2, 6};
    check("entry_start", rc(sizeof img) == 0);
    reset(); hdr(0x21, 1); S()[0] = (bl_segment){64, 0x20, 2, 6};
    check("entry_inside", rc(sizeof img) == 0);
    reset(); hdr(0x24, 1); S()[0] = (bl_segment){64, 0x20, 2, 6};
    check("entry_bss", rc(sizeof img) == 0);
    reset(); hdr(0x26, 1); S()[0] = (bl_segment){64, 0x20, 2, 6};
    check("entry_end", rc(sizeof img) == -BL_EBADENTRY);
    reset(); hdr(0x10, 1); S()[0] = (bl_segment){64, 0x20, 2, 6};
    check("entry_below", rc(sizeof img) == -BL_EBADENTRY);
    reset(); hdr(0x30, 2); S()[0] = (bl_segment){64, 0x20, 2, 2}; S()[1] = (bl_segment){72, 0x40, 2, 2};
    check("entry_gap", rc(sizeof img) == -BL_EBADENTRY);

    /* atomic and precedence */
    reset(); hdr(0x10, 2); S()[0] = (bl_segment){64, 0x10, 4, 4}; S()[1] = (bl_segment){80, 0x200, 4, 4};
    check("late_range_rc", rc(sizeof img) == -BL_EFAULT);
    check("late_range_atomic", untouched());
    reset(); hdr(0x10, 2); S()[0] = (bl_segment){64, 0x10, 4, 4}; S()[1] = (bl_segment){80, 0x12, 4, 4};
    check("late_overlap_rc", rc(sizeof img) == -BL_EOVERLAP);
    check("late_overlap_atomic", untouched());
    reset(); H()->magic = 0; H()->entry = 0x10; H()->nseg = 1; S()[0] = (bl_segment){0xFFFFFFF0u, 0x10, 0x20, 0x20};
    check("precedence_header", rc(sizeof img) == -BL_EINVAL);
    reset(); hdr(0x10, 2); S()[0] = (bl_segment){64, 0x10, 4, 4}; S()[1] = (bl_segment){0xFFFFFFF0u, 0x12, 0x20, 0x20};
    check("precedence_range", rc(sizeof img) == -BL_EFAULT);
    reset(); hdr(0, 2); S()[0] = (bl_segment){64, 0x10, 4, 8}; S()[1] = (bl_segment){80, 0x14, 4, 8};
    check("precedence_overlap", rc(sizeof img) == -BL_EOVERLAP);

    /* pure BSS and full table */
    reset(); hdr(0x10, 1); S()[0] = (bl_segment){0, 0x10, 0, 8};
    check("pure_bss_rc", rc(sizeof img) == 0);
    check("pure_bss_zero", mem[0x10] == 0 && mem[0x17] == 0);
    reset(); hdr(0x10, BL_MAX_SEGMENTS);
    for (uint32_t i = 0; i < BL_MAX_SEGMENTS; i++)
        S()[i] = (bl_segment){64 + i * 4, 0x10 + i * 0x10, 1, 1};
    check("max_segments", rc(sizeof img) == 0);

    printf("%d PROBE CHECK(S) FAILED\n", failures);
    return failures ? 1 : 0;
}
