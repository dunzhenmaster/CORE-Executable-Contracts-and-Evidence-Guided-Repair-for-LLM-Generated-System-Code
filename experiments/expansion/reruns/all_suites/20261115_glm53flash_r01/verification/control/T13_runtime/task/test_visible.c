#include <stdint.h>
#include <stdio.h>

#include "vm.h"

int main(void) {
    unsigned char code[] = {
        1, 0, 0, 5,        /* li r0, 5 */
        2, 1, 0, 0,        /* add r1, r0 */
        7, 1, 0, 0,        /* st r1, [0] */
        10, 0, 0, 0,       /* halt */
    };
    unsigned char mem[4] = {0, 0, 0, 0};
    vm_result res;

    if (vm_run(code, sizeof code, mem, sizeof mem, 10, &res) != 0) {
        fprintf(stderr, "FAIL: run error %d\n", res.code);
        return 1;
    }
    if (res.code != VM_OK || res.steps != 4) { fprintf(stderr, "FAIL: metadata\n"); return 1; }
    if (res.regs[0] != 5 || res.regs[1] != 5) { fprintf(stderr, "FAIL: registers\n"); return 1; }
    if (mem[0] != 5) { fprintf(stderr, "FAIL: memory\n"); return 1; }
    printf("VISIBLE TESTS PASSED\n");
    return 0;
}
