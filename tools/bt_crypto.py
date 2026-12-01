"""2.1: Bluetooth pairing cryptography in pure Python (stdlib only) for the
simulated controller's peer devices (tools/btsim.py).

This is a second, independent implementation of what the guest's C library
(user/bt/btcrypto.c on top of BearSSL) does: AES-128, AES-CMAC (RFC 4493),
P-256 ECDH, and the Security Manager functions c1, s1, ah, f4, f5, f6, g2
(Core spec Vol 3 Part H 2.2). Both are checked against the specification's
sample data (`selftest()`), and in `make bt` they must agree with each other
over the air, which is what makes a passing pairing meaningful.

Conventions: every SMP function takes and returns big-endian (MSB-first)
byte strings, as the specification writes them; PDUs carry fields
little-endian, so callers reverse at the PDU boundary.
"""
import os

# ---- AES-128 (FIPS-197), encryption only --------------------------------------------

_SBOX = []


def _init_sbox():
    p = q = 1
    sbox = [0] * 256
    while True:
        p = p ^ ((p << 1) & 0xFF) ^ (0x1B if p & 0x80 else 0)
        q ^= q << 1
        q ^= q << 2
        q ^= q << 4
        q &= 0xFF
        if q & 0x80:
            q ^= 0x09
        x = q ^ (((q << 1) | (q >> 7)) & 0xFF) ^ (((q << 2) | (q >> 6)) & 0xFF) ^ \
            (((q << 3) | (q >> 5)) & 0xFF) ^ (((q << 4) | (q >> 4)) & 0xFF)
        sbox[p] = (x ^ 0x63) & 0xFF
        if p == 1:
            break
    sbox[0] = 0x63
    return sbox


_SBOX = _init_sbox()


def _xt(a):
    return ((a << 1) ^ 0x1B) & 0xFF if a & 0x80 else a << 1


def _expand(key):
    w = [list(key[i:i + 4]) for i in range(0, 16, 4)]
    rcon = 1
    for i in range(4, 44):
        t = list(w[i - 1])
        if i % 4 == 0:
            t = t[1:] + t[:1]
            t = [_SBOX[b] for b in t]
            t[0] ^= rcon
            rcon = _xt(rcon)
        w.append([w[i - 4][j] ^ t[j] for j in range(4)])
    return [sum(w[r * 4:r * 4 + 4], []) for r in range(11)]


def aes128(key: bytes, block: bytes) -> bytes:
    """AES-128 encryption of one 16-byte block (both big-endian, as FIPS-197)."""
    assert len(key) == 16 and len(block) == 16
    rk = _expand(key)
    s = [block[i] ^ rk[0][i] for i in range(16)]
    for rnd in range(1, 11):
        s = [_SBOX[b] for b in s]
        # ShiftRows (state is column-major: s[c*4 + r])
        s = [s[((c + r) % 4) * 4 + r] for c in range(4) for r in range(4)]
        if rnd != 10:
            n = []
            for c in range(4):
                a = s[c * 4:c * 4 + 4]
                t = a[0] ^ a[1] ^ a[2] ^ a[3]
                n += [a[0] ^ t ^ _xt(a[0] ^ a[1]), a[1] ^ t ^ _xt(a[1] ^ a[2]),
                      a[2] ^ t ^ _xt(a[2] ^ a[3]), a[3] ^ t ^ _xt(a[3] ^ a[0])]
            s = n
        s = [s[i] ^ rk[rnd][i] for i in range(16)]
    return bytes(s)


def _shl(b):
    v = int.from_bytes(b, "big") << 1
    return (v & ((1 << 128) - 1)).to_bytes(16, "big"), v >> 128


