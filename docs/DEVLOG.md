# Development log

Chronological hardware-test log, newest entries first (after the summary table), from the
first playable build (2026-12-18) onward. Earlier bring-up is in [STATUS.md](STATUS.md).
Hashes identify the exact NRO each hardware log came from; `build/analysis/` paths refer
to local rollback copies that are not in the repository.

State at 2026-12-18 end: Interval 01 loads, renders lit and sharp, camera stable, player walks around.

## Fixes (in order)

| Area | File | Fix |
|---|---|---|
| Gameserver load | runtime/src/modules.cpp, sdl_main, headless_main | `reserve_lazy_module_ranges()` reserves gameclient/gameserver/clientfx ranges before the heap grows into them |
| Present alpha | third_party/patches/dxvk-switch/0006 | opaque present alpha |
| (no effect) | dxvk patch 0007 | EQUAL-depth tolerance â€” candidate to revert |
| DXT textures | shims/d3dx9/d3dx9.cpp | `D3DXLoadSurfaceFromMemory`/Volume: same-format DXT1/3/5 block copy (all material textures were failing â†’ placeholders) |
| Volume boxes | d3dx9.cpp `guest_box` | D3DBOX field order is L,T,R,B,F,Back |
| Effect annotations | d3dx9.cpp | parse/register annotations, GetAnnotation(ByName) |
| Shared params | d3dx9.cpp | effect-pool `shared` parameters propagate across effects (light volumes, fog, exposure) |
| Preshaders | d3dx9.cpp | evaluator for PRES/CLIT/FXLC in shader bytecode (13/43 shaders); opcode = bits 20-30, bit31 = scalar first input, args [rel,table,offset], tables 1 lit / 2 input / 4 out float / 7 temp |
| Motion blur | d3dx9.cpp | stopgap: `k_mObjectToClip_Previous := current` (env `FEAR2_MOTION_BLUR=1` restores) |
| Window/desktop | shims/user32/user32.cpp, d3d9/bridge.cpp | desktop rect valid; `set_display_size()` on CreateDevice/Reset resizes window = backbuffer |
| Cursor | user32.cpp | real cursor; `SetCursorPos` posts WM_MOUSEMOVE |
| Mouse look | user32.cpp, sdl_main | send `WM_NCACTIVATE` (create, mode change, focus) â€” engine input handler 0x0046CE93 ignores WM_MOUSEMOVE until 0x86; mouse axis f_0046C7BA = stored pos âˆ’ client centre |
| Render modes | sdl_main display_modes | exact 16:9 sizes (960x540, not 544) |
| Controls | sdl_main pump_switch_keys | console layout by position; right stick â†’ mouse look (`FEAR2_ARROW_LOOK=1` = old arrow-key turning) |
| Capture tooling | bridge.cpp | draws.txt per-draw state, pc0-7 constants, volume means, stage_NN snapshots (read render target), preshader trace |
| Dispatcher | runtime/src/dispatch.cpp, host.h | `rt::override_function(addr, fn)` â€” wraps lifted functions reached by indirect calls |

## Native gamepad (8 PM baseline)

Learned from F2Redux (analysed only, not run/copied). Engine: CLTInput vtable at 0x677FA0;
device manager = CLTInput+4 holds 6 devices: [0] keyboard (vt 0x67807C), [1] mouse (vt 0x678050),
[2..5] gamepads (empty on PC). Engine polls (+0x08) and resets (+0x28) all six.
Device vtable (thiscall): +0 dtor(flags), +4 changed(id), +8 poll(), +0xC value(id)â†’x87,
+0x10 prev(id), +0x14/18/1C â†’ 1/0/1, +0x20 connected, +0x24 (1 arg), +0x28 reset.
Gamepad ids 2000-2013 buttons (DPad U/D/L/R, Start, Back, LS, RS, LB, RB, A, B, X, Y),
2014 RT, 2015 LT, 2016/17 LX/LY, 2018/19 RX/RY.

Done: `shims/input/engine_gamepad.cpp` hooks CLTInput init 0x0046B414 and attaches our device
in slot 2 (log confirms). Game never reads it: no gamepad bindings in PC profile.

## Controller bindings (8:13 PM)

CLTInput update 0x46BCA4 polls the devices and visits enabled 32-byte records via
0x46B9A4. The two control IDs are at +0x10 and +0x14. The PC change dispatcher
0x46CC3A explicitly skips slots 2â€“5. CLTInput +0x50/+0x54/+0x58 query transformed
value, raw value and pressed state. GameClient 0x103F44B0 calls the pressed check.

The bridge merges pad samples into the keyboard and mouse device changed/value/previous
methods for polled PC IDs. It leaves saved bindings alone. SDL keeps unpolled controls,
menu events, pause and analog mouse look. The mapping assumes default PC keys.
Joy-Con controls now start automatically. L sends middle mouse for the weapon wheel,
D-pad Right sends wheel up, Y taps reload or holds use. Set FEAR2_NATIVE_PAD=0 to
disable the bridge. Look for `gamepad: active PC bindings mask` and `gamepad: binding`
in the log. Direct reads of IDs 2000+ are unnecessary for this path.

`python tests/runtime/test_engine_pad.py` passed with the lifted engine functions,
synthetic bindings and simulated HID. Still verify actual action assignments and feel
on hardware. Staged SHA256 `E5F892B781E8BEBBFF5531414012EF61BEF21140B1BE9941845E2A133D6ADD78`.

## Shadow volumes and pause text (8:18 PM)

The white wedges near the weapon and doorway could be shadow meshes drawing into color.
The D3DX pass binder handled only 6 of 20 render state operations in Layer01's Loki
library. It now handles depth, fill, cull, color writes and both stencil faces as well.
The offline check covered 152 effects and 1114 passes. All 56 shadow-volume passes
requesting a zero color mask now map to D3DRS_COLORWRITEENABLE. Check the hardware log
for `color writes disabled` and any render state failures. Existing scene samples count
near-white pixels. No global bloom or exposure change.

Plus in gameplay arms a bounded glyph probe. Look for `pause glyph atlas` after the
pause animation. Missing options are still under investigation. Controller test passed.
Rollback copy at `build/analysis/FEAR2-2026-12-18-2013.nro`.
Staged SHA256 `7C290237F2A76E21D24E4CBEB0E5CC8960292CB8816ED9B6409DBDE9C59CDFF2`.

## Frame 8494 and controller results (8:33 PM)

The returned NRO matched the 8:18 PM SHA256. Hardware logs confirm shadow color masking
and binding reads for movement, sprint, jump, melee and fire. Some checks repeat within
a frame. The new logger reports one transition per control per poll without consuming it.
Right stick still drives mouse look. Slow motion sometimes falls back to keyboard input.

`20261218-092519-f8494-0` shows black skinned geometry in both live and detailed frames.
The opaque skinned base pass samples a 4x4 emissive texture. Later draws bind diffuse
and normal textures but add very little to the silhouette. The cause is still open.
The workaround in `skinned_ambient.h` matches the captured shader pair and gives RGB
a floor of 20% of diffuse while preserving bloom alpha. Disable with FEAR2_SKINNED_AMBIENT=0.
All 116 UI draws were stencil-only. Preserve GFx-owned clip and color mask changes
across Effect::End. Check pause options and HUD in the next run.

Tests passed with the captured shaders (tests/d3d9/test_skinned_ambient.cpp) and
tests/runtime/test_engine_pad.py. Rollback copy at `build/analysis/FEAR2-2026-12-18-2018.nro`.
Staged SHA256 `4675B5641FCF3006B317EB8AE136A5D557B068A4FDFA05840D8B8A26667DE31A`.

## Frame-rate work (8:42 PM)

