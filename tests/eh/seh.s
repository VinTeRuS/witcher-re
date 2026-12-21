# SEH frames laid out as MSVC 8 emits them (clang's __try uses another prologue, which the game does not have):
# run_seh3 through _except_handler3, run_seh4 through a local _except_handler4 -> _except_handler4_common. Both:
# callee __finally (1), own __finally (3), filter, __except (2): order 132. Return 0 on success.
.intel_syntax noprefix
.text

.macro raise
    push 0
    push 0
    push 0
    push 0xe0000001
    call dword ptr [__imp__RaiseException@16]
.endm
.macro note digit
    mov eax, dword ptr [_order]
    imul eax, eax, 10
    add eax, \digit
    mov dword ptr [_order], eax
.endm

# prologue: level -1 (EH3) or -2 (EH4, cookie-xored table)
.macro frame none, table, handler
    push ebp
    mov ebp, esp
    push \none
    .byte 0x68
    .long \table
    .byte 0x68
    .long \handler
    mov eax, dword ptr fs:[0]
    push eax
.if \none == -2
    lea eax, [ebp-16]           # /GS form (VC 8): `lea` right before the install
    mov dword ptr fs:[0], eax
.else
    mov dword ptr fs:[0], esp   # the old form
.endif
    sub esp, 8
    push ebx
    push esi
    push edi
.if \none == -2
    mov eax, dword ptr [_cookie]
    xor dword ptr [ebp-8], eax
.endif
    mov dword ptr [ebp-24], esp
.endm
.macro leave_frame
    mov ecx, dword ptr [ebp-16]
    mov dword ptr fs:[0], ecx
    pop edi
    pop esi
    pop ebx
    mov esp, ebp
    pop ebp
    ret
.endm

.macro variant n, none, handler
callee\n:
    frame \none, callee_table\n, \handler
    mov dword ptr [ebp-4], 0
    raise
    leave_frame
callee_finally\n:
    note 1
    ret

.globl _run_seh\n
_run_seh\n:
    mov dword ptr [_order], 0
    frame \none, table\n, \handler
    mov dword ptr [ebp-4], 0
    mov dword ptr [ebp-4], 1
    call callee\n
    mov dword ptr [_order], 99
    jmp done\n
filter\n:
    mov eax, dword ptr [ebp-20]
    mov eax, dword ptr [eax]
    cmp dword ptr [eax], 0xe0000001
    mov eax, 0
    sete al
    ret
finally\n:
    note 3
    ret
except\n:
    mov esp, dword ptr [ebp-24]
    note 2
done\n:
    mov dword ptr [ebp-4], \none
    xor eax, eax
    cmp dword ptr [_order], 132
    setne al
    leave_frame
.endm

variant 3, -1, __except_handler3
variant 4, -2, handler4

handler4:
    push dword ptr [esp+16]
    push dword ptr [esp+16]
    push dword ptr [esp+16]
    push dword ptr [esp+16]
    .byte 0x68
    .long check_cookie
    .byte 0x68
    .long _cookie
    call __except_handler4_common
    add esp, 24
    ret
check_cookie:
    ret

.data
_order: .long 0
_cookie: .long 0x5a5a1234
callee_table3: .long -1, 0, callee_finally3
table3: .long -1, filter3, except3, 0, 0, finally3
callee_table4: .long -2, 0, -2, 0, -2, 0, callee_finally4
table4: .long -2, 0, -2, 0, -2, filter4, except4, 0, 0, finally4
