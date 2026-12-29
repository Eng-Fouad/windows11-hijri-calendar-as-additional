// Builds hooks for ARM64: the function's first 16 bytes become a jump.
#pragma once

inline DWORD64 ProgramCounter(const CONTEXT& context) {
    return context.Pc;
}

// Moving an instruction is only safe if it doesn't refer to its own address.
inline bool IsMovable(UINT32 i) {
    return (i & 0x1F000000) != 0x10000000 &&  // ADR, ADRP
           (i & 0x7C000000) != 0x14000000 &&  // B, BL
           (i & 0xFE000000) != 0x54000000 &&  // B.cond
           (i & 0x7C000000) != 0x34000000 &&  // CBZ, CBNZ, TBZ, TBNZ
           (i & 0x3B000000) != 0x18000000 &&  // LDR (literal)
           (i & 0xFE000000) != 0xD6000000;    // BR, BLR, RET
}

inline void WriteJump(BYTE* at, const void* destination) {
    const UINT32 code[] = {0x58000051, 0xD61F0220};  // ldr x17, #8; br x17
    memcpy(at, code, sizeof(code));
    memcpy(at + sizeof(code), &destination, sizeof(destination));
}

inline BYTE* AllocateSlots(const BYTE*, size_t size) {
    return static_cast<BYTE*>(VirtualAlloc(
        nullptr, size, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
}

// Fills in the jump, and a copy of the original start of the function that
// continues with the rest of it.
inline bool PrepareHook(Hook& hook, BYTE* slot) {
    UINT32 code[4];
    memcpy(code, hook.target, sizeof(code));
    for (UINT32 instruction : code) {
        if (!IsMovable(instruction)) {
            return false;
        }
    }
    memcpy(slot, code, sizeof(code));
    WriteJump(slot + 16, hook.target + 16);
    WriteJump(hook.patch, hook.replacement);
    hook.patchSize = 16;
    hook.trampoline = slot;
    return true;
}
