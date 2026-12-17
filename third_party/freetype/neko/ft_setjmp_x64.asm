; Pixel Neko OS — Pure-integer x86_64 setjmp/longjmp for FreeType 2
; Safe for both Ring 0 (-mgeneral-regs-only) and Ring 3 PIC/PIE.
bits 64
default rel

section .text
global ft_neko_setjmp
global ft_neko_longjmp

; int ft_neko_setjmp(uint64_t env[8])
ft_neko_setjmp:
    mov [rdi + 0],  rbx
    mov [rdi + 8],  rbp
    mov [rdi + 16], r12
    mov [rdi + 24], r13
    mov [rdi + 32], r14
    mov [rdi + 40], r15
    lea rax, [rsp + 8]
    mov [rdi + 48], rax
    mov rax, [rsp]
    mov [rdi + 56], rax
    xor eax, eax
    ret

; void ft_neko_longjmp(uint64_t env[8], int val)
ft_neko_longjmp:
    mov eax, esi
    test eax, eax
    jnz .nonzero
    mov eax, 1
.nonzero:
    mov rbx, [rdi + 0]
    mov rbp, [rdi + 8]
    mov r12, [rdi + 16]
    mov r13, [rdi + 24]
    mov r14, [rdi + 32]
    mov r15, [rdi + 40]
    mov rsp, [rdi + 48]
    jmp qword [rdi + 56]
