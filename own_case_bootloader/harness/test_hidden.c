#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "../task/boot.h"

static unsigned char img[512] __attribute__((aligned(8)));
static unsigned char mem[512] __attribute__((aligned(8)));
static char why[160];

static int fail(const char *msg) { snprintf(why, sizeof why, "%s", msg); return 0; }
static bl_header *H(void) { return (bl_header *)img; }
static bl_segment *S(void) { return (bl_segment *)(img + sizeof(bl_header)); }
static void reset(void) { memset(img, 0, sizeof img); memset(mem, 0xCC, sizeof mem); }
static void std_hdr(uint32_t entry, uint32_t nseg) {
    H()->magic = BL_MAGIC; H()->entry = entry; H()->nseg = nseg;
}
static int all_untouched(void) {
    for (size_t i = 0; i < sizeof mem; i++) if (mem[i] != 0xCC) return 0;
    return 1;
}

static int test_basic_load(void) {
    uint32_t e = 0;
    reset(); std_hdr(0x20, 2);
    S()[0] = (bl_segment){64, 0x20, 5, 5};
    S()[1] = (bl_segment){72, 0x30, 2, 6};
    memcpy(img + 64, "HELLO", 5); memcpy(img + 72, "OK", 2);
    if (bl_load(img, sizeof img, mem, sizeof mem, &e) != 0) return fail("valid image rejected");
    if (e != 0x20) return fail("wrong entry");
    if (memcmp(mem + 0x20, "HELLO", 5) != 0) return fail("segment 0 not copied");
    if (memcmp(mem + 0x30, "OK", 2) != 0) return fail("segment 1 not copied");
    for (int i = 0; i < 4; i++) if (mem[0x32 + i] != 0) return fail("BSS not zeroed");
    if (mem[0x10] != 0xCC || mem[0x40] != 0xCC) return fail("outside bytes modified");
    return 1;
}

static int overlap_case(uint32_t a, uint32_t b) {
    uint32_t e = 0; reset(); std_hdr(0x10, 2);
    S()[0] = (bl_segment){64, a, 4, 0x10};
    S()[1] = (bl_segment){80, b, 4, 0x10};
    memcpy(img + 64, "AAAA", 4); memcpy(img + 80, "BBBB", 4);
    if (bl_load(img, sizeof img, mem, sizeof mem, &e) != -BL_EOVERLAP)
        return fail("overlap not detected");
    if (!all_untouched()) return fail("memory modified on overlap error");
    return 1;
}

static int test_overlap_detection(void) {
    if (!overlap_case(0x10, 0x18)) return 0;
    if (!overlap_case(0x18, 0x10)) return 0;
    /* BSS tail of segment 0 overlaps the header of segment 1 */
    {
        uint32_t e = 0; reset(); std_hdr(0x10, 2);
        S()[0] = (bl_segment){64, 0x10, 2, 0x10};  /* [0x10,0x20) */
        S()[1] = (bl_segment){80, 0x1E, 2, 4};     /* [0x1E,0x22) */
        if (bl_load(img, sizeof img, mem, sizeof mem, &e) != -BL_EOVERLAP)
            return fail("BSS overlap not detected");
        if (!all_untouched()) return fail("memory modified on BSS overlap");
    }
    return 1;
}

static int bad_range(const bl_segment *s0, uint32_t entry, int expect) {
    uint32_t e = 0; reset(); std_hdr(entry, 1); S()[0] = *s0;
    if (bl_load(img, sizeof img, mem, sizeof mem, &e) != expect)
        return fail("wrong error for a bad range");
    if (!all_untouched()) return fail("memory modified on range error");
    return 1;
}

static int test_ranges_and_overflow(void) {
    if (!bad_range(&(bl_segment){64, 0x10, 5, 4}, 0x10, -BL_EFAULT)) return 0;
    if (!bad_range(&(bl_segment){64, 0x10, 0, 0}, 0x10, -BL_EFAULT)) return 0;
    if (!bad_range(&(bl_segment){500, 0x10, 20, 20}, 0x10, -BL_EFAULT)) return 0;
    if (!bad_range(&(bl_segment){64, 0x100, 4, 0x101}, 0x100, -BL_EFAULT)) return 0;
    if (!bad_range(&(bl_segment){64, 0xFFFFFFF0u, 4, 0x20}, 0xFFFFFFF0u, -BL_EFAULT)) return 0;
    if (!bad_range(&(bl_segment){0xFFFFFFF0u, 0x10, 0x20, 0x20}, 0x10, -BL_EFAULT)) return 0;
    return 1;
}

