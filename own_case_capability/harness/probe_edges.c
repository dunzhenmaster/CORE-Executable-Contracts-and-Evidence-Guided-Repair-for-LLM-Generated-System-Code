/*
 * Per-check edge probe for the capability-based object manager (T6).
 *
 * harness/test_hidden.c stops a test at its first failing check (codebook v1.5
 * R11), so a fault masked behind an earlier one would stay invisible. This probe
 * walks the rules of harness/requirements.md one check at a time and never stops
 * early: every line is printed as PASS/FAIL <check>. A failing check is only
 * reported as false when the preceding state it depends on was established
 * (guarded by `need()`), so one broken prerequisite cannot cascade into noise.
 *
 * Build: gcc -O1 -g probe_edges.c <capability.c> -o probe
 */
#include <stdio.h>
#include <string.h>

#include "capability.h"

#define ALL_RIGHTS (CAP_READ | CAP_WRITE | CAP_GRANT)

static int g_bad;                       /* prerequisites that failed: their checks are skipped */

static int need(int cond) {
    if (!cond) g_bad++;
    return cond;
}

#define CHECK(name, cond) printf("%s %s\n", (cond) ? "PASS" : "FAIL", name)
#define SKIP(name)        printf("SKIP %s\n", name)

static unsigned char g_scratch[CAP_BLOB_BYTES];

