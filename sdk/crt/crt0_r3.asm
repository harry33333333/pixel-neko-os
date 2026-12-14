; Pixel Neko OS - Ring 3 PXE C Runtime Entry (crt0_r3)
[bits 64]
default rel

extern main
extern pxe_exit
extern __init_array_start
extern __init_array_end

global _start

section .text
_start:
    xor ebp, ebp
    mov r12d, [rsp]         ; argc (callee-saved across constructors)
    lea r13, [rsp + 8]      ; argv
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
    call pxe_exit
.hang:
    pause
    jmp .hang
