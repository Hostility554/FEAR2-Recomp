/* Resumable frames for structured exception handling.
 *
 * Functions that install SEH/C++ EH frames register a RecompFrame on entry.
 * When an exception handler transfers control to a continuation label inside
 * such a function (catch continuation, __except block), the dispatcher finds
 * the innermost active frame owning that label and longjmps into it; the
 * function's landing pad then jumps to the label.
 */
#ifndef RECOMP_SEH_H
#define RECOMP_SEH_H

#include <setjmp.h>

#include "recomp/x86.h"

#ifdef __cplusplus
extern "C" {
#endif

#if defined(_WIN32)
/* Modern Windows' setjmp is an SEH-integrated ucrtbase intrinsic, and GCC's
 * own __builtin_setjmp/__builtin_longjmp also misbehave here (both observed
 * with the headless debug harness, platform/headless) -- called from
 * machine-generated C with an unusual stack frame (goto-heavy control flow
 * plus __attribute__((cleanup(...)))) that neither tolerates the way a
 * normal hand-written function would. recomp_win_setjmp/recomp_win_longjmp
 * (runtime/src/win_setjmp.S) are real, hand-written assembly functions --
 * just rsp/rbp/return-address, no signal mask, no SEH chain changes, all we
 * need here -- controlling every instruction from function entry with no
 * C-compiler-generated prologue in the way, which neither of the above
 * manage to avoid for this call shape. */
typedef void* RecompJmpBuf[3];
int recomp_win_setjmp(RecompJmpBuf jb);
void recomp_win_longjmp(RecompJmpBuf jb, int v); /* never returns */
#else
typedef jmp_buf RecompJmpBuf;
#endif

typedef struct RecompFrame {
    RecompJmpBuf jb;
    const uint32_t* labels; /* sorted block addresses of the owning function */
    uint32_t nlabels;
    uint32_t target;        /* label to resume at after a longjmp */
    struct RecompFrame* prev;
} RecompFrame;

void recomp_frame_enter(RecompFrame* f, const uint32_t* labels, uint32_t n);
void recomp_frame_leave(RecompFrame* f);

/* Resumes at a label of an active frame; returns only if none owns it. */
void recomp_resume_at(uint32_t target);

#if defined(__SWITCH__)
/* newlib maps _setjmp to sigsetjmp; Horizon has no signal mask to save anyway. */
#define RECOMP_SETJMP(jb) setjmp(jb)
#define RECOMP_LONGJMP(jb, v) longjmp(jb, v)
#elif defined(_WIN32)
#define RECOMP_SETJMP(jb) 0
#define RECOMP_LONGJMP(jb, v) recomp_win_longjmp(jb, v)
#elif defined(__APPLE__)
#define RECOMP_SETJMP(jb) _setjmp(jb)
#define RECOMP_LONGJMP(jb, v) _longjmp(jb, v)
#else
#define RECOMP_SETJMP(jb) _setjmp(jb)
#define RECOMP_LONGJMP(jb, v) _longjmp(jb, v)
#endif

#ifdef __cplusplus
}
#endif

#endif
