EXTERN ObserveSourceMeshTest:PROC
PUBLIC SourceMeshClearanceEntry
PUBLIC SourceMeshStepEntry

.code

; The verified mesh query saves its CDB::RESULT pointer in the caller frame.
; Forward the five native arguments plus that pointer, the character and the
; probe kind. The original return address stays in place on both stacks.
mesh_entry MACRO entry, resultSlot, probe
entry PROC FRAME
    sub rsp, 48h
    .allocstack 48h
    .endprolog
    mov eax, DWORD PTR [rsp+70h]
    mov DWORD PTR [rsp+20h], eax
    mov rax, QWORD PTR [rsp+resultSlot+50h]
    mov QWORD PTR [rsp+28h], rax
    mov rax, QWORD PTR [rsp+390h]
    mov QWORD PTR [rsp+30h], rax
    mov DWORD PTR [rsp+38h], probe
    call ObserveSourceMeshTest
    add rsp, 48h
    ret
entry ENDP
ENDM

mesh_entry SourceMeshClearanceEntry, 78h, 1
mesh_entry SourceMeshStepEntry, 80h, 2
END
