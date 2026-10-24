# 0 "/home/pravesh/dynamorio/core/drlibc/drlibc_xarch.asm"
# 0 "<built-in>"
# 0 "<command-line>"
# 1 "/usr/include/stdc-predef.h" 1 3 4
# 0 "<command-line>" 2
# 1 "/home/pravesh/dynamorio/core/drlibc/drlibc_xarch.asm"
# 37 "/home/pravesh/dynamorio/core/drlibc/drlibc_xarch.asm"
# 1 "/home/pravesh/dynamorio/core/drlibc/../arch/asm_defines.asm" 1
# 42 "/home/pravesh/dynamorio/core/drlibc/../arch/asm_defines.asm"
# 1 "/home/pravesh/dynamorio/configure.h" 1
# 43 "/home/pravesh/dynamorio/core/drlibc/../arch/asm_defines.asm" 2
# 38 "/home/pravesh/dynamorio/core/drlibc/drlibc_xarch.asm" 2
.text


# 52 "/home/pravesh/dynamorio/core/drlibc/drlibc_xarch.asm"
        .align 0 
.global unexpected_return 
.hidden unexpected_return 
.type unexpected_return, %function
unexpected_return:
        
 mov rdx, 0x0 
 mov rsi, 0x0 
 mov rdi, 0x0 
 call d_r_internal_error 





        jmp unexpected_return
       


