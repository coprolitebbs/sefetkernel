#!/usr/bin/env python3
"""
fix_ext2_perms.py — установка прав/владельцев в ext2-образе без монтирования.

Аналог debugfs "sif" для случаев, когда debugfs недоступен (нет libss):
/bin, /usbin — 0755 (владелец root), /config-дерево и данные — 0644.
Нужен, потому что e2tools создаёт файлы с uid/gid запустившего процесса
и без битов выполнения, а sefet OS проверяет права по i_uid/i_gid/i_mode.

Использование: python3 fix_ext2_perms.py <image.ext2>
"""
import struct
import sys

# Каталоги — 0755 (тип 0x4000)
DIRS = [
    "/bin", "/usbin", "/adrv", "/config", "/config/boot", "/config/sekhmet",
    "/config/img", "/config/locales", "/config/drivers",
]
# Файлы — 0755 (тип 0x8000)
EXECS = [
    "kernel", "fb_dr.drv", "block.drv", "usb.drv", "f12_dr.drv", "ext2_dr.drv",
    "hello.bin", "halt.bin", "chorus.bin", "cat.bin", "ls.bin", "free.bin",
    "touch.bin", "rm.bin", "mkdir.bin", "rmdir.bin", "setbg.bin", "thoth.elf",
    "lsusb.elf", "lspci.elf", "arfetch.elf", "df.elf", "arcom.elf", "grinfo.elf",
    "sbconfig.elf", "login.elf", "modplay.elf", "sekhmet.elf",
    "kb_check.bin", "arr_test.elf", "sc_test.elf", "gputest.elf", "mtest.elf",
    "beep.elf", "sine.elf",
]
# Файлы — 0644
DATA = [
    "/config/boot/boot.cfg", "/config/boot/users.cfg", "/config/boot/groups.cfg",
    "/config/sekhmet/config.cfg", "/config/sekhmet/sekhmet.hlp",
    "/config/img/sekhmet.png", "/config/img/ewall.png",
    "/config/locales/en.cfg", "/config/locales/ru.cfg",
    "/config/drivers/sb16.cfg", "/config/drivers/ac97.cfg",
    "/demo.mod", "/fx-poly1.mod", "/track2.mod", "/track3.mod",
]

ROOT_INO = 2


class Ext2:
    def __init__(self, path):
        self.f = open(path, "r+b")
        self.f.seek(1024)
        sb = self.f.read(1024)
        magic = struct.unpack_from("<H", sb, 56)[0]
        if magic != 0xEF53:
            raise SystemExit("not an ext2 image (magic %04x)" % magic)
        self.block_size = 1024 << struct.unpack_from("<I", sb, 24)[0]
        self.inode_size = struct.unpack_from("<H", sb, 88)[0]
        self.inodes_per_group = struct.unpack_from("<I", sb, 32)[0]
        self.blocks_per_group = struct.unpack_from("<I", sb, 32 - 4)  # offset 28
        # group descriptors начинаются с блока 2 при 1К-блоках (после superblock-блока 1)
        gd_block = 2 if self.block_size == 1024 else 1
        self.f.seek(gd_block * self.block_size)
        gd = self.f.read(64 * 32)
        # group desc: bg_block_bitmap(4) bg_inode_bitmap(4) bg_inode_table(4)
        self.inode_tables = []
        for i in range(0, len(gd), 32):
            tbl = struct.unpack_from("<I", gd, i + 8)[0]
            if tbl == 0:
                break
            self.inode_tables.append(tbl)

    def inode_offset(self, ino):
        grp = (ino - 1) // self.inodes_per_group
        idx = (ino - 1) % self.inodes_per_group
        return self.inode_tables[grp] * self.block_size + idx * self.inode_size

    def read_inode(self, ino):
        self.f.seek(self.inode_offset(ino))
        return bytearray(self.f.read(self.inode_size))

    def write_inode(self, ino, data):
        self.f.seek(self.inode_offset(ino))
        self.f.write(data)

    def set_perm(self, ino, mode, uid, gid):
        inode = self.read_inode(ino)
        struct.pack_into("<H", inode, 0, mode)   # i_mode
        struct.pack_into("<H", inode, 2, uid)    # i_uid
        struct.pack_into("<H", inode, 24, gid)   # i_gid
        self.write_inode(ino, inode)

    def dir_entries(self, ino):
        """Словарь имя -> (inode, file_type) для каталога ino (прямые блоки + 12)."""
        inode = self.read_inode(ino)
        entries = {}
        bs = self.block_size
        for ptr_i in range(12):
            blk = struct.unpack_from("<I", inode, 40 + 4 * ptr_i)[0]
            if blk == 0:
                break
            self.f.seek(blk * bs)
            buf = self.f.read(bs)
            off = 0
            while off + 8 <= len(buf):
                # dirent: inode(4) rec_len(2) name_len(1) file_type(1)
                d_ino, rec_len, name_len, ftype = struct.unpack_from("<IHBB", buf, off)
                if rec_len < 8 or off + rec_len > len(buf):
                    break
                if d_ino != 0:
                    name = buf[off + 8: off + 8 + name_len].decode("latin-1")
                    entries[name] = (d_ino, ftype)
                off += rec_len
        return entries

    def lookup(self, path):
        """inode номер по абсолютному пути или None."""
        cur = ROOT_INO
        parts = [p for p in path.split("/") if p]
        for part in parts:
            entries = self.dir_entries(cur)
            if part not in entries:
                return None
            cur = entries[part][0]
        return cur


def main():
    if len(sys.argv) != 2:
        print(__doc__)
        sys.exit(1)
    fs = Ext2(sys.argv[1])

    fixed, missed = 0, []
    for d in DIRS:
        ino = fs.lookup(d)
        if ino is None:
            missed.append(d)
            continue
        fs.set_perm(ino, 0x4000 | 0o755, 0, 0)
        fixed += 1

    for base, names in (("/bin", EXECS), ("/usbin", EXECS)):
        for name in names:
            ino = fs.lookup(base + "/" + name)
            if ino is None:
                continue  # файла нет в этом каталоге — нормально
            fs.set_perm(ino, 0x8000 | 0o755, 0, 0)
            fixed += 1

    for path in DATA:
        ino = fs.lookup(path)
        if ino is None:
            missed.append(path)
            continue
        fs.set_perm(ino, 0x8000 | 0o644, 0, 0)
        fixed += 1

    fs.f.close()
    print("fix_ext2_perms: %d inode(s) updated" % fixed)
    if missed:
        print("not found (ok if intentional): %s" % ", ".join(missed))


if __name__ == "__main__":
    main()
