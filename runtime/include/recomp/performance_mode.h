#pragma once
// Low two bits select the experiment. High bits identify mixed perf windows.
#ifdef __cplusplus
extern "C" {
#endif
extern unsigned fear2_perf_generation;
extern unsigned fear2_light_tests, fear2_light_filtered;
static inline unsigned fear2_perf_state(void) {
    return __atomic_load_n(&fear2_perf_generation,__ATOMIC_RELAXED);
}
static inline unsigned fear2_perf_mode(void) { return fear2_perf_state() & 3u; }
static inline void fear2_perf_select(unsigned mode) {
    unsigned old=fear2_perf_state();
    if (mode<=2 && (old&3u)!=mode)
        __atomic_store_n(&fear2_perf_generation,((old+4u)&~3u)|mode,__ATOMIC_RELAXED);
}
#ifdef __cplusplus
}
#endif
