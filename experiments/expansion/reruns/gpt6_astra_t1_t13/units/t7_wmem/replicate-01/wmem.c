#include "wmem.h"

#include <string.h>

/* Reserve space beyond the driver's buffer allowance for mailbox writes. */
#define BUFFER_CAPACITY (WM_SBUF + WM_SLOTS * (WM_MSGWORDS + 1))

struct buffered_store {
    int addr;
    unsigned value;
};

struct store_buffer {
    struct buffered_store entries[BUFFER_CAPACITY];
    size_t count;
};

static unsigned memory_words[WM_ADDRS];
static struct store_buffer buffers[WM_CORES];
/* Reservation only: message contents always come from the machine words. */
static unsigned char slot_pending[WM_SLOTS];

static int valid_core(int core)
{
    return core >= 0 && core < WM_CORES;
}

static int valid_addr(int addr)
{
    return addr >= 0 && addr < WM_ADDRS;
}

static int valid_slot(int slot)
{
    return slot >= 0 && slot < WM_SLOTS;
}

int wm_init(void)
{
    memset(memory_words, 0, sizeof memory_words);
    memset(buffers, 0, sizeof buffers);
    memset(slot_pending, 0, sizeof slot_pending);
    return 0;
}

int wm_store(int core, int addr, unsigned value)
{
    struct store_buffer *buffer;

    if (!valid_core(core) || !valid_addr(addr))
        return -WM_EINVAL;

    buffer = &buffers[core];
    /* The specified driver bound cannot reach this defensive drain. */
    if (buffer->count == BUFFER_CAPACITY)
        wm_fence(core);

    buffer->entries[buffer->count].addr = addr;
    buffer->entries[buffer->count].value = value;
    ++buffer->count;
    return 0;
}

unsigned wm_load(int core, int addr)
{
    const struct store_buffer *buffer;
    size_t i;

    if (!valid_core(core) || !valid_addr(addr))
        return 0;

    buffer = &buffers[core];
    for (i = buffer->count; i > 0; --i) {
        if (buffer->entries[i - 1].addr == addr)
            return buffer->entries[i - 1].value;
    }
    return memory_words[addr];
}

int wm_fence(int core)
{
    struct store_buffer *buffer;
    size_t i;

    if (!valid_core(core))
        return -WM_EINVAL;

    buffer = &buffers[core];
    for (i = 0; i < buffer->count; ++i)
        memory_words[buffer->entries[i].addr] = buffer->entries[i].value;
    buffer->count = 0;
    return 0;
}

int wm_publish(int core, int addr)
{
    struct store_buffer *buffer;
    size_t i;
    size_t j;

    if (!valid_core(core) || !valid_addr(addr))
        return 0;

    buffer = &buffers[core];
    for (i = 0; i < buffer->count; ++i) {
        if (buffer->entries[i].addr != addr)
            continue;
        memory_words[addr] = buffer->entries[i].value;
        for (j = i + 1; j < buffer->count; ++j)
            buffer->entries[j - 1] = buffer->entries[j];
        --buffer->count;
        return 1;
    }
    return 0;
}

unsigned wm_mem(int addr)
{
    return valid_addr(addr) ? memory_words[addr] : 0;
}

int wm_send(int core, int slot, const unsigned *msg, int words)
{
    int i;

    if (!valid_core(core) || !valid_slot(slot) || msg == NULL ||
        words < 1 || words > WM_MSGWORDS)
        return -WM_EINVAL;

    /* An unpublished ready flag still reserves its slot for its sender. */
    if (slot_pending[slot] || wm_load(core, WM_SLOT_FLAG(slot)) != 0)
        return -WM_EBUSY;

    slot_pending[slot] = 1;
    for (i = 0; i < words; ++i)
        wm_store(core, WM_SLOT_WORD(slot, i), msg[i]);

    /* Finish publishing the payload before the ready store can be published. */
    wm_fence(core);
    wm_store(core, WM_SLOT_FLAG(slot), (unsigned)words);
    return 0;
}

int wm_recv(int core, int slot, unsigned *msg, int words)
{
    unsigned length;
    unsigned i;

    if (!valid_core(core) || !valid_slot(slot) || msg == NULL ||
        words < 1 || words > WM_MSGWORDS)
        return -WM_EINVAL;

    length = wm_load(core, WM_SLOT_FLAG(slot));
    if (length == 0)
        return 0;
    if (length > WM_MSGWORDS || length > (unsigned)words)
        return -WM_EINVAL;

    for (i = 0; i < length; ++i)
        msg[i] = wm_load(core, WM_SLOT_WORD(slot, (int)i));

    /* Flush any local ready flag before publishing the final free flag. */
    wm_store(core, WM_SLOT_FLAG(slot), 0);
    wm_fence(core);
    slot_pending[slot] = 0;
    return (int)length;
}