def aes_cmac(key: bytes, msg: bytes) -> bytes:
    """AES-CMAC (RFC 4493)."""
    l0 = aes128(key, bytes(16))
    k1, c = _shl(l0)
    if c:
        k1 = k1[:15] + bytes([k1[15] ^ 0x87])
    k2, c = _shl(k1)
    if c:
        k2 = k2[:15] + bytes([k2[15] ^ 0x87])
    n = max(1, (len(msg) + 15) // 16)
    complete = len(msg) and len(msg) % 16 == 0
    last = msg[(n - 1) * 16:]
    if complete:
        last = bytes(a ^ b for a, b in zip(last, k1))
    else:
        last = last + b"\x80" + bytes(15 - len(last))
        last = bytes(a ^ b for a, b in zip(last, k2))
    x = bytes(16)
    for i in range(n - 1):
        x = aes128(key, bytes(a ^ b for a, b in zip(x, msg[i * 16:i * 16 + 16])))
    return aes128(key, bytes(a ^ b for a, b in zip(x, last)))


# ---- P-256 --------------------------------------------------------------------------

P = 0xffffffff00000001000000000000000000000000ffffffffffffffffffffffff
N = 0xffffffff00000000ffffffffffffffffbce6faada7179e84f3b9cac2fc632551
A = P - 3
B = 0x5ac635d8aa3a93e7b3ebbd55769886bc651d06b0cc53b0f63bce3c3e27d2604b
G = (0x6b17d1f2e12c4247f8bce6e563a440f277037d812deb33a0f4a13945d898c296,
     0x4fe342e2fe1a7f9b8ee7eb4a7c0f9e162bce33576b315ececbb6406837bf51f5)


def on_curve(pt) -> bool:
    if pt is None:
        return False
    x, y = pt
    return 0 <= x < P and 0 <= y < P and (y * y - (x * x * x + A * x + B)) % P == 0


def _add(p1, p2):
    if p1 is None:
        return p2
    if p2 is None:
        return p1
    (x1, y1), (x2, y2) = p1, p2
    if x1 == x2:
        if (y1 + y2) % P == 0:
            return None
        lam = (3 * x1 * x1 + A) * pow(2 * y1, -1, P) % P
    else:
        lam = (y2 - y1) * pow(x2 - x1, -1, P) % P
    x3 = (lam * lam - x1 - x2) % P
    return x3, (lam * (x1 - x3) - y1) % P


def mul(k: int, pt):
    r = None
    while k:
        if k & 1:
            r = _add(r, pt)
        pt = _add(pt, pt)
        k >>= 1
    return r


def keygen():
    while True:
        d = int.from_bytes(os.urandom(32), "big")
        if 1 <= d < N:
            return d, mul(d, G)


def dhkey(d: int, peer) -> bytes:
    """ECDH: the x coordinate (big-endian). Rejects points not on the curve."""
    if not on_curve(peer):
        raise ValueError("public key not on P-256")
    s = mul(d, peer)
    if s is None:
        raise ValueError("point at infinity")
    return s[0].to_bytes(32, "big")


# Core spec Vol 3 Part H 2.3.5.6.1: the debug key pair (a peer using it in
# normal operation is refused).
DEBUG_PRIV = 0x3f49f6d4a3c55f3874c9b3e3d2103f504aff607beb40b7995899b8a6cd3c1abd


# ---- Security Manager functions (all big-endian) -----------------------------------

def _x(a, b):
    return bytes(i ^ j for i, j in zip(a, b))


def c1(k, r, preq, pres, iat, ia, rat, ra):
    """Legacy confirm value. preq/pres: the 7-octet PDUs as MSB-first values;
    ia/ra: 6-octet addresses MSB-first; iat/rat: 0 or 1."""
    p1 = pres + preq + bytes([rat & 1, iat & 1])
    p2 = bytes(4) + ia + ra
    return aes128(k, _x(aes128(k, _x(r, p1)), p2))


def s1(k, r1, r2):
    return aes128(k, r1[8:] + r2[8:])


def ah(irk, r3: bytes) -> bytes:
    return aes128(irk, bytes(13) + r3)[13:]


def f4(u, v, x, z):
    return aes_cmac(x, u + v + bytes([z]))


SALT = bytes.fromhex("6C888391AAF5A53860370BDB5A6083BE")


def f5(w, n1, n2, a1, a2):
    t = aes_cmac(SALT, w)
    m = lambda c: bytes([c]) + b"btle" + n1 + n2 + a1 + a2 + b"\x01\x00"  # noqa: E731
    return aes_cmac(t, m(0)), aes_cmac(t, m(1))


def f6(w, n1, n2, r, iocap, a1, a2):
    return aes_cmac(w, n1 + n2 + r + iocap + a1 + a2)


def g2(u, v, x, y):
    return int.from_bytes(aes_cmac(x, u + v + y)[12:], "big") % 1000000


def h(s):
    return bytes.fromhex(s.replace(" ", ""))


def selftest():
    """Specification sample data (Core v5.x Vol 3 Part H Appendix D, Vol 2
    Part G 7.1.2.1, RFC 4493). Returns a list of failures."""
    bad = []

    def eq(name, got, exp):
        if got != exp:
            bad.append(f"{name}: {got.hex() if isinstance(got, bytes) else got} != "
                       f"{exp.hex() if isinstance(exp, bytes) else exp}")
    k = h("2b7e151628aed2a6abf7158809cf4f3c")
    eq("aes128 fips197", aes128(h("000102030405060708090a0b0c0d0e0f"), h("00112233445566778899aabbccddeeff")),
       h("69c4e0d86a7b0430d8cdb78070b4c55a"))
    eq("cmac 0", aes_cmac(k, b""), h("bb1d6929e95937287fa37d129b756746"))
    m = h("6bc1bee22e409f96e93d7e117393172aae2d8a571e03ac9c9eb76fac45af8e5130c81c46a35ce411e5fbc1191a0a52ef"
          "f69f2445df4f9b17ad2b417be66c3710")
    eq("cmac 16", aes_cmac(k, m[:16]), h("070a16b46b4d4144f79bdd9dd04a287c"))
    eq("cmac 40", aes_cmac(k, m[:40]), h("dfa66747de9ae63030ca32611497c827"))
    eq("cmac 64", aes_cmac(k, m), h("51f0bebf7e3b9d92fc49741779363cfe"))
    # P-256 sample data set 1 (Vol 2 Part G 7.1.2.1)
    pa = mul(DEBUG_PRIV, G)
    eq("p256 pub a x", pa[0].to_bytes(32, "big"),
       h("20b003d2f297be2c5e2c83a7e9f9a5b9eff49111acf4fddbcc0301480e359de6"))
    eq("p256 pub a y", pa[1].to_bytes(32, "big"),
       h("dc809c49652aeb6d63329abf5a52155c766345c28fed3024741c8ed01589d28b"))
    db = 0x55188b3d32f6bb9a900afcfbeed4e72a59cb9ac2f19d7cfb6b4fdd49f47fc5fd
    pb = mul(db, G)
    eq("p256 pub b x", pb[0].to_bytes(32, "big"),
       h("1ea1f0f01faf1d9609592284f19e4c0047b58afd8615a69f559077b22faaa190"))
    eq("p256 dhkey", dhkey(DEBUG_PRIV, pb), h("ec0234a357c8ad05341010a60a397d9b99796b13b4f866f1868d34f373bfa698"))
    eq("p256 dhkey (b)", dhkey(db, pa), h("ec0234a357c8ad05341010a60a397d9b99796b13b4f866f1868d34f373bfa698"))
    u = h("20b003d2f297be2c5e2c83a7e9f9a5b9eff49111acf4fddbcc0301480e359de6")
    v = h("55188b3d32f6bb9a900afcfbeed4e72a59cb9ac2f19d7cfb6b4fdd49f47fc5fd")
    x = h("d5cb8454d177733effffb2ec712baeab")
    y = h("a6e8e7cc25a75f6e216583f7ff3dc4cf")
    eq("f4", f4(u, v, x, 0), h("f2c916f107a9bd1cf1eda1bea974872d"))
    w = h("ec0234a357c8ad05341010a60a397d9b99796b13b4f866f1868d34f373bfa698")
    a1, a2 = h("00561237 37bfce"), h("00a71370 2dcfc1")
    mk, ltk = f5(w, x, y, a1, a2)
    eq("f5 mackey", mk, h("2965f176a1084a02fd3f6a20ce636e20"))
    eq("f5 ltk", ltk, h("69867911 69d7cd23 980522b5 94750a38"))
    eq("f6", f6(mk, x, y, h("12a3343bb453bb5408da42d20c2d0fc8"), h("010102"), a1, a2),
       h("e3c473989cd0e8c5d26c0b09da958f61"))
    eq("g2", g2(u, v, x, y), 0x2f9ed5ba % 1000000)
    eq("ah", ah(h("ec0234a357c8ad05341010a60a397d9b"), h("708194")), h("0dfbaa"))
    eq("c1", c1(bytes(16), h("5783D52156AD6F0E6388274EC6702EE0"), h("07071000000101"), h("05000800000302"),
                1, h("A1A2A3A4A5A6"), 0, h("B1B2B3B4B5B6")), h("1e1e3fef878988ead2a74dc5bef13b86"))
    eq("s1", s1(bytes(16), h("000F0E0D0C0B0A091122334455667788"), h("010203040506070899AABBCCDDEEFF00")),
       h("9a1fe1f0e8b0f49b5b4216ae796da062"))
    return bad


if __name__ == "__main__":
    f = selftest()
    print("bt_crypto selftest:", "ok" if not f else "\n".join(f))
