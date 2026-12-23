# Heavy scenes to 40 FPS: where the frame goes and the plan

**2026-12-23 10:10 PM:** plain guest loads in the FAST path (tools/relax_loads.py) -> heavy fights ~40 FPS on Maximum
(fit 23.4 ms @1000 draws). See docs/PLAN_40FPS.md and docs/SESSION_2026-12-18.md.

**2026-12-23 3:40 PM:** widening FAST specialization to the engine chunks the host PC profiler flagged
(build 4759e509) cut heavy frame time 15-20%: Maximum heavy fights 35.9 FPS (was ~30.5). Profiling
method: FEAR2_PROFILE_PC=1 FEAR2_PROFILE_PC_TID=260 + tools/scripts/symbolize_prof_pc.py.

Resolution does not matter for speed: 1280x720 ran heavy scenes at the same FPS as 960x540.

Key finding (2026-12-23, Maximum vs Switch preset vs all-Low): FPS scales almost linearly with draw
count, ~20-25 us of main-thread CPU per object drawn. Busiest moments: Max 28 FPS @1334 draws,
Low 41.5 FPS @930. Maximum at 40 FPS needs the per-object cost cut by ~1/3 (~8 us/draw).

Data: hardware log of build BFE41CED (2026-12-23, 382 s, FAST CPU mode, 960x540, handheld),
8 slow windows (>=1000 draws, <33 FPS) vs 32 light windows (300-699 draws, >45 FPS).

## The frame is one CPU thread

| | Slow (27 FPS) | Light (54 FPS) |
|---|---|---|
| Frame time | 37.2 ms | 18.7 ms |
| Main-thread CPU time | 37.1 ms | 17.1 ms |
| Before first draw | 24.8 ms | 10.8 ms |
| Draw phase | 12.4 ms | 6.5 ms |
| Draw calls | 1173 | 535 |
| Our D3D layer (fx+state+dip) | 2.9 ms | 1.6 ms |

The GPU is idle most of the frame (GPU MAX made it worse: memory/power contention).
40 FPS = 25 ms, so heavy frames need about -12 ms of main-thread work.

## Where the slow frame goes (inclusive, ms/frame)

| Work | Slow | Light | Growth |
|---|---|---|---|
| Client update 10381310 (total) | 22.7 | 11.4 | +11.3 |
| - scene render 0060AF1B | 11.0 | 4.3 | +6.7 |
| -- lights 00628EF7 (incl. point-light shadow cube maps 0062C61D 3.5) | 4.3 | 1.7 | +2.7 |
| -- per-light pass loop 0062921B | 4.0 | 1.5 | +2.5 |
| -- remaining object submission | 2.7 | 1.1 | +1.6 |
| - 1037B570 | 2.5 | 1.2 | +1.3 |
| - 1041A1F0 | 2.4 | 2.2 | +0.2 |
| - 10350B70 | 2.1 | 1.2 | +1.0 |
| - 10376510 | 1.2 | 0.5 | +0.7 |
| - rest of 103805D0 | 3.0 | 2.7 | +0.3 |
| HUD ActionScript interpreter 005A4B70 | 5.6 | 3.1 | +2.5 |
| Server dispatch 1075FBC0 (AI etc.) | 2.3 | 0.3 | +2.0 |
| Physics/misc (004FE390, 004B9910, 0040C794, 103413A0, 004202B6) | ~3.4 | ~1.0 | +2.4 |

The object loop 00623BEF costs ~8 us per object (~950 objects/frame heavy, ~330 light);
shadow cube maps re-submit every caster six times. Per-object callbacks at 00622D54 are mostly
clientfx particle/effect renderers (10A25570 19 us/call, 10A0C5E0, 10A05260, 10A2F3C0) and
gameclient 1044B860 (108 us/call).

## Levers, ranked by expected heavy-frame saving

1. Lighting/shadows (8.3 ms heavy). a) In-game graphics options: user was at Maximum on Light/Shadow
   Detail, Reflections, Effects, World, Corpse, Particle Bouncing, Shell Casings (2026-12-23). Test preset:
   Light High, Shadow Medium, Reflections Medium, Effects High, Particles Low, Casings Off, World High, Corpse Medium. b) Code: cache
   point-light shadow cube maps when the light and its casters have not moved (engine change).
2. HUD ActionScript (5.6 ms heavy): ~67 interpreter calls/frame at ~86 us. Native fast paths for
   the hottest opcodes, or measure whether the HUD can update its script every other frame.
3. clientfx FAST specialization (done 2026-12-23, build 7921FAAB+): clientfx had no FAST path;
   297 functions / ~92k stack sites now specialized. Expect 0.5-1 ms heavy.
4. D3D call overhead: measured 2026-12-23: 9000 generic COM calls per heavy frame cost only
   1.7 ms (0.19 us/call); CommitChanges redundancy 6-8% in gameplay. Low priority.
4a. Physics step rate (2026-12-23, AUTO TEST: no gain, 29.8 vs 29.0 FPS -> not a lever): engine steps physics at 45 Hz fixed with up to 2 steps
   per frame -> ~1.6 steps per heavy frame. Quick Settings PHYSICS RATE 30 HZ / TEST added.
4a2. Multithreaded physics (2026-12-23): tried on hardware -> silent crash ~34 s in, no FPS gain. Dead end.
   Havok multithreaded simulation is supported by the engine; Quick Settings PHYSICS THREADS added.
4b. Physics contact bursts (all scenes, worst at the vending machine): 004FE390/004FDA00
   reversed-pair contact queries ~2.7 us each, up to ~1150-2800 per frame = 3-6 ms spikes.
   Native closest-points/contact helpers would cut this; also check debris deactivation.
5. Client subsystems 1037B570 / 10350B70 / 10376510 (+3 ms heavy): sub-probe next.
6. Server/AI and physics (+4.4 ms heavy): single-threaded by engine design; profile before
   considering any threading.

Full-state effect restores (multi-pass) were fixed 2026-12-23 (compact multi-pass snapshot).
