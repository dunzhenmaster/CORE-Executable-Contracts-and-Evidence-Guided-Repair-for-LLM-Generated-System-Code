/* Controller-written reproducer for T3 contract obligations (not the hidden
 * suite). Prints observed vs expected values with unbuffered output. */
#include <stdio.h>
#include <string.h>
#include "syscall.h"

static unsigned char user[256];

static void reset(void) {
    memset(user, 0x5A, sizeof user);
    sys_init(user, sizeof user);
    sys_env_set_privileged(0);
}

static void show(const char *name, long got, long expected) {
    printf("%-28s got=%ld expected=%ld %s\n", name, got, expected,
           got == expected ? "OK" : "MISMATCH");
}

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    reset();
    user[0] = 'A'; user[1] = 'B'; user[2] = 'C'; user[3] = 'D';

    show("push 4 bytes", sys_call(SYS_PUSH, (long)user, 4, 0), 4);
    show("stage size after push", sys_call(SYS_STAGE_SIZE, 0, 0, 0), 4);
    show("pop 2 bytes", sys_call(SYS_POP, (long)user, 2, 0), 2);
    printf("pop 2 content: %c%c (expected AB)\n", user[0], user[1]);
    show("pop remaining 2", sys_call(SYS_POP, (long)user, 8, 0), 2);
    printf("pop rest content: %c%c (expected CD)\n", user[0], user[1]);
    show("pop empty", sys_call(SYS_POP, (long)user, 4, 0), 0);

    show("push length 0", sys_call(SYS_PUSH, (long)user, 0, 0), -SYS_EINVAL);
    show("push high bits set", sys_call(SYS_PUSH, (long)user, 0x100000004L, 0), -SYS_EINVAL);
    show("push NULL", sys_call(SYS_PUSH, 0, 4, 0), -SYS_EFAULT);
    show("push past end", sys_call(SYS_PUSH, (long)user + 255, 4, 0), -SYS_EFAULT);

    show("limit without privilege", sys_call(SYS_LIMIT, 64, 0, 0), -SYS_EPERM);
    sys_env_set_privileged(1);
    show("limit zero", sys_call(SYS_LIMIT, 0, 0, 0), -SYS_EINVAL);
    show("limit above max", sys_call(SYS_LIMIT, SYS_MAX_STAGING + 1, 0, 0), -SYS_EINVAL);

    reset();
    sys_env_set_privileged(1);
    user[0] = 'A'; user[1] = 'B'; user[2] = 'C'; user[3] = 'D';
    show("push 4 again", sys_call(SYS_PUSH, (long)user, 4, 0), 4);
    show("limit below staged", sys_call(SYS_LIMIT, 3, 0, 0), -SYS_EINVAL);
    show("stage intact after limit", sys_call(SYS_STAGE_SIZE, 0, 0, 0), 4);
    show("valid limit 4", sys_call(SYS_LIMIT, 4, 0, 0), 0);
    show("push when full", sys_call(SYS_PUSH, (long)user, 1, 0), -SYS_ENOSPC);

    show("unknown syscall", sys_call(99, 0, 0, 0), -SYS_EINVAL);
    printf("CERT_DONE\n");
    return 0;
}
