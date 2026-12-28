/* setjmp.S — x86_64 setjmp/longjmp for axiomeOS userspace.
 *
 * Saves/restores the callee-saved registers (rbx, rbp, r12-r15), rsp,
 * and the return address (rip).  Follows the System V AMD64 ABI.
 *
 * jmp_buf layout (offsets in bytes from env):
 *   [0]   rbx
 *   [8]   rbp
 *   [16]  r12
 *   [24]  r13
 *   [32]  r14
 *   [40]  r15
 *   [48]  rsp (points to return address pushed by 'call setjmp')
 *   [56]  rip (saved return address from setjmp call site)
 *
 * setjmp(jmp_buf env) — env decays to long*. Returns 0 on initial call,
 * non-zero (val) when entered via longjmp.
 * longjmp(jmp_buf env, int val) — never returns; jumps back to setjmp.
 */

.intel_syntax noprefix
.section .text

/* int setjmp(jmp_buf env) */
.global setjmp
.type setjmp, @function
setjmp:
    /* Save callee-saved registers. */
    mov [rdi + 0],  rbx
    mov [rdi + 8],  rbp
    mov [rdi + 16], r12
    mov [rdi + 24], r13
    mov [rdi + 32], r14
    mov [rdi + 40], r15
    /* Save stack pointer (points to return address pushed by call setjmp). */
    mov [rdi + 48], rsp
    /* Save return address (top of stack). */
    mov rax, [rsp]
    mov [rdi + 56], rax
    /* Return 0 for the initial setjmp call. */
    xor eax, eax
    ret

/* void longjmp(jmp_buf env, int val) — never returns. */
.global longjmp
.type longjmp, @function
longjmp:
    /* Restore callee-saved registers. */
    mov rbx, [rdi + 0]
    mov rbp, [rdi + 8]
    mov r12, [rdi + 16]
    mov r13, [rdi + 24]
    mov r14, [rdi + 32]
    mov r15, [rdi + 40]
    /* Restore stack pointer and skip past the call-return address,
       so the stack matches the state after a normal ret from setjmp. */
    mov rsp, [rdi + 48]
    add rsp, 8
    /* RCX = target RIP (the setjmp call site). */
    mov rcx, [rdi + 56]
    /* EAX = return value passed to longjmp. */
    mov eax, esi
    /* Jump to the setjmp return site. setjmp will return val. */
    jmp rcx

.size setjmp, . - setjmp
.size longjmp, . - longjmp
