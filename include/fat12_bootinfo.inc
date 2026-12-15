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

;FAT12 filesystem info builder

build_fs_info:
    push edi
    mov edi,FSINFO_ADDR

    mov dword [edi+FS_TYPE],FS_FAT12

    xor eax,eax
    mov ax,[bps]
    mov [edi+FS_BYTES_PER_SECTOR],eax

    xor eax,eax
    mov ax,[spc]
    mov [edi+FS_SECTORS_PER_CLUSTER],eax

    xor eax,eax
    mov ax,[rsvd]
    mov [edi+FS_RESERVED_SECTORS],eax

    xor eax,eax
    mov ax,[nfats]
    mov [edi+FS_FAT_COUNT],eax

    xor eax,eax
    mov ax,[fatsz]
    mov [edi+FS_FAT_SIZE],eax

    xor eax,eax
    mov ax,[root_start]
    mov [edi+FS_ROOT_START],eax

    xor eax,eax
    mov ax,[root_size]
    mov [edi+FS_ROOT_SIZE],eax

    xor eax,eax
    mov ax,[data_start]
    mov [edi+FS_DATA_START],eax

    pop edi

    ret
