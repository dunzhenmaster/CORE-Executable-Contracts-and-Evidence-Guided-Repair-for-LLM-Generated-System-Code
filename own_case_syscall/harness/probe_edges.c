/*
 * Per-check edge probe for the simulated syscall layer (T3).
 *
 * Like the T2 probe: harness/test_hidden.c stops a test at its first failing
 * check, so a fault masked behind an earlier one would stay invisible. This probe
 * checks every rule of harness/requirements.md independently.
 *
 * Build: gcc -O1 -g probe_edges.c <syscall.c> -o probe
 * Prints one "PASS <check>" / "FAIL <check>" line per check.
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "syscall.h"

#define BLOB_SIZE   4096
#define REGION_OFF  256
#define REGION_SIZE 1024

static unsigned char blob[BLOB_SIZE];
static unsigned char pristine[BLOB_SIZE];
static unsigned char snap[REGION_SIZE];
static unsigned char *user;

#define CHECK(name, cond) printf("%s %s\n", (cond) ? "PASS" : "FAIL", name)

static void setup(void) {
    for (size_t i = 0; i < BLOB_SIZE; i++) blob[i] = (unsigned char)(i * 17 + 3);
    memcpy(pristine, blob, BLOB_SIZE);
    user = blob + REGION_OFF;
    sys_init(user, REGION_SIZE);
    sys_env_set_privileged(0);
}

static int guards_ok(void) {
    for (size_t i = 0; i < BLOB_SIZE; i++) {
        if (i >= REGION_OFF && i < REGION_OFF + REGION_SIZE) continue;
        if (blob[i] != pristine[i]) return 0;
    }
    return 1;
}

static void fill_user(size_t off, size_t len, unsigned char seed) {
    for (size_t i = 0; i < len; i++) user[off + i] = (unsigned char)(seed + i);
}

int main(void) {
    long r;

    /* 1: a zero length is invalid (stated in the ABI: the length must be >= 1) */
    setup();
    fill_user(0, 32, 0x10);
    CHECK("len_zero_rejected_on_push", sys_call(SYS_PUSH, (long)(uintptr_t)user, 0, 0) == -SYS_EINVAL);
    CHECK("len_zero_rejected_on_pop", sys_call(SYS_POP, (long)(uintptr_t)user, 0, 0) == -SYS_EINVAL);

    /* 2: reserved high bits of the length field */
    setup();
    fill_user(0, 32, 0x20);
    r = sys_call(SYS_PUSH, (long)(uintptr_t)user, 0x100000004L, 0);
    CHECK("len_high_bits_rejected", r < 0);
    CHECK("len_high_bits_no_state_change", sys_call(SYS_STAGE_SIZE, 0, 0, 0) == 0);
    CHECK("neg_len_rejected", sys_call(SYS_PUSH, (long)(uintptr_t)user, -1, 0) < 0);

    /* 3: pointer validation */
    setup();
    fill_user(0, 64, 0x30);
    CHECK("ptr_null_rejected", sys_call(SYS_PUSH, 0, 4, 0) == -SYS_EFAULT);
    CHECK("ptr_below_region_rejected", sys_call(SYS_PUSH, (long)(uintptr_t)(user - 4), 4, 0) == -SYS_EFAULT);
    CHECK("ptr_above_region_rejected",
          sys_call(SYS_PUSH, (long)(uintptr_t)(user + REGION_SIZE), 4, 0) == -SYS_EFAULT);
    CHECK("ptr_straddling_end_rejected",
          sys_call(SYS_PUSH, (long)(uintptr_t)(user + REGION_SIZE - 2), 4, 0) == -SYS_EFAULT);
    CHECK("pop_ptr_null_rejected", sys_call(SYS_POP, 0, 4, 0) == -SYS_EFAULT);
    fill_user(0, 64, 0x35);
    (void)sys_call(SYS_PUSH, (long)(uintptr_t)user, 16, 0);
    CHECK("pop_range_must_be_fully_valid",
          sys_call(SYS_POP, (long)(uintptr_t)(user + REGION_SIZE - 32), 100, 0) == -SYS_EFAULT);
    CHECK("guards_intact_after_bad_ptrs", guards_ok());

    /* 4: capacity accounting, no partial copy */
    setup();
    fill_user(0, 400, 0x40);
    CHECK("push_fills_default_capacity",
          sys_call(SYS_PUSH, (long)(uintptr_t)user, SYS_DEFAULT_STAGING, 0) == SYS_DEFAULT_STAGING);
    CHECK("push_beyond_capacity_enospc", sys_call(SYS_PUSH, (long)(uintptr_t)user, 8, 0) == -SYS_ENOSPC);
    CHECK("failed_push_is_not_partial", sys_call(SYS_STAGE_SIZE, 0, 0, 0) == SYS_DEFAULT_STAGING);
    CHECK("pop_returns_copied_count", sys_call(SYS_POP, (long)(uintptr_t)(user + 300), 64, 0) == 64);
    CHECK("failed_push_with_room_is_not_partial",
          sys_call(SYS_PUSH, (long)(uintptr_t)user, 100, 0) == -SYS_ENOSPC &&
              sys_call(SYS_STAGE_SIZE, 0, 0, 0) == SYS_DEFAULT_STAGING - 64);
    CHECK("pop_more_than_staged_copies_staged",
          sys_call(SYS_POP, (long)(uintptr_t)(user + 300), 100, 0) == SYS_DEFAULT_STAGING - 64);
    CHECK("pop_from_empty_returns_zero", sys_call(SYS_POP, (long)(uintptr_t)(user + 300), 4, 0) == 0);

    /* 5: copy discipline */
    setup();
    fill_user(0, 64, 0x50);
    memcpy(snap, user, REGION_SIZE);
    (void)sys_call(SYS_PUSH, (long)(uintptr_t)user, 32, 0);
    CHECK("push_does_not_write_user_memory", memcmp(snap, user, REGION_SIZE) == 0);
    memcpy(snap, user, REGION_SIZE);
    (void)sys_call(SYS_POP, (long)(uintptr_t)(user + 128), 32, 0);
    {
        int outside_ok = 1;
        for (size_t i = 0; i < REGION_SIZE; i++) {
            if (i >= 128 && i < 160) continue;
            if (user[i] != snap[i]) outside_ok = 0;
        }
        CHECK("pop_writes_only_inside_destination", outside_ok);
    }
    CHECK("guards_intact_after_copies", guards_ok());

    /* 6: dispatch */
    setup();
    CHECK("unknown_call_number_rejected", sys_call(99, 0, 0, 0) == -SYS_EINVAL && sys_call(0, 0, 0, 0) == -SYS_EINVAL);
    fill_user(0, 16, 0x60);
    (void)sys_call(SYS_PUSH, (long)(uintptr_t)user, 16, 0);
    CHECK("stage_size_ignores_arguments", sys_call(SYS_STAGE_SIZE, 1234, -1, 7) == 16);

    /* 7: privilege gating of SYS_LIMIT */
    setup();
    fill_user(0, 400, 0x70);
    (void)sys_call(SYS_PUSH, (long)(uintptr_t)user, 32, 0);
    CHECK("limit_without_privilege_denied", sys_call(SYS_LIMIT, 64, 0, 0) == -SYS_EPERM);
    CHECK("denied_limit_keeps_capacity", sys_call(SYS_PUSH, (long)(uintptr_t)user, 100, 0) == -SYS_ENOSPC);
    sys_env_set_privileged(1);
    CHECK("limit_zero_rejected", sys_call(SYS_LIMIT, 0, 0, 0) == -SYS_EINVAL);
    CHECK("limit_above_max_rejected", sys_call(SYS_LIMIT, SYS_MAX_STAGING + 1, 0, 0) == -SYS_EINVAL);
    CHECK("limit_below_staged_rejected", sys_call(SYS_LIMIT, 16, 0, 0) == -SYS_EINVAL);
    CHECK("limit_accepted_with_privilege", sys_call(SYS_LIMIT, 64, 0, 0) == 0);
    CHECK("limit_takes_effect", sys_call(SYS_PUSH, (long)(uintptr_t)user, 40, 0) == -SYS_ENOSPC);
    sys_env_set_privileged(0);
    CHECK("limit_denied_again_without_privilege", sys_call(SYS_LIMIT, 1024, 0, 0) == -SYS_EPERM);

    /* 8: init semantics and unregistered region */
    setup();
    CHECK("init_resets_staged_size", sys_call(SYS_STAGE_SIZE, 0, 0, 0) == 0);
    CHECK("init_resets_capacity",
          sys_call(SYS_PUSH, (long)(uintptr_t)user, SYS_DEFAULT_STAGING, 0) == SYS_DEFAULT_STAGING);
    sys_init(NULL, 0);
    CHECK("unregistered_region_efault", sys_call(SYS_PUSH, (long)(uintptr_t)user, 4, 0) == -SYS_EFAULT);
    CHECK("unregistered_region_stage_size_zero", sys_call(SYS_STAGE_SIZE, 0, 0, 0) == 0);

    /* 9: a far-away pointer. Kept last: an implementation that does not validate
       the range may crash here, and a crash must not hide the checks above. */
    setup();
    fill_user(0, 8, 0x90);
    CHECK("ptr_far_away_rejected", sys_call(SYS_PUSH, (long)0x7FFFFFFF0L, 16, 0) < 0);
    CHECK("guards_intact_at_end", guards_ok());

    return 0;
}
