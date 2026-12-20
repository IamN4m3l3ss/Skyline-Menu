// Where every hooked game function arrives. Each hook has a small thunk near the game (hooks.cpp MakeThunk):
//   mov r11, <Slot*>; jmp [sky_hook_entry]
// The game called the function with the Win64 convention; this saves its registers as a host::Regs (loader.h), calls
// sky_hook_dispatch(slot, regs) with the System V one, puts the (maybe changed) registers back and runs the original
// (slot->original, at offset 0 of Slot), or returns regs->rax at once when regs->skip is set.
// Win64 keeps rdi, rsi and xmm6-15 across calls and System V doesn't: all of them are saved here.
    .intel_syntax noprefix
    .text
    .globl sky_hook_entry
    .hidden sky_hook_entry
    .type sky_hook_entry, @function
sky_hook_entry:
    sub rsp, 0x168                  // [rsp] was the return address (rsp = 8 mod 16): now 0 mod 16
    mov [rsp + 0x100], rax
    mov [rsp + 0x108], rcx
    mov [rsp + 0x110], rdx
    mov [rsp + 0x118], r8
    mov [rsp + 0x120], r9
    mov [rsp + 0x128], r10
    mov [rsp + 0x130], r11
    mov [rsp + 0x138], rdi
    mov [rsp + 0x140], rsi
    lea rax, [rsp + 0x168]
    mov [rsp + 0x148], rax          // the caller's rsp
    mov qword ptr [rsp + 0x150], 0  // skip
    mov [rsp + 0x158], r11          // slot
    movaps [rsp + 0x00], xmm0
    movaps [rsp + 0x10], xmm1
    movaps [rsp + 0x20], xmm2
    movaps [rsp + 0x30], xmm3
    movaps [rsp + 0x40], xmm4
    movaps [rsp + 0x50], xmm5
    movaps [rsp + 0x60], xmm6
    movaps [rsp + 0x70], xmm7
    movaps [rsp + 0x80], xmm8
    movaps [rsp + 0x90], xmm9
    movaps [rsp + 0xA0], xmm10
    movaps [rsp + 0xB0], xmm11
    movaps [rsp + 0xC0], xmm12
    movaps [rsp + 0xD0], xmm13
    movaps [rsp + 0xE0], xmm14
    movaps [rsp + 0xF0], xmm15
    mov rdi, r11
    mov rsi, rsp
    call sky_hook_dispatch
    movaps xmm0, [rsp + 0x00]
    movaps xmm1, [rsp + 0x10]
    movaps xmm2, [rsp + 0x20]
    movaps xmm3, [rsp + 0x30]
    movaps xmm4, [rsp + 0x40]
    movaps xmm5, [rsp + 0x50]
    movaps xmm6, [rsp + 0x60]
    movaps xmm7, [rsp + 0x70]
    movaps xmm8, [rsp + 0x80]
    movaps xmm9, [rsp + 0x90]
    movaps xmm10, [rsp + 0xA0]
    movaps xmm11, [rsp + 0xB0]
    movaps xmm12, [rsp + 0xC0]
    movaps xmm13, [rsp + 0xD0]
    movaps xmm14, [rsp + 0xE0]
    movaps xmm15, [rsp + 0xF0]
    mov rcx, [rsp + 0x108]
    mov rdx, [rsp + 0x110]
    mov r8, [rsp + 0x118]
    mov r9, [rsp + 0x120]
    mov r10, [rsp + 0x128]
    mov rdi, [rsp + 0x138]
    mov rsi, [rsp + 0x140]
    mov r11, [rsp + 0x158]
    mov r11, [r11]                  // slot->original
    cmp qword ptr [rsp + 0x150], 0
    mov rax, [rsp + 0x100]
    lea rsp, [rsp + 0x168]          // lea: the flags of the cmp stay
    jne 1f
    jmp r11
1:  ret
    .size sky_hook_entry, . - sky_hook_entry
    .section .note.GNU-stack, "", @progbits
