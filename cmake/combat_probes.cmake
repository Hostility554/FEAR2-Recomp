# Instrument build-local copies only. Leave lifted sources and ordinary builds alone.
find_package(Python3 REQUIRED COMPONENTS Interpreter)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CMAKE_SOURCE_DIR}/tools/fast_stack.py" "${CMAKE_SOURCE_DIR}/tools/x87_local.py" "${CMAKE_SOURCE_DIR}/tools/relax_loads.py")
# A cache entry from an earlier OFF default would win over option(); force the experiment setting.
set(FEAR2_RELAXED_LOADS ON CACHE BOOL "FAST variants use plain guest loads; BASE keeps acquire loads (2026-12-23 experiment)" FORCE)
# 2026-12-23 10:40 PM experiment: FAST bodies also get plain stores; BASE keeps release stores (ruler compares).
set(FEAR2_RELAXED_STORES ON CACHE BOOL "FAST variants use plain guest stores (experiment)" FORCE)
function(fear2_specialize output module chunk)
  # Keep guest SSE multiply/add rounding boundaries when the host can fuse them.
  set_property(SOURCE "${output}" APPEND PROPERTY COMPILE_OPTIONS "-ffp-contract=off" "-g1")
  execute_process(COMMAND "${Python3_EXECUTABLE}" "${CMAKE_SOURCE_DIR}/tools/fast_stack.py"
      "${output}.base" "${output}" "${module}" "${chunk}"
      RESULT_VARIABLE result)
  if(NOT result EQUAL 0)
    message(FATAL_ERROR "Stack specialization failed for ${output}")
  endif()
  # FAST variants: plain guest loads instead of acquire loads (tools/relax_loads.py). BASE keeps full TSO.
  if(FEAR2_RELAXED_LOADS)
    set(relax_args "")
    if(FEAR2_RELAXED_STORES)
      set(relax_args "--stores")
    endif()
    execute_process(COMMAND "${Python3_EXECUTABLE}" "${CMAKE_SOURCE_DIR}/tools/relax_loads.py" "${output}" "${output}" ${relax_args}
        RESULT_VARIABLE result OUTPUT_QUIET)
    if(NOT result EQUAL 0)
      message(FATAL_ERROR "Relaxed loads failed for ${output}")
    endif()
  endif()
  # x87 stack in fixed-index locals inside straight-line runs (bit-exact; tests/runtime/test_x87_local.py).
  execute_process(COMMAND "${Python3_EXECUTABLE}" "${CMAKE_SOURCE_DIR}/tools/x87_local.py" "${output}" "${output}"
      RESULT_VARIABLE result OUTPUT_QUIET)
  if(NOT result EQUAL 0)
    message(FATAL_ERROR "x87 localization failed for ${output}")
  endif()
