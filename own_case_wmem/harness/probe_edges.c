/*
 * Per-check edge probe for the weakly ordered machine with mailboxes (T7).
 *
 * harness/test_hidden.c stops a test at its first failing check (codebook v1.5
 * R11), so a fault masked behind an earlier one would stay invisible. This probe
 * walks the rules of harness/requirements.md one check at a time and never stops
 * early.
 *
 * Build: gcc -O1 -g probe_edges.c <wmem.c> -o probe
 */
#include <stdio.h>
#include <string.h>

#include "wmem.h"

#define CHECK(name, cond) printf("%s %s\n", (cond) ? "PASS" : "FAIL", name)

static unsigned g_msg[WM_MSGWORDS] = {0xA1, 0xA2, 0xA3, 0xA4};
static unsigned g_out[WM_MSGWORDS];

/* hand a message over the interconnect: a sender may legitimately leave its stores
 * buffered, so the driver publishes them before another core is expected to receive */
static void drain_slot(int core, int slot) {
    for (int i = 0; i < WM_MSGWORDS + 4; i++)
        if (wm_publish(core, WM_SLOT_FLAG(slot)) == 0) break;
    for (int i = 0; i < WM_MSGWORDS; i++)
        for (int k = 0; k < 2; k++)
            if (wm_publish(core, WM_SLOT_WORD(slot, i)) == 0) break;
}

