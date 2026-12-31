"""Crafted PS4 fake packages for tools/test_fake_package.py: an encrypted, signed outer image around a compressed
inner one, as the real ones are, written from the format alone. Encryption goes through OpenSSL's libcrypto."""
import ctypes
import hashlib
import hmac
import struct
import zlib

CONTENT_ID = "IV0000-TEST00001_00-CRAFTEDPACKAGE00"


def _tree_nodes(tree):
    """Inodes in order for {name: bytes, or a dict for a folder}: [(is folder, data or children)], root first."""
    nodes = []

    def add(value):
        number = len(nodes)
        nodes.append(None)
        nodes[number] = (True, {name: add(inside) for name, inside in value.items()}, None) if isinstance(value, dict) else (False, value, None)
        return number
    add(tree)
    return nodes


def pfs(tree, block, signed=False, seed=None, scatter=False, compressed_flag=False):
    """An image of `tree` under uroot. `scatter` leaves a gap after every block of a file, so each needs its pointer."""
    stride, size = (36, 0x2C8) if signed else (4, 0xA8)
    nodes = [(True, {"uroot": 1}, None)]
    nodes += [(folder, {n: i + 1 for n, i in data.items()} if folder else data, None) for folder, data, _ in _tree_nodes(tree)]
    table_blocks = -(-len(nodes) // (block // size))
    blocks = {}
    next_block = 1 + table_blocks

    def place(data, spread):
        nonlocal next_block
        out = []
        for at in range(0, max(1, len(data)), block):
            blocks[next_block] = data[at:at + block]
            out.append(next_block)
            next_block += 2 if spread else 1
        return out
    table = bytearray(table_blocks * block)
    for number, (folder, data, _) in enumerate(nodes):
        if folder:
            rows = [(".", number, 4), ("..", number, 5)] if number else []
            rows += [(name, child, 3 if nodes[child][0] else 2) for name, child in data.items()]
            chunks, current = [], b""
            for name, child, kind in rows:
                length = (16 + len(name.encode()) + 1 + 7) & ~7
                if len(current) + length > block: chunks.append(current.ljust(block, b"\0")); current = b""
                current += struct.pack("<IIII", child, kind, len(name.encode()), length) + name.encode().ljust(length - 16, b"\0")
            body = b"".join(chunks) + current.ljust(block, b"\0")
        else: body = data
        spread = scatter and not folder
        where = place(body, spread)
        node = bytearray(size)
        struct.pack_into("<HHIqq", node, 0, (0o040555 if folder else 0o100555), 1, 0x10 | (compressed_flag and not folder), len(body), len(body))
        struct.pack_into("<I", node, 96, len(where))
        slots = [0] * 17
        if spread and len(where) > 1:
            slots[:12] = (where[:12] + [0] * 12)[:12]
            each, rest = block // stride, where[12:]

            def link(numbers):
                return place(b"".join(bytes(stride - 4) + struct.pack("<I", n) for n in numbers), False)[0]
            if rest: slots[12] = link(rest[:each])
            if rest[each:]: slots[13] = link([link(rest[i:i + each]) for i in range(each, len(rest), each)])
        else: slots[:2] = [where[0], 0xFFFFFFFF]
        for i, slot in enumerate(slots): struct.pack_into("<I", node, 100 + i * stride + stride - 4, slot)
        at = number // (block // size) * block + number % (block // size) * size
        table[at:at + size] = node
    image = bytearray(next_block * block)
    struct.pack_into("<QQ", image, 0, 1, 20130315)
    struct.pack_into("<H", image, 0x1C, 8 | signed | (4 if seed else 0))
    struct.pack_into("<I", image, 0x20, block)
    struct.pack_into("<QQQQQ", image, 0x28, 1, len(nodes), next_block, table_blocks, 0)
    if seed: image[0x370:0x380] = seed
    image[block:block + len(table)] = table
    for number, data in blocks.items(): image[number * block:number * block + len(data)] = data
    return bytes(image)


def pfsc(data, block=0x10000, level=6):
    """`data` in blocks: zeros marked empty, what shrinks deflated, the rest stored."""
    data = data.ljust(-(-len(data) // block) * block, b"\0")
    count = len(data) // block
    start = -(-(0x400 + 8 * (count + 1)) // block) * block
    offsets, body = [start], []
    for i in range(count):
        plain = data[i * block:(i + 1) * block]
        packed = plain if not level else zlib.compress(plain, level)
        # The span of an empty block is longer than a block, with nothing in it worth reading.
        packed = bytes(block + 16) if level and not any(plain) else plain if len(packed) >= block else packed
        body.append(packed)
        offsets.append(offsets[-1] + len(packed))
    head = struct.pack("<4sIIIqqQq", b"PFSC", 0, 6, block, block, 0x400, start, len(data))
    return (head.ljust(0x400, b"\0") + struct.pack(f"<{count + 1}q", *offsets)).ljust(start, b"\0") + b"".join(body)


def _xts(libcrypto, key, data, first):
    lib = ctypes.CDLL(libcrypto)
    lib.EVP_CIPHER_CTX_new.restype = lib.EVP_aes_128_xts.restype = ctypes.c_void_p
    context = ctypes.c_void_p(lib.EVP_CIPHER_CTX_new())
    lib.EVP_EncryptInit_ex(context, ctypes.c_void_p(lib.EVP_aes_128_xts()), None, key, None)
    out, buffer, length = bytearray(data), ctypes.create_string_buffer(0x1000), ctypes.c_int()
    for at in range(first, len(data), 0x1000):
        lib.EVP_EncryptInit_ex(context, None, None, None, struct.pack("<QQ", at // 0x1000, 0))
        lib.EVP_EncryptUpdate(context, buffer, ctypes.byref(length), bytes(data[at:at + 0x1000]), 0x1000)
        out[at:at + 0x1000] = buffer.raw
    lib.EVP_CIPHER_CTX_free(context)
    return bytes(out)


def package(libcrypto, tree, entries, passcode="0" * 32, newer=False, compress=True, level=6, outer_block=0x1000, inner_block=0x1000,
            encrypted_entry=None, inner_flag=False):
    inner = pfs(tree, inner_block, compressed_flag=inner_flag)
    seed = bytes(range(16))
    outer = pfs({"pfs_image.dat": pfsc(inner, level=level) if compress else inner}, outer_block, signed=True, seed=seed, scatter=True)
    key = hashlib.sha256(hashlib.sha256(struct.pack(">I", 1)).digest() + hashlib.sha256(CONTENT_ID.encode().ljust(48, b"\0")).digest()
                         + passcode.encode()).digest()
    if newer: key = hmac.new(key, seed, hashlib.sha256).digest()
    both = hmac.new(key, struct.pack("<I", 1) + seed, hashlib.sha256).digest()
    outer = _xts(libcrypto, both[16:] + both[:16], outer, outer_block)
    names, rows, body = b"\0", [], b""
    for name, (number, data) in entries.items():
        rows.append((number, len(names), 0x80000000 if name == encrypted_entry else 0, data))
        names += name.encode() + b"\0"
    rows.insert(0, (0x200, 0, 0, names))
    table_at, body_at = 0x1000, 0x1000 + 32 * len(rows)
    table = b""
    for number, name_at, flags, data in rows:
        table += struct.pack(">IIIIIIQ", number, name_at, flags, 0, body_at + len(body), len(data), 0)
        body += data
    head = bytearray(0x1000)
    head[:4] = b"\x7fCNT"
    struct.pack_into(">I", head, 0x10, len(rows))
    struct.pack_into(">I", head, 0x18, table_at)
    head[0x40:0x40 + 36] = CONTENT_ID.encode()
    image_at = -(-(body_at + len(body)) // 0x1000) * 0x1000
    struct.pack_into(">QQQ", head, 0x408, 0x8000000000000000 | newer << 61, image_at, len(outer))
    return (bytes(head) + table + body).ljust(image_at, b"\0") + outer
