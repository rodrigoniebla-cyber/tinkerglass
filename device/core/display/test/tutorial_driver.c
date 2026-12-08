/* Host test of tutorial.h. SPDX-License-Identifier: AGPL-3.0-or-later */
#include <stdio.h>
#include "../tutorial.h"

#define CHECK(c, m) do { if (!(c)) { printf("FAIL: %s\n", m); fails++; } } while (0)

int main(void) {
    int fails = 0;
    uint64_t obj[0xe8 / 8], before[0xe8 / 8];
    uint32_t code[16] = { 0 };
    memset(obj, 0x5a, sizeof obj);
    memcpy(before, obj, sizeof obj);
    obj[TUTORIAL_STATE / 8] = before[TUTORIAL_STATE / 8] = 0x78;

    CHECK(tutorial_clear(obj, code) == 0 && !memcmp(obj, before, sizeof obj), "other code: the object is left alone");
    CHECK(tutorial_clear(obj, NULL) == 0 && !memcmp(obj, before, sizeof obj), "no code: the object is left alone");
    CHECK(tutorial_clear(NULL, code) == 0, "no object");

    code[10] = 0xf9401e60u; code[11] = 0xb40004a0u;
    CHECK(tutorial_clear(obj, code) == 0x78, "says what was there");
    CHECK(obj[TUTORIAL_STATE / 8] == 0, "the pointer is clear");
    obj[TUTORIAL_STATE / 8] = 0x78;
    CHECK(!memcmp(obj, before, sizeof obj), "and nothing else has changed");
    if (!fails) printf("OK\n");
    return fails != 0;
}
