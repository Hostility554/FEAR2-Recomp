#pragma once
// Runtime on/off switches for optimisations, flipped by AUTO TEST's EXPERIMENTS stage
// (shims/input/switch_settings.h) to measure each one in the same fight. Bit = 1: on.
#define FEAR2_EXP_ASYNC_LOG 0
#define FEAR2_EXP_HANDLE_CACHE 1
#define FEAR2_EXP_DRAW_DEDUPE 2   /* skip unchanged decl/stream/indices in 00626D73 (default off until measured) */
#define FEAR2_EXP_DEFAULT 3u
#ifdef __cplusplus
extern "C" {
#endif
extern unsigned fear2_experiment_bits;
/* Bumped by the D3D9 bridge whenever anyone changes vertex declaration, stream sources or indices
   (setters, *UP draws, state blocks, Reset, Present) and by the effect shim's state-block restores. */
extern unsigned fear2_geom_gen;
/* Guest loads: 0 = acquire (LDAPR, x86 TSO), 1 = plain (LDR). Used by recomp/x86.h under RECOMP_TSO. */
extern unsigned fear2_relaxed_loads;
#ifdef __cplusplus
}
#endif
static inline void fear2_geom_bump(void) { __atomic_fetch_add(&fear2_geom_gen, 1u, __ATOMIC_RELAXED); }
static inline int fear2_experiment(int id) {
    return (int)((__atomic_load_n(&fear2_experiment_bits, __ATOMIC_RELAXED) >> id) & 1u);
}
static inline void fear2_set_experiment(int id, int on) {
    if (on) __atomic_fetch_or(&fear2_experiment_bits, 1u << id, __ATOMIC_RELAXED);
    else __atomic_fetch_and(&fear2_experiment_bits, ~(1u << id), __ATOMIC_RELAXED);
}