Target is sustained 30 FPS. The returned 8:18 PM log averaged 13.30 FPS over presents
7080â€“8400 and 11.45 FPS over 7800â€“8280 before the manual capture. No 8:33 hardware
timings were available. All comparisons should use similar moving gameplay.

- Built `build/switch2` with FEAR2_WATCH=OFF, keeping FEAR2_TSO=ON.
- Shared effect parameters now resolve to one value per pool and name. Cached sampler
  and parameter indices, combined contiguous float register uploads and removed
  repeated matrix packing, diagnostic formatting and logging locks.
- Camera tracing, load tracing and automatic scene readbacks are opt-in with
  FEAR2_TRACE_CAMERA, FEAR2_TRACE_LOAD and FEAR2_SAMPLE_SCENE. Manual capture still works.
- `perf: frame=` records 120 completed presents per window, excluding capture windows.
  Check p95/p99 and over33 against the 33.33 ms budget. present-ms, fx-ms, state-ms,
  dip-ms are average wall times on the rendering thread. They do not measure GPU
  execution time. Compare while moving and in combat. No quality or resolution changes.
- Tests passed for 444 layouts, shared values, cached bindings, timing summaries,
  captured shader pair and controller. Rollback at `build/analysis/FEAR2-2026-12-18-2033.nro`.
  Staged SHA256 `4680AD916C06888A83DB613703EBF24892CF94EF3A138AFE80DB625C74CD1C1F`.

## Frame rate: audio (Claude, 9:55â€“10:07 PM)

Profiler (`FEAR2_PROFILE_INDIRECT=1`, runtime/src/profiler_switch.cpp) showed the game
thread ~80% blocked in XAudio2 calls during combat (Start/SubmitSourceBuffer from
0x00607758). Cause: one SDL device per voice; device pause/resume/open take SDL's
device lock held by the mixer. Fix in shims/audio/xaudio2.cpp: one shared device,
voices are plain SDL_AudioStreams bound/unbound (Start/Stop) and destroyed on an
SDL control thread. Combat went 7â€“17 â†’ 18â€“22 FPS. 10:07 build (shared device) pending.
Lock timing (`perf: locks/frame`) shows buffer/texture locks are negligible (0.03 ms).
**Do not use std::thread on Switch** â€” it crashed at creation (twice); use SDL_CreateThread
or libnx threadCreate. Do not grow thread_local structs (libnx TLS is small; crashed at boot).
`FEAR2_PROFILE` is read by profiler_switch.cpp â€” don't reuse that name.

## Physics/collision broken (open, top priority)

Bullets hit nothing (no decals/sparks, enemies and player take no gunfire damage),
physics props never move, player clips into props when jumping. Melee kills, firing/ammo
/FX/sound work. => everything through Havok fails; engine-native checks work.
Ruled out: unimplemented imports (none hit), timers (all steady_clock, QPF 10 MHz),
rsqrtss/rcpss lifting (correct), 0x6F6E54 stub object (unused in combat).
FEAR2_CPUS=1 did NOT change thread count (5 workers at 0x0043FFD2 come from workerMap
xml), so Havok threading is untested. Havok strings: hkpWorld, hkpMultiThreadedSimulation,
hkpWorldRayCaster, hkpSimpleWorldRayCaster, hkpRayHitCollector, hkp3AxisSweep, TtRayCast.
2026-12-19 findings: Havok hkpWorld ray casters (0x004E71D0 etc.) are dead code. Engine
interfaces (name strings sit beside vtables): ILTServer obj 0x6E4438 vt 0x675670 (method
names via ptr table 0x6E44E0+), ILTClient obj 0x6E3138 vt 0x66F258, ILTPhysics.Server
0x6E4418, ILTPhysicsSim.Server 0x6E3C3C. IntersectSegment = +0x94: server 0x00448FB4
(-> world [0x6F2FBC] vt+0x10), client 0x00406FBE (-> [0x6ECB68] vt+0x10). Server bullets:
GameServer CProjectile::DoVector f_1074ED40 calls [0x10932AE8]->+0x94. Fire trace
(FEAR2_TRACE_FIRE, rt::arm_call_trace) over 6 trigger presses: DoVector never called
IntersectSegment; server made no intersect calls at all; client camera probe intersect
returned hits. => the server never runs the bullet path. 5:06 AM build adds engine->server
callback tracing + isect counters (`isect server/client` lines) to find where it stops.
5:06 results: server DoVector DOES run for AI (shooter class CAI 0x108FE6F0) and hits
MainWorld (accepted, damage msg sent). Some AI shots start at (0,0,0) = bad muzzle pos.
Player shots never reach server DoVector: GameClient has its own CProjectile::DoVector
f_10498BF0 (client-side hit detection) which uses custom ray fn [proj+0xF0] if set
(call at 10498DF4) else [0x105041E8]->+0x94. Its intersect sites never fired all session.
Server shell 0x1091CC30: OnMessage 10668830 (msg id 0x64 + subid), Update 106684C0.
Class names: GameServer ClassDef ptr -> name (MainWorld 108F8928, CCharacterHitBox 108F5E64,
CPlayerObj 108F9414, CAI 108FE6F0, WorldModelBase 108FCA28). ClientFX isect site
10A0826F always misses (0/1493). 5:19 build logs every indirect call inside both DoVectors
(`dovec client/server` lines) + `fire: trigger press N` markers.
5:19 results (ROOT CAUSE AREA): every player shot (141) in client DoVector traces FROM (0,0,0)
to dir*100000 â€” direction correct, fire POSITION zero -> misses everything. Fire pos comes
from CClientWeapon f_1042C8C0: if weapon db attr "FireAlongMuzzleSocket" -> ILTModel
GetSocketTransform (engine 0x0042B775 -> 0x0042A79B -> GetNodeTransform 0x00429D66 x socket
offset 0x00429663) else camera object GetObjectPos (ILTClient vt 0x66F258 +0x48 =
0x004067E9, copies obj+0x14). Some AI shots on server also start at (0,0,0): same socket
path suspected. 5:34 build logs `firepos:` lines (each engine call in 0x1042C8C0..0x1042DC80
with the 3 floats behind each arg pointer after the call).

