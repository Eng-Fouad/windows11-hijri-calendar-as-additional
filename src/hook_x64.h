// Builds hooks for x64: the function's first 5 bytes become a jump.
#pragma once

inline DWORD64 ProgramCounter(const CONTEXT& context) {
    return context.Rip;
}

struct Instruction {
    int length;       // 0 if it isn't known to be safe to move.
    int ripRelative;  // Where its RIP-relative offset is, or 0.
};

// Reads one instruction. Only knows those that functions commonly start with,
// and leaves out everything that jumps, calls or returns.
inline Instruction ReadInstruction(const BYTE* code) {
    const BYTE* p = code;
    bool operand16 = false, wide = false;
    while (*p == 0x66 || *p == 0xF2 || *p == 0xF3) {
        operand16 |= *p++ == 0x66;
    }
    if ((*p & 0xF0) == 0x40) {
        wide = (*p++ & 8) != 0;
    }

    const BYTE op = *p++;
    bool modRm = true;
    int immediate = 0;
    if (op == 0x0F) {
        const BYTE op2 = *p++;
        const bool known =
            op2 == 0x10 || op2 == 0x11 || op2 == 0x1E || op2 == 0x1F ||
            op2 == 0x28 || op2 == 0x29 || op2 == 0x57 || op2 == 0x6E ||
            op2 == 0x6F || op2 == 0x7E || op2 == 0x7F || op2 == 0xAF ||
            op2 == 0xB6 || op2 == 0xB7 || op2 == 0xBE || op2 == 0xBF ||
            op2 == 0xEF || (op2 & 0xF0) == 0x40 || (op2 & 0xF0) == 0x90;
        if (!known) {
            return {};
        }
    } else if (op < 0x40 && (op & 7) < 4) {  // ADD, OR, AND, SUB, XOR, CMP...
    } else if (op < 0x40 && (op & 7) < 6) {
        modRm = false;
        immediate = (op & 7) == 4 ? 1 : operand16 ? 2 : 4;
    } else if ((op >= 0x50 && op < 0x60) || op == 0x90) {  // PUSH, POP, NOP
        modRm = false;
    } else if (op == 0x63 || (op >= 0x84 && op <= 0x8B) || op == 0x8D ||
               (op >= 0xD0 && op <= 0xD3)) {  // MOV, LEA, TEST, shifts
    } else if (op == 0x80 || op == 0x83 || op == 0xC0 || op == 0xC1 ||
               op == 0xC6) {
        immediate = 1;
    } else if (op == 0x81 || op == 0xC7) {
        immediate = operand16 ? 2 : 4;
    } else if (op >= 0xB8 && op <= 0xBF) {
        modRm = false;
        immediate = wide ? 8 : operand16 ? 2 : 4;
    } else if (op == 0xF6 || op == 0xF7) {
        if (((*p >> 3) & 7) < 2) {
            immediate = op == 0xF6 ? 1 : operand16 ? 2 : 4;
        }
    } else if (op == 0xFF) {
        const int kind = (*p >> 3) & 7;
        if (kind != 0 && kind != 1 && kind != 6) {  // Not INC, DEC or PUSH.
            return {};
        }
    } else {
        return {};
    }

    int ripRelative = 0;
    if (modRm) {
        const BYTE m = *p++;
        const int mod = m >> 6, rm = m & 7;
        if (mod != 3) {
            int displacement = mod == 1 ? 1 : mod == 2 ? 4 : 0;
            if (rm == 4) {
                const BYTE sib = *p++;
                if (mod == 0 && (sib & 7) == 5) {
                    displacement = 4;
                }
            } else if (mod == 0 && rm == 5) {
                displacement = 4;
                ripRelative = static_cast<int>(p - code);
            }
            p += displacement;
        }
    }
    p += immediate;
    return {static_cast<int>(p - code), ripRelative};
}

inline bool FitsIn32Bits(INT64 value) {
    return value == static_cast<INT32>(value);
}

inline void WriteFarJump(BYTE* at, const void* destination) {
    const BYTE code[] = {0xFF, 0x25, 0, 0, 0, 0};  // jmp [rip]
    memcpy(at, code, sizeof(code));
    memcpy(at + sizeof(code), &destination, sizeof(destination));
}

// The jump in the function reaches at most 2 GB, so this looks for free
// memory close to it.
inline BYTE* AllocateSlots(const BYTE* target, size_t size) {
    constexpr INT64 kStep = 64 * 1024, kReach = 0x40000000;
    const auto start =
        static_cast<INT64>(reinterpret_cast<ULONG_PTR>(target)) & ~(kStep - 1);
    for (INT64 distance = kStep; distance < kReach; distance += kStep) {
        for (INT64 address : {start - distance, start + distance}) {
            if (address < kStep) {
                continue;
            }
            auto at = reinterpret_cast<void*>(address);
            MEMORY_BASIC_INFORMATION info;
            if (!VirtualQuery(at, &info, sizeof(info)) ||
                info.State != MEM_FREE) {
                continue;
            }
            if (void* memory = VirtualAlloc(at, size, MEM_COMMIT | MEM_RESERVE,
                                            PAGE_READWRITE)) {
                return static_cast<BYTE*>(memory);
            }
        }
    }
    return nullptr;
}

// Fills in the jump, and a copy of the original start of the function that
// continues with the rest of it. The slot holds a far jump to the
// replacement, followed by that copy.
inline bool PrepareHook(Hook& hook, BYTE* slot) {
    constexpr int kJumpSize = 5;
    BYTE* copy = slot + 16;
    int size = 0;
    while (size < kJumpSize) {
        const BYTE* source = hook.target + size;
        const Instruction instruction = ReadInstruction(source);
        if (!instruction.length || size + instruction.length > 32) {
            return false;
        }
        memcpy(copy + size, source, instruction.length);
        if (instruction.ripRelative) {
            INT32 offset;
            memcpy(&offset, source + instruction.ripRelative, sizeof(offset));
            const INT64 moved = offset + (source - (copy + size));
            if (!FitsIn32Bits(moved)) {
                return false;
            }
            offset = static_cast<INT32>(moved);
            memcpy(copy + size + instruction.ripRelative, &offset,
                   sizeof(offset));
        }
        size += instruction.length;
    }
    WriteFarJump(copy + size, hook.target + size);
    WriteFarJump(slot, hook.replacement);

    const INT64 distance = slot - (hook.target + kJumpSize);
    if (!FitsIn32Bits(distance)) {
        return false;
    }
    const auto offset = static_cast<INT32>(distance);
    hook.patch[0] = 0xE9;  // jmp
    memcpy(hook.patch + 1, &offset, sizeof(offset));
    hook.patchSize = kJumpSize;
    hook.trampoline = copy;
    return true;
}