int main(void) {
    /* ---------------------------------------------------------------- */
    /* 1. the store buffer                                              */
    /* ---------------------------------------------------------------- */
    wm_init();
    CHECK("store_returns_zero", wm_store(0, 5, 0xAAu) == 0);
    CHECK("core_observes_its_own_store", wm_load(0, 5) == 0xAAu);
    CHECK("other_cores_do_not_see_it", wm_load(1, 5) == 0 && wm_load(2, 5) == 0);
    CHECK("memory_does_not_see_it", wm_mem(5) == 0);
    CHECK("newest_buffered_store_wins", wm_store(0, 5, 0xBBu) == 0 && wm_load(0, 5) == 0xBBu);
    CHECK("publish_returns_one", wm_publish(0, 5) == 1);
    CHECK("publish_takes_the_oldest_for_that_address", wm_mem(5) == 0xAAu);
    CHECK("published_value_is_visible_to_others", wm_load(1, 5) == 0xAAu);
    CHECK("the_core_still_forwards_its_newest", wm_load(0, 5) == 0xBBu);
    CHECK("second_publish_publishes_the_second", wm_publish(0, 5) == 1 && wm_mem(5) == 0xBBu);
    CHECK("publish_with_empty_buffer_returns_zero", wm_publish(0, 5) == 0);
    CHECK("publish_ignores_other_addresses", wm_publish(0, 6) == 0);

    CHECK("store_two_addresses", wm_store(0, 7, 0x11u) == 0 && wm_store(0, 8, 0x22u) == 0);
    CHECK("buffered_stores_stay_out_of_memory", wm_mem(7) == 0 && wm_mem(8) == 0);
    CHECK("fence_returns_zero", wm_fence(0) == 0);
    CHECK("fence_publishes_every_buffered_store", wm_mem(7) == 0x11u && wm_mem(8) == 0x22u);
    CHECK("fence_empties_the_buffer", wm_fence(0) == 0 && wm_mem(7) == 0x11u);
    CHECK("other_cores_see_fenced_values", wm_load(3, 7) == 0x11u);

    CHECK("two_buffers_are_independent",
          wm_store(1, 9, 0x31u) == 0 && wm_store(2, 9, 0x32u) == 0 &&
          wm_fence(1) == 0 && wm_mem(9) == 0x31u && wm_fence(2) == 0 && wm_mem(9) == 0x32u);

    CHECK("same_address_issue_order",
          wm_store(0, 10, 1) == 0 && wm_store(0, 10, 2) == 0 && wm_fence(0) == 0 && wm_mem(10) == 2);
    CHECK("a_fence_fixes_what_others_see",
          wm_store(0, 11, 5) == 0 && wm_fence(0) == 0 && wm_store(0, 11, 6) == 0 &&
          wm_mem(11) == 5 && wm_load(0, 11) == 6 && wm_publish(0, 11) == 1 && wm_mem(11) == 6);

    CHECK("store_bad_core_denied", wm_store(-1, 0, 0) == -WM_EINVAL && wm_store(WM_CORES, 0, 0) == -WM_EINVAL);
    CHECK("store_bad_address_denied", wm_store(0, -1, 0) == -WM_EINVAL && wm_store(0, WM_ADDRS, 0) == -WM_EINVAL);
    CHECK("load_bad_arguments_are_zero",
          wm_load(-1, 0) == 0 && wm_load(WM_CORES, 0) == 0 && wm_load(0, -1) == 0 && wm_load(0, WM_ADDRS) == 0);
    CHECK("mem_bad_address_is_zero", wm_mem(-1) == 0 && wm_mem(WM_ADDRS) == 0);
    CHECK("fence_bad_core_denied", wm_fence(-1) == -WM_EINVAL && wm_fence(WM_CORES) == -WM_EINVAL);
    CHECK("publish_bad_arguments_return_zero", wm_publish(-1, 0) == 0 && wm_publish(0, -1) == 0);

    /* ---------------------------------------------------------------- */
    /* 2. mailbox lifecycle and error codes                             */
    /* ---------------------------------------------------------------- */
    wm_init();
    memset(g_out, 0xEE, sizeof g_out);
    CHECK("send_returns_zero", wm_send(0, 0, g_msg, 3) == 0);
    CHECK("sender_observes_its_own_ready_flag", wm_load(0, WM_SLOT_FLAG(0)) == 3);
    CHECK("driver_fence_ok", wm_fence(0) == 0);
    CHECK("ready_flag_carries_the_length", wm_mem(WM_SLOT_FLAG(0)) == 3);
    CHECK("payload_reaches_the_slot_words",
          wm_mem(WM_SLOT_WORD(0, 0)) == 0xA1u && wm_mem(WM_SLOT_WORD(0, 1)) == 0xA2u &&
          wm_mem(WM_SLOT_WORD(0, 2)) == 0xA3u);
    CHECK("payload_word_past_the_length_is_untouched", wm_mem(WM_SLOT_WORD(0, 3)) == 0);
    CHECK("send_on_a_busy_slot_denied", wm_send(0, 0, g_msg, 3) == -WM_EBUSY);
    CHECK("busy_send_changed_nothing", wm_mem(WM_SLOT_FLAG(0)) == 3 && wm_mem(WM_SLOT_WORD(0, 0)) == 0xA1u);
    CHECK("send_zero_words_denied", wm_send(0, 0, g_msg, 0) == -WM_EINVAL);
    CHECK("send_null_message_denied", wm_send(0, 0, NULL, 1) == -WM_EINVAL);
    CHECK("send_oversized_message_denied", wm_send(0, 0, g_msg, WM_MSGWORDS + 1) == -WM_EINVAL);
    CHECK("send_unknown_slot_denied", wm_send(0, WM_SLOTS, g_msg, 1) == -WM_EINVAL);
    CHECK("send_unknown_core_denied", wm_send(WM_CORES, 0, g_msg, 1) == -WM_EINVAL);

    CHECK("small_receive_denied", wm_recv(1, 0, g_out, 2) == -WM_EINVAL);
    CHECK("denied_receive_consumed_nothing", wm_mem(WM_SLOT_FLAG(0)) == 3);
    CHECK("denied_receive_left_the_buffer_alone", g_out[0] == 0xEEEEEEEEu);

    int n = wm_recv(1, 0, g_out, WM_MSGWORDS);
    CHECK("receive_returns_the_length", n == 3);
    CHECK("receive_copied_the_payload", g_out[0] == 0xA1u && g_out[1] == 0xA2u && g_out[2] == 0xA3u);
    CHECK("receive_wrote_only_that_many_words", g_out[3] == 0xEEEEEEEEu);
    CHECK("receive_freed_the_slot_in_memory", wm_mem(WM_SLOT_FLAG(0)) == 0);

    memset(g_out, 0xEE, sizeof g_out);
    CHECK("receive_from_a_free_slot_is_zero", wm_recv(1, 0, g_out, WM_MSGWORDS) == 0);
    CHECK("free_slot_receive_left_the_buffer_alone", g_out[0] == 0xEEEEEEEEu);
    CHECK("another_core_reuses_the_slot_at_once", wm_send(2, 0, g_msg, 2) == 0);
    drain_slot(2, 0);
    CHECK("the_reused_slot_carries_the_new_message",
          wm_recv(3, 0, g_out, WM_MSGWORDS) == 2 && g_out[0] == 0xA1u && g_out[1] == 0xA2u);

    CHECK("receive_unknown_slot_denied", wm_recv(3, WM_SLOTS, g_out, 4) == -WM_EINVAL);
    CHECK("receive_null_buffer_denied", wm_recv(3, 0, NULL, 4) == -WM_EINVAL);
    CHECK("receive_zero_words_denied", wm_recv(3, 0, g_out, 0) == -WM_EINVAL);
    CHECK("receive_unknown_core_denied", wm_recv(WM_CORES, 0, g_out, 4) == -WM_EINVAL);
    CHECK("full_length_message_roundtrip_send", wm_send(1, 3, g_msg, WM_MSGWORDS) == 0);
    drain_slot(1, 3);
    CHECK("full_length_message_roundtrip",
          wm_recv(0, 3, g_out, WM_MSGWORDS) == WM_MSGWORDS && g_out[3] == 0xA4u);

    /* ---------------------------------------------------------------- */
    /* 3. the two ordering guarantees                                   */
    /* ---------------------------------------------------------------- */
    wm_init();
    CHECK("short_send_ok", wm_send(0, 1, g_msg, 2) == 0);
    /* the interconnect may advance the ready flag word on its own, ahead of the payload */
    for (int i = 0; i < WM_MSGWORDS + 4; i++) wm_publish(0, WM_SLOT_FLAG(1));
    CHECK("flag_only_publication_is_visible", wm_mem(WM_SLOT_FLAG(1)) == 2);
    CHECK("payload_precedes_readiness", wm_mem(WM_SLOT_WORD(1, 0)) == 0xA1u && wm_mem(WM_SLOT_WORD(1, 1)) == 0xA2u);
    CHECK("receiver_gets_the_whole_message",
          wm_recv(1, 1, g_out, WM_MSGWORDS) == 2 && g_out[0] == 0xA1u && g_out[1] == 0xA2u);
    CHECK("consuming_frees_the_slot_in_memory", wm_mem(WM_SLOT_FLAG(1)) == 0);
    CHECK("a_core_that_never_fenced_can_reuse_the_slot", wm_send(0, 1, g_msg, 1) == 0);

    /* the other order the interconnect may use: payload first, readiness last */
    CHECK("full_send_ok", wm_send(2, 2, g_msg, WM_MSGWORDS) == 0);
    for (int i = 0; i < WM_MSGWORDS; i++) wm_publish(2, WM_SLOT_WORD(2, i));
    for (int i = 0; i < WM_MSGWORDS + 4; i++) wm_publish(2, WM_SLOT_FLAG(2));
    CHECK("payload_first_order_is_safe",
          wm_mem(WM_SLOT_FLAG(2)) == WM_MSGWORDS && wm_mem(WM_SLOT_WORD(2, 3)) == 0xA4u);
    CHECK("full_message_received_after_payload_first",
          wm_recv(3, 2, g_out, WM_MSGWORDS) == WM_MSGWORDS && g_out[3] == 0xA4u);
    CHECK("second_slot_freed_for_every_core", wm_mem(WM_SLOT_FLAG(2)) == 0 && wm_send(1, 2, g_msg, 1) == 0);

    /* the message must survive the interconnect draining only some words first */
    CHECK("send_before_partial_drain", wm_send(3, 0, g_msg, 3) == 0);
    wm_publish(3, WM_SLOT_WORD(0, 1));
    for (int i = 0; i < WM_MSGWORDS + 4; i++) wm_publish(3, WM_SLOT_FLAG(0));
    CHECK("partial_drain_still_publishes_the_payload", wm_mem(WM_SLOT_WORD(0, 0)) == 0xA1u);
    CHECK("partially_drained_message_is_received_correctly",
          wm_recv(0, 0, g_out, WM_MSGWORDS) == 3 && g_out[0] == 0xA1u && g_out[2] == 0xA3u);

    return 0;
}
