# Plan: Maximum settings at 40 FPS in heavy fights

**2026-12-23 11:20 PM - TARGET REACHED:** plain loads everywhere + plain stores in FAST: heavy fights average
43.9 FPS on Maximum (fit 22.2 ms @1000 draws, 24.4 ms @1200 = 41 FPS); 4.6% of gameplay windows below 40.
Stable over 9+ min with 11 checkpoint saves. Remaining: consolidate (plain stores everywhere), long stability runs.

**2026-12-23 10:10 PM - status: ~40 FPS in heavy fights reached with plain guest loads in the FAST path**
(fit 23.4 ms @1000 draws, 25.8 ms @1200; heavy average 39.9 FPS). Next: plain loads everywhere, then confirm
stability over longer play and harden the 1200-1400 object range (26.8 ms, one window).

Written 2026-12-23 4:50 PM, after the 5f991103 run. No new builds until this plan is agreed.

## Where we are

| | Frame time at ~1300 objects | FPS |
|---|---|---|
| Start of day (Maximum) | ~35 ms | 28-29 |
| Best measured (4759e509, same-fight run A) | ~31 ms | ~32-34 |
| Target | 25 ms | 40 |

**Gap: about 6 ms per heavy frame.**

What happened today: the one change that clearly worked was FAST specialization of the engine chunks the
host profiler pointed at (-15-20%). Everything else (native trail loop, x87 pass, probe cut, extra
chunks, effect cache, async log) was either too small to see or could not be told apart from noise.
The last three runs of nearly the same build gave 35.9, 34.3 and 31.6 FPS in heavy fights. No
throttling (38-40 C, CPU 1689.6 MHz, GPU 561 MHz in all). **The measurement noise (5-10%) is bigger
than the changes we are testing (1-5%).** That is the first thing to fix.

## Heavy frame budget (cpu-window probes, windows >=1100 objects, ~30 ms frames)

| Block | ms/frame | Notes |
|---|---|---|
| Client update 10381310 (total) | 19.4-21.4 | includes the scene render below |
| - Scene render 0060AF1B | 9.8-10.7 | |
| -- Object loop 00623BEF | 6.8-7.3 | ~1300 objects, many tiny wrappers |
| -- Light list 00628EF7 | 4.0-4.3 | |
| -- Per-light passes 0062921B | 3.6-3.9 | objects re-drawn per light |
| -- Point-light shadow cube maps 0062C61D | 3.1-3.2 | casters drawn 6 times per light |
| HUD script interpreter 005A4B70 | 4.8-5.7 | runs every frame |
| Server / AI 1075FBC0 | 1.7-2.8 | |
| Draw submission (D3D bridge + DXVK + copies) | ~4 | ~13% of main-thread samples |

## Phase 0 - measurement we can trust (first build)

**Status 2026-12-23 5:15 PM: built (AUTO TEST EXPERIMENTS stage, 2 switches). HUD item needs a
FEAR2_PROFILE_INDIRECT run first to find its per-frame root (it is event-driven and recursive).**

Goal: detect a 3% change in **one** run.

1. **Every optimisation gets an on/off switch**, readable at runtime.
2. **AUTO TEST gets an EXPERIMENTS stage**: for each registered switch it alternates on/off every
   window (~3 s) in the same fight, 8 pairs per switch, like CPU MODE TEST already does. Paired
   windows see the same fight, so fight-to-fight noise cancels.
3. The analyzer prints each experiment as a paired result: mean difference in frame time at equal
   object count, with an error bar. A result counts only if it is outside the error bar.
4. Switches in the first build: async log, effect-handle cache, and the Phase 1 items below
   (default off until proven).

Exit criterion: the same switch tested twice gives the same answer within 2%.

**Result of the first run (2026-12-23 5:45 PM):** the stage works, but window-level pairing is too
coarse: per-window noise is ~2 ms and neighbouring windows are no more alike, so 4+4 windows give a
~1-1.4 ms error bar (even the CPU MODE control was not significant). **Phase 0b:** alternate the switch
every frame for the whole stage and accumulate frame time per state; adjacent frames share the same
fight, giving an expected error bar of ~0.15 ms.