int main(void) {
    memset(g_scratch, 0x5A, sizeof g_scratch);

    /* ---------------------------------------------------------------- */
    /* 1. init, tasks, and the failure codes of bad task ids            */
    /* ---------------------------------------------------------------- */
    cap_init();
    CHECK("init_returns_zero", cap_init() == 0);
    CHECK("nothing_valid_right_after_init", cap_rights(0, 0) == -1);
    CHECK("invalid_task_read_denied", cap_read(0, 0, 0, g_scratch, 1) == -CAP_EINVAL);

    int t0 = cap_task_create();
    CHECK("first_task_is_returned", t0 >= 0 && t0 < CAP_MAX_TASKS);

    cap_init();
    int ids[CAP_MAX_TASKS];
    for (int i = 0; i < CAP_MAX_TASKS; i++) ids[i] = cap_task_create();
    CHECK("task_create_fills_the_table", ids[CAP_MAX_TASKS - 1] >= 0);
    CHECK("task_create_rejects_when_full", cap_task_create() == -1);
    int distinct = 1;
    for (int i = 0; i < CAP_MAX_TASKS; i++)
        for (int j = i + 1; j < CAP_MAX_TASKS; j++)
            if (ids[i] == ids[j]) distinct = 0;
    CHECK("task_ids_are_distinct", distinct);

    cap_init();
    CHECK("blob_create_bad_task_denied",
          cap_blob_create(-1, 8) == -1 && cap_blob_create(CAP_MAX_TASKS, 8) == -1);

    /* ---------------------------------------------------------------- */
    /* 2. blob creation: sizes, tables, no partial state                */
    /* ---------------------------------------------------------------- */
    cap_init();
    int a = cap_task_create(), b = cap_task_create(), c = cap_task_create();
    CHECK("blob_create_zero_size_denied", cap_blob_create(a, 0) == -1);
    CHECK("blob_create_oversize_denied", cap_blob_create(a, CAP_BLOB_BYTES + 1) == -1);
    int h = cap_blob_create(a, 64);
    CHECK("blob_create_ok", h >= 0);
    CHECK("blob_create_max_size_ok", cap_blob_create(a, CAP_BLOB_BYTES) >= 0);
    CHECK("blob_size_is_returned", need(h >= 0) && cap_blob_size(a, h) == 64);
    CHECK("fresh_capability_has_every_right",
          need(h >= 0) && cap_rights(a, h) == ALL_RIGHTS);

    /* the blob table fills exactly once (2 blobs exist already) */
    int made = 2;
    while (cap_blob_create(a, 8) >= 0) made++;
    CHECK("blob_table_fills_exactly_once", made == CAP_MAX_BLOBS);

    /* a task whose capability table is full cannot create a blob, and the failed
     * call must not consume a blob slot */
    cap_init();
    a = cap_task_create(); b = cap_task_create(); c = cap_task_create();
    h = cap_blob_create(a, 32);
    int bh[CAP_MAX_CAPS], nbh = 0;
    for (int i = 0; i < CAP_MAX_CAPS; i++) {
        int r = cap_grant(a, h, b, CAP_READ);
        if (r >= 0) bh[nbh++] = r;
    }
    CHECK("grant_fills_target_table", need(h >= 0) && nbh == CAP_MAX_CAPS);
    CHECK("blob_create_with_full_cap_table_denied", cap_blob_create(b, 8) == -1);
    /* no partial state: the blob slot was given back */
    int other = cap_blob_create(c, 8);
    CHECK("failed_create_does_not_consume_a_blob_slot", other >= 0);

    /* ---------------------------------------------------------------- */
    /* 3. byte access: ranges, zero length, NULL, bad handles           */
    /* ---------------------------------------------------------------- */
    cap_init();
    a = cap_task_create(); b = cap_task_create(); c = cap_task_create();
    h = cap_blob_create(a, 64);
    unsigned char src[64], dst[64], before[64];
    for (int i = 0; i < 64; i++) src[i] = (unsigned char)(0x30 + i);

    CHECK("write_inside_range", need(h >= 0) && cap_write(a, h, 8, src, 16) == 16);
    CHECK("read_returns_written_bytes", need(h >= 0) && cap_read(a, h, 8, dst, 16) == 16 &&
          memcmp(dst, src, 16) == 0);
    CHECK("write_at_end_is_in_range", need(h >= 0) && cap_write(a, h, 56, src, 8) == 8);

    /* zero length transfers nothing and must not look at the pointer */
    CHECK("zero_length_write_at_start", need(h >= 0) && cap_write(a, h, 0, NULL, 0) == 0);
    CHECK("zero_length_read_at_end", need(h >= 0) && cap_read(a, h, 64, NULL, 0) == 0);
    CHECK("zero_length_write_at_end", need(h >= 0) && cap_write(a, h, 64, NULL, 0) == 0);
    CHECK("zero_length_past_end_denied", need(h >= 0) && cap_read(a, h, 65, NULL, 0) == -CAP_EFAULT);
    CHECK("null_source_with_length_denied", need(h >= 0) && cap_write(a, h, 0, NULL, 4) == -CAP_EFAULT);
    CHECK("null_destination_with_length_denied", need(h >= 0) && cap_read(a, h, 0, NULL, 4) == -CAP_EFAULT);

    /* a rejected write must not change a single byte */
    if (need(h >= 0 && cap_read(a, h, 0, before, 64) == 64)) {
        CHECK("write_past_end_denied", cap_write(a, h, 60, src, 8) == -CAP_EFAULT);
        memset(dst, 0, sizeof dst);
        CHECK("read_back_after_rejected_write", cap_read(a, h, 0, dst, 64) == 64);
        CHECK("rejected_write_changed_no_byte", memcmp(before, dst, 64) == 0);
    } else {
        SKIP("write_past_end_denied");
        SKIP("read_back_after_rejected_write");
        SKIP("rejected_write_changed_no_byte");
    }
    CHECK("offset_past_end_denied", need(h >= 0) && cap_read(a, h, 65, dst, 1) == -CAP_EFAULT);

    CHECK("read_bad_handle", need(h >= 0) && cap_read(a, -1, 0, dst, 4) == -CAP_EINVAL);
    CHECK("write_bad_handle", need(h >= 0) && cap_write(a, -1, 0, src, 4) == -CAP_EINVAL);
    CHECK("size_of_bad_handle", cap_blob_size(a, -1) == (unsigned long)-1);
    CHECK("rights_of_bad_handle", cap_rights(a, -1) == -1);

    /* ---------------------------------------------------------------- */
    /* 4. rights are per capability, and a handle is task-local         */
    /* ---------------------------------------------------------------- */
    cap_init();
    a = cap_task_create(); b = cap_task_create(); c = cap_task_create();
    h = cap_blob_create(a, 64);
    int h_ro = need(h >= 0) ? cap_grant(a, h, a, CAP_READ) : -1;
    CHECK("read_only_capability_is_read_only", need(h_ro >= 0) && cap_rights(a, h_ro) == CAP_READ);
    CHECK("read_only_capability_can_read", need(h_ro >= 0) && cap_read(a, h_ro, 0, dst, 4) == 4);
    CHECK("read_only_capability_cannot_write",
          need(h_ro >= 0) && cap_write(a, h_ro, 0, src, 4) == -CAP_EPERM);
    int h_wo = need(h >= 0) ? cap_grant(a, h, b, CAP_WRITE) : -1;
    CHECK("write_only_capability_cannot_read",
          need(h_wo >= 0) && cap_read(b, h_wo, 0, dst, 4) == -CAP_EPERM);
    CHECK("write_only_capability_can_write", need(h_wo >= 0) && cap_write(b, h_wo, 0, src, 4) == 4);
    /* the two capabilities of the same task do not interfere */
    CHECK("sibling_capability_unaffected", need(h >= 0) && cap_write(a, h, 0, src, 4) == 4);
    /* a handle that does not exist in the calling task's table is a bad handle */
    CHECK("other_task_handle_is_not_valid_here",
          need(h >= 0) && cap_read(c, h, 0, dst, 4) == -CAP_EINVAL &&
          cap_read(b, h, 0, dst, 4) == -CAP_EINVAL);
    CHECK("handle_of_another_task_cannot_be_granted",
          need(h >= 0) && cap_grant(c, h, b, CAP_READ) == -CAP_EINVAL);

    /* ---------------------------------------------------------------- */
    /* 5. grant: narrowing, escalation, target table, returned handle   */
    /* ---------------------------------------------------------------- */
    cap_init();
    a = cap_task_create(); b = cap_task_create(); c = cap_task_create();
    h = cap_blob_create(a, 32);
    int hb = need(h >= 0) ? cap_grant(a, h, b, CAP_READ | CAP_WRITE) : -1;
    CHECK("subset_grant_succeeds", hb >= 0);
    CHECK("subset_grant_has_exactly_the_requested_rights",
          need(hb >= 0) && cap_rights(b, hb) == (CAP_READ | CAP_WRITE));
    CHECK("granted_handle_is_usable_by_the_target", need(hb >= 0) && cap_read(b, hb, 0, dst, 4) == 4);
    CHECK("granted_handle_is_not_usable_by_the_caller",
          need(hb >= 0) && cap_read(a, hb, 0, dst, 4) == -CAP_EINVAL);

    /* escalation: B holds READ|GRANT but not WRITE */
    int hrg = need(h >= 0) ? cap_grant(a, h, b, CAP_READ | CAP_GRANT) : -1;
    int d = cap_task_create();
    CHECK("read_grant_capability_installed", hrg >= 0);
    CHECK("cannot_grant_a_right_it_does_not_hold",
          need(hrg >= 0) && cap_grant(b, hrg, c, CAP_WRITE) == -CAP_EPERM);
    CHECK("cannot_escalate_a_grant",
          need(hrg >= 0) && cap_grant(b, hrg, c, CAP_READ | CAP_WRITE) == -CAP_EPERM);
    CHECK("can_grant_a_subset_of_the_held_rights",
          need(hrg >= 0) && d >= 0 && cap_grant(b, hrg, d, CAP_READ | CAP_GRANT) >= 0);
    /* the two refused escalation attempts must not have consumed a slot in c;
     * c received nothing else, so filling it must yield exactly CAP_MAX_CAPS */
    int filled = 0;
    while (filled <= CAP_MAX_CAPS && cap_grant(a, h, c, CAP_READ) >= 0) filled++;
    CHECK("escalation_attempt_leaves_no_state_behind", filled == CAP_MAX_CAPS);

    /* a capability without CAP_GRANT cannot pass anything on */
    CHECK("grant_without_the_grant_right_denied",
          need(hb >= 0) && cap_grant(b, hb, c, CAP_READ) == -CAP_EPERM);

    CHECK("grant_with_no_rights_denied", need(h >= 0) && cap_grant(a, h, b, 0) == -CAP_EINVAL);
    CHECK("grant_with_undefined_right_denied", need(h >= 0) && cap_grant(a, h, b, 8) == -CAP_EINVAL);
    CHECK("grant_to_unknown_task_denied", need(h >= 0) && cap_grant(a, h, 99, CAP_READ) == -CAP_EINVAL);
    CHECK("grant_with_bad_handle_denied", cap_grant(a, -1, b, CAP_READ) == -CAP_EINVAL);

    /* the target table can fill up: -CAP_ENOSPC and no partial state */
    cap_init();
    a = cap_task_create(); b = cap_task_create(); c = cap_task_create();
    h = cap_blob_create(a, 16);
    nbh = 0;
    for (int i = 0; i < CAP_MAX_CAPS + 2; i++) {
        int r = cap_grant(a, h, b, CAP_READ);
        if (r >= 0) { bh[nbh++] = r; continue; }
        CHECK("grant_into_a_full_table_reports_enospc", r == -CAP_ENOSPC);
        break;
    }
    CHECK("grant_filled_the_target_table_exactly", need(h >= 0) && nbh == CAP_MAX_CAPS);
    CHECK("failed_grant_left_the_target_intact",
          nbh > 0 && cap_rights(b, bh[0]) == CAP_READ && cap_read(b, bh[0], 0, dst, 4) == 4);
    int hc = need(h >= 0) ? cap_grant(a, h, c, CAP_READ) : -1;
    CHECK("failed_grant_left_the_source_intact", need(h >= 0) && hc >= 0 &&
          cap_read(c, hc, 0, dst, 4) == 4);

    /* ---------------------------------------------------------------- */
    /* 6. revocation: cascade, root survives, sibling branch survives   */
    /* ---------------------------------------------------------------- */
    cap_init();
    a = cap_task_create(); b = cap_task_create(); c = cap_task_create();
    int ha = cap_blob_create(a, 64);
    hb = need(ha >= 0) ? cap_grant(a, ha, b, ALL_RIGHTS) : -1;
    int hc2 = need(hb >= 0) ? cap_grant(b, hb, c, ALL_RIGHTS) : -1;
    CHECK("three_level_chain_installed", need(hc2 >= 0) && cap_write(c, hc2, 0, src, 8) == 8);
    /* a second, independent branch from the same root */
    int hd = need(ha >= 0) ? cap_grant(a, ha, c, CAP_READ) : -1;
    CHECK("sibling_branch_installed", hd >= 0);

    CHECK("revoke_returns_zero", need(ha >= 0) && cap_revoke(a, ha) == 0);
    CHECK("revoked_from_capability_survives", need(ha >= 0) && cap_write(a, ha, 0, src, 8) == 8);
    CHECK("direct_child_invalidated",
          need(hb >= 0) && cap_read(b, hb, 0, dst, 8) == -CAP_EINVAL);
    CHECK("grandchild_invalidated_transitively",
          need(hc2 >= 0) && cap_read(c, hc2, 0, dst, 8) == -CAP_EINVAL);
    CHECK("other_branch_of_the_same_root_invalidated",
          need(hd >= 0) && cap_read(c, hd, 0, dst, 1) == -CAP_EINVAL);
    CHECK("use_after_revocation_is_einval_not_eperm",
          need(hb >= 0) && cap_read(b, hb, 0, dst, 8) == -CAP_EINVAL &&
          cap_write(b, hb, 0, src, 1) == -CAP_EINVAL);
    CHECK("revoke_of_an_invalidated_capability_denied",
          need(hb >= 0) && cap_revoke(a, hb) == -CAP_EINVAL);
    CHECK("revoke_of_a_bad_handle_denied", cap_revoke(a, -1) == -CAP_EINVAL);
    CHECK("revoke_without_derivations_is_ok", need(ha >= 0) && cap_revoke(a, ha) == 0);

    /* a task revoking its own derived capability must not touch the granter */
    int hb2 = need(ha >= 0) ? cap_grant(a, ha, b, CAP_READ) : -1;
    CHECK("re_grant_after_revocation_ok", hb2 >= 0);
    CHECK("revoking_own_derived_capability_ok", need(hb2 >= 0) && cap_revoke(b, hb2) == 0);
    CHECK("granter_unaffected_by_the_targets_revocation",
          need(ha >= 0) && cap_read(a, ha, 0, dst, 8) == 8);
    CHECK("capability_survives_its_own_revocation",
          need(hb2 >= 0) && cap_read(b, hb2, 0, dst, 1) == 1);

    /* revoking a middle capability leaves the root and its other children alone */
    cap_init();
    a = cap_task_create(); b = cap_task_create(); c = cap_task_create();
    ha = cap_blob_create(a, 32);
    hb = need(ha >= 0) ? cap_grant(a, ha, b, ALL_RIGHTS) : -1;
    hc2 = need(hb >= 0) ? cap_grant(b, hb, c, CAP_READ) : -1;
    CHECK("mid_chain_revoke_returns_zero", need(hb >= 0) && cap_revoke(b, hb) == 0);
    CHECK("mid_chain_revoke_keeps_the_root", need(ha >= 0) && cap_read(a, ha, 0, dst, 1) == 1);
    CHECK("mid_chain_revoke_keeps_the_middle",
          need(hb >= 0) && cap_read(b, hb, 0, dst, 1) == 1);
    CHECK("mid_chain_revoke_invalidates_the_grandchild",
          need(hc2 >= 0) && cap_read(c, hc2, 0, dst, 1) == -CAP_EINVAL);

    /* ---------------------------------------------------------------- */
    /* 7. destroy: ownership, invalidation, permanence                  */
    /* ---------------------------------------------------------------- */
    cap_init();
    a = cap_task_create(); b = cap_task_create(); c = cap_task_create();
    h = cap_blob_create(a, 64);
    hb = need(h >= 0) ? cap_grant(a, h, b, ALL_RIGHTS) : -1;
    CHECK("non_owner_cannot_destroy_even_with_all_rights",
          need(hb >= 0) && cap_blob_destroy(b, hb) == -CAP_EPERM);
    CHECK("failed_destroy_leaves_the_handles_valid",
          need(h >= 0 && hb >= 0) && cap_read(a, h, 0, dst, 1) == 1 &&
          cap_read(b, hb, 0, dst, 1) == 1);
    CHECK("owner_can_destroy", need(h >= 0) && cap_blob_destroy(a, h) == 0);
    CHECK("owners_handle_invalidated_after_destroy",
          need(h >= 0) && cap_read(a, h, 0, dst, 1) == -CAP_EINVAL);
    CHECK("other_tasks_handle_invalidated_after_destroy",
          need(hb >= 0) && cap_read(b, hb, 0, dst, 1) == -CAP_EINVAL);
    CHECK("writers_handle_invalidated_after_destroy",
          need(hb >= 0) && cap_write(b, hb, 0, src, 1) == -CAP_EINVAL);
    CHECK("size_of_destroyed_handle_is_minus_one", cap_blob_size(a, h) == (unsigned long)-1);
    CHECK("rights_of_destroyed_handle_is_minus_one", cap_rights(a, h) == -1);
    CHECK("destroy_of_an_invalidated_handle_denied", cap_blob_destroy(a, h) == -CAP_EINVAL);

    /* permanence: reuse every blob slot, then the old handles must still fail */
    int fresh = -1, remade = 0;
    for (int i = 0; i < CAP_MAX_BLOBS + 2; i++) {
        int nh = cap_blob_create(a, 32);
        if (nh < 0) break;
        if (fresh < 0) fresh = nh;
        remade++;
    }
    CHECK("blob_slots_can_be_reused_after_a_destroy", remade > 0 && fresh >= 0);
    CHECK("destroyed_handle_still_invalid_after_blob_slot_reuse",
          need(fresh >= 0) && cap_read(a, h, 0, dst, 1) == -CAP_EINVAL);
    CHECK("destroyed_handles_other_task_still_invalid_after_reuse",
          need(fresh >= 0) && cap_read(b, hb, 0, dst, 1) == -CAP_EINVAL);
    CHECK("destroyed_handle_cannot_be_granted_after_reuse",
          need(fresh >= 0) && cap_grant(b, hb, c, CAP_READ) == -CAP_EINVAL);
    CHECK("fresh_handle_works_after_slot_reuse",
          need(fresh >= 0) && cap_write(a, fresh, 0, src, 8) == 8);

    /* permanence across capability-slot reuse (revocation) */
    cap_init();
    a = cap_task_create(); b = cap_task_create(); c = cap_task_create();
    ha = cap_blob_create(a, 32);
    hb = need(ha >= 0) ? cap_grant(a, ha, b, ALL_RIGHTS) : -1;
    CHECK("revoke_before_slot_reuse", need(hb >= 0) && cap_revoke(a, ha) == 0);
    int again = need(ha >= 0) ? cap_grant(a, ha, b, CAP_READ) : -1;
    CHECK("capability_slot_reused_after_revocation", again >= 0);
    CHECK("revoked_handle_still_invalid_after_cap_slot_reuse",
          need(hb >= 0) && cap_read(b, hb, 0, dst, 1) == -CAP_EINVAL);
    CHECK("revoked_handle_cannot_be_revoked_again",
          need(hb >= 0) && cap_revoke(b, hb) == -CAP_EINVAL);

    printf("probe done (%d failed prerequisite(s))\n", g_bad);
    return 0;
}
