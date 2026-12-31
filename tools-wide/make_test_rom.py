"""Makes a tiny DS program for testing WideDS, so no real game is needed.

It draws a 3D scene with a triangle on each side that is only visible in 16:9,
and fills the second screen with a color that is the result of a long
calculation (white while A is held or the screen is touched).
Usage: python make_test_rom.py out.nds
"""
import struct
import sys

BASE = 0x02000000


def fx(v):
    return int(round(v * 4096)) & 0xFFFFFFFF


def vtx(x, y, z):
    x, y, z = (fx(v) & 0xFFFF for v in (x, y, z))
    return [(0x0400048C, x | (y << 16)), (0x0400048C, z)]


def scene():
    w = [(0x04000440, 0)]                                       # projection: 4:3 perspective
    near, far = 0.1, 10.0
    a, b = -(far + near) / (far - near), -2 * far * near / (far - near)
    m = [0.75, 0, 0, 0, 0, 1, 0, 0, 0, 0, a, -1, 0, 0, b, 0]
    w += [(0x04000458, fx(v)) for v in m]
    w += [(0x04000440, 2), (0x04000454, 0)]                     # position: identity
    w += [(0x04000580, 255 << 16 | 191 << 24), (0x040004A4, 0x001F00C0)]

    def tri(color, *points):
        out = [(0x04000500, 0), (0x04000480, color)]
        for p in points:
            out += vtx(*p)
        return out + [(0x04000504, 0)]
    # ground, across the whole wide view
    w += tri(0x02E0, (-4, -2, -2), (4, -2, -2), (4, -1, -2))
    w += tri(0x02E0, (-4, -2, -2), (4, -1, -2), (-4, -1, -2))
    w += tri(0x001F, (-0.8, -0.8, -2), (0.8, -0.8, -2), (0, 1, -2))         # middle: red
    w += tri(0x03FF, (-3.5, -0.8, -2), (-2.8, -0.8, -2), (-3.1, 1, -2))     # left: yellow
    w += tri(0x7C1F, (2.8, -0.8, -2), (3.5, -0.8, -2), (3.1, 1, -2))        # right: magenta
    return w + [(0x04000540, 0)]                                # swap buffers


SETUP = [
    (0x04000304, 0x820F),               # both 2D engines and 3D on, engine A on top
    (0x04000000, 0x00010108),           # engine A: 3D as background 0
    (0x04001000, 0x00010000),           # engine B: just its background color
    (0x04000060, 0),
    (0x04000350, 0x001F7E00),           # sky
    (0x04000354, 0x7FFF),
]


class Asm:
    """Just enough of an ARM assembler."""

    def __init__(self):
        self.code, self.labels, self.fix = [], {}, []

    def __call__(self, *words):
        self.code += words

    def label(self, name):
        self.labels[name] = len(self.code)

    def branch(self, cond, name):
        self.fix.append((len(self.code), 'b', cond, name))
        self.code.append(0)

    def load(self, reg, name):          # ldr reg, [pc, name]
        self.fix.append((len(self.code), 'l', reg, name))
        self.code.append(0)

    def finish(self):
        for at, kind, x, name in self.fix:
            off = (self.labels[name] - at - 2) * 4
            if kind == 'b':
                self.code[at] = x << 28 | 0x0A000000 | (off >> 2 & 0xFFFFFF)
            else:
                self.code[at] = 0xE59F0000 | x << 12 | off
        return self.code


EQ, NE, AL = 0, 1, 14


def arm9():
    a = Asm()
    a(0xE3A0D783)                       # mov sp, #0x020C0000
    a.load(0, 'psetup')
    a.label('setup')
    a(0xE8B00006, 0xE3510000)           # ldmia r0!, {r1, r2}; cmp r1, #0
    a(0x15812000)                       # strne r2, [r1]
    a.branch(NE, 'setup')
    # the calculation: xorshift, multiplications and memory, in a loop
    a(0xE3A04001)                       # mov r4, #1
    a.load(5, 'count')
    a.load(8, 'buffer')
    a.label('calc')
    a(0xE0244684)                       # eor r4, r4, r4, lsl #13
    a(0xE02448A4)                       # eor r4, r4, r4, lsr #17
    a(0xE0244284)                       # eor r4, r4, r4, lsl #5
    a(0xE0844005)                       # add r4, r4, r5
    a(0xE0060594)                       # mul r6, r4, r5
    a(0xE20530FF)                       # and r3, r5, #255
    a(0xE7886103)                       # str r6, [r8, r3, lsl #2]
    a(0xE2233055)                       # eor r3, r3, #0x55
    a(0xE7987103)                       # ldr r7, [r8, r3, lsl #2]
    a(0xE0944007)                       # adds r4, r4, r7
    a(0xE2A44001)                       # adc r4, r4, #1
    a(0xE2555001)                       # subs r5, r5, #1
    a.branch(NE, 'calc')
    a.label('frame')
    a.load(3, 'vcount')
    a.label('wait')
    a(0xE1D310B0, 0xE35100C0)           # ldrh r1, [r3]; cmp r1, #192
    a.branch(NE, 'wait')
    a.label('wait2')
    a(0xE1D310B0, 0xE35100C1)
    a.branch(NE, 'wait2')
    a.load(0, 'pscene')
    a.label('draw')
    a(0xE8B00006, 0xE3510000, 0x15812000)
    a.branch(NE, 'draw')
    a.load(3, 'keys')
    a.load(9, 'palette')
    a(0xE1D310B0, 0xE1A02004)           # ldrh r1, [r3]; mov r2, r4
    a(0xE3110001, 0x03E02000)           # tst r1, #1; mvneq r2, #0
    a(0xE1C920B0)                       # strh r2, [r9]
    a.branch(AL, 'frame')
    a.label('psetup'); a(0)
    a.label('pscene'); a(0)
    a.label('count'); a(300000)
    a.label('buffer'); a(0x02010000)
    a.label('vcount'); a(0x04000006)
    a.label('keys'); a(0x04000130)
    a.label('palette'); a(0x05000400)
    code = a.finish()
    for name, table in (('psetup', SETUP), ('pscene', scene())):
        code[a.labels[name]] = BASE + len(code) * 4
        for addr, value in table:
            code += [addr, value & 0xFFFFFFFF]
        code += [0, 0]
    return struct.pack(f'<{len(code)}I', *code)


def crc16(data):
    c = 0xFFFF
    for b in data:
        c ^= b
        for _ in range(8):
            c = c >> 1 ^ (0xA001 if c & 1 else 0)
    return c


def main(path):
    code9, code7 = arm9(), struct.pack('<I', 0xEAFFFFFE)
    code9 += bytes(-len(code9) % 512)
    off9, off7 = 0x200, 0x200 + len(code9)
    h = bytearray(0x200)
    h[0:16] = b'WIDETEST\0\0\0\0####'
    struct.pack_into('<8I', h, 0x20, off9, BASE, BASE, len(code9), off7, 0x02380000, 0x02380000, 4)
    end = off7 + 512
    struct.pack_into('<II', h, 0x80, end, 0x200)
    struct.pack_into('<H', h, 0x15E, crc16(h[:0x15E]))
    rom = bytes(h) + code9 + code7
    rom += bytes(0x20000 - len(rom))
    with open(path, 'wb') as f:
        f.write(rom)


if __name__ == '__main__':
    main(sys.argv[1])