**ROOT CAUSE FOUND (6:04 AM build):** shims/msvcp80/string.cpp used a 24-byte std::string
layout; MSVC 2005 (msvcp80) uses 28 bytes: allocator +0, _Bx +4, _Mysize +0x14, _Myres
+0x18 (verified from GameClient inlined code at 0x1047129C). Every shimmed string was 4 bytes
off vs the game's inlined reads. Concrete failure: weapon muzzle socket name (CClientWeapon
+0x2DC) read back empty -> ILTModel::GetSocket 0x0042AE1D returned 0x3D, socket 0xFF ->
GetSocketTransform failed -> fire position (0,0,0) for every player shot. Fixed layout +
updated tests/runtime/test_string_calls.cpp (passes). Expect other name-driven systems to
change too. Rollback copy: build/analysis/FEAR2-2026-12-19-string-fix.nro is the fix build.
Hardware result: shots hit (82/82 traced), player collision push-back gone, vaulting works.
Still open: blood drawn over occluding geometry (live.bmp in gpu-dumps/20261218-191219-f12954-0);
detailed capture of that dump didn't include the blood â€” need a capture with blood on screen.
Blood capture 20261218-193307-f11267-0: decal over soldier. Every biased draw in both dumps
uses D3DRS_DEPTHBIAS = -0.5 exactly (slope 0) â€” huge in D3D9 units (normal decals ~ -1e-4),
pulls decals in front of nearer geometry. Path: engine table at 0x72EBF0 (8 x {slope,bias},
accessor 0x00612C5E) filled by ILTRenderer vt 0x68FD20 +0x8C SetDepthBiasTableEntry
(0x0060B6AD -> 0x0060B3F9 plain store); applied by 0x006230C0 -> 0x006150C0 SetRenderState
(0xAF slope, 0xC3 bias). Per-object index via +0x90 (0x0060B048). No 0xBF000000 immediate in
any module -> value computed/read at run time. 6:40 build logs `depthbias:` table writes.
Also: D3DX effect state table (d3dx9.cpp effect_render_state) lacks ops 3 ZWRITEENABLE,
79 SLOPESCALEDEPTHBIAS, 98 DEPTHBIAS, 75 BLENDOP, alpha test 4/10/11, stencil ref/masks 27-29.
6:35+ builds: Switch button names in prompts via CLTInput GetControlName 0x0046B4B3 override
(FEAR2_PC_PROMPTS=1 disables). User confirmed working.
6:40 trace: table[1] = {slope 0, bias -0.5} set by GameClient f_10375190 from its own constant
0x104CE0C0 (= -0.5 in the original DLL) -> genuine game value, used only by the 11 first-person
weapon/arms draws (keeps the gun in front). NOT the blood cause. Entries 2-4 = slope -3/-6/-9,
bias ~-2e-7.. (decals). Renderer in use is DXVK (deko3d path inactive: no texture dumps).
Blood decal draws + bullet holes (white squares) + flying paper with weapon-icon-looking textures
are all drawn after the old 4000-record capture cap; 6:56 build raises it to kDumpLogMax=40000
(shims/d3d9/bridge.cpp). Next: capture with bullet holes/blood on screen and read their records.
Full-frame capture 20261218-200344-f11734-0 results:
- Blood decals = 9379ae770534/3dc5d65d8b1f (multiply 1/3, LEQUAL) at draws 6337+; they carry
  DEPTHBIAS -0.5 (table[1], the view-model bias) -> pulled in front of characters = blood-through.
  Bias timeline: 00623BEF resets bias per object earlier in the frame, but from draw 6307
  (9379ae770534/b6cf04f060e5 additive FX, likely weapon-attached) to frame end it stays -0.5.
  Either late FX/decals get index 1 or their render path never resets bias (leak). Engine reads
  index from byte [[obj+0x38]+0x1C]>>4; set via ILTRenderer +0x90 (0x0060B048).