**Phase 0 DONE (2026-12-23 6:40 PM):** frame-interleaved A/B validated - FAST vs BASE -3.48 ms +/-0.10.
Effects of ~0.2 ms are now measurable in one run. Handle cache -0.27 ms (real). Use the fast-mode
experiment as a build-to-build ruler (BASE code does not change between FAST-only codegen builds).

## Phase 1 - the 6 ms, in order of gain per risk

Each item is one change, behind a switch, measured with Phase 0 before the next one starts.

| # | Change | Expected saving | Risk | Notes |
|---|---|---|---|---|
| 1 | HUD script every other frame (re-estimated 2026-12-23 7 PM: Flash/AS is ~2-3 ms true cost, so ~1-1.3 ms; event handler 0058D890 is only 1-2 calls/frame - root still being located with hud-vm timing) | ~1-1.3 ms | Low-medium | 005A4B70 costs ~5 ms per frame. HUD animations would update at 20 Hz when the game runs at 40. Must keep input/menus every frame; verify which entry point drives the in-game HUD only. |
| 2 | Draw submission: drop redundant state before DXVK (re-estimated ~0.1-0.5 ms: DXVK already filters redundant state and re-uploads per-object constants every draw) | 0.1-0.5 ms | Low | Every draw re-sends vertex declaration, stream source, indices, textures and samplers (00626D73). 32% of effect commits are identical to the previous one. Filter in the bridge; also avoid the staging copy for dynamic buffers where safe. |
| 3 | Point-light shadow cube maps: reuse when nothing moved | 1.5-2.5 ms | Medium | 0062C61D redraws casters 6x per shadowed point light every frame. Reuse last frame's cube when the light and every caster in range are unchanged. Visual check needed (moving lights, opening doors, the torch through the door). |
| 4 | Object loop wrappers (00623BEF tree) | 0.5-1 ms | Low | Native leaves for the remaining hot wrappers (0061370B, 00618F03, 00622D9C path) now that probes no longer distort them. |
| 5 | Codegen: keep registers/x87 in locals across loop labels | 1-3 ms | High effort | fast_stack.py and x87_local.py only work inside straight-line runs. 72% of time is lifted code, so a few % there is worth ms. Needs host equivalence tests per pattern. Long-term track, not on the critical path. |

Items 1-3 together are ~5-7 ms, which closes the gap. Items 4-5 are margin.

**Measured 2026-12-23 7:30 PM (frame-interleaved):** NATIVE PHYSICS -0.63 ms (-2.0%, real) -> on by default
(env updated). Effect-handle cache -0.27 ms (real, on). HUD VM true cost ~1.06 ms/frame -> item 1 worth ~0.5 ms,
moved below the render-path work. Remaining big block: render path (~25% of main-thread time: object loop,
light passes, shadow cubes).

**Added 2026-12-23 7 PM:** native collision shortcuts (NATIVE PHYSICS) were off in the user's settings; ~3.3% of
main-thread samples are in routines they replace. Measured per frame in the next AUTO TEST.

Not worth doing (measured): physics rate 30 Hz, multithreaded physics (crashed), GPU clock, CPU clock
above 1.7 GHz, TURBO, more FAST chunks with low profile share (code size made it slower).

## Phase 2 - make it the default experience

- Ship the proven switches on by default.
- If Maximum still dips below 40 in the very busiest fights, offer the measured "Switch" preset
  (Light High, Shadow Medium, Reflections Medium, Effects High, Particles Low, Casings Off,
  World High, Corpse Medium) as a one-tap option in Quick Settings.

## Working rules from today

- One change per build, each with a switch, each measured in-run with Phase 0. Never stack
  unmeasured changes.
- Profiler runs (FEAR2_PROFILE_PC) are for finding targets only; they cost ~7 ms per heavy frame.
- Compare builds by frame time at equal object count (fit or paired windows), never raw averages.
- When adding a chunk to fear2_profile_chunk, check path-bound includes (see memory gotcha).
