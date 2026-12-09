/* Shared by the module and the IPS generator: the module only installs its frame hook when
 * the patch in the game is the one it was built with. Bump when the stub or site changes. */
#ifndef OOTGZ_VERSION_H
#define OOTGZ_VERSION_H

#define OOTGZ_PATCH_VERSION 8 /* 6: the no-void stub; 7: the trail stub; 8: the forced drowning stub */
#define OOTGZ_MARKER        "OOTGZ\0\0\0"  /* at cave_start, followed by u32 patch version and game revision */
#define OOTGZ_STUB_OFF      0x40           /* stub at CAVE_START + this */
#define OOTGZ_STORES_OFF    0x80           /* the lock stubs from here: the X+Y stub, then one per z64hd_store */
#define OOTGZ_NO_VOID_OFF   0x200          /* the void-out decision's stub (after the lock stubs' 0xB0 bytes) */
#define OOTGZ_TRAIL_OFF     0x240          /* the trail stub (trail.c): 68 instructions */
#define OOTGZ_DROWN_OFF     0x360          /* the drowning check's stub (where the hold_me branch has it, after its trail stub) */
#define OOTGZ_TRAIL_ORIGINAL 0x6D010F44u   /* stp d4, d3, [x26, #0x10]: the instruction at trail_site */

#endif
