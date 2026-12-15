 ; Copyright (C) 2012-2026 SefetOS by Dmitry H
 ;
 ; This program is free software: you can redistribute it and/or modify
 ; it under the terms of the GNU General Public License as published by
 ; the Free Software Foundation, either version 3 of the License, or
 ; (at your option) any later version.
 ;
 ; This program is distributed in the hope that it will be useful,
 ; but WITHOUT ANY WARRANTY; without even the implied warranty of
 ; MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
 ; GNU General Public License for more details.
 ;
 ; You should have received a copy of the GNU General Public License
 ; along with this program. If not, see <https://www.gnu.org/licenses/>.

;Вывод на экран

;Один символ: AL = символ

debug_char:
    ;push ax
    ;push bx
    ;push cx
    ;push dx
    push si
    push di
    push es
    push ds
    pusha
    cmp al, 13
    je .dc_print
    cmp al, 10
    je .dc_print
    cmp al, 0x20
    jb .dc_sub
    cmp al, 0x7E
    jbe .dc_print
.dc_sub:
    mov al, '?'
.dc_print:
    mov ah, 0x0E
    mov bx, 0x0007
    int 0x10
    popa
    pop ds
    pop es
    pop di
    pop si
    ;pop dx
    ;pop cx
    ;pop bx
    ;pop ax
    ret

;Один ниббл: AL = 0..15
debug_nibble:
    and al, 0x0F
    cmp al, 10
    jb .digit
    add al, 'A' - 10
    jmp .out
.digit:
    add al, '0'
.out:
    jmp debug_char

;Байт: AL
debug_hex_byte:
    push ax
    mov ah, al
    shr al, 4
    call debug_nibble
    mov al, ah
    call debug_nibble
    pop ax
    ret


print_char:
    push ax
    push bx
    mov bx, 0x0007
    mov ah, 0x0E
    int 0x10
    pop bx
    pop ax

    ret

print_string:
    push ax
    push si

.loop:
    lodsb
    test al, al
    jz .done
    call print_char
    jmp .loop

.done:
    pop si
    pop ax

    ret




;Вывод слова в hex (AX) через порт 0xE9 (сохраняет все регистры)
debug_hex_word:
    push ax
    mov al, ah
    call debug_hex_byte
    pop ax
    call debug_hex_byte
    ret



;newline
newline:
    push ax
    mov al, 13
    call debug_char
    mov al, 10
    call debug_char
    pop ax
    ret

;Вывод символа AL на экран (BIOS Teletype)
screen_print_char:
    push ax
    push bx
    push cx
    push dx
    push si
    push di
    push es
    push ds
    mov ah, 0x0E
    mov bx, 0x0007
    int 0x10
    pop ds
    pop es
    pop di
    pop si
    pop dx
    pop cx
    pop bx
    pop ax
    ret

;Вывод ниббла (4 бита) AL на экран в HEX
screen_hex_nibble:
    push ax
    and al, 0x0F
    add al, '0'
    cmp al, '9'
    jle .sh_print
    add al, 7         ; 'A'-'F'
.sh_print:
    call screen_print_char
    pop ax
    ret

;Вывод байта AL на экран в HEX
screen_hex_byte:
    push ax
    push bx           ;+++ BL временный: BX у вызывателей — указатель
    mov bl, al        ;Сохраняем байт в BL

    shr al, 4         ;Старший ниббл
    call screen_hex_nibble

    mov al, bl        ;Младший ниббл
    call screen_hex_nibble

    pop bx
    pop ax
    ret

;Вывод слова AX на экран в HEX
screen_hex_word:
    push ax
    xchg al, ah       ; Старший байт первый
    call screen_hex_byte
    pop ax
    call screen_hex_byte
    ret

