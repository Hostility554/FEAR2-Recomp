# Native rewrites: approach and targets

Started 2026-12-23. Goal: cut main-thread CPU per heavy frame so Maximum settings hold 40 FPS
(about -8 us per drawn object, or ~10 ms per heavy frame in total).

## What the data says (heavy windows, >=1000 draws)

The per-object render path (00623BEF and callees) is NOT one big loop. It is a tree of small
wrappers and virtual calls (00622D9C -> 0061370B -> [obj+4], 00618F03 -> [obj+0x104],
00623325 -> 00626D73 = SetVertexDeclaration/SetStreamSource/SetIndices/DrawIndexedPrimitive),
each 0.2-2 us inclusive and mostly made of D3D calls and further virtual calls. Many of its
leaves are already native (cmake/combat_probes.cmake chunk 0050 leaves list). Rewriting single
wrappers saves only ~0.1 ms each. The fat, pure-compute targets are the per-object CALLBACKS:

| Target | Cost | What it is |
|---|---|---|
| gameclient 1044B860 -> 1044A720 | 75-90 us/call, 200-1500 calls per 120 frames: 0.6-1.2 ms/frame heavy | x87 trail/ribbon vertex builder (dynamic VB, 3 x 20-byte vertices per step) |
| clientfx 10A25570 | 13-19 us/call | particle/effect renderer |
| clientfx 10A0C5E0 / 10A05260 / 10A2F3C0 | 4.6 / 6.3 / 18.5 us/call | effect renderers |
| HUD interpreter 005A4B70 | ~5 ms/frame heavy | ActionScript VM (bigger job) |

Measured from the per-target timing at call site 0x622D5A (contact-sample lines).

## Probe overhead (fixed 2026-12-23)

With CPU DETAIL on (the default), ~27,800 probe start/finish pairs ran per heavy frame
(e.g. 00622E62 ~9k/frame, 00624BA2 ~4.4k, 00618F6E ~3.2k). Each pair is two system-tick reads
plus an atomic add, roughly 1-1.5 ms per heavy frame, and it inflated every small measurement.
All probes over ~150 calls/frame and the per-call timing at 0x613759 were removed (build after
2026-12-23 2:30 PM). The chunks stay in fear2_profile_chunk so codegen is unchanged.
Backups: build/analysis/CMakeLists.pre-probecut.txt, combat_probes.pre-probecut.cmake.

## First rewrite: 1044A720 (trail vertex builder)

Disassembly: build/analysis/disasm-1044A720.txt (414 instructions, gameclient gen_0024.c).
Structure:
- Virtual calls on the render interface in [esp+0xF0] (vtable +0x04 begin/check, +0x3C lock
  3-component buffer, +0x34, +0x20/+0x48/+0x1C flush/draw/relock, +0x38 end).
- Outer loop over items [edi+0x14] (array at [edi+0x28], bounds-checked via [0x104C137C]).
- Per item: helper calls 103357E0, 10335760, 10348310 x2 (transforms), then the inner loop
  1044A933..1044ABF7 over points (stride 0x14 source at ebx, 0x3C output per step at esi),
  computing positions with fmul/fadd on a 3x3 basis and writing xyz/colour/uv.
- When the buffer fills ([esp+0x18] counter), it flushes via +0x20/+0x48 and relocks via +0x1C.

Plan (bit-exact against the lifted code):
1. Native C replacement for the inner loop only (1044A933..1044ABF7), entered with the same
   guest state; keep every virtual call (lock/flush/draw) in lifted code. Use double
   arithmetic in the same operation order and round to float exactly where the guest does
   fstp/fst to memory, matching the recompiler's x87 model (st = double).
2. PC host test (like tests/runtime update-loop tests): run lifted vs native on random point
   arrays/bases, compare output bytes and final registers/stack.
3. Hook via cmake string replace at L_1044A933 with a goto to the loop exit (pattern already
   used for scene_skip_unlit / contact_motion), plus a Quick Settings/env switch for A/B.
4. Then the clientfx renderers (same approach), then the HUD interpreter's hottest opcodes.

## Status 2026-12-23 ~2:45 PM: first native rewrite built

- tools/native/gen_trail_loop.py generates runtime/include/recomp/trail_native.h from the lifted
  gen_0024.c: x87 stack -> eight fixed-index locals (push depth is constant per instruction),
  registers -> locals, same operations in the same order, same float rounding points.
- tests/runtime/test_trail_native.py: 3000 random runs (114k vertex steps, 565 buffer-full exits),
  native == lifted bit for bit (registers, x87 stack, all memory). Run with the msys64 ucrt64 gcc
  on PATH (the devkitPro msys gcc has no host headers).
- PC timing: 60-point trail 1054 ns lifted -> 540 ns native (1.95x).
- Hook: cmake/combat_probes.cmake (client chunk 0024) inserts at L_1044A93B
  `if (fear2_native_trail() && trail_loop_native(c)) goto L_1044ABFD;` in both the plain and FAST
  variants. FEAR2_NATIVE_TRAIL=0 in env.txt switches back; the log prints `native: trail loop on/off`.
