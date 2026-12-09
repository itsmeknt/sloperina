/* mkips: writes ootgz's IPS32 patch for main (build host tool).
 *
 *   mkips <out.ips>
 *
 * The patch (offsets are main offsets + 0x100, the NSO header, as Atmosphère and Lichii/Eden
 * expect; see FINDINGS §3):
 *   CAVE_START          "OOTGZ\0\0\0" + u32 version + u32 revision (the module checks this)
 *   CAVE_START + 0x40   stub:  adrp x16, slot ; ldr x16, [x16, #slot_lo]
 *                              cbz  x16, 1f   ; br  x16
 *                          1:  b    unlock               (original behaviour until hooked)
 *   FRAME_SITE          b stub                            (was: b unlock, a tail call)
 *   STORES_OFF          the X+Y store's stub (builds with stores): saves x16/x17, tests the X and Y bits at
 *                       lock_slot and runs the original stp, one single-value store (Y held: str d0 at +0x10,
 *                       X held: str d1 at +0x18) or nothing (both held). Then one stub per single store (Z,
 *                       collision): skips the store while its bit is set, else runs it. Each site becomes `b`.
 *   NO_VOID_OFF         the void-out decision's stub (abyss_check, FINDINGS 9.25): returns at once while
 *                       PATCH_BIT_NO_VOID is set at lock_slot, else runs the first instruction (pacibsp) and
 *                       goes on. x16 is free at a function's entry (IP0). Its first instruction becomes `b`.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../ootgz/ootgz_version.h"
#include "../ootgz/z64hd_builds.h"

#define NSO_HEADER 0x100

#define X16         16 /* the stub's scratch register (IP0: free to clobber at a branch) */
#define X17         17 /* the store stubs' second scratch register, saved around the test */
#define STUB_INSNS  5
#define STUB_SIZE   (STUB_INSNS * 4)
#define STORE_INSNS 9
#define STORE_SIZE  (STORE_INSNS * 4)
#define PAIR_INSNS  17 /* the X+Y store's stub: four ways to run it, one per lock state */
#define PAIR_SIZE   (PAIR_INSNS * 4)
#define MARKER_SIZE 16 /* OOTGZ_MARKER (8), the version (4), the revision (4) */
#define NO_VOID_INSNS 6
#define NO_VOID_SIZE  (NO_VOID_INSNS * 4)

#define PACIBSP 0xD503237Fu /* the decision's first instruction in every build (checked with re64.py) */
#define RET     0xD65F03C0u

#define STP_X16_X17_PRE  0xA9BF47F0u /* stp x16, x17, [sp, #-16]! */
#define LDP_X16_X17_POST 0xA8C147F0u /* ldp x16, x17, [sp], #16 */

/* --- AArch64 instruction encodings --------------------------------------------------------- */

/* b to: a 26-bit word offset */
static uint32_t insn_b(uint32_t from, uint32_t to)
{
  return 0x14000000u | ((uint32_t)((int32_t)(to - from) >> 2) & 0x3FFFFFFu);
}

/* adrp rd, to's 4 KiB page: a 21-bit page offset split into immlo (2 bits) and immhi (19 bits) */
static uint32_t insn_adrp(int rd, uint32_t from, uint32_t to)
{
  int32_t pages = (int32_t)((to & ~0xFFFu) - (from & ~0xFFFu)) >> 12;
  uint32_t immlo = (uint32_t)pages & 3;
  uint32_t immhi = ((uint32_t)pages >> 2) & 0x7FFFF;
  return 0x90000000u | immlo << 29 | immhi << 5 | (uint32_t)rd;
}

/* ldr xt, [xn, #off]: off a multiple of 8 */
static uint32_t insn_ldr_x(int rt, int rn, uint32_t off)
{
  return 0xF9400000u | (off / 8) << 10 | (uint32_t)rn << 5 | (uint32_t)rt;
}

/* cbz xt, to: a 19-bit word offset */
static uint32_t insn_cbz_x(int rt, uint32_t from, uint32_t to)
{
  return 0xB4000000u | (((uint32_t)((int32_t)(to - from) >> 2) & 0x7FFFF) << 5) | (uint32_t)rt;
}

static uint32_t insn_br(int rn) { return 0xD61F0000u | (uint32_t)rn << 5; }

/* b.cond to: a 19-bit word offset */
static uint32_t insn_bcond(uint32_t cond, uint32_t from, uint32_t to)
{
  return 0x54000000u | (((uint32_t)((int32_t)(to - from) >> 2) & 0x7FFFF) << 5) | (cond & 15);
}