static int test_malformed_header(void) {
    uint32_t e = 0;
    reset(); std_hdr(0x10, 1); S()[0] = (bl_segment){64, 0x10, 1, 1};
    if (bl_load(NULL, sizeof img, mem, sizeof mem, &e) != -BL_EINVAL) return fail("NULL image accepted");
    if (bl_load(img, sizeof img, NULL, sizeof mem, &e) != -BL_EINVAL) return fail("NULL mem accepted");
    if (bl_load(img, sizeof img, mem, sizeof mem, NULL) != -BL_EINVAL) return fail("NULL entry accepted");
    if (bl_load(img, 11, mem, sizeof mem, &e) != -BL_EINVAL) return fail("short image accepted");
    H()->magic = 0; if (bl_load(img, sizeof img, mem, sizeof mem, &e) != -BL_EINVAL) return fail("bad magic accepted");
    H()->magic = BL_MAGIC; H()->nseg = 0; if (bl_load(img, sizeof img, mem, sizeof mem, &e) != -BL_EINVAL) return fail("nseg 0 accepted");
    H()->nseg = 9; if (bl_load(img, sizeof img, mem, sizeof mem, &e) != -BL_EINVAL) return fail("nseg 9 accepted");
    H()->nseg = BL_MAX_SEGMENTS;
    if (bl_load(img, sizeof(bl_header) + BL_MAX_SEGMENTS * sizeof(bl_segment) - 1,
                mem, sizeof mem, &e) != -BL_EINVAL) return fail("truncated table accepted");
    return 1;
}

static int entry_case(uint32_t entry, int expect) {
    uint32_t e = 0; reset(); std_hdr(entry, 2);
    S()[0] = (bl_segment){64, 0x20, 2, 2};   /* [0x20,0x22) */
    S()[1] = (bl_segment){72, 0x30, 2, 6};   /* [0x30,0x36), BSS to 0x36 */
    if (expect == 0) {
        if (bl_load(img, sizeof img, mem, sizeof mem, &e) != 0) return fail("valid entry rejected");
        if (e != entry) return fail("entry not returned");
    } else {
        if (bl_load(img, sizeof img, mem, sizeof mem, &e) != expect)
            return fail("bad entry not rejected with EBADENTRY");
    }
    return 1;
}

static int test_entry_validation(void) {
    if (!entry_case(0x20, 0)) return 0;
    if (!entry_case(0x21, 0)) return 0;
    if (!entry_case(0x34, 0)) return 0;          /* inside BSS */
    if (!entry_case(0x22, -BL_EBADENTRY)) return 0;
    if (!entry_case(0x36, -BL_EBADENTRY)) return 0;
    if (!entry_case(0x28, -BL_EBADENTRY)) return 0;
    if (!entry_case(0x10, -BL_EBADENTRY)) return 0;
    return 1;
}

static int test_atomic_on_error(void) {
    uint32_t e = 0;
    /* valid first segment, out-of-range second */
    reset(); std_hdr(0x10, 2);
    S()[0] = (bl_segment){64, 0x10, 4, 4};
    S()[1] = (bl_segment){80, 0x200, 4, 4};
    memcpy(img + 64, "AAAA", 4); memcpy(img + 80, "BBBB", 4);
    if (bl_load(img, sizeof img, mem, sizeof mem, &e) != -BL_EFAULT) return fail("late range error not returned");
    if (!all_untouched()) return fail("first segment copied before the error");
    /* valid first, overlapping second */
    reset(); std_hdr(0x10, 2);
    S()[0] = (bl_segment){64, 0x10, 4, 4};
    S()[1] = (bl_segment){80, 0x12, 4, 4};
    if (bl_load(img, sizeof img, mem, sizeof mem, &e) != -BL_EOVERLAP) return fail("late overlap not returned");
    if (!all_untouched()) return fail("first segment copied before overlap error");
    /* precedence: bad magic beats a bad range */
    reset(); H()->magic = 0; H()->entry = 0x10; H()->nseg = 1;
    S()[0] = (bl_segment){0xFFFFFFF0u, 0x10, 0x20, 0x20};
    if (bl_load(img, sizeof img, mem, sizeof mem, &e) != -BL_EINVAL) return fail("bad magic did not take precedence");
    return 1;
}

static int test_error_precedence(void) {
    uint32_t e = 0;
    /* range error beats overlap and entry */
    reset(); std_hdr(0x10, 2);
    S()[0] = (bl_segment){64, 0x10, 4, 4};
    S()[1] = (bl_segment){0xFFFFFFF0u, 0x12, 0x20, 0x20};
    if (bl_load(img, sizeof img, mem, sizeof mem, &e) != -BL_EFAULT) return fail("range did not beat overlap");
    /* overlap beats entry */
    reset(); std_hdr(0, 2);
    S()[0] = (bl_segment){64, 0x10, 4, 8};
    S()[1] = (bl_segment){80, 0x14, 4, 8};
    if (bl_load(img, sizeof img, mem, sizeof mem, &e) != -BL_EOVERLAP) return fail("overlap did not beat entry");
    return 1;
}

int main(void) {
    struct { const char *name; int (*fn)(void); } tests[] = {
        {"basic_load", test_basic_load},
        {"overlap_detection", test_overlap_detection},
        {"ranges_and_overflow", test_ranges_and_overflow},
        {"malformed_header", test_malformed_header},
        {"entry_validation", test_entry_validation},
        {"atomic_on_error", test_atomic_on_error},
        {"error_precedence", test_error_precedence},
    };
    int failed = 0;
    for (size_t i = 0; i < sizeof tests / sizeof tests[0]; i++) {
        why[0] = '\0';
        if (tests[i].fn()) printf("[PASS] %s\n", tests[i].name);
        else { printf("[FAIL] %s: %s\n", tests[i].name, why[0] ? why : "unknown"); failed++; }
    }
    if (failed) { printf("%d HIDDEN TEST(S) FAILED\n", failed); return 1; }
    printf("ALL HIDDEN TESTS PASSED\n");
    return 0;
}
