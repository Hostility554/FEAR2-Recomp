// Minimal setjmp/longjmp for the headless Windows debug harness
// (platform/headless): see recomp/seh.h for why neither the UCRT's
// SEH-integrated setjmp nor GCC's __builtin_setjmp/__builtin_longjmp work
// called from the lifted code's machine-generated function shape. Real
// functions, not inline asm: the whole point is to control every
// instruction from function entry with no C-compiler-generated prologue in
// the way, which a macro expanding inline into the caller cannot guarantee.
// jb[0]=rsp, jb[1]=rbp, jb[2]=return address, matching RecompJmpBuf in
// recomp/seh.h. Microsoft x64 calling convention: first arg in rcx.
// x64 Windows requires every function to have unwind metadata (.pdata): one
// missing it here was exactly this bug (a hang observed as an infinite
// RtlVirtualUnwind2/KiUserExceptionDispatcher loop on the guest thread, not
// a crash -- the OS stack walker that needed to unwind through this
// function, for some unrelated fault elsewhere, could never make progress).
// .seh_endprologue immediately after entry: neither function has one (no
// push, no stack allocation), so there is nothing to describe beyond that.
    .text
    .globl recomp_win_setjmp
    .def recomp_win_setjmp; .scl 2; .type 32; .endef
    .seh_proc recomp_win_setjmp
recomp_win_setjmp:
    .seh_endprologue
    movq    (%rsp), %rax       // our own return address: the caller's next instruction
    movq    %rax, 16(%rcx)
    leaq    8(%rsp), %rax      // caller's rsp at the call site (before the call pushed a return address)
    movq    %rax, 0(%rcx)
    movq    %rbp, 8(%rcx)      // still the caller's rbp: we never set up our own frame
    xorl    %eax, %eax
    ret
    .seh_endproc

    .globl recomp_win_longjmp
    .def recomp_win_longjmp; .scl 2; .type 32; .endef
    .seh_proc recomp_win_longjmp
recomp_win_longjmp:
    .seh_endprologue
    movq    0(%rcx), %rsp
    movq    8(%rcx), %rbp
    movl    $1, %eax           // every caller in this codebase passes v=1
    jmpq    *16(%rcx)
    .seh_endproc