static uint32_t insn_tbnz(int rt, uint32_t bit, uint32_t from, uint32_t to)
{
  return 0x37000000u | (bit & 31) << 19 | (((uint32_t)((int32_t)(to - from) >> 2)) & 0x3FFFu) << 5 |
         (uint32_t)rt;
}

/* the trail stub's (OOTGZ_TRAIL_OFF): pairs of registers to and from [sp, #off] */
static uint32_t insn_stp_x(int a, int b, uint32_t off) { return 0xA9000000u | (off / 8 & 0x7F) << 15 | (uint32_t)b << 10 | 31u << 5 | (uint32_t)a; }
static uint32_t insn_ldp_x(int a, int b, uint32_t off) { return 0xA9400000u | (off / 8 & 0x7F) << 15 | (uint32_t)b << 10 | 31u << 5 | (uint32_t)a; }
static uint32_t insn_stp_q(int a, int b, uint32_t off) { return 0xAD000000u | (off / 16 & 0x7F) << 15 | (uint32_t)b << 10 | 31u << 5 | (uint32_t)a; }
static uint32_t insn_ldp_q(int a, int b, uint32_t off) { return 0xAD400000u | (off / 16 & 0x7F) << 15 | (uint32_t)b << 10 | 31u << 5 | (uint32_t)a; }
static uint32_t insn_str_x_sp(int t, uint32_t off) { return 0xF9000000u | (off / 8) << 10 | 31u << 5 | (uint32_t)t; }
static uint32_t insn_ldr_x_sp(int t, uint32_t off) { return 0xF9400000u | (off / 8) << 10 | 31u << 5 | (uint32_t)t; }
static uint32_t insn_sub_sp(uint32_t imm) { return 0xD10003FFu | imm << 10; }
static uint32_t insn_add_sp(uint32_t imm) { return 0x910003FFu | imm << 10; }
static uint32_t insn_fmov_d(int d, int n) { return 0x1E604000u | (uint32_t)n << 5 | (uint32_t)d; }
#define MRS_X17_NZCV 0xD53B4211u
#define MSR_NZCV_X17 0xD51B4211u
#define BLR_X16      0xD63F0200u
#define MOV_X0_X26   0xAA1A03E0u /* orr x0, xzr, x26 */

/* The trail stub: at trail_site (the integrator's store of a body's new X and Y), while [trail_slot] is set, calls
 * it as void (uintptr_t motion, double x, double y, double z) with the body's new position, every register (and the
 * flags) kept as they were: it runs mid-function, where any of them may be live. Then the original store. */
#define TRAIL_FRAME 0x2A0 /* x0-x15, x18 and x30, nzcv (0xA0), q0-q31 (0x200) */
static int trail_stub(const struct z64hd_build *build, uint32_t at, uint32_t *code)
{
  int n = 0, skip_at;
  code[n++] = STP_X16_X17_PRE;
  code[n] = insn_adrp(X16, at + 4 * (uint32_t)n, build->trail_slot);
  n++;
  code[n++] = insn_ldr_x(X16, X16, build->trail_slot & 0xFFF);
  int cbz = n++; /* filled in below: to the skip */
  code[n++] = insn_sub_sp(TRAIL_FRAME);
  for (int r = 0; r < 16; r += 2)
    code[n++] = insn_stp_x(r, r + 1, 8 * r);
  code[n++] = insn_stp_x(18, 30, 0x80);
  code[n++] = MRS_X17_NZCV;
  code[n++] = insn_str_x_sp(X17, 0x90);
  for (int r = 0; r < 32; r += 2)
    code[n++] = insn_stp_q(r, r + 1, 0xA0 + 16 * r);
  code[n++] = MOV_X0_X26;
  code[n++] = insn_fmov_d(2, 1); /* z first: d1 is overwritten next */
  code[n++] = insn_fmov_d(1, 3);
  code[n++] = insn_fmov_d(0, 4);
  code[n++] = BLR_X16;
  code[n++] = insn_ldr_x_sp(X17, 0x90);
  code[n++] = MSR_NZCV_X17;
  for (int r = 0; r < 32; r += 2)
    code[n++] = insn_ldp_q(r, r + 1, 0xA0 + 16 * r);
  code[n++] = insn_ldp_x(18, 30, 0x80);
  for (int r = 0; r < 16; r += 2)
    code[n++] = insn_ldp_x(r, r + 1, 8 * r);
  code[n++] = insn_add_sp(TRAIL_FRAME);
  skip_at = n;
  code[n++] = LDP_X16_X17_POST;
  code[n++] = OOTGZ_TRAIL_ORIGINAL;
  code[n] = insn_b(at + 4 * n, build->trail_site + 4);
  n++;
  code[cbz] = insn_cbz_x(X16, at + 4 * cbz, at + 4 * skip_at);
  return n;
}

