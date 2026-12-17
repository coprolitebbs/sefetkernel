#!/usr/bin/env python3
"""
MBR + EBR для HDD-образа Sefet OS.

Раскладка сектора 0 (MBR):
  байты 0..445   — загрузочный код boot_hdd.bin (НЕ трогается)
  байты 446..509 — 4 записи разделов по 16 байт
  байты 510..511 — сигнатура 55 AA
    запись 1 — первичный раздел 1: корневая ext2 (внутри раздела, в LBA 1..63
               диска, лежат загрузчики — раздел просто "знает", где корневая ФС)
    запись 2 — extended-контейнер (тип 0x0F), внутри живут логические диски
Extended:
  EBR — сектор по адресу ext_start, формат как у MBR:
    запись 0 — логический диск (старт задаётся ОТНОСИТЕЛЬНО этого EBR)
    запись 1 — следующий EBR (старт относительно начала extended);
               у нас логический диск один, поэтому запись 1 пустая

Использование:
  mkmbr.py <образ> <root_start> <root_count> <ext_start> <logical_rel> <logical_count>

Пример (значения из build.sh):
  mkmbr.py output/hdd_ext2.img 64 131008 131072 32 131008
"""
import struct
import sys

# Типы разделов
T_LINUX = 0x83      # ext2/ext4
T_EXT_LBA = 0x0F    # extended-контейнер (LBA)


def entry(typ: int, start: int, count: int) -> bytes:
    """16-байтная запись раздела. CHS-поля заполнены FE FF FF — при LBA-адресации
    (которую использует Sefet OS и современные инструменты) они не участвуют."""
    b = bytearray(16)
    b[0] = 0x00                    # boot-флаг (загрузка идёт через свой MBR-код)
    b[1:4] = b'\xfe\xff\xff'       # CHS начала
    b[4] = typ
    b[5:8] = b'\xfe\xff\xff'       # CHS конца
    b[8:12] = struct.pack('<I', start)
    b[12:16] = struct.pack('<I', count)
    return bytes(b)


def main() -> int:
    if len(sys.argv) != 7:
        print(__doc__)
        return 1
    img = sys.argv[1]
    root_start, root_count = int(sys.argv[2]), int(sys.argv[3])
    ext_start = int(sys.argv[4])
    logical_rel, logical_count = int(sys.argv[5]), int(sys.argv[6])

    # extended покрывает EBR + отступ до логического диска + сам диск
    ext_count = logical_rel + logical_count

    with open(img, 'r+b') as f:
        # --- MBR: только область записей разделов, загрузочный код цел ---
        f.seek(446)
        table = entry(T_LINUX, root_start, root_count)
        table += entry(T_EXT_LBA, ext_start, ext_count)
        table += bytes(16) + bytes(16)          # записи 3 и 4 пустые
        f.write(table)
        f.seek(510)
        f.write(b'\x55\xaa')

        # --- EBR: первый сектор extended-раздела ---
        f.seek(ext_start * 512)
        ebr = bytearray(512)
        ebr[446:462] = entry(T_LINUX, logical_rel, logical_count)
        # запись 1 пустая: следующих логических дисков нет
        ebr[510:512] = b'\x55\xaa'
        f.write(ebr)

    print("mkmbr: MBR ok")
    print("  part1 (root ext2):  LBA %d..%d" % (root_start, root_start + root_count - 1))
    print("  extended (0x0F):    LBA %d..%d" % (ext_start, ext_start + ext_count - 1))
    print("  EBR at LBA %d" % ext_start)
    print("  logical sda5 (/home): LBA %d..%d" % (
        ext_start + logical_rel, ext_start + logical_rel + logical_count - 1))
    return 0


if __name__ == '__main__':
    sys.exit(main())
