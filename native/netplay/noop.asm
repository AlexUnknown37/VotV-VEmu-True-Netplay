.CODE
PUBLIC folder_sync_noop
folder_sync_noop PROC
    xor eax, eax
    xorps xmm0, xmm0
    ret
folder_sync_noop ENDP
END
