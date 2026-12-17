#include <assert.h>
#include <stdio.h>
#include "../../firmware/m1-hogp/src/security_policy.h"
int main(void)
{
    for (unsigned level = 0; level <= 4; ++level)
        for (unsigned key = 0; key <= 16; ++key)
            for (unsigned bond = 0; bond <= 1; ++bond)
                assert(bridge_security_ready(level, key, bond) ==
                       (level == 4 && key == 16 && bond == 1));
    for (unsigned id = 0; id < 256; ++id)
        for (unsigned len = 0; len <= 65; ++len)
            assert(bridge_report_valid(id, len) ==
                   ((id == 1 && len == 4) || (id == 2 && len == 8)));
    puts("SECURITY_REPORT_NATIVE_PASS");
}
