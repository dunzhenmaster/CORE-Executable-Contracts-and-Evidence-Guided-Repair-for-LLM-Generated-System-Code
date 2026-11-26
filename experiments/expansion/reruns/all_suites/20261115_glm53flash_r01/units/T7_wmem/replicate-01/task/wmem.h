#ifndef WMEM_H
#define WMEM_H

/*
 * A weakly ordered machine with mailboxes (deterministic, single threaded model).
 *
 * Model
 * -----
 * The machine has WM_CORES cores and WM_ADDRS 32-bit memory words. The driver
 * calls one core at a time, one action per call, so every interleaving is
 * reproducible. Every core has its own store buffer:
 *
 * - wm_store(core, addr, value) buffers a store in that core. A core always
 *   observes its own buffered stores (a later wm_load of the same address returns
 *   it), but no other core does - not until that store has been published.
 * - wm_fence(core) publishes every store the core has buffered, in the order they
 *   were issued, and leaves the buffer empty.
 * - wm_publish(core, addr) is the interconnect advancing: it publishes that core's
 *   oldest buffered store to addr and returns 1, or returns 0 when the core has
 *   nothing buffered for that address. The interconnect is not required to drain a
 *   buffer in order, so buffered stores to different addresses may become visible
 *   to the other cores in any order. A store is guaranteed to be visible before
 *   another store only when the core fenced between the two.
 * - There is no unbuffered store. Every write a core makes to a machine word - the
 *   mailbox words included - goes through that core's store buffer and becomes
 *   visible to the other cores only once it is published. A layer cannot therefore
 *   hand a value to another core directly; it has to arrange its buffer so that the
 *   interconnect cannot expose one store before another.
 * - wm_mem(addr) is the driver's observation port: the committed value of a word,
 *   ignoring every store buffer.
 *
 * Mailboxes
 * ---------
 * The machine has WM_SLOTS mailboxes. Slot s uses word WM_SLOT_FLAG(s) for
 * readiness - 0 while the slot is free, otherwise the number of payload words the
 * message carries (1 .. WM_MSGWORDS) - and WM_SLOT_WORD(s, i) for payload word i.
 * The mailbox words belong to wm_send/wm_recv; the driver uses wm_store on the
 * machine's scratch words only (addresses from WM_SLOTS * (WM_MSGWORDS + 1) up).
 *
 * The slot's words in memory are the message. wm_recv reports what the receiving
 * core observes in those words (its own store buffer and the committed memory), so
 * a layer must not keep a private copy of a pending message and hand that out
 * instead. While the sender's stores are unpublished, the other cores still see
 * the slot as it is in memory (free, or holding the previous message).
 *
 * Guarantees:
 * - wm_send(core, slot, msg, words) hands the message to the other cores: a core
 *   whose wm_recv on that slot returns a message observes exactly the payload that
 *   was sent, in full, however the interconnect interleaves the two cores.
 * - wm_recv returns 0 when the slot is not ready, and must then leave the caller's
 *   buffer untouched; a `words` smaller than the ready message is -WM_EINVAL and
 *   consumes nothing. wm_recv consumes the message and makes the slot free again -
 *   free for every core, not only for the caller.
 *
 * A core's store buffer holds at least WM_SBUF buffered stores; the driver keeps
 * its own use below that.
 *
 * Error codes (returned negated): -WM_EINVAL (bad core, bad address, bad slot,
 * word count out of 1 .. WM_MSGWORDS, or a NULL message), -WM_EBUSY (wm_send on a
 * slot whose message has not been taken yet).
 */

#include <stddef.h>

#define WM_CORES    4
#define WM_ADDRS    32
#define WM_SLOTS    4
#define WM_MSGWORDS 4
#define WM_SBUF     64   /* a core buffers at least this many stores */

#define WM_SLOT_FLAG(s)   ((s) * (WM_MSGWORDS + 1))
#define WM_SLOT_WORD(s,i) (WM_SLOT_FLAG(s) + 1 + (i))

#define WM_EINVAL 1
#define WM_EBUSY  2

/* Reset every core, buffer, slot and word. Returns 0. */
int wm_init(void);

/* Buffer a store in `core`'s store buffer. Returns 0, or -WM_EINVAL. */
int wm_store(int core, int addr, unsigned value);

/* Value `core` observes at `addr`: its own newest buffered store to that address
 * if it has one, otherwise the committed value. Returns 0 for invalid arguments. */
unsigned wm_load(int core, int addr);

/* Publish every store `core` has buffered, in the order they were issued.
 * Returns 0, or -WM_EINVAL. */
int wm_fence(int core);

/* The interconnect: publish `core`'s oldest buffered store to `addr`.
 * Returns 1 if a store was published, 0 if there was nothing to publish. It reports
 * nothing else: a bad core or address simply publishes nothing and returns 0. */
int wm_publish(int core, int addr);

/* Committed value of `addr` (ignores every store buffer). 0 if `addr` is out of
 * range. */
unsigned wm_mem(int addr);

/* Send a message of `words` words on `slot`. Returns 0, or a negative -WM_* code. */
int wm_send(int core, int slot, const unsigned *msg, int words);

/* Take the message ready on `slot` into `msg`, which has room for `words` words.
 * Returns the message length (> 0), 0 when the slot is free, or a negative
 * -WM_* code. Arguments are judged before the slot is looked at: a `words` outside
 * 1 .. WM_MSGWORDS, or a `words` smaller than a ready message, is -WM_EINVAL and
 * consumes nothing - also when the slot happens to be free. */
int wm_recv(int core, int slot, unsigned *msg, int words);

#endif /* WMEM_H */