/* --- every build fills every offset (z64hd.h) ---------------------------------------------- */

/* true if name is one of the build's absent fields (a space-separated list) */
static int named_absent(const struct z64hd_build *build, const char *name)
{
  size_t len = strlen(name);
  for (const char *p = build->absent; p && *p;) {
    while (*p == ' ')
      p++;
    const char *end = p;
    while (*end && *end != ' ')
      end++;
    if ((size_t)(end - p) == len && strncmp(p, name, len) == 0)
      return 1;
    p = end;
  }
  return 0;
}

/* Every build's missing offsets, on stderr: how many aren't 0 and aren't named in its absent list. A gap would
 * quietly turn a feature off on that version, so the build stops instead. */
static int missing_offsets(void)
{
  int missing = 0;
  for (size_t i = 0; i < sizeof(z64hd_builds) / sizeof(*z64hd_builds); i++) {
    const struct z64hd_build *b = &z64hd_builds[i];
#define F(name)                                                                                     \
    if (!b->name && !named_absent(b, #name)) {                                                       \
      fprintf(stderr, "mkips: %s has no " #name " (find it, or name it in .absent)\n", b->version);  \
      missing++;                                                                                     \
    }
    /* F(name) for every u32 member of struct z64hd_build, made from z64hd.h by the Makefile: a new offset is
     * checked without being listed anywhere else */
#include "z64hd_fields.h"
#undef F
    if (!b->pair && !named_absent(b, "pair")) {
      fprintf(stderr, "mkips: %s has no pair (find it, or name it in .absent)\n", b->version);
      missing++;
    }
    if (!b->stores && !named_absent(b, "stores")) {
      fprintf(stderr, "mkips: %s has no stores (find them, or name them in .absent)\n", b->version);
      missing++;
    }
    for (size_t k = 0; k < sizeof(b->link_paths) / sizeof(*b->link_paths); k++)
      if ((!b->link_paths[k].global || !b->link_paths[k].member) && !named_absent(b, "link_paths")) {
        fprintf(stderr, "mkips: %s has no link_paths[%zu] (find it, or name link_paths in .absent)\n",
                b->version, k);
        missing++;
      }
  }
  return missing;
}

/* --- writing the patch -------------------------------------------------------------------- */

static void put_le32(uint8_t *p, uint32_t value)
{
  p[0] = value;
  p[1] = value >> 8;
  p[2] = value >> 16;
  p[3] = value >> 24;
}

/* One IPS32 record: a big-endian u32 file offset and u16 length, then the bytes. */
static void write_record(FILE *f, uint32_t main_off, const uint8_t *data, uint16_t len)
{
  uint32_t offset = main_off + NSO_HEADER;
  uint8_t header[6] = { offset >> 24, offset >> 16, offset >> 8, offset, len >> 8, len };
  fwrite(header, 1, 6, f);
  fwrite(data, 1, len, f);
}

int main(int argc, char **argv)
{
  if (argc != 2) {
    fprintf(stderr, "usage: mkips <out.ips>\n");
    return 1;
  }
  if (missing_offsets())
    return 1;
  const char *name = argv[1];
  for (const char *p = name; *p; p++)
    if (*p == '/' || *p == '\\')
      name = p + 1;
  const struct z64hd_build *build = NULL;
  for (size_t i = 0; i < sizeof(z64hd_builds) / sizeof(*z64hd_builds); i++) {
    const char *id = z64hd_builds[i].build_id;
    size_t len = strlen(id);
    if (strncmp(name, id, len) == 0 && strcmp(name + len, ".ips") == 0) {
      build = &z64hd_builds[i];
      break;
    }
  }
  if (!build) {
    fprintf(stderr, "unknown game build ID in patch filename: %s\n", name);
    return 1;
  }
  if ((build->hook_slot & 7) || build->cave_start + OOTGZ_STUB_OFF + STUB_SIZE > build->cave_end) {
    fprintf(stderr, "invalid hook slot or code cave for %s\n", build->version);
    return 1;
  }
  uint32_t stores_at = build->cave_start + OOTGZ_STORES_OFF;
  uint32_t stores_size = (build->pair ? PAIR_SIZE : 0) + build->store_count * STORE_SIZE;
  if ((build->pair || build->store_count) &&
      ((build->lock_slot & 7) || stores_at + stores_size > build->cave_end)) {
    fprintf(stderr, "invalid lock slot or code cave for %s\n", build->version);
    return 1;
  }
  uint32_t no_void_at = build->cave_start + OOTGZ_NO_VOID_OFF;
  if (build->abyss_check && ((build->lock_slot & 7) || !build->lock_slot || stores_at + stores_size > no_void_at ||
                             no_void_at + NO_VOID_SIZE > build->cave_end)) {
    fprintf(stderr, "no room for the no-void stub, or no lock slot, for %s\n", build->version);
    return 1;
  }

  uint8_t marker[MARKER_SIZE] = { 0 };
  memcpy(marker, OOTGZ_MARKER, 8);
  put_le32(marker + 8, OOTGZ_PATCH_VERSION);
  put_le32(marker + 12, build->revision);

  uint32_t stub_at = build->cave_start + OOTGZ_STUB_OFF;
  uint32_t code[STUB_INSNS] = {
    insn_adrp(X16, stub_at, build->hook_slot),
    insn_ldr_x(X16, X16, build->hook_slot & 0xFFF),
    insn_cbz_x(X16, stub_at + 8, stub_at + 16), /* no hook yet: to the original branch */
    insn_br(X16),
    insn_b(stub_at + 16, build->gd_unlock),
  };
  uint8_t stub[STUB_SIZE];
  for (int i = 0; i < STUB_INSNS; i++)
    put_le32(stub + 4 * i, code[i]);

  uint8_t site[4];
  put_le32(site, insn_b(build->frame_site, stub_at));

  FILE *f = fopen(argv[1], "wb");
  if (!f) {
    perror(argv[1]);
    return 1;
  }
  fwrite("IPS32", 1, 5, f);
  write_record(f, build->cave_start, marker, sizeof(marker));
  write_record(f, stub_at, stub, sizeof(stub));
  write_record(f, build->frame_site, site, sizeof(site));

  uint32_t at = stores_at;
  if (build->pair) {
    const struct z64hd_pair *p = build->pair;
    uint32_t site_at = p->off;
    uint32_t back = site_at + 4;
    uint32_t pair_code[PAIR_INSNS] = {
      STP_X16_X17_PRE,                                       /* +0 */
      insn_adrp(X16, at + 4, build->lock_slot),              /* +4 */
      insn_ldr_x(X17, X16, build->lock_slot & 0xFFF),        /* +8 */
      insn_tbnz(X17, LOCK_BIT_X, at + 12, at + 32),          /* X held: to hx */
      insn_tbnz(X17, LOCK_BIT_Y, at + 16, at + 48),          /* Y held only: to hy */
      LDP_X16_X17_POST,                                      /* neither: the original store */
      p->original,
      insn_b(at + 28, back),
      insn_tbnz(X17, LOCK_BIT_Y, at + 32, at + 60),          /* hx: both held: skip */
      LDP_X16_X17_POST,                                      /* X held: write Y only */
      p->x_held,
      insn_b(at + 44, back),
      LDP_X16_X17_POST,                                      /* hy: write X only */
      p->y_held,
      insn_b(at + 56, back),
      LDP_X16_X17_POST,                                      /* skip */
      insn_b(at + 64, back),
    };
    uint8_t bytes[PAIR_SIZE];
    for (int k = 0; k < PAIR_INSNS; k++)
      put_le32(bytes + 4 * k, pair_code[k]);
    write_record(f, at, bytes, sizeof(bytes));
    uint8_t branch[4];
    put_le32(branch, insn_b(site_at, at));
    write_record(f, site_at, branch, sizeof(branch));
    at += PAIR_SIZE;
  }
  for (uint32_t i = 0; i < build->store_count; i++) {
    const struct z64hd_store *store = &build->stores[i];
    uint32_t site_at = store->off;
    uint32_t skip = at + 7 * 4;
    uint32_t back = site_at + 4;
    uint32_t store_code[STORE_INSNS] = {
      STP_X16_X17_PRE,
      insn_adrp(X16, at + 4, build->lock_slot),
      insn_ldr_x(X17, X16, build->lock_slot & 0xFFF),
      insn_tbnz(X17, store->bit, at + 12, skip),
      LDP_X16_X17_POST,
      store->original,
      insn_b(at + 24, back),
      LDP_X16_X17_POST,
      insn_b(at + 32, back),
    };
    uint8_t bytes[STORE_SIZE];
    for (int k = 0; k < STORE_INSNS; k++)
      put_le32(bytes + 4 * k, store_code[k]);
    write_record(f, at, bytes, sizeof(bytes));

    uint8_t branch[4];
    put_le32(branch, insn_b(site_at, at));
    write_record(f, site_at, branch, sizeof(branch));
    at += STORE_SIZE;
  }
  if (build->abyss_check) {
    uint32_t site_at = build->abyss_check;
    uint32_t a = no_void_at;
    uint32_t no_void_code[NO_VOID_INSNS] = {
      insn_adrp(X16, a, build->lock_slot),
      insn_ldr_x(X16, X16, build->lock_slot & 0xFFF),
      insn_tbnz(X16, PATCH_BIT_NO_VOID, a + 8, a + 20), /* set: return before anything (LR not signed yet) */
      PACIBSP,                                         /* the original first instruction */
      insn_b(a + 16, site_at + 4),
      RET,
    };
    uint8_t bytes[NO_VOID_SIZE];
    for (int k = 0; k < NO_VOID_INSNS; k++)
      put_le32(bytes + 4 * k, no_void_code[k]);
    write_record(f, a, bytes, sizeof(bytes));
    uint8_t branch[4];
    put_le32(branch, insn_b(site_at, a));
    write_record(f, site_at, branch, sizeof(branch));
  }
  if (build->trail_site) {
    uint32_t a = build->cave_start + OOTGZ_TRAIL_OFF;
    uint32_t code[80];
    int n = trail_stub(build, a, code);
    if (a < no_void_at + NO_VOID_SIZE || a + 4 * (uint32_t)n > build->cave_end || (build->trail_slot & 7) ||
        !build->trail_slot) {
      fprintf(stderr, "no room for the trail stub, or no trail slot, for %s\n", build->version);
      fclose(f);
      return 1;
    }
    uint8_t bytes[sizeof(code)];
    for (int k = 0; k < n; k++)
      put_le32(bytes + 4 * k, code[k]);
    write_record(f, a, bytes, 4 * (uint32_t)n);
    uint8_t branch[4];
    put_le32(branch, insn_b(build->trail_site, a));
    write_record(f, build->trail_site, branch, sizeof(branch));
  }
  if (build->drown_check) {
    /* the drowning check's stub: returns true at once when the actor it checks ([x0]) is the one in [drown_slot], else
     * runs the first instruction (pacibsp) and goes on. x16 and x17 are free at a function's entry (IP0, IP1) */
    uint32_t site_at = build->drown_check;
    uint32_t a = build->cave_start + OOTGZ_DROWN_OFF;
    uint32_t drown_code[10] = {
      insn_adrp(X16, a, build->drown_slot),
      insn_ldr_x(X16, X16, build->drown_slot & 0xFFF),
      insn_cbz_x(X16, a + 8, a + 32),   /* no actor: the original */
      0xF9400011u,                      /* ldr x17, [x0]: the actor it checks */
      0xEB11021Fu,                      /* cmp x16, x17 */
      insn_bcond(1u /* ne */, a + 20, a + 32),
      0x52800020u,                      /* mov w0, #1: that actor drowns (before anything: LR not signed yet) */
      RET,
      PACIBSP,                          /* the original first instruction */
      insn_b(a + 36, site_at + 4),
    };
    if (a < no_void_at + NO_VOID_SIZE || a + sizeof(drown_code) > build->cave_end ||
        (build->drown_slot & 7) || !build->drown_slot) {
      fprintf(stderr, "no room for the drowning stub, or no drowning slot, for %s\n", build->version);
      fclose(f);
      return 1;
    }
    uint8_t bytes[sizeof(drown_code)];
    for (int k = 0; k < 10; k++)
      put_le32(bytes + 4 * k, drown_code[k]);
    write_record(f, a, bytes, sizeof(bytes));
    uint8_t branch[4];
    put_le32(branch, insn_b(site_at, a));
    write_record(f, site_at, branch, sizeof(branch));
  }
  fwrite("EEOF", 1, 4, f);
  if (fclose(f) != 0) {
    perror(argv[1]);
    return 1;
  }
  return 0;
}
