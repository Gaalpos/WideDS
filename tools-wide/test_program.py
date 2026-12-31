"""Tests the Windows program with the test ROM, and checks the pictures.
Usage: python test_program.py <WideDS.exe> [--window]
--window also opens it like a player would, without sound, for a few seconds
"""
import os
import subprocess
import sys
import tempfile

from test_core import HERE, close, load


def main():
    failed = 0

    def check(what, got, ok):
        nonlocal failed
        failed += not ok
        print(f'  {"ok  " if ok else "FAIL"} {what}: {got}', flush=True)

    with tempfile.TemporaryDirectory() as tmp:
        rom, data = os.path.join(tmp, 'test.nds'), os.path.join(tmp, 'data')
        subprocess.check_call([sys.executable, os.path.join(HERE, 'make_test_rom.py'), rom])

        def run(*options):
            r = subprocess.run([os.path.abspath(sys.argv[1]), rom, '--mute', '--data', data, *options],
                               stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=300)
            print(r.stdout.decode(errors='replace').strip(), flush=True)
            return r.returncode

        code = run('--headless', '--frames', '200', '--shots', '200', '--out', tmp, '--scale', '2', '--size', '1280x720')
        check('exit code', code, code == 0)
        if not code:
            w, h, px = load(os.path.join(tmp, '00200.png'))
            check('size', (w, h), (w, h) == (1280, 720))
            for what, x, y, want in (('middle is red', 0.5, 0.55, (255, 0, 0)), ('left side is yellow', 0.064, 0.65, (255, 255, 0)),
                                     ('right side is magenta', 0.936, 0.65, (255, 0, 255))):
                check(what, px(x, y), close(px(x, y), want))
        if '--window' in sys.argv:
            code = run('--seconds', '4')
            check('exit code with a window', code, code == 0)
            check('makes its data folder', data, os.path.isdir(data))
    print('all good' if not failed else f'{failed} checks failed')
    return failed != 0


if __name__ == '__main__':
    sys.exit(main())