- If regenerating gen_0024.c, re-run the generator and the test.

Why it works (applies to all x87-heavy code): the lifted code keeps the x87 stack in c->st[]
with a moving c->ftop, and the compiler must assume guest memory writes may alias it, so every
fld/fmul/fstp is a load/store of c->st plus index arithmetic. With constant-index locals the
values stay in registers. The same generator pattern can be applied to other hot x87 loops
(clientfx renderers next), and possibly as a general fast_stack.py pass later.

## Next: clientfx renderers need a general x87 pass (surveyed 2026-12-23)

The clientfx callbacks are thin wrappers around large x87 functions:

| Callback | Body | Instructions (x87) | Shape |
|---|---|---|---|
| 10A25570 | 10A1B620 | 9231 (6011) | one per-particle loop 10A1B9E1..10A2552E with ~390 calls inside (helpers), sub-loops of ~500 instructions each with 4-7 calls |
| 10A2F3C0 | 10A2E220 | 1187 (807) | loop 10A2F0DA..10A2F2C0, 127 instructions, 3 calls |
| 10A05260 | 10A045D0 | 924 (731) | no loop (per particle), 18 calls |
| 10A0C5E0 | 10A0BFD0 | 191 (36) | call-free inner loop 10A0C0E0..10A0C1A8 (small x87 share) |

Unlike the trail loop these contain calls, so the region generator must be extended:
- Track x87 depth p through every basic block (lifted labels are the block boundaries);
  require one consistent depth per label (MSVC code satisfies this).
- Keep the stack in fixed-index locals; spill to c->st / c->ftop before any call
  (direct f_*, recomp_call, imports, helpers taking c such as fcom_sw/recomp_fround) and
  reload after (a float-returning callee leaves one extra value: re-derive p from c->ftop).
- Apply per function from cmake like fast_stack.py; verify with the host harness by running
  the lifted and transformed function on random guest state with stubbed callees that
  record their arguments and return fixed values.
This would speed up every x87-heavy function it is applied to (130k fpush sites game-wide),
not just one loop. Order: 10A2E220 and 10A045D0 (moderate size), then 10A1B620, then
engine-wide hot x87 functions.

## Checked and ruled out (2026-12-23)

- Guest memory ordering: RECOMP_TSO maps loads to acquire, but GCC 16 with -mcpu=cortex-a78c
  already emits LDAPR (RCpc, the cheap TSO-correct form) rather than LDAR: gameclient gen_0024.o
  has 7128 ldapr, 0 ldar, 8675 stlr, 57k plain ldr. No free win there.
- recomp_call is already a dense-table lookup (runtime/src/dispatch.cpp); not a bottleneck.

## General x87 pass (2026-12-23 ~2:50 PM): tools/x87_local.py

- Applied after fast_stack.py to every chunk passed to fear2_profile_chunk (engine render/physics/HUD
  chunks, gameclient, clientfx). Within a run of consecutive instruction blocks with no label, branch,
  return or call (and no other use of the context), the x87 depth is constant per instruction, so
  ST(i) -> local x87_k; touched slots are loaded once, written slots + c->ftop stored once at run end.
  Runs with fewer than 4 x87 references are left alone.
- Verified bit-exact: tests/runtime/test_x87_local.py (transforms the lifted trail loop, 3000 random
  runs vs the untransformed lifted loop).
- PC timing (TSO memory model): trail loop 3570 ns lifted -> 2002 ns with the pass (1.78x);
  hand-generated native 945 ns. gameclient gen_0024 alone: 502 runs transformed.
- `restrict` on the context pointer was tried first and gave nothing: the runtime ftop index is what
  forces the stack through memory.
- Rollback: build/analysis/combat_probes.pre-x87.cmake (remove the x87_local execute_process).

## Per-object loop 00623BEF (surveyed 2026-12-23 8:30 PM)

Disassembly: build/analysis/disasm-00623BEF.txt (381 instructions, 48 calls, 5 back-edges: nested loops
00623CAD..00624039 outer, 00623D71..00624012, 00623DA3..00623FF0, 00623D3F..00623E4C, 00623CD8..00623D0E).
Callees by count: 00622E62 x7, 00624BA2 x5 (both already native leaves: scene_cursor_get/equal),
006230C0 x3, [ebp+0x78] x2 (virtual), 006237D0/006234DB/006230A1/00621381/00618F03/00613766/0060C3B4/
0046D384 x2, then 006233BB, 00623325 (-> 00626D73 draw submit), 00622D9C, 00622D36 (per-object
callback), 0061AB0B/AB01/AA38, 00618F23/F10/EC0/DE4, 0060C56F/0060C3D0 (matrix setup).
Step 1 done: draw-submit dedupe in 00626D73 (experiment). Next candidates, each as a switch:
- 006234DB transform setup (matrix ops into 0x72F340/0x72F230/0x72FD94, ~650 calls/frame) - native.
- 006233BB/00623325 batching loop - native, together with the dedupe.
- Then the loop body itself, using the generator approach (keep lifted semantics, locals for regs/x87).
