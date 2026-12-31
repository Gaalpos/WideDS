"""Tests a built core with the test program, and checks the pictures.
Usage: python test_core.py <coretest program> <core> [kinds of OpenGL, separated by commas] [options of coretest]
"""
import os
import struct
import subprocess
import sys
import tempfile
import zlib

HERE = os.path.dirname(os.path.abspath(__file__))


def load(path):
    b = open(path, 'rb').read()
    i, z, w, h = 8, b'', 0, 0
    while i < len(b):
        n, t = struct.unpack('>I4s', b[i:i + 8])
        if t == b'IHDR':
            w, h = struct.unpack('>II', b[i + 8:i + 16])
        if t == b'IDAT':
            z += b[i + 8:i + 8 + n]
        i += 12 + n
    r, s = zlib.decompress(z), w * 3 + 1
    return w, h, lambda x, y: tuple(r[int(y * h) * s + 1 + int(x * w) * 3:][:3])


def close(a, b):
    return all(abs(x - y) <= 12 for x, y in zip(a, b))


def expected_color():
    """The test program's calculation."""
    m, r4, buf = 0xFFFFFFFF, 1, [0] * 256
    for r5 in range(300000, 0, -1):
        r4 ^= r4 << 13 & m
        r4 ^= r4 >> 17
        r4 ^= r4 << 5 & m
        r4 = r4 + r5 & m
        buf[r5 & 255] = r4 * r5 & m
        t = r4 + buf[r5 & 255 ^ 0x55]
        r4 = (t & m) + 1 + (t >> 32) & m
    c = [r4 >> s & 31 for s in (0, 5, 10)]
    return tuple((v << 3 | v >> 2) for v in c)


def main():
    tool, core = (os.path.abspath(p) for p in sys.argv[1:3])
    kinds = (sys.argv[3] if len(sys.argv) > 3 else 'desktop,es').split(',')
    extra, bad, want = sys.argv[4:], 0, expected_color()

    def check(what, got, ok):
        nonlocal bad
        bad += not ok
        print(f'  {"ok  " if ok else "FAIL"} {what}: {got}')
    with tempfile.TemporaryDirectory() as tmp:
        rom = os.path.join(tmp, 'test.nds')
        subprocess.check_call([sys.executable, os.path.join(HERE, 'make_test_rom.py'), rom])
        for kind in kinds:
            for jit in ('enabled', 'disabled'):
                for aspect in ('16:9', '4:3'):
                    print(f'== {kind}, JIT {jit}, {aspect}', flush=True)
                    r = subprocess.run([tool, core, rom, '--gl', kind, '--out', tmp, '--frames', '330', '--shots', '200,320', '--input', '260-330 A',
                                        '--set', f'wideds_jit={jit}', '--set', f'wideds_aspect={aspect}', '--set', 'wideds_resolution=2',
                                        '--statetest', '--contexttest', *extra], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=300)
                    print(r.stdout.decode(errors='replace'), flush=True)
                    check('exit code', r.returncode, r.returncode == 0)
                    if r.returncode:
                        continue
                    w, h, px = load(os.path.join(tmp, '00200.png'))
                    wide = aspect == '16:9'
                    check('size', (w, h), abs(w / h - (16 / 9 if wide else 4 / 3)) < 0.01)
                    check('middle is red', px(0.5, 0.55), close(px(0.5, 0.55), (255, 0, 0)))
                    check('ground', px(0.5, 0.95), px(0.5, 0.95)[1] > 150 and px(0.5, 0.95)[0] < 30)
                    if wide:
                        check('left side is yellow', px(0.064, 0.65), close(px(0.064, 0.65), (255, 255, 0)))
                        check('right side is magenta', px(0.936, 0.65), close(px(0.936, 0.65), (255, 0, 255)))
                    # the second screen has only one color, so it isn't shown while playing
                    subprocess.run([tool, core, rom, '--gl', kind, '--out', tmp, '--frames', '230', '--shots', '200,230', '--input', '210-240 A',
                                    '--set', f'wideds_jit={jit}', '--set', f'wideds_aspect={aspect}', '--set', 'wideds_second_screen=touch', *extra],
                                   stdout=subprocess.DEVNULL, timeout=300)
                    got = load(os.path.join(tmp, '00200.png'))[2](0.5, 0.5)
                    check(f'calculation, {want} expected', got, close(got, want))
                    got = load(os.path.join(tmp, '00230.png'))[2](0.5, 0.5)
                    check('white while A is held', got, close(got, (255, 255, 255)))
    print('all good' if not bad else f'{bad} checks failed')
    return bad != 0


if __name__ == '__main__':
    sys.exit(main())
