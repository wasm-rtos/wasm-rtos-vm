"""Random valid programs: loops, branches with values, tables of branches, calls, 64-bit values, memory; values left under them. programs.py DIR COUNT [SEED]"""
import random, pathlib, sys
R = random.Random(int(sys.argv[3]) if len(sys.argv) > 3 else 1)
out = pathlib.Path(sys.argv[1]); out.mkdir(parents=True, exist_ok=True)
def u(n):
    b = []
    while n > 127: b.append(n & 127 | 128); n >>= 7
    return bytes(b + [n])
def s(n):
    b = []
    while True:
        v = n & 127; n >>= 7
        if (n == 0 and not v & 64) or (n == -1 and v & 64): return bytes(b + [v])
        b.append(v | 128)
I, L = 0x7F, 0x7E
def sec(i, p): return bytes([i]) + u(len(p)) + p
class F:
    def __init__(z, params, res, callees): z.params, z.res, z.callees = params, res, callees; z.locals = [R.choice([I, I, L]) for _ in range(R.randrange(2, 6))]; z.vars = params + z.locals; z.n = 0; z.labels = []
    def pick(z, t):
        c = [i for i, x in enumerate(z.vars) if x == t]; return R.choice(c) if c else None
    def const(z, t): return bytes([0x41 if t == I else 0x42]) + s(R.choice([0, 1, -1, 5, 255, 65535, R.randrange(-2**31, 2**31), R.randrange(-130, 130)]))
    def ex(z, t, d):
        k = R.randrange(14); z.n += 1
        if d <= 0 or k < 3:
            v = z.pick(t); return b'\x20' + u(v) if v is not None and R.random() < .7 else z.const(t)
        if k < 6: # div/rem rarely
            ops = [0x6a, 0x6b, 0x6c, 0x71, 0x72, 0x73, 0x74, 0x75, 0x76, 0x77, 0x78] + ([0x6e, 0x70] if R.random() < .1 else [])
            o = R.choice(ops); return z.ex(t, d - 1) + z.ex(t, d - 1) + bytes([o if t == I else o + 0x12])
        if k == 6:
            if t == I:
                a = R.choice([I, L]); return z.ex(a, d - 1) + z.ex(a, d - 1) + bytes([R.randrange(0x46, 0x50) if a == I else R.randrange(0x51, 0x5b)])
            return z.ex(I, d - 1) + bytes([R.choice([0xac, 0xad])])
        if k == 7: return z.ex(L, d - 1) + b'\xa7' if t == I else z.ex(L, d - 1) + z.ex(I, d - 1) + b'\x1a'
        if k == 8:
            v = z.pick(t); return z.ex(t, d - 1) + (b'\x22' + u(v) if v is not None else b'')
        if k == 9: # memory, inside of it
            return z.ex(I, d - 1) + b'\x41' + s(0x7ff8) + b'\x71' + (R.choice([b'\x28\x02', b'\x2c\x00', b'\x2d\x00', b'\x2f\x01']) if t == I else b'\x29\x03') + u(R.randrange(0, 600))
        if k == 10: return z.ex(t, d - 1) + z.ex(t, d - 1) + z.ex(I, d - 1) + b'\x1b'
        if k == 11: return b'\x23' + u(0 if t == I else 1)
        if k == 12 and z.callees:
            c = [(i, f) for i, f in z.callees if f.res == t]
            if c: i, f = R.choice(c); return b''.join(z.ex(p, d - 2) for p in f.params) + b'\x10' + u(i)
        # a block that gives a value, left early or not
        z.labels.insert(0, t); b = z.st(1) + z.ex(t, d - 2) + z.ex(I, d - 1) + b'\x0d\x00' if R.random() < .6 else z.st(1) + z.ex(t, d - 1)
        z.labels.pop(0)
        if R.random() < .4:
            z.labels.insert(0, t); e = z.ex(t, d - 1); z.labels.pop(0); return z.ex(I, d - 1) + b'\x04' + bytes([t]) + b + b'\x05' + e + b'\x0b'
        return b'\x02' + bytes([t]) + b + b'\x0b'
    def st(z, n):
        o = b''
        for _ in range(R.randrange(n + 1) if n < 2 else n):
            k = R.randrange(12)
            t = R.choice([I, I, L]); v = z.pick(t)
            if k < 3 and v is not None: o += z.ex(t, 3) + b'\x21' + u(v)
            elif k == 3: o += z.ex(I, 2) + b'\x41' + s(0x7ff8) + b'\x71' + z.ex(t, 2) + (R.choice([b'\x36\x02', b'\x3a\x00', b'\x3b\x01']) if t == I else b'\x37\x03') + u(R.randrange(0, 600))
            elif k == 4: o += z.ex(t, 2) + b'\x24' + u(0 if t == I else 1)
            elif k == 5: z.labels.insert(0, 0); o += z.ex(I, 2) + b'\x04\x40' + z.st(1) + (b'\x05' + z.st(1) if R.random() < .5 else b'') + b'\x0b'; z.labels.pop(0)
            elif k == 6: # a counted loop
                c = len(z.vars); z.vars.append(0); z.locals.append(I)
                z.labels.insert(0, 'loop'); o += b'\x41' + s(R.randrange(1, 9)) + b'\x21' + u(c) + b'\x03\x40' + z.st(1) + b'\x20' + u(c) + b'\x41\x7f\x6a' + b'\x22' + u(c) + b'\x0d\x00\x0b'; z.labels.pop(0)
            elif k == 7:
                z.labels.insert(0, 0); o += b'\x02\x40' + z.st(1) + z.ex(I, 2) + b'\x0d' + u(0) + z.st(1) + b'\x0b'; z.labels.pop(0)
            elif k == 8: # to one of two ends
                z.labels.insert(0, 0); z.labels.insert(0, 0); o += b'\x02\x40\x02\x40' + z.ex(I, 2) + b'\x0e' + u(3) + b'\0\1\0\1\0\x0b' + z.st(1) + b'\x0b'; z.labels = z.labels[2:]
            elif k == 9: o += z.ex(t, 2) + z.ex(I, 2) + b'\x1a\x1a'
            elif k == 10: # in bulk, over itself too; rarely outside
                a = lambda: z.ex(I, 1) + b'\x41' + s(0x7ff0) + b'\x71'
                o += a() + a() + a() + (b'\xfc\x0b\x00' if R.random() < .5 else b'\xfc\x0a\x00\x00')
            else: o += b'\x01'
        return o
    def body(z):
        c = z.st(R.randrange(2, 7)) + z.ex(z.res, 3)
        p = u(len(z.locals)) + b''.join(b'\1' + bytes([t]) for t in z.locals) + c + b'\x0b'
        return u(len(p)) + p
for i in range(int(sys.argv[2])):
    fs = []
    for k in range(R.randrange(1, 4)):
        fs.append(F([R.choice([I, L]) for _ in range(R.randrange(0, 4))], R.choice([I, L]), [])); fs[-1].callees = list(enumerate(fs[:-1]))
    fs.append(F([], I, list(enumerate(fs))))
    m = b'\0asm\1\0\0\0' + sec(1, u(len(fs)) + b''.join(b'\x60' + u(len(f.params)) + bytes(f.params) + b'\1' + bytes([f.res]) for f in fs))
    m += sec(3, u(len(fs)) + b''.join(u(k) for k in range(len(fs)))) + sec(5, b'\1\1\1\1') + sec(6, b'\2\x7f\1\x41\3\x0b\x7e\1\x42\x7d\x0b') + sec(7, b'\1\3run\0' + u(len(fs) - 1))
    m += sec(10, u(len(fs)) + b''.join(f.body() for f in fs))
    (out / ('r%05d.wasm' % i)).write_bytes(m)
