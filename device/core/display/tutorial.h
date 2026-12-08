/*
 * A fault in DJI's flight tutorial (fw 01.00.1600), which made the UI crash about a second after it started:
 * the constructor of McTutorial::Manager clears all of the object but one pointer, the state machine's. Until the
 * aircraft's type is known, its timer follows whatever an earlier owner of that memory left there. Whether
 * that is zero depends on the heap, which every preloaded library changes.
 *
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */
#ifndef TUTORIAL_H
#define TUTORIAL_H

#include <stdint.h>
#include <string.h>

#define TUTORIAL_STATE 0x38

/* Before the manager's init, the first to start anything that sets or follows the pointer. run: the code of
 * runStateMachine. Returns what was there; nothing is touched unless that code is the one above. */
static inline uint64_t tutorial_clear(void *manager, const void *run) {
    static const uint32_t use[2] = { 0xf9401e60u, 0xb40004a0u };        /* ldr x0, [x19, #0x38]; cbz x0, … */
    uint64_t was;
    if (!manager || !run || memcmp((const char *)run + 0x28, use, sizeof use)) return 0;
    memcpy(&was, (char *)manager + TUTORIAL_STATE, sizeof was);
    memset((char *)manager + TUTORIAL_STATE, 0, sizeof was);
    return was;
}

#endif
