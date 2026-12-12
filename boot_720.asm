 ; Copyright (C) 2012-2026 SEFETOS by Dmitry H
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

BITS 16
ORG 0x7C00

jmp short start
nop

; ---- BPB для 720K ----
OEMLabel          db "MYOS    "
BytesPerSector    dw 512
SectorsPerCluster db 2
ReservedSectors   dw 1
NumberOfFATs      db 2
RootEntries       dw 224
TotalSectors      dw 1440
MediaDescriptor   db 0xF9
SectorsPerFAT     dw 3
SectorsPerTrack   dw 9
Heads             dw 2
HiddenSectors     dd 0
TotalSectorsBig   dd 0

DriveNumber       db 0
Unused            db 0
ExtendedBootSig   db 0x29
VolumeSerial      dd 0x12345678
VolumeLabel       db "MYOS      "
FileSystem        db "FAT12   "

; Макрос отладки — BIOS INT 10h, работает на реальном железе
%macro DEBUG 1
    ;int 10h AH=0E портит AX и BX; BX на всех точках вызова не живой —
    ;сохраняем только AX (экономия байт в boot-секторе)
    push ax
    mov al, %1
    mov ah, 0x0E
    mov bx, 0x0007
    int 0x10
    pop ax
%endmacro

start:
    cli
    xor ax, ax
    mov ds, ax
    mov es, ax
    mov ss, ax
    mov sp, 0x7C00
    ;Номер диска сохраняем ДО sti: после sti обработчик IRQ (BIOS)
    ;может испортить DL (на QEMU — DL=0xFC)
    mov [drive], dl
    sti
    cld

    DEBUG 'S'

    ; --- Форсированный motor-on + spin-up ---
    ; DOR константа: на части чипсетов (в т.ч. CS5530) порт 0x3F2
    ; не читается, и read-modify-write записывает мусор
    mov dx, 0x3F2           ; DOR
    mov al, 0x1C            ; drive 0, RESET# снят, DMA+IRQ разрешены, мотор0
    out dx, al

    ;Ждём раскрутку мотора по тикам BIOS — не зависит от частоты CPU
    mov ax, 10
    call wait_ticks

    ;Сброс контроллера через BIOS (провал не фатален: чтения в disk.inc
    ;сами делают сброс между попытками)
    mov ah, 0x00
    mov dl, [cs:drive]
    int 0x13

    ; ---- Инициализация диска ----
    ;mov ah, 0x00
    ;mov dl, [drive]
    ;int 0x13
    ;jc disk_error
    ;DEBUG 'I'

    ; ---- Чтение FAT (LBA=1, 3 сектора) в 0x9000:0 ----
    mov ax, 0x9000
    mov es, ax
    xor bx, bx
    mov ax, 1
    mov cx, 3
    call disk_read_sectors
    jc disk_error
    DEBUG 'F'

    ; ---- Чтение корневого каталога (LBA=7, 14 секторов) в 0x8000:0 ----
    mov ax, 0x8000
    mov es, ax
    xor bx, bx
    mov ax, 7
    mov cx, 14
    call disk_read_sectors
    jc disk_error
    DEBUG 'R'

    ;РЕД. 33: вытеснение кэша перед поиском (см. шапку)
    call evict_cache

    ; ---- Поиск F12.LD ----
    mov ax, 0x8000
    mov es, ax
    xor bx, bx
    mov cx, 224

.search_loop:
    test cx, cx
    jz .nf

    mov al, [es:bx]
    test al, al
    jz .nf
    cmp al, 0xE5
    jz .next

    push cx
    push si
    push di
    mov si, filename
    mov di, bx
    mov cx, 11
    cld
    repe cmpsb
    pop di
    pop si
    pop cx
    jz found

.next:
    add bx, 32
    dec cx
    jmp .search_loop

.nf:
    DEBUG 'N'
    jmp $

found:
    mov ax, [es:bx + 26]
    mov [cluster], ax
    DEBUG 'X'

    ; ---- Кластер -> LBA: LBA = (cluster - 2) * spc + 21 ----
    mov ax, [cluster]
    sub ax, 2
    mov bx, 2               ; 720K: sectors_per_cluster = 2
    mul bx
    add ax, 21              ; data_start = 1 + 2*3 + 14
    mov [sector], ax

    ; ---- Загрузка F12.LD (32 сектора) в 0x7E00 ----
    xor ax, ax
    mov es, ax
    mov bx, 0x7E00
    mov ax, [sector]
    mov cx, 32              ;точный размер f12ld (16384 байта)
    call disk_read_sectors
    jc disk_error
    DEBUG 'L'
    call evict_cache        ;свежий fetch stage2 (см. шапку)
    DEBUG 'S'

    mov dl, [drive]
    jmp 0x0000:0x7E00

; ---- Подтирание кэша GX1 ----
evict_cache:
    push ax
    push cx
    push si
    push ds
    xor ax, ax
    mov ds, ax
    mov si, 0x1000
    mov cx, 0x2000
    cld
    rep lodsw
    pop ds
    pop si
    pop cx
    pop ax
    ret

disk_error:
    DEBUG 'E'
    jmp $

; ---- Данные ----
drive   db 0
filename db "F12     LD "
cluster dw 0
sector  dw 0
disk_spt   dw 9         ; 720K
disk_heads dw 2

%include "include/disk.inc"

times 510-($-$$) db 0
dw 0xAA55