- Projected decals also exist (9379ae770534/ff37cf71f028 sample depth map #1).
- Bullet holes = de06623ad6f5 (multiply 1/3 + additive 5/2) with s0 4x4 DXT1 L1 -> white squares.
- Character depth in the depth pass is correct (01_*fmt114 depth image); world EQUAL light
  passes are correctly masked by characters (stage diff) -> not a depth-pass bug.
7:15 build: logs `depthbias: object X index N caller` (+0x90) and `d3d9: tiny texture` (<=4x4
creates with caller); draws.txt textures now carry @host-pointer ids.

## 2026-12-20 4:54 PM - per-draw CPU optimizations, pending hardware test

Staged SHA256 5DC96949B727CCCE594CC49D11295F75CBDC1BF2F2423639447862D2589DAAB6, previous 401EF8BC saved as build/analysis/FEAR2-2026-12-20-1646.nro.
The runtime directly indexes the first 2048 aligned host thunks while retaining the normal path for overrides and overlapping modules. Ordinary draws bypass GPU capture probes and shader debug work. SetValue and pass entry use dedicated handlers. Effect handles retain a pointer to the owner under the effect mutex. BeginPass takes the effect lock once. Predecode immutable render and sampler opcodes, snapshot only numeric uploads, and filter unchanged samplers before copying. Preserve live constants, texture changes, ambient selection, depth guards and capture support.
Host checks passed for dispatch replacements, collisions and overrides, proxy retirement, ordinary and capture draws, effect handles and 888 layouts. BENCH_EFFECT_COMMANDS=1 python tests/d3d9/test_effect_fastpath.py measured 28.58 vs 14.24 ns/pass median for synthetic desktop render-state copying and decoding only. No console FPS estimate. Compare native replay at 2560x1440 with FG off using matched route windows, over25, draws, fx-ms, state-ms, dip-ms, present-ms and thread-cpu-ms. Exclude manual detours.

## 2026-12-20 4:46 PM - recording baseline, manual takeover still untested on hardware

Returned hash 401EF8BC. Archived under build/analysis/run-20261220-1646. Recording from 122.09 to 422.106 at 2560x1440 native (generation off) contained 14102 samples. All 731 consecutive button states matched in the desktop test at five rates. The 85 complete recording windows averaged 34.48 FPS, 18 windows at least 40 FPS, 17 below 30. Measured effect, state and indexed draw timers combined were 3.735 microseconds per reported draw. Use the same route for the 4:54 test. Across 97 windows including later play, average 34.11 FPS. Five hitches 172.6–184.22 ms. All six checkpoint reports show prepare 00406E89 taking 182.67–188.38 ms, serialize 0041E68F 5.39–6.41 ms. Preparation forwards to 00439436. Check elapsed time in its virtual call at 004394E0 before choosing an optimization.

Staged SHA256 401EF8BC0DC151CB0D474042CCE4668A231BEF2FB948F865BAE8A74C4BFD7383. Archived prior files including input-route.bin in build/analysis/run-20261220-1630.
Physical Minus toggles manual input during replay. Clock freezes until the next Minus release. Exclude manual=1 intervals from benchmarks. Plus and Minus together still stop. Six controller fixtures passed. Simulated ten-second takeover at 90 seconds kept all 994 states in order at 22/30/40/60/120 Hz. Game movement can still drift.
Inline ordered accesses in gameserver chunk 17. save-stages reports both server method targets and elapsed time via checkpoint_calls.h.

## 2026-12-20 4:30 PM - renderer cache and guest CPU, hardware log received

Replay 154.05 to 253.04 stopped after door drift. 28 complete windows 35.54 native FPS vs 35.45 across corresponding original recording windows. Treat as approximate. Later windows starting after 256.26 averaged 34.59. Checkpoint gap from 106EACDD to 0043922C, 181-189 ms. Six later hitches 173-181 ms. No late/error flags in 64 audio reports.

Staged SHA256 987CC840B32C2F321CCF4DF9AC9D44950CA27354773A66D6E13BABE109838650. Preserved the prior build, route, config and log in build/analysis/run-20261220-1615.
One aligned 64-byte line per four-way COM proxy set, sharing the existing set epoch. Added inline ordered guest accesses for chunks 7, 8 and 13. The 00438240 write site is another wrapper. Log its parent from EBP+20 at 00417B71. No save format changes.
Proxy retirement, memory, save I/O and 888 register layouts passed. tests/runtime/test_input_route.cpp reproduced 994 button states in sequence at 22/30/40/60/120 Hz on the returned file. No hardware replay in this log.

## 2026-12-20 4:15 PM - CPU and save-stream build, hardware log received

Frame generation off from 19.132 seconds. Recorded 14537 changes over 300 seconds from 117.35. Complete 120-frame windows within capture averaged 34.23 native FPS. Across all 95 windows starting after 117.35, average 34.36 FPS and 8249/11400 frames over 25 ms. Heavy scenes with 1000+ draws averaged 30.04 FPS. Seven checkpoints showed 184-189 ms between a one-byte and four-byte write, both via 00438240. Six later hitches had median 178.32 ms. No failed draws in these windows or logged late starts/errors across 47 audio reports.

Staged SHA256 03DA97E2093510CD584534C715A94FCDA6CCE03964C8949CE329532753158E97. Previous build preserved in build/analysis/FEAR2-2026-12-20-1606.nro.
Seven additional translation units inline ordered guest loads and stores. Host tests cover 888 register layouts including 4x4 column transpose and bounded preshader input uploads. Capture, replay and generation settings unchanged.
Correction to the 3:56 note. The 0046749F path writes at most 4096 bytes per request, insufficient for 327736 bytes in 19 requests. Check save-work previous and next parent return PCs and byte counts at the gap before attributing it to any one stream. No change to save contents or synchronization.
Compare the same checkpoint route with generation off on both builds. Count native frames over 25 ms separately from checkpoint windows. Confirm reload.

## 2026-12-20 4:06 PM - controller test routes, pending hardware test

Staged SHA256 5C230B50E8A5EE1FF0048A12261A6ACB2164E2CA6FE8C086FA57A4FA28E7DFED. Previous NRO backed up in build/analysis/FEAR2-2026-12-20-1556.nro.
Quick Settings (+ and -) offers Controller (session only), Record Input and Replay Input. A starts, release controls, reopen panel to stop and save or cancel playback. One input-route.bin beside env.txt, up to 300 seconds or 65536 changes. Recording enables live input. Playback ignores the live pad except for overlay access and stops on disconnect. Start from the same checkpoint and camera angle. Wall-clock replay can drift with frame timing or AI. Compare input-route markers and frame samples. Host input pump and panel tests passed.

## 2026-12-20 3:56 PM - full-resolution interpolation and CPU work, hardware log received

Returned NRO hash matches this build. Archived build/analysis/FEAR2-2026-12-20-1556.log. The 4:06 PM route controls still need hardware coverage.
At 2560x1440 with 2x enabled, the 84 windows ending after 120 seconds cover 10080 native frames and 10069 extra submissions. Time-weighted native 27.47 FPS and submitted 54.90 FPS. Mean thread CPU 27.25 ms, FG timing 5.83 ms, no failed draws. At 428.048 seconds a 120-frame stretch averaged 21.07 FPS with median 46.81 ms and worst 63.63 ms, separate from the isolated save spikes.
Seven checkpoints spent 189-196 ms before request eight on t332. All six later saves coincide with the six gameplay frames exceeding 100 ms (174-185 ms). The write return site 00417B71 is shared. Inspect upstream preparation around 0046774A and 0046749F, including the read and checksum calls before 0046754B. Measure before attributing the delay to one routine. Actual writes took 2.79-4.17 ms per save.

Staged FEAR2.nro SHA256 48D50E3627622D3C7045012F7DC2C865F8178032C2F14118866350D80BB9847D.
Previous build and log saved under build/analysis/FEAR2-2026-12-20-1229.{nro,log}.

The 12:29 run at 2560x1440 enabled generation at 7:37.846. Across 38 complete windows it submitted 4555 extras for 4560 native frames, averaging 27.53 native and 55.02 submitted FPS. Five combat windows averaged 25.53 native. Earlier native-only sections had lighter workloads. Compare the same camera route with generation on and off next time. Aiming felt fine, motion looked softer.

Resolve directly to the full backbuffer and refine motion at 320x180. This removes a 720p cap and an upscale copy but increases shader work. Desktop D3D9 tests passed at 640x360 and 2560x1440 including exact native restore. All six 1440p moving patterns improved. No aim or config changes.

Inline ordered memory access in eleven additional hot translation units and reuse the current TEB within TlsGetValue. Memory, checkpoint I/O, pacing and effect tests passed. Eight checkpoint windows had median worst frame 180 ms despite writes taking 2.55-3.62 ms. Check save-work logs for CPU time and inter-write gaps on next run.

## 2026-12-20 12:29 PM - optional 2x interpolation and native uploads, hardware tested

FEAR2.nro SHA256 2C6711321DF4C6E443694CC87F835F1E90FE752B389F89EBBE9173370F446450.
Only the NRO changed in staging. Backup in build/analysis/FEAR2-2026-12-20-1217.nro.

- Press Plus and Minus together, enable the counter, then choose Frame
  Generation with A or Right. Close with B to apply and save the setting.
  FEAR2_FRAME_GENERATION=0 is the default and recovery setting in env.txt.
  BASE counts game frames. OUT includes successful extra Present submissions.
  Neither counter measures physical scanout. The overlay preview in
  build/analysis/fg-settings.bmp uses simulated timing.
- Custom PS 3.0 screen-space interpolation on D3D9/DXVK. Each eligible
  full frame saves its native endpoint, estimates local motion between
  320x180 guides, then warps both endpoints for an intermediate image up to
  1280x720. The native image is restored before the ordinary Present. The
  port's own overlay is composited separately. Game HUD elements are in
  the history images, so inspect edges, flashes and aiming during fast pans.
  The 60 Hz FIFO can limit the base cadence to 30 with both presents active.
- Skip captures, settings, partial updates and frames with fewer than 100
  draws. Gaps above 75 ms and device resets require fresh history.
  Compare the same combat encounter with generation off and on in one run.
  Inspect fg-extra, fg-ms (wall time including extra Present, part of
  draw-to-present-ms), submitted-fps, over25 and frame-sample lines.
- Native path packs shader constants into reusable buffers and caches FPS
  geometry. Native 40 FPS remains unverified. Windows D3D9 tests passed for
  six horizontal speeds at 640x360 and 2560x1440, stationary input, stale
  history, byte-exact native restoration and reset. Controller, persistence,
  timing and 444 register layout checks passed. Regenerate frame_shaders.h
  with python tools/scripts/compile_interpolation.py on Windows.

## 2026-12-20 12:17 PM - CPU dispatch, graphics cache and checkpoints, pending hardware test

FEAR2.nro SHA256 A3BCA3A08A985A2F95ADE4D6894DC2D60289C3800918A18FEBD4BE9ADC2C4D08.
Copy the NRO alone. Backup and log are in build/analysis/FEAR2-2026-12-20-1138.{nro,log}.

- The returned build matched 5822AE3F and logged the pacing marker. The
  13m14s run stayed at 2560x1440 internal after the initial resolution change.
  Across 182 complete windows starting after 120 s, submitted FPS averaged
  32.48 versus 31.31 last run. 29.1% exceeded 33.33 ms, 78.4% exceeded 25 ms.
  Timed waits fell from 4.90 ms to near zero but Present averaged 4.91 ms.
  Scenes differ, so these changes do not isolate a gain from pacing.
- The 15 native aim check windows averaged 26.33 FPS. Of 37.98 ms per frame,
  21.22 ms preceded the first draw, 16.45 ms ran from draw to Present and
  0.31 ms was inside Present. Average presenting-thread CPU time was 37.58 ms.
  The log recorded zero failed draws and no late callbacks or errors in 77 audio reports.
- Switch 2 D3D9 averaged 1049 registry misses per frame in these windows.
  Expanded the per-thread cache from 64 to 1024 entries, with per-set
  retirement epochs. Eight static tables avoid growing TLS. Additional
  threads use the registry. FEAR2_COM_CACHE=0 bypasses the cache. Unknown
  proxies still return null and now log the first eight and powers of two.
  The runtime inlines primary dispatch hits and shares the old miss path.
- Ten checkpoint windows had a median worst frame of 188.15 ms. Median
  write time was 8.16 ms. Saves of 327736 and 393264 bytes now fit in the
  512 KiB buffer. Profiles keep 128 KiB. Check open-to-first-ms and
  first-to-close-ms alongside write-ms. Seeks and flushes still drain.
- The startup profiler samples main-thread indirect contexts in short bursts
  from about 90 seconds for up to 15 minutes. Each frame-sample row ranks
  inclusive target@caller observations. Unobserved calls and time outside
  indirect calls limit coverage. These are wall samples, not CPU percentages.
  FEAR2_NO_FRAME_SAMPLES=1 skips this phase. Test sustained fire, reload
  and checkpoints at the same internal resolution.

## 2026-12-20 11:38 AM - DXVK frame pacing, hardware results above

FEAR2.nro SHA256 5822AE3FA1E4312DBD73290222717DA74829BAEEEBB58F10A2E7BEF23CA53125.
Copy only the NRO. The previous build is in build/analysis/FEAR2-2026-12-20-1049.nro.

- The NRO returned with the 18m04s log matches 36D9BEF9. The median longest
  frame in checkpoint windows fell from 2398.73 ms (7 windows) to 194.15 ms
  (11 windows). Median timed file I/O on the presenting thread in those
  windows dropped from 2203.04 ms to 3.32 ms. Some hitching remains.
- At 2560x1440 internal, the 251 full 120-frame windows after two minutes
  averaged 31.31 FPS. 83.6% of frames exceeded 25 ms. The eight windows
  containing native aim checks averaged 26.26 FPS, 1175 draws, 37.98 ms
  of presenting-thread CPU and only 0.21 ms of timed waits per frame.
  These checks sample combat and do not mark every shot.
- Timed waits and COM cache hits rose together later in the run. The engine
  polls GetData(FLUSH) with Sleep(0) after Present in PreventFrameBuffering
  at 0060DA20. On Switch 2 DXVK only, return D3DERR_NOTAVAILABLE for the
  event allocation returning to 0060DA57. The engine sets 0072E2A8 and skips
  future polling. DXVK still limits queued frames. Check the DXVK frame
  pacing marker and compare waits, p95 and stick response on the same route.
  Set FEAR2_KEEP_FRAME_QUERY=1 in env.txt to restore the original path.
- pre-draw-ms measures the previous Present completion to the first observed
  draw. draw-to-present-ms measures that draw to the next Present entry.
  Both are wall times averaged over split-frames. Present itself is separate.
  No new GPU query or TLS storage. Host query routing, frame timing, 444
  register layouts and save batching, seek and reload checks passed.

## 2026-12-20 10:49 AM - CPU and save performance, hardware results above

FEAR2.nro SHA256 36D9BEF9CE98D681FA4D86699ABD5B53FF66349623C65E0FAF009EA0E7CD9CD3.
Copy only the NRO. Backup at build/analysis/FEAR2-2026-12-19-2207.nro.

- Baseline 17BCDB83 ran 640 seconds, ending at 2560x1440 internal and
  1280x720 output. Seven checkpoint windows included a 2.26â€“2.57 s frame.
  Seven 800â€“1099 draw windows with sampled shot checks averaged 23.71 FPS.
  The single mixer logged no late callbacks or errors. The previous 35 min
  run (CCA3AC3D) has a separate report in build/analysis/FEAR2-35min.html.
- In that longer run all 17 checkpoints coincided with a hitch. Median
  timed checkpoint writes took 13.63 ms versus 2357 ms of total file I/O
  in the window. The recurring 10481ED5 path lookup builds Profiles, and
  10481FD0 builds the relative .ltprofile filename. File-specific elapsed
  time was missing, so this is a hypothesis to verify on hardware.
- Synchronous save and profile files now use 64 KiB read-ahead on read-only
  handles and 128 KiB write batching on new or truncated files. A position
  query accounts for pending bytes without flushing. Real seeks, flush and
  close still drain writes. FEAR2_DIRECT_SAVE=1 disables buffering. Check
  checkpoint, profile-write, save-read, slow-file and window-ms(log/io/wait).
- D3D9 uses the generation-checked COM lookup cache by default on Switch 2
  (FEAR2_COM_CACHE=0 disables). Effects reuse upload and preshader buffers
  with independent storage during nested calls. Common sampler slots use
  a fixed array and mask. No extra per-thread workspace was added.
- FEAR2_INLINE_FRAME_MEMORY targets 14 generated sources while preserving
  RECOMP_TSO. ARM object relocation checks counted 92,387 rd/wr references
  before and zero after. Executable section growth was 3,019,636 bytes.
  This is a code size tradeoff. Actual performance needs a hardware run.
- New perf fields include over25 out of 120, proxy-hit/miss and thread-cpu-ms
  (presenting thread only, -1 when unavailable). Test sustained fire, two
  checkpoints and a reload at a fixed resolution. Compare p95, over25 and
  worst frame separately. No FPS cap, resolution or control changes.
- Passed host checks for a million guest memory operations, save batching,
  seek/overwrite/reload, short writes, disk full, cache invalidation, effects,
  25 ms threshold, dispatch, critical sections, audio refill and controls.

## 2026-12-19 10:07 PM - scene depth and outdoor effects, pending hardware test

FEAR2.nro SHA256 17BCDB8381B0EA031DA1DB3EDB1B22BCB55BF48D09886165F64816EF4BDEBD25.
Copy only the NRO. Includes the 09:59 PM audio changes. Backup at
build/analysis/FEAR2-2026-12-19-2159.nro.

- Reception captures 21612 and 21950 have an unbiased white strip (4730
  and 6102). In 21612 all 63 static depth draws through 562 have -0.5.
  At y=344 the linear depth continues from the exposed strip (x=250,
  406.7) across the soldier (x=340, 411.4). In 21950 the soldier has
  depth 211 vs the desk at 465. This makes the stale depth a candidate
  for the dark seam. The exact darkening draw is still unconfirmed.
- In 27526 the sky starts at -0.5. Linear depth is zero across row 300
  and resumes at the bottom of the 342-row sky viewport. In 27671 the
  sky starts at zero bias and foreground depth survives.
- D3DX full block restore now preserves the engine's current bias and
  slope, matching compact restore. The bridge clears only -0.5 with zero
  slope on successful full color/depth/stencil clears to Z=1. Set
  FEAR2_KEEP_SCENE_BIAS=1 to disable these two changes for comparison.
  Check the one-time "preserved engine depth bias" and "cleared stale
  PlayerView bias" messages to distinguish the two paths. Captures log
  entryBias before Clear and fall coordinates from existing readbacks.
- Extended the scoped light guard to additive_falloff_hdr and added
  refract_panning with ONE/ZERO to the water guard. Mock draw checks on
  3556 recorded draws selected 27526/7684, 27526/7704 and 27671/7435.
  test_decal_depth.py also checks scene resets and full restores separately.
  test_effect_fastpath.py passed. Verify on device at the desk and pool,
  including weapon sights and switching weapons during a burst.

## 2026-12-19 09:59 PM - single audio mixer and dispatch, pending hardware test

FEAR2.nro SHA256 6C7B44FF8021A127FBBA67920EE633CD03D7EB745543E1229ECB5F06BF5734B8.
Copy only the NRO. Keep the settings on the SD card. The previous NRO is
backed up at build/analysis/FEAR2-2026-12-19-1648.nro.

- The returned CCA3AC3D build ran for about 35 minutes. Quick Settings
  submitted and saved changes. The video shows the pistol out at 13.5 s
  with automatic fire still audible around 16 s. The previous log contains
  no mixer timing, so it cannot identify the cause of the delay.
- 547 complete 120-frame windows averaged 32.31 submitted FPS including
  startup. Windows ending from 420 s onward averaged 27.77 FPS, with
  47.1% of frames over 33.33 ms. The last 55 windows averaged 21.75 FPS.
  The 20 windows above 1100 draws/frame after 420 s averaged 17.40 FPS.
  Manual capture frames are excluded. No draw failures reported.
- Switch 2 XAudio2 now feeds one SDL output stream on demand. Start, stop
  and destroy update the mixer directly. PCM plays at the device rate
  with per-voice fractional position, frequency ratio and a linked stereo
  peak limiter. Guest stream callbacks remain on the guest thread. Routing,
  effects and looping remain incomplete. FEAR2_LEGACY_AUDIO=1 selects
  the previous per-voice SDL backend for comparison.
- Check for "single pull mixer active" and "audio:" lines. max-start-ms
  measures eligibility to first mix, not time to speaker. max-gap-ms and
  late measure callback spacing. perf lines append audio-ms, cs-wait-ms
  and lookup-ms per frame on the present thread. Some calls overlap.
- The dispatcher preserves displaced cache entries, avoids invalidating
  every thread for new reserved thunks and separates trace handling.
  Four million deliberately colliding host lookups took 28.88 s before
  and 0.23 s after. This is a synthetic benchmark, not a game FPS estimate.
- Local tests passed for 1200 overlapping shots, stop and silence, sample
  rate and pitch, 4000 concurrent voice cycles, real guest dialogue refill
  with a simulated sink, dispatch, critical sections, controller and effects.
  Check sustained fire, reload sound and dialogue on Switch, then compare
  a repeat of the slow section. Stable 30 FPS is still unverified.

## 2026-12-19 04:48 PM - Quick Settings, previous build

FEAR2.nro SHA256 CCA3AC3D85E5E2DF5BA191F88CA9B0666B926C6568F09A6B23058490AA5DA8C0.
The 16:41 files are backed up under build/analysis/FEAR2-2026-12-19-1641.
Keep the existing SD env.txt if it already has 60% assist. Future changes
save on panel close. The staged env.txt retains 60%.

- Plus and Minus together toggle the panel. Solo actions fire on release.
  Use the D-pad or left stick to navigate and adjust, A to change or capture,
  B to close. The game continues while the panel consumes input.
- The settings file stores FEAR2_AIM_ASSIST_PERCENT (0 to 100),
  FEAR2_AIM_TRACKING (0/1), FEAR2_LOOK_PERCENT (50 to 200) and
  FEAR2_FPS_COUNTER (0/1, default off). Settings apply live. Aim nodes stay
  registered at zero for re-enabling without a level reload.
- GPU Dump closes the panel and calls the existing manual capture. The
  FPS meter samples submitted frames over half-second windows and skips
  both manual capture frames. The old direct capture chord is disabled on
  both Npad and XInput paths for Switch 2.
- Local tests covered both chord orders, held input, single capture, settings
  persistence, aim toggling, controller routing, frame meter and panel bounds.
  The preview in build/analysis/quick-settings.png uses simulated meter data
  on a previous capture. Check real DXVK output, solo pause/PDA, save after
  restart, capture feedback and the previous water correction on hardware.

## 2026-12-19 04:41 PM - previous build, water pending hardware test

FEAR2.nro SHA256 939493A300E7421F6F4D0AF0A6D7EA8B7F719753F1DDF2B63FA1A331D10EE514.
Copy FEAR2.nro and env.txt together. The 16:27 build and original settings
are backed up under build/analysis/FEAR2-2026-12-19-1627.nro and .txt.

- Hardware confirmed snap and tracking at 334.376 and 334.466 seconds,
  with 17 corrections in 64 checks. Staged FEAR2_AIM_ASSIST_PERCENT=60
  per request. Snap and tracking remain enabled. The compiled default is 95.
- Pool water over the table and deck in both captures. Frame 15613 draw
  7037 and frame 15822 draw 6870 use translucent/envbumpmap.fxo with
  PlayerView bias -0.5. The previous zero-bias experiment missed both.
  Removed that experiment. Clear only -0.5 on the matching alpha-blended,
  depth-tested pool pass and restore immediately. The draw-state fixture
  changed exactly one of 1061 and one of 1018 draws. Check near Flip Cover.
- tools/scripts/analyze_switch_frames.py fear2.log --first 14522
  --last 15601 covers 1080 frames after the I/O spike and before capture.
  Average 29.23 submitted FPS, 55.9% over 33.33 ms. Render-thread log
  time averaged 0.0391 ms/frame, equivalent to 0.0334 FPS if fully saved.
  This does not measure timer overhead or other threads. The 120 frames
  ending at 15361 averaged 44.94 ms, 1182 draws and 0.0254 ms/frame
  of logging. Capture pauses of 17.7 and 17.3 s are excluded.

## 2026-12-19 04:27 PM - previous staged build

FEAR2.nro SHA256 4F0B35A1FD4DA0E0847DE2A430579E0A8F07A8FC1695537239C74714403A4340.
Copy FEAR2.nro and env.txt together. The 16:13 files are backed up under
build/analysis/FEAR2-2026-12-19-1613.nro and .txt. The returned NRO matched
08:37, so the automatic Joy-Con routing below still needs a hardware check.

- At 413.164 seconds the log showed 32 aim checks, zero targets and zero
  corrections. The hostile branch of GameClient 10336680 called a shared
  ret 8 stub. Intercept only return site 1033671A via aim_calls.h, using
  103AC580 for the character-owned node on player+934. 10335030 already
  removes it. Recheck after lifting if GameClient addresses change.
- FEAR2_AIM_ASSIST_PERCENT=95 is staged and the default. Range 0..100.
  Zero disables registration and assist. FEAR2_DISABLE_AIM_SLOWDOWN also
  disables camera turns, keeping shot assistance. ZL press widens acquisition
  to about 19.5 degrees, normal stick acquisition about 7. Track Upper_Torso
  using 103AD580, 103AC6E0 visibility, 10336A00 rotation and 103E0D10 turn.
  Strong stick input breaks the lock. Look for hostile registered, ZL snap
  check, camera snap, camera tracking and native shot correction applied.
- Pool draws 18053/5273 and 20694/1901 had zero bias with LEQUAL and
  SRCALPHA/INVSRCALPHA. Trial +1/8192 depth only on 78b9371de1e8/254b039e488d
  with matching state. Restore immediately. FEAR2_KEEP_WATER_DEPTH=1 opts
  out. Check the wooden bridge for bleed and missing shallow water. A
  separate refraction pass remains unchanged. Visual cause is unconfirmed.
- Local tests used lifted list insert/remove, quaternion, camera turn and
  shot code with simulated target selection, visibility and timing. Input,
  stream refill and effect tests passed. test_decal_depth.py matched one
  pair per pool capture and zero in 12677/12887, with state restoration.

## 2026-12-19 04:13 PM - previous staged build

FEAR2.nro SHA256 AD24A2F039CE97AA103879317B0A0DAA9C84BB6E08E32DDC9FCEDE733E640CC9.
Copy only the NRO. The prior build is in build/analysis/FEAR2-2026-12-19-0837.nro.
The staged env.txt retains FEAR2_AIM_ASSIST_PERCENT=60.

- Joy-Con controls start at boot. Holding Minus no longer changes profiles.
  Minus acts on release for PDA in gameplay and Back in menus. Plus+Minus
  still captures a frame. B confirms, A backs out, and the left stick and
  D-pad navigate menus. A held direction repeats after 380 ms, then every 145 ms.
- Automatic navigation depends on the native pad bridge and default bindings.
  Keep FEAR2_NATIVE_PAD enabled. The engine polls movement or use/reload in
  gameplay. Start and continue can also poll Space and Fire. The controller
  log now records stick routing changes. Check the pause menu on hardware.
- The lifted CLTInput fixture passed startup, directional repeat, transitions,
  continued gameplay, Minus, capture and disconnect tests. Audio refill,
  shot assist, slowdown and graphics fastpath regressions also passed locally.

## 2026-12-19 08:37 AM - previous staged build

FEAR2.nro SHA256 91CC57CEF64C91EFF7DD2C74752BED363188C1DF394D683681499314E4893EB1.
Copy only the NRO. Includes 08:27 graphics fixes. Rollback is build/analysis/FEAR2-2026-12-19-0827.nro.
The returned 08:19 build used FEAR2_AIM_ASSIST_PERCENT=60, matching the staged env.
At 372.532 s ZR reached the CVar reads. That build did not trace actual targets or blends.

- In shims/audio/xaudio2.cpp the stream polls now invoke OnBufferEnd 605496
  for the 72DB24 callback on consumed buffers with matching live context.
  605469 advances context+138 to let 6080DB refill the other ring buffer.
  No callbacks from SDL threads. FEAR2_DISABLE_STREAM_REFILL=1 opts out.
  Check for 'stream refilled after OnBufferEnd' and verify a long dialogue line.
  tests/runtime/test_stream_refill.py with a simulated sink reproduced 8192 bytes then silence
  on legacy and 37376 bytes in order (10 buffers) after the change.
- CMake force-includes shims/input/aim_calls.h for two GameClient units.
  After 103CA143 the game thread samples the shot manager and Upper_Torso
  at most once per 45 ms while the stick moves. Fine look speed scales down
  inside 6 degrees, reaching the configured reduction inside 3 degrees. Full
  deflection preserves fast turns. FEAR2_DISABLE_AIM_SLOWDOWN=1 opts out.
  FEAR2_AIM_ASSIST_PERCENT=0 disables both slowdown and shot assistance.
  Check 'target slowdown engaged', 'native shot target found' and 'native shot
  correction applied'. Verify frame time and feel on hardware.
- Local controller tests passed for simulated target and loss, off-cone, full
  throw, disconnect and shot blend. Audio and graphics fastpath tests passed.

## 2026-12-19 08:27 AM - previous graphics build, pending hardware test

FEAR2.nro SHA256 2B636BF1FEB4CC67AFFBA9849E6ED9DFD32340714121041A33044D61FB20F081.
Copy only the NRO. Includes aim assist. Rollback is build/analysis/FEAR2-2026-12-19-0819.nro.

- The seven 2112xx to 2118xx captures and log match C803C2C3 (08:04).
  Nine checkpoints took 5 writes each, 11.85-17.80 ms write time. The 197
  reported windows ending after frame 10000 averaged 37.33 FPS, with 3217
  of 23640 intervals over 33.33 ms and zero reported draw failures.
- Reception strip across soldiers in 11289/11426, draws 6801/6453. Draw 6801
  peaks at 448,204 on foreground depth 162.45. Pillar glints in 23386 at
  616,264 and 540,244 (8794/8867). 23981 draws 8339/8359 peak at 584,204
  and 588,208. All use PlayerView bias -0.5, additive blend and LEQUAL.
- shims/d3d9/decal_depth.h, bridge.cpp and shims/d3dx9/d3dx9.cpp remove
  that offset for the duration of matching draws. Shader 9379ae770534 with
  b6cf04f060e5, 386e59986b61 or db5d389bcefd, plus de06623ad6f5/49a68aa7bdfe
  with SRCALPHA/ONE only for object origin clip W >64. This last check is
  a heuristic. Player sight W was 28.37-28.61, distant biased sights 493-772.
  FEAR2_KEEP_LIGHT_BIAS=1 disables just this change. Check world light and
  remote sight bias guard messages. The underlying bias leak is unresolved.
  No evidence of an opaque enemy weapon mesh bypassing depth in these dumps.
- test_decal_depth.py with all seven folders matched 18 of 627 negative-bias
  draws with a mock device and captured shaders. Original blood guard, state
  restore, effect fastpath and controller tests passed. Check actual glows,
  tracers, weapon sights, and close wall interaction on the console.

## 2026-12-19 08:19 AM - previous hardware build

FEAR2.nro SHA256 F5FA15221FF13C85E0575E3CA14D9CD6B6515D96E9D416A5CA268B30398B7B96.
Copy only the NRO. Rollback is build/analysis/FEAR2-2026-12-19-0804.nro.
Includes the depth and checkpoint changes below.

- Controller aim assist is on by default. FEAR2_AIM_ASSIST_PERCENT in env.txt
  accepts whole percentages from 0 (off) to 60, default 35. Requires native pad.
- shims/input/engine_gamepad.cpp filters the 004489A6 float reads from
  GameClient 1042CD3E/63/88 during ZR fire. Earlier fire trace showed 5/0/0.
  Cap the angle at 3.5 degrees and set min and max to the same fraction.
  Native 103AD580 target selection and 1042C8C0 shot calculation remain in
  charge. No camera motion, global setting writes or grenade tuning.
- tests/runtime/test_engine_pad.py passed with default, off, 50, capped 99
  and invalid settings. Uses the lifted shot blend and a simulated target.
  On hardware check shots near an enemy torso and through cover. The one-time
  'ZR shot reached native aim assist settings' log confirms the reads only.
  Real target acquisition and combat frame time still need hardware checks.

## 2026-12-19 08:04 AM - previous build, pending hardware test

FEAR2.nro SHA256 C803C2C3FD3E39C2D68DD149333193F664A8D52EFA6A862815CD625B9BF7D258.
Copy only the NRO. The returned env.txt already matches. Rollback is
build/analysis/FEAR2-2026-12-19-0744.nro.

- Returned NRO 563F8350. The 31 complete windows ending after present 10000
  (including a menu interval) averaged 37.47 FPS with 193/3720 over 33.33 ms.
  Average effect state time fell to 0.48 ms from 2.72 ms in the previous run.
  Different scenes and durations. No stable 30 FPS claim. Captures excluded.
- All four 205xxx captures completed. The two decal pairs showed zero bias on
  all 63 records, including 29 from normal captures. Blood no longer crosses the
  soldier in f12758 live.bmp. Keep the scoped bias correction.
- Wall squares in f10465 correspond to 13 DP impacts. Alpha discard is already
  in 033ad22bedc3 and fe7ed0f30fca. Lighting 7108ef9a1341 requests EQUAL and
  brightens the squares. Debris in f12758 has the same pattern (2fdb2b506468
  then 071041fdfff5). DXVK patch 0007 converted EQUAL to LEQUAL and added -8
  units of bias. The new Switch 2 default uses native EQUAL. If other lighting
  disappears or flickers, FEAR2_RELAX_EQUAL_DEPTH=1 restores the old behavior.
- Frames 10321 and 12026 ended windows with 2.4 s spikes and 2.21/2.20 s
  render-thread I/O following the Save directory lookup. New synchronous saves
  under WBGames/FEAR2/Save coalesce small writes up to 128 KiB. Check checkpoint:
  for file, bytes, requests, writes and time. FEAR2_DIRECT_SAVE=1 opts out.
  Verify checkpoint reload on hardware. No asynchronous save thread.
- Minus+Plus now captures real depth each time. Set FEAR2_PROBE_DEPTH=1 for
  alternating magenta diagnostics and FEAR2_DUMP_STAGES=1 for intermediate images.
  Frame, render targets, grid sampling, shaders, and draw logs remain enabled.
- All seven DXVK reverse checks passed. Rebuilt D3D9 and the merged archive.
  Local tests passed for captured depth and decal shaders, UI state, strings,
  controller, skinned shader, and checkpoint writes (8192 to 4 in a synthetic
  test, short writes, ENOSPC retry, interruption, seek, and byte comparison).

## 2026-12-19 07:44 AM - previous hardware build

Copy FEAR2.nro and env.txt. SHA256 of the NRO is
563F8350D33D2ECD118A8AB3FB0F1EDA784791051471618199B3BCC5B40EFFAC.
The 07:25 hardware build and config are backed up under
build/analysis/FEAR2-2026-12-19-0725.nro and .txt (rename the latter to env.txt).

- The returned NRO matched 5843E368. The last 80 complete perf windows (ending at
  frame 19631, excluding captures) averaged 33.65 submitted FPS. 1705 of 9600
  intervals exceeded 33.33 ms. No draw failures. Logging on the presenting thread
  reached 404.78 ms in one 120-frame window. Stable 30 FPS is still unverified.
- The staged env removes FEAR2_TRACE_FIRE and FEAR2_PROFILE_INDIRECT. Profiling now
  ends after startup. Dispatch bypasses disabled fire tracing. Bias index tracing
  now requires FEAR2_TRACE_BIAS=1. The gameplay hooks are unchanged.
- The last dump had 35 GFx BeginPass records. Compact state restore now supports
  single-pass UI effects whose mapped render states only touch culling/alpha blend.
  GFx retains control of stencil and clip. FEAR2_FULL_UI_STATE=1 disables this change.
- Blood mitigation in shims/d3d9/decal_depth.h, bridge.cpp and d3dx9.cpp. Two exact
  shader pairs, Z enabled, LEQUAL, no depth writes, ZERO/SRCCOLOR multiply and -0.5
  bias are required. Reset for the indexed draw and restore immediately. The three
  dumps contain 16/8/7 matching records. Look for "world decal bias guard active".
  FEAR2_KEEP_DECAL_BIAS=1 disables it. The origin of the bias is still unknown.
- Correction to issue B below. Draw 6680 uses 1478E2D0 as tMultiplyMap. White is
  neutral for this multiply shader. Draw 6686 uses a separate 64x64 tAdditiveMap
  (14883CF0). Draw 4158 uses white as tSpecularMap at s4, with a 128x128 diffuse
  texture at s0. These draws do not establish a missing texture. For the next
  normal manual capture, compare grid4 light/dark counts (change >24) and peak
  rise coordinates with live.bmp. The grid compares consecutive backbuffer samples.
  It can miss small particles or include intervening clears. No new GPU readbacks.
- Host tests passed for UI mask preservation, failed capture cleanup, 444 register
  layouts, decal guard/real shader matching, skinned shader, VC8 strings and lifted
  controller callbacks including the ZR label. NRO header and staging hashes verified.

## Status at end of session (2026-12-19 ~7:30 AM) â€” previous hardware build

Latest staged build: `FEAR2.nro` 7:25 AM, SHA-256 starts 5843E368 (diagnostics on;
env.txt has FEAR2_TRACE_FIRE=1 â€” remove that line for normal play).
Known-good gameplay fixes this session, all confirmed by the user on hardware:
1. **std::string ABI fix** (shims/msvcp80/string.cpp, 28-byte VC8 layout) -> shooting hits,
   enemies take damage, collision push-back gone, vaulting works. Test:
   tests/runtime/test_string_calls.cpp (passes; build with msys ucrt64 g++ -std=c++20
   -Iruntime/include -Ishims).
2. **Switch button names in prompts** (shims/input/engine_gamepad.cpp control_name_hook on
   CLTInput 0x0046B4B3; FEAR2_PC_PROMPTS=1 restores PC names). Confirmed working.
3. XAudio2 shared SDL device (combat FPS), earlier in session.

Diagnostics added (keep or remove later):
- runtime/src/dispatch.cpp: `dovec`/`firepos`/`fireframe` loggers (FEAR2_TRACE_FIRE), calltrace
  (rt::arm_call_trace, now unused), all guest reads guarded by rt::guest_span_backed.
- shims/input/engine_gamepad.cpp: isect counters (install_intersect_counters, FEAR2_TRACE_FIRE),
  depth-bias table + per-object index logging (install_depth_bias_trace, always on).
- shims/d3d9/bridge.cpp: capture cap kDumpLogMax=40000; tiny-texture creation log; draws.txt
  texture entries `[fmt WxH Lmips @hostptr =first8bytes]` (bytes only for <=8x8 managed).
- platform/sdl/sdl_main.cpp: `fire: trigger press N` markers.

### Open issue A: blood drawn over characters ("through objects")
- Blood effects (shader 9379ae770534/3dc5d65d8b1f, multiply blend, LEQUAL) render with
  D3DRS_DEPTHBIAS = -0.5 = depth-bias table[1] (the first-person "PlayerView" bias set by
  GameClient f_10375190 from its constant 0x104CE0C0; genuine game value, correct for gun/arms).
- Table[1] is assigned explicitly only to: the weapon (GameClient 103DC7ED/10429E41/10429E5D,
  toggled 1/0 per frame), and 39 ClientFX particle systems at level load (ClientFX f_10A05280,
  flag props+0x59 read from the FX file; flags 54..5D = 00 00 00 01 00 01 00 01 00 00).
  **Blood effects created during combat are NOT assigned index 1** (7:25 log) â€” yet draw with -0.5.
- Engine applies bias per object in f_00623BEF: index = byte[[obj+0x38]+0x1C] >> 4, calls
  f_006230C0(index) -> f_006150C0 (SetRenderState 0xAF slope, 0xC3 bias) only when index changes.
  In the frame, bias goes -0.5 at draw 6307 (additive FX) and never resets for later FX.
- Hypotheses to test next: (a) the index nibble of new render objects is uninitialised
  (port heap returns recycled non-zero memory where Windows gives zeroed pages) -> find where
  the engine allocates the render object at [obj+0x38] and whether it zeroes +0x1C; quick test:
  make HeapAlloc/malloc/operator new zero-fill (check shims/kernel32 heap + rt::heap_alloc) and
  see if blood stops; (b) particle/FX render path doesn't go through f_00623BEF so bias leaks
  from the previous PlayerView FX â€” then reset bias to table[0] when FX batches start.
- Possible quick mitigation (not done): in the effect/D3D layer, treat DEPTHBIAS=-0.5 as 0 for
  blended draws that don't write depth (zwrite 0) â€” gun/arms write depth, FX don't. Verify the
  player's muzzle flash still looks right.

### Open issue B: bullet holes are white squares
- Bullet-hole decals (shaders 8a729856cb4e/33139c76a81e light passes, c4849996c3d6/0bbf1723557f,
  de06623ad6f5 multiply+additive) sample a 4x4 DXT1 1-mip texture. 7:25 capture
  (gpu-dumps/20261218-203644-f19150-0) shows three such textures: @9DA800 = all black
  (281 uses, legit black emissive), **@9DB600 = solid white (FFFF FFFF / 00000000, 13 uses)**,
  @BE8C00 = grey. White 4x4 = engine default/missing texture -> real bullet-hole texture not
  loaded. Confirmed: the white texture is bound by the bullet-hole draws (de06623ad6f5/7c43d7500a9e
  multiply x5, 1f1f55902725/33139c76a81e and /b967f0af95bd lit decal passes x4 each). Created by engine texture loader caller 0x0061C34B. Next: find the engine's
  texture-load-by-name path (exe; it reads from .Arch01 archives) and log names that fall back to
  the default; likely another name/string or path-resolution issue (cf. the string ABI bug).

### Other observations
- Flying paper debris shows pictures that look like weapon icons â€” unconfirmed whether wrong
  texture or genuine content; check after issue B (same texture path?).
- D3DX effect state table (shims/d3dx9/d3dx9.cpp effect_render_state) lacks ops 3 ZWRITEENABLE,
  4/10/11 alpha test, 27-29 stencil ref/masks, 75 BLENDOP, 79 SLOPESCALEDEPTHBIAS,
  92 CCW_STENCILFUNC, 98 DEPTHBIAS, 102 BLENDOPALPHA (Wine d3dx9 numbering) â€” add them.
- Renderer in use is DXVK (deko3d backend inactive). Capture: Minus+Plus; every 2nd capture is
  the magenta depth-off probe (ignore those).
- Physics: user reports collision/vault OK after string fix; ask for specific symptoms if any.

## Remaining issues
- Verify sustained gameplay frame times on hardware.
- Image dark/red (lit scene ~20/255 before post).
- Real cause of bad Previous matrix (motion blur).
- Resolution: output 720p â†’ consider 1080p output / 720p render.
