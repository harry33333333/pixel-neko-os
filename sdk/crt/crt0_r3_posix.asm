; Pixel Neko OS - Ring 3 PXE C/C++ Runtime Entry for PXE_RUNTIME=posix (crt0_r3_posix)
;
; Unlike the classic crt0_r3, this entry calls picolibc's exit() so that
; .fini_array destructors (including the tinystdio stdout flush) and
; atexit/__cxa_atexit handlers run before pxe_exit().  It also publishes the
; kernel-provided envp in picolibc's `environ`.
[bits 64]
default rel

extern main
extern exit
extern environ
extern __init_array_start
extern __init_array_end

global _start

section .text
_start:
    xor ebp, ebp
    mov r12d, [rsp]         ; argc (callee-saved across constructors)
    lea r13, [rsp + 8]      ; argv

    ; envp = argv + (argc + 1) * 8
    lea rax, [r13 + 8]
    mov ecx, r12d
    lea rax, [rax + rcx * 8]
    mov [rel environ], rax

    and rsp, -16            ; align stack per System V AMD64 ABI

    ; Run .init_array constructors (C++ / third-party static initializers)
    lea rbx, [rel __init_array_start]
    lea r14, [rel __init_array_end]
.init_loop:
    cmp rbx, r14
    jae .init_done
    mov rax, [rbx]
    test rax, rax
    jz .init_next
    call rax
.init_next:
    add rbx, 8
    jmp .init_loop
.init_done:
    mov edi, r12d
    mov rsi, r13
    call main
    mov edi, eax
    call exit               ; flushes stdio, runs .fini_array, then _exit()
.hang:
    pause
    jmp .hang