endfunction()
function(fear2_profile_chunk listname root module chunk)
  set(input "${root}/src/gen_${chunk}.c")
  set(output "${CMAKE_CURRENT_BINARY_DIR}/timed/${module}/gen_${chunk}.c")
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${input}")
  file(READ "${input}" code)
  foreach(addr IN LISTS ARGN)
    set(head "void f_${addr}(X86* c) {")
    string(FIND "${code}" "${head}" pos)
    if(pos LESS 0)
      message(FATAL_ERROR "Missing timed function ${addr}")
    endif()
    string(REPLACE "${head}" "static void body_${addr}(X86* c);
void f_${addr}(X86* c) {
    const uint64_t start=fear2_probe_start();
    body_${addr}(c);
    if (start) fear2_probe_finish(probe_${addr},start);
}
static void body_${addr}(X86* c) {" code "${code}")
  endforeach()
  set(leaves "")
  if(module STREQUAL "engine" AND chunk STREQUAL "0001")
    set(leaves 0040C715:shape_four 0040C748:shape_six)
  elseif(module STREQUAL "engine" AND chunk STREQUAL "0005")
    string(FIND "${code}" "push32(c, 0x420324u); f_0042015D(c);" found)
    if(found LESS 0)
      message(FATAL_ERROR "Missing bounds update continuation")
    endif()
    string(REPLACE "L_004202B6:;" "L_004202B6:; update_bounds(c); goto bounds_ready;" code "${code}")
    string(REPLACE "push32(c, 0x420324u); f_0042015D(c);" "push32(c, 0x420324u); f_0042015D(c);
bounds_ready:;" code "${code}")
    string(PREPEND code "#include \"recomp/update_loops.h\"\n")
  elseif(module STREQUAL "engine" AND chunk MATCHES "^002[79]$")
    string(PREPEND code "#include \"recomp/contact_math.h\"\nextern uint32_t fear2_physics_tls_thunk;\n")
    set(leaves 00655500:contact_relative 006553F0:contact_inverse)
    if(chunk STREQUAL "0027")
      set(tls_sites 4ED8A7 4ED8E9 4ED994 4ED9D1)
      string(REPLACE "L_004EE144:;" "L_004EE144:; contact_adjust(c); goto L_004EE174;" code "${code}")
    else()
      set(tls_sites 5026DC 502802 50284E)
      string(REPLACE "L_0050271F:;" "L_0050271F:; contact_motion(c); goto motion_done;" code "${code}")
      string(REPLACE "/* 005027A8: fld [edi+0x04] */" "motion_done:;" code "${code}")
    endif()
    foreach(pc IN LISTS tls_sites)
      set(site "push32(c, 0x${pc}u); recomp_call(c, t);")
      string(FIND "${code}" "${site}" found)
      if(found LESS 0)
        message(FATAL_ERROR "Missing solver TLS call ${pc}")
      endif()
      string(REPLACE "${site}" "push32(c, 0x${pc}u);
        if (t && t==fear2_physics_tls_thunk) imp_kernel32_TlsGetValue(c);
        else recomp_call(c,t);" code "${code}")
    endforeach()
  elseif(module STREQUAL "engine" AND chunk STREQUAL "0028")
    foreach(site "L_004FDA42:;" "/* 004FDB62: call edx */" "L_004FE3C4:;" "L_004FE3F4:;")
      string(FIND "${code}" "${site}" found)
      if(found LESS 0)
        message(FATAL_ERROR "Missing contact block ${site}")
      endif()
    endforeach()
    string(REPLACE "L_004FDA42:;" "L_004FDA42:; contact_prepare(c); goto contact_prepared;" code "${code}")
    string(REPLACE "/* 004FDB62: call edx */" "contact_prepared:; /* 004FDB62: call edx */" code "${code}")
    string(REPLACE "L_004FE3C4:;" "L_004FE3C4:; contact_adjust(c); goto L_004FE3F4;" code "${code}")
    # Randomized 1/64 sampling avoids phase-locking to repeating shape pairs.
    set(site "push32(c, 0x4FDB64u); recomp_call(c, t);")
    string(FIND "${code}" "${site}" found)
    if(found LESS 0)
      message(FATAL_ERROR "Missing contact callback")
    endif()
    string(PREPEND code "static _Thread_local unsigned contact_seed;\n")
    string(REPLACE "${site}" "contact_seed=contact_seed*1664525u+1013904223u;
        const uint64_t sample=(contact_seed>>26)==0 ? fear2_probe_start() : 0;
        ${site}
        if (sample) fear2_contact_finish(t,sample);" code "${code}")
    string(PREPEND code "void fear2_contact_finish(unsigned,uint64_t);\n")
    set(leaves 0042CD00:contact_rotation 00655450:contact_transform)
    string(PREPEND code "#include \"recomp/contact_math.h\"\n")
  elseif(module STREQUAL "engine" AND chunk STREQUAL "0039")
    set(leaves 005A4550:ui_push_empty 005A69A0:ui_copy_scalar 005A4070:ui_empty_slot 0056C610:ui_no_listener 00566F70:frame_stack_slot 005A68E0:frame_scalar_release 005A6ED0:frame_block_slot 005A3E50:ui_value_compare 005A5C50:ui_null_value)
  elseif(module STREQUAL "engine" AND chunk MATCHES "^005[01]$")
    if(chunk STREQUAL "0050")
      foreach(region 6247B1:624858:scene_group_materials 628F88:629008:scene_skip_unlit)
        string(REPLACE ":" ";" fields "${region}")
        list(GET fields 0 start)
        list(GET fields 1 resume)
        list(GET fields 2 loop)
        string(FIND "${code}" "L_00${start}:;" found)
        if(found LESS 0)
          message(FATAL_ERROR "Missing scene pass ${start}")
        endif()
        string(REPLACE "L_00${start}:;" "L_00${start}:; if (${loop}(c)) goto L_00${resume};" code "${code}")
      endforeach()
    endif()
    set(leaves 00451D05:scene_distance 006249C6:scene_submit_material 00624A43:scene_submit_full 00624A91:scene_submit_simple 006232FF:scene_cached_material
        00425152:scene_sort_pairs 00419057:within_radius 0061C92C:frame_list_size 0046D362:frame_list_item 0060C2DF:frame_copy_four
        0046D384:scene_cursor_init 00622E62:scene_cursor_get 00621381:scene_cursor_next
        00624BA2:scene_cursor_equal 00620CE4:scene_flags 0061135C:scene_reset_four
        00618DCC:scene_material_slot 0062456B:scene_append_record 00628EA2:scene_append_pair 00622E04:scene_records_size
        00627886:scene_light_color 0062C112:scene_tinted_color 00424751:scene_cursor_next_pair)
  elseif(module STREQUAL "client" AND chunk STREQUAL "0017")
    # Three render routes under 103DD300. Keep inclusive timings distinct.
    set(slot 157)
    foreach(pc 103DC702 103DC887 103DD343)
      set(site "push32(c, 0x${pc}u); recomp_call(c, t);")
      string(FIND "${code}" "${site}" found)
      if(found LESS 0)
        message(FATAL_ERROR "Missing render route ${pc}")
      endif()
      string(REPLACE "${site}" "{ const uint64_t vt=fear2_probe_start(); ${site} if(vt) fear2_view_finish(${slot},0x${pc}u,t,vt); }" code "${code}")
      math(EXPR slot "${slot}+1")
    endforeach()
  elseif(module STREQUAL "client" AND chunk STREQUAL "0011")
    foreach(loop 103814A0:103814C6:0:103F3CB0 103814E0:10381506:1:103F60F0)
      string(REPLACE ":" ";" fields "${loop}")
      list(GET fields 0 start)
      list(GET fields 1 resume)
      list(GET fields 2 pass)
      list(GET fields 3 callback)
      string(FIND "${code}" "L_${start}:;" found)
      if(found LESS 0)
        message(FATAL_ERROR "Missing client loop ${start}")
      endif()
      string(REPLACE "L_${start}:;" "L_${start}:; {
        const uint64_t begin=fear2_probe_start();
        client_walk(c,${pass},f_${callback});
        if(begin) fear2_probe_finish(probe_${start},begin);
        goto L_${resume};
      }" code "${code}")
    endforeach()
    # Index nested calls by return PC. Use the original dispatch for
    # virtual calls so overrides and late module bindings still apply.
    string(FIND "${code}" "void f_103805D0(X86* c) {" view_start)
    string(FIND "${code}" "static void body_10381310(X86* c);" view_end)
    if(view_start LESS 0 OR view_end LESS_EQUAL view_start)
      message(FATAL_ERROR "Client view range missing")
    endif()
    math(EXPR span "${view_end}-${view_start}")
    string(SUBSTRING "${code}" 0 ${view_start} before)
    string(SUBSTRING "${code}" ${view_start} ${span} view)
    string(SUBSTRING "${code}" ${view_end} -1 after)
    # A C statement separator also separates CMake lists. Match the
    # generated PC and call as one token by masking the separator.
    string(REPLACE "u); " "u)@ " view "${view}")
    string(REGEX MATCHALL "push32[(]c, 0x1038[0-9A-F]+u[)]@ (recomp_call[(]c, t[)]|f_[0-9A-F]+[(]c[)])" sites "${view}")
    set(slot 0)
    foreach(site IN LISTS sites)
      string(REGEX MATCH "0x[0-9A-F]+u" pc "${site}")
      if(site MATCHES "f_([0-9A-F]+)")
        set(target "0x${CMAKE_MATCH_1}u")
      else()
        set(target "t")
      endif()
      string(REPLACE "${site};" "{ const uint64_t vt=fear2_probe_start(); ${site}; if(vt) fear2_view_finish(${slot},${pc},${target},vt); }" view "${view}")
      math(EXPR slot "${slot}+1")
    endforeach()
    if(slot LESS 80 OR slot GREATER 157)
      message(FATAL_ERROR "Unexpected client view call count ${slot}")
    endif()
    string(REPLACE "u)@ " "u); " view "${view}")
    set(code "${before}${view}${after}")
    # Profile just the client update's own calls, including the alternate entry.
    foreach(pair 10381720:1039F9F0 103817C2:1037FF50 103817D2:1037B570 1038181E:10380F40 1038184A:1039C9F0 1038199C:103B5DF0)
      string(REPLACE ":" ";" fields "${pair}")
      list(GET fields 0 pc)
      list(GET fields 1 addr)
      set(call "push32(c, 0x${pc}u); f_${addr}(c);")
      string(REPLACE "${call}" "{ const uint64_t begin=fear2_probe_start(); ${call}
        if(begin) fear2_probe_finish(probe_${addr},begin); }" code "${code}")
    endforeach()
    set(leaves 10401240:any_view_enabled 103B8F70:view_enabled 10400730:view_reverse_begin
        10400760:view_reverse_next 10377190:view_defaults 103F4030:frame_inactive_channel 104006D0:client_begin 10400700:client_next)
  endif()
  if(module STREQUAL "engine" AND chunk STREQUAL "0047")
    # Virtual call in 0061370B (call [edx+4] at 00613756): per-target timing.
    set(site "push32(c, 0x613759u); recomp_call(c, t);")
    string(FIND "${code}" "${site}" found)
    if(found LESS 0)
      message(FATAL_ERROR "Missing virtual call site 00613756")
    endif()
    # Per-call timing removed 2026-12-23 (~600 calls/frame; targets 00625ABE/00625A10 measured at 0.2-0.3 us).
    string(PREPEND code "void fear2_contact_finish(unsigned,uint64_t);
")
  endif()
  if(module STREQUAL "engine" AND chunk STREQUAL "0050")
    # Per-object callback in 00622D36 ([obj+0xD0](state, obj+0x1F4, [obj+0xD4])):
    # time each target separately through the contact table (contact-sample lines).
    set(site "push32(c, 0x622D5Au); recomp_call(c, t);")
    string(FIND "${code}" "${site}" found)
    if(found LESS 0)
      message(FATAL_ERROR "Missing object callback site 00622D54")
    endif()
    string(REPLACE "${site}" "{ const uint64_t cb=fear2_probe_start(); ${site} if(cb) fear2_contact_finish(t,cb); }" code "${code}")
    string(PREPEND code "void fear2_contact_finish(unsigned,uint64_t);
")
  endif()
  if(module STREQUAL "engine" AND chunk STREQUAL "0051")
    foreach(region 62B8BB:62B8E2:0 62B911:62B95B:1 62B988:62B9B7:2)
      string(REPLACE ":" ";" fields "${region}")
      list(GET fields 0 start)
      list(GET fields 1 resume)
      list(GET fields 2 pass)
      string(FIND "${code}" "L_00${start}:;" found)
      if(found LESS 0)
        message(FATAL_ERROR "Missing scene loop ${start}")
      endif()
      string(REPLACE "L_00${start}:;" "L_00${start}:;
    if (scene_skip_filtered(c,${pass},0x${resume}u)) goto L_00${resume};" code "${code}")
    endforeach()
  endif()
  # 2026-12-24 release candidate: the dialogue investigation traces (sound keep-alive, client kill/remove, server
  # done/kill traces and the chunk 0016/0045 hooks) were removed; the fixes (MP3 decoder, dialogue guard) stay.
  if(module STREQUAL "engine" AND chunk STREQUAL "0012")
    # Dialogue guard release (runtime/src/cpu.cpp): issue a held KillSound once the line has finished playing.
    # The loop in 0044BF77 saves its next node before calling 00457DF8, so killing here is safe; KillSound marks
    # the sound dead ([+0x0E]=1) and the body below then returns at once.
    set(site "    /* 00457DF8: mov edx, ecx */")
    string(FIND "${code}" "${site}" found)
    if(found LESS 0)
      message(FATAL_ERROR "Missing server sound update site 00457DF8")
    endif()
    string(REPLACE "${site}" "    { const uint32_t held_ = fear2_dialogue_release(c);\n      if (held_) { const uint32_t a_ = c->eax, c_ = c->ecx, d_ = c->edx;\n        push32(c, held_); push32(c, 0x00457DF8u); f_004475D3(c); fear2_dialogue_released();\n        c->eax = a_; c->ecx = c_; c->edx = d_; } }\n${site}" code "${code}")
    string(PREPEND code "uint32_t fear2_dialogue_release(X86*);\nvoid fear2_dialogue_released(void);\n")
  endif()
  if(module STREQUAL "engine" AND chunk STREQUAL "0050")
    # Draw-submit dedupe in 00626D73 (runtime/src/cpu.cpp fear2_draw_skip, experiment FEAR2_EXP_DRAW_DEDUPE).
    # Each setter block reloads the device and vtable, so skipping a whole push/call block is safe.
    foreach(pair "00626D85:0:00626D96" "00626D96:1:00626DAD" "00626DAD:2:00626DBE")
      string(REPLACE ":" ";" fields "${pair}")
      list(GET fields 0 at)
      list(GET fields 1 which)
      list(GET fields 2 next)
      set(block "    /* ${at}: ")
      string(FIND "${code}" "${block}" found)
      if(found LESS 0)
        message(FATAL_ERROR "Missing draw block ${at}")
      endif()
      string(REPLACE "${block}" "L_${at}:;\n    if (fear2_draw_skip(c,${which})) goto L_${next};\n${block}" code "${code}")
    endforeach()
    string(REPLACE "    /* 00626DBE: " "L_00626DBE:;\n    /* 00626DBE: " code "${code}")
    string(REPLACE "    /* 00626DE0: " "L_00626DE0:;\n    fear2_draw_done();\n    /* 00626DE0: " code "${code}")
    string(PREPEND code "int fear2_draw_skip(X86*,int);\nvoid fear2_draw_done(void);\n")
  endif()
  if(module STREQUAL "engine" AND chunk STREQUAL "0039")
    # HUD/Flash VM top-level timing (runtime/src/cpu.cpp fear2_vm_enter/leave).
    set(site "    body_005A4B70(c);
    if (start) fear2_probe_finish(probe_005A4B70,start);")
    string(FIND "${code}" "${site}" found)
    if(found LESS 0)
      message(FATAL_ERROR "Missing 005A4B70 probe wrapper")
    endif()
    string(REPLACE "${site}" "    const int vm=fear2_vm_enter(c->esp);
    body_005A4B70(c);
    fear2_vm_leave(vm);
    if (start) fear2_probe_finish(probe_005A4B70,start);" code "${code}")
    string(PREPEND code "int fear2_vm_enter(uint32_t);
void fear2_vm_leave(int);
")
  endif()
  if(module STREQUAL "engine" AND chunk STREQUAL "0037")
    # HUD root finder: sample the guest call chain at entry of 0058D890 (outermost frame seen
    # above the HUD script interpreter 005A4B70). runtime/src/cpu.cpp fear2_hud_sample.
    set(head "void f_0058D890(X86* c) {")
    string(FIND "${code}" "${head}" found)
    if(found LESS 0)
      message(FATAL_ERROR "Missing HUD entry 0058D890")
    endif()
    string(REPLACE "${head}" "static void hudbody_0058D890(X86* c);
void f_0058D890(X86* c) {
    fear2_hud_sample(c->esp);
    hudbody_0058D890(c);
}
static void hudbody_0058D890(X86* c) {" code "${code}")
    string(PREPEND code "void fear2_hud_sample(uint32_t);
")
  endif()
  if(module STREQUAL "client" AND chunk STREQUAL "0024")
    # Native trail vertex loop in 1044A720 (tools/native/gen_trail_loop.py, tests/runtime/test_trail_native.py).
    # Common-path iterations run natively; buffer-full flushes fall back to the lifted code at A93B.
    foreach(label "L_1044A93B:;" "L_1044ABFD:;")
      string(FIND "${code}" "${label}" found)
      if(found LESS 0)
        message(FATAL_ERROR "Missing trail loop label ${label}")
      endif()
    endforeach()
    string(REPLACE "L_1044A93B:;" "L_1044A93B:;
    if (fear2_native_trail() && trail_loop_native(c)) goto L_1044ABFD;" code "${code}")
    string(PREPEND code "#include \"recomp/trail_native.h\"
int fear2_native_trail(void);
")
  endif()
  if(leaves)
    foreach(pair IN LISTS leaves)
      string(REPLACE ":" ";" parts "${pair}")
      list(GET parts 0 fn)
      list(GET parts 1 leaf)
      string(REPLACE "f_${fn}(c);" "do { if (!${leaf}(c)) f_${fn}(c); } while (0);" code "${code}")
    endforeach()
    string(PREPEND code "#include \"recomp/update_loops.h\"\n")
  endif()
  file(CONFIGURE OUTPUT "${output}.base" CONTENT "#include \"recomp/combat_probes.h\"
@code@" @ONLY)
  fear2_specialize("${output}" "${module}" "${chunk}")
  list(FIND ${listname} "${input}" idx)
  if(idx LESS 0)
    message(FATAL_ERROR "Missing profile source ${input}")
  endif()
  list(REMOVE_AT ${listname} ${idx})
  list(INSERT ${listname} ${idx} "${output}")
  set(${listname} "${${listname}}" PARENT_SCOPE)
endfunction()
