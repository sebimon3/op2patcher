EXTERN DrawArmedLines:PROC
EXTERN DrawArmedTexture:PROC
EXTERN DrawUnarmedExport:PROC
PUBLIC ArmedLinesEntry
PUBLIC ArmedTextureEntry
PUBLIC UnarmedExportEntry

.code
ArmedLinesEntry PROC FRAME
    sub rsp, 38h
    .allocstack 38h
    .endprolog
    mov r10, [rsp + 38h]
    mov [rsp + 20h], r10
    lea r10, [rsp + 40h]
    mov [rsp + 28h], r10
    call DrawArmedLines
    add rsp, 38h
    ret
ArmedLinesEntry ENDP

IndexedDrawEntry MACRO name, callback
name PROC FRAME
    sub rsp, 58h
    .allocstack 58h
    .endprolog
    mov r10d, dword ptr [rsp + 80h]
    mov dword ptr [rsp + 20h], r10d
    mov r10d, dword ptr [rsp + 88h]
    mov dword ptr [rsp + 28h], r10d
    mov r10d, dword ptr [rsp + 90h]
    mov dword ptr [rsp + 30h], r10d
    mov r10, [rsp + 58h]
    mov [rsp + 38h], r10
    lea r10, [rsp + 60h]
    mov [rsp + 40h], r10
    call callback
    add rsp, 58h
    ret
name ENDP
ENDM

IndexedDrawEntry ArmedTextureEntry, DrawArmedTexture
IndexedDrawEntry UnarmedExportEntry, DrawUnarmedExport
END
