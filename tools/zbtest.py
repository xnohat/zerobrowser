#!/usr/bin/env python3
"""Off-screen test driver for zerobrowser.

  zbtest.py shot OUT.png            convert the fake framebuffer to PNG
  zbtest.py keys 'text' ...         send keys; tokens: <enter> <esc> <tab> <bs> <up> <down>
                                    <left> <right> <space> <S-x> (shift) <A-x> (alt) <F1>, plain text otherwise

Run the browser with ZB_FB=/tmp/zbfb ZB_INPUT=/tmp/zbin (a FIFO).
"""
import struct, sys, time, os

FB = os.environ.get('ZB_FB', '/tmp/zbfb')
INP = os.environ.get('ZB_INPUT', '/tmp/zbin')

KEY = {'esc': 1, 'bs': 14, 'tab': 15, 'enter': 28, 'space': 57, 'up': 103, 'down': 108, 'left': 105,
       'right': 106, 'home': 102, 'end': 107, 'pgup': 104, 'pgdn': 109, 'del': 111, 'help': 138,
       'shift': 42, 'ctrl': 29, 'alt': 56}
for i in range(10):
    KEY['F%d' % (i + 1)] = 59 + i
LETTERS = {c: code for code, c in zip(
    [16, 17, 18, 19, 20, 21, 22, 23, 24, 25, 30, 31, 32, 33, 34, 35, 36, 37, 38, 44, 45, 46, 47, 48, 49, 50],
    'qwertyuiopasdfghjklzxcvbnm')}
DIG = {'1': 2, '2': 3, '3': 4, '4': 5, '5': 6, '6': 7, '7': 8, '8': 9, '9': 10, '0': 11}
SYM = {'!': 26, '@': 27, '#': 39, '$': 40, '%': 41, '^': 43, '&': 51, '*': 52, '(': 53, ')': 94, '~': 55,
       '`': 69, '_': 70, '-': 71, '+': 72, '=': 73, '[': 74, ']': 75, '{': 76, '}': 77, ';': 79, ':': 80,
       "'": 81, '"': 82, '<': 83, '>': 85, '\\': 86, '|': 89, ',': 90, '.': 91, '/': 92, '?': 93}


def ev(f, code, val):
    t = time.time()
    f.write(struct.pack('llHHi', int(t), int((t % 1) * 1e6), 1, code, val))
    f.write(struct.pack('llHHi', int(t), int((t % 1) * 1e6), 0, 0, 0))


def tap(f, code, shift=False, alt=False):
    if alt:
        ev(f, 56, 1)
    if shift:
        ev(f, 42, 1)
    ev(f, code, 1)
    ev(f, code, 0)
    if shift:
        ev(f, 42, 0)
    if alt:
        ev(f, 56, 0)
    f.flush()
    time.sleep(0.06)


def keys(args):
    with open(INP, 'wb', buffering=0) as f:
        for a in args:
            i = 0
            while i < len(a):
                if a[i] == '<' and '>' in a[i:]:
                    tok = a[i + 1:a.index('>', i)]
                    i = a.index('>', i) + 1
                    if tok.startswith('wait'):
                        time.sleep(float(tok[4:] or 1))
                        continue
                    alt = tok.startswith('A-')
                    if alt:
                        tok = tok[2:]
                    shift = tok.startswith('S-')
                    if shift:
                        tok = tok[2:]
                    code = KEY.get(tok) or LETTERS.get(tok.lower()) or DIG.get(tok) or SYM.get(tok)
                    tap(f, code, shift, alt)
                    continue
                c = a[i]
                i += 1
                if c.lower() in LETTERS:
                    tap(f, LETTERS[c.lower()], c.isupper())
                elif c in DIG:
                    tap(f, DIG[c])
                elif c == ' ':
                    tap(f, 57)
                elif c in SYM:
                    tap(f, SYM[c])


def shot(out):
    from PIL import Image
    d = open(FB, 'rb').read(320 * 170 * 2)
    im = Image.new('RGB', (320, 170))
    px = []
    for i in range(0, len(d), 2):
        v = d[i] | d[i + 1] << 8
        px.append(((v >> 11) << 3, ((v >> 5) & 63) << 2, (v & 31) << 3))
    im.putdata(px)
    im = im.resize((640, 340), Image.NEAREST)
    im.save(out)


if __name__ == '__main__':
    if sys.argv[1] == 'shot':
        shot(sys.argv[2])
    else:
        keys(sys.argv[2:])
