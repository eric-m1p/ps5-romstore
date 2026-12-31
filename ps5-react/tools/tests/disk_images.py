"""Tiny disk images holding one folder tree, laid out as real ones are: enough for Archives.inspect to read.
A tree is {name: None for a file, or a dict for a folder}."""
import struct

GAME = {"eboot.bin": None, "sce_sys": {"icon0.png": None, "param.json": None}}
PS4_GAME = {"eboot.bin": None, "sce_sys": {"param.sfo": None}}
WRAPPED = {"PPSA12345-app": GAME}


def _folders(tree, first):
    """[(number, parent number, {name: (number, is folder)})], numbers from `first` in the order they appear."""
    count, out = [first], []

    def visit(folder, number, parent):
        entries = {}
        out.append((number, parent, entries))
        children = []
        for name, inside in folder.items():
            count[0] += 1
            entries[name] = (count[0], inside is not None)
            if inside is not None: children.append((inside, count[0]))
        for inside, child in children: visit(inside, child, number)
    visit(tree, first, first)
    return out


def ufs2(tree, fragment=4096, superblock=65536, big_endian=False):
    block, image = max(4096, fragment), bytearray(1 << 20)
    table = (superblock + 65536) // fragment
    sb = bytearray(1376)
    for at, value in ((16, table), (48, block), (52, fragment), (184, 64), (188, 1 << 20)): struct.pack_into("<I", sb, at, value)
    struct.pack_into(">I" if big_endian else "<I", sb, 1372, 0x19540119)
    image[superblock:superblock + 1376] = sb
    data = table * fragment + 64 * 256
    data = -(-data // block) * block
    for number, parent, entries in _folders(tree, 2):
        rows = [(".", number, 4), ("..", parent, 4)] + [(name, n, 4 if folder else 8) for name, (n, folder) in entries.items()]
        out = b""
        for i, (name, n, kind) in enumerate(rows):
            size = (8 + len(name) + 1 + 3) & ~3
            if i == len(rows) - 1: size = 512 - len(out)
            out += struct.pack("<IHBB", n, size, kind, len(name)) + name.encode().ljust(size - 8, b"\0")
        node = table * fragment + number * 256
        struct.pack_into("<H", image, node, 0o040555)
        struct.pack_into("<Q", image, node + 16, len(out))
        struct.pack_into("<Q", image, node + 112, data // fragment)
        image[data:data + len(out)] = out
        data += block
    return bytes(image)


def exfat(tree, cluster_shift=3):
    sector, cluster, fat, heap = 512, 512 << cluster_shift, 24, 32
    image = bytearray(1 << 20)
    image[0:11] = b"\xeb\x76\x90EXFAT   "
    for at, value in ((80, fat), (88, heap), (92, 200), (96, 5)): struct.pack_into("<I", image, at, value)
    image[108], image[109], image[510], image[511] = 9, cluster_shift, 0x55, 0xAA
    for number, _, entries in _folders(tree, 5):
        out = struct.pack("<BB", 0x83, 4) + bytes(30)
        for name, (n, folder) in entries.items():
            text = name.encode("utf-16-le"); parts = -(-len(name) // 15)
            out += struct.pack("<BBHH", 0x85, 1 + parts, 0, 0x10 if folder else 0x20) + bytes(26)
            out += struct.pack("<BBBBHHQIIQ", 0xC0, 3 if folder else 1, 0, len(name), 0, 0, cluster, 0, n, cluster)
            for part in range(parts): out += b"\xC1\0" + text[part * 30:part * 30 + 30].ljust(30, b"\0")
        at = heap * sector + (number - 2) * cluster
        image[at:at + len(out)] = out
        struct.pack_into("<I", image, fat * sector + number * 4, 0xFFFFFFFF)
    return bytes(image)


def pfs(tree, version=2, mode=8):
    block = 4096
    image = bytearray(1 << 20)
    struct.pack_into("<QQ", image, 0, version, 20130315)
    struct.pack_into("<H", image, 0x1C, mode)
    struct.pack_into("<I", image, 0x20, block)
    struct.pack_into("<QQQQQ", image, 0x28, 1, 20, 0, 1, 0)
    folders = [(0, 0, {"flat_path_table": (1, False), "uroot": (2, True)})] + _folders(tree, 2)
    for i, (number, parent, entries) in enumerate(folders):
        rows = ([] if not number else [(".", number, 4), ("..", parent, 5)]) + [(name, n, 3 if folder else 2) for name, (n, folder) in entries.items()]
        out = b""
        for name, n, kind in rows:
            size = (16 + len(name) + 1 + 7) & ~7
            out += struct.pack("<IIII", n, kind, len(name), size) + name.encode().ljust(size - 16, b"\0")
        node = block + number * 0xA8
        struct.pack_into("<HHIqq", image, node, 0o040555, 1, 0x10, block, block)
        struct.pack_into("<Iii", image, node + 96, 1, 4 + i, -1)
        image[(4 + i) * block:(4 + i) * block + len(out)] = out
    return bytes(image)


def package(title="CUSA00001", ps5=False):
    header = (b"\x7fCNT" + bytes(60) + f"UP0006-{title}_00-GAME000000000000".encode()).ljust(256, b"\0")
    return header if not ps5 else (b"\x7fFIH" + bytes(0x54) + struct.pack("<Q", 0x200)).ljust(0x200, b"\0") + header
