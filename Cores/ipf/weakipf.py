#!/usr/bin/env python3
"""Makes a copy of an IPF with weak bits, to test readers on: none of the library's Atari ST disks has any.

  weakipf.py in.ipf out.ipf

In the first track that has one, 32 bytes in the middle of the first long data element become weak bits, the way a
fuzzy-bit protection is stored. That sector then has a bad CRC and reads differently on every revolution; the rest
of the track is untouched. Check the result with sttest.sh or ipftest.sh.
"""
import struct, sys, zlib

src, dst = sys.argv[1], sys.argv[2]
b = bytearray(open(src, 'rb').read())

def put_crc(pos, size):
    b[pos + 8:pos + 12] = bytes(4)
    b[pos + 8:pos + 12] = struct.pack('>I', zlib.crc32(b[pos:pos + size]))

block_counts = {}  # data key -> blocks in that track
pos = 0
while pos < len(b):
    tag, size = bytes(b[pos:pos + 4]), struct.unpack('>I', b[pos + 4:pos + 8])[0]
    if tag == b'IMGE':
        block_counts[struct.unpack('>I', b[pos + 64:pos + 68])[0]] = struct.unpack('>I', b[pos + 52:pos + 56])[0]
    if tag != b'DATA':
        pos += size
        continue
    extra, key = struct.unpack('>I', b[pos + 12:pos + 16])[0], struct.unpack('>I', b[pos + 24:pos + 28])[0]
    data = pos + 28
    for block in range(block_counts.get(key, 0)):
        p = data + struct.unpack('>I', b[data + 32 * block + 28:data + 32 * block + 32])[0]
        while b[p] & 0x1f:  # elements of the block's data stream, up to its end mark
            width, kind = b[p] >> 5, b[p] & 0x1f
            count = int.from_bytes(b[p + 1:p + 1 + width], 'big')
            payload = p + 1 + width
            flags = struct.unpack('>I', b[data + 32 * block + 20:data + 32 * block + 24])[0]
            if kind == 2 and count >= 256 and not flags & 4:  # 256 data bytes or more, sized in bytes
                first, weak = count // 2, 32
                new = (bytes([2 << 5 | 2]) + first.to_bytes(2, 'big') + b[payload:payload + first]
                       + bytes([1 << 5 | 5, weak])
                       + bytes([2 << 5 | 2]) + (count - first - weak).to_bytes(2, 'big') + b[payload + first + weak:payload + count])
                cut = (payload + count - p) - len(new)
                b[p:payload + count] = new
                for i in range(block_counts[key]):  # descriptions after the cut moved up
                    for field in (8, 28):
                        at = data + 32 * i + field
                        offset = struct.unpack('>I', b[at:at + 4])[0]
                        if data + offset > p:
                            b[at:at + 4] = struct.pack('>I', offset - cut)
                extra -= cut
                b[pos + 12:pos + 16] = struct.pack('>I', extra)
                b[pos + 20:pos + 24] = struct.pack('>I', zlib.crc32(b[data:data + extra]))
                put_crc(pos, 28)
                open(dst, 'wb').write(b)
                print(f'weak bits in the track with data key {key}, block {block}')
                sys.exit(0)
            p = payload + (count if kind in (1, 2, 3, 4) else 0)
    pos += size + extra
sys.exit('no long data element found')
