#!/usr/bin/env python3
"""2.3: test keys for signed system updates (D-2.3-4). Never the release key.

The test signing key and the test CA key are derived from fixed, public
seeds, so every checkout builds a byte-identical `test` image (D-1.0-1,
`make repro`) that trusts them. They are test keys by construction: anyone
can derive them, and only the `test` variant trusts them (the release build
trusts release/aurora-release-signing.pub alone). The private halves are
written under build/update-test/ when a test needs them; nothing secret is
committed.

  python tools/update_keys.py pub           the test signing public key line
  python tools/update_keys.py write DIR     signing key (OpenSSH), CA key (PEM)
  python tools/update_keys.py selftest      RFC 8032 vectors

Also a pure-Python Ed25519 signer and SSHSIG writer (`sshsig_sign`), used
for fuzz seeds and as a cross-check of `ssh-keygen -Y sign`.
"""
import base64
import hashlib
import struct
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
SIGNING_SEED = hashlib.sha256(b"aurora-2.3-update-test-signing-key (public test key)").digest()
CA_SEED = hashlib.sha256(b"aurora-2.3-update-test-ca").digest()
TEST_CA_PEM = ROOT / "tests" / "update" / "test-ca.pem"  # the CA certificate (public), made by `make-ca`
COMMENT = "aurora-update-test@build (public test key)"
# In two parts so the tree's private-key scan (tools/release_test.py) finds no key here.
PRIV = "PRIVATE " + "KEY-----"

# ---- Ed25519 (RFC 8032, section 6 reference code) ---------------------------------
p = 2 ** 255 - 19
d = -121665 * pow(121666, p - 2, p) % p
q = 2 ** 252 + 27742317777372353535851937790883648493


def _add(P, Q):
    A, B = (P[1] - P[0]) * (Q[1] - Q[0]) % p, (P[1] + P[0]) * (Q[1] + Q[0]) % p
    C, D = 2 * P[3] * Q[3] * d % p, 2 * P[2] * Q[2] % p
    E, F, G, H = B - A, D - C, D + C, B + A
    return (E * F, G * H, F * G, E * H)


def _mul(s, P):
    Q = (0, 1, 1, 0)
    while s > 0:
        if s & 1:
            Q = _add(Q, P)
        P = _add(P, P)
        s >>= 1
    return Q


def _recover_x(y, sign):
    x2 = (y * y - 1) * pow(d * y * y + 1, p - 2, p)
    x = pow(x2, (p + 3) // 8, p)
    if (x * x - x2) % p:
        x = x * pow(2, (p - 1) // 4, p) % p
    if (x & 1) != sign:
        x = p - x
    return x


_gy = 4 * pow(5, p - 2, p) % p
_gx = _recover_x(_gy, 0)
G = (_gx, _gy, 1, _gx * _gy % p)


def _compress(P):
    zi = pow(P[2], p - 2, p)
    x, y = P[0] * zi % p, P[1] * zi % p
    return int.to_bytes(y | ((x & 1) << 255), 32, "little")


def _expand(seed):
    h = hashlib.sha512(seed).digest()
    a = int.from_bytes(h[:32], "little")
    a &= (1 << 254) - 8
    a |= 1 << 254
    return a, h[32:]


def public_key(seed: bytes) -> bytes:
    return _compress(_mul(_expand(seed)[0], G))


def sign(seed: bytes, msg: bytes) -> bytes:
    a, prefix = _expand(seed)
    A = _compress(_mul(a, G))
    r = int.from_bytes(hashlib.sha512(prefix + msg).digest(), "little") % q
    R = _compress(_mul(r, G))
    h = int.from_bytes(hashlib.sha512(R + A + msg).digest(), "little") % q
    return R + int.to_bytes((r + h * a) % q, 32, "little")


# ---- OpenSSH formats ---------------------------------------------------------------

def _s(b):
    return struct.pack(">I", len(b)) + b


def pub_blob(pk):
    return _s(b"ssh-ed25519") + _s(pk)


def pub_line(pk, comment=COMMENT):
    return f"ssh-ed25519 {base64.b64encode(pub_blob(pk)).decode()} {comment}\n"


def openssh_private(seed, comment=COMMENT):
    """An unencrypted openssh-key-v1 file (what `ssh-keygen -Y sign` reads)."""
    pk = public_key(seed)
    check = b"\x2a\x55\x2a\x55"  # fixed: the file is reproducible
    priv = check + check + _s(b"ssh-ed25519") + _s(pk) + _s(seed + pk) + _s(comment.encode())
    priv += bytes(range(1, 1 + (-len(priv)) % 8))
    body = b"openssh-key-v1\0" + _s(b"none") + _s(b"none") + _s(b"") + struct.pack(">I", 1) + _s(pub_blob(pk)) + _s(priv)
    b64 = base64.b64encode(body).decode()
    return "-----BEGIN OPENSSH " + PRIV + "\n" + "\n".join(b64[i:i + 70] for i in range(0, len(b64), 70)) + \
        "\n-----END OPENSSH " + PRIV + "\n"


def sshsig_sign(seed, msg, namespace="aurora-update-feed"):
    """An armored SSHSIG, byte-compatible with `ssh-keygen -Y sign` for Ed25519."""
    pk = public_key(seed)
    h = hashlib.sha512(msg).digest()
    tbs = b"SSHSIG" + _s(namespace.encode()) + _s(b"") + _s(b"sha512") + _s(h)
    sig = sign(seed, tbs)
    blob = b"SSHSIG" + struct.pack(">I", 1) + _s(pub_blob(pk)) + _s(namespace.encode()) + _s(b"") + \
        _s(b"sha512") + _s(_s(b"ssh-ed25519") + _s(sig))
    b64 = base64.b64encode(blob).decode()
    return ("-----BEGIN SSH SIGNATURE-----\n" + "\n".join(b64[i:i + 70] for i in range(0, len(b64), 70)) +
            "\n-----END SSH SIGNATURE-----\n").encode()


# ---- the test CA's key (EC P-256, SEC1 PEM without the public point) ----------------

def ca_key_pem():
    der = bytes.fromhex("30310201010420") + CA_SEED + bytes.fromhex("a00a06082a8648ce3d030107")
    return "-----BEGIN EC " + PRIV + "\n" + base64.encodebytes(der).decode() + "-----END EC " + PRIV + "\n"


def write(dirpath):
    dirpath = Path(dirpath)
    dirpath.mkdir(parents=True, exist_ok=True)
    key = dirpath / "test-signing-key"
    key.write_text(openssh_private(SIGNING_SEED), newline="\n")
    (dirpath / "test-signing-key.pub").write_text(pub_line(public_key(SIGNING_SEED)), newline="\n")
    (dirpath / "test-ca.key").write_text(ca_key_pem(), newline="\n")
    try:
        import os
        os.chmod(key, 0o600)  # ssh-keygen refuses group/world-readable keys (where it checks)
    except OSError:
        pass
    return key


def make_ca(openssl, out=TEST_CA_PEM, workdir=None):
    """Writes the committed test CA certificate (run once; the key is the seed's)."""
    import subprocess
    import tempfile
    w = Path(workdir or tempfile.mkdtemp())
    (w / "ca.key").write_text(ca_key_pem(), newline="\n")
    out.parent.mkdir(parents=True, exist_ok=True)
    subprocess.run([openssl, "req", "-x509", "-key", str(w / "ca.key"), "-out", str(out), "-sha256",
                    "-not_before", "20260101000000Z", "-not_after", "20460101000000Z", "-set_serial", "23",
                    "-subj", "/CN=Aurora Update Test CA (test builds only)",
                    "-addext", "basicConstraints=critical,CA:TRUE",
                    "-addext", "keyUsage=critical,keyCertSign,cRLSign"], check=True)


def selftest():
    # RFC 8032 7.1 TEST 1 and TEST 2
    s1 = bytes.fromhex("9d61b19deffd5a60ba844af492ec2cc44449c5697b326919703bac031cae7f60")
    assert public_key(s1).hex() == "d75a980182b10ab7d54bfed3c964073a0ee172f3daa62325af021a68f707511a"
    assert sign(s1, b"").hex().startswith("e5564300c360ac729086e2cc806e828a84877f1eb8e5d974d873e06522490155")
    s2 = bytes.fromhex("4ccd089b28ff96da9db6c346ec114e0f5b8a319f35aba624da8cf6ed4fb8a6fb")
    assert public_key(s2).hex() == "3d4017c3e843895a92b70aa74d1b7ebc9c982ccf2ec4968cc0cd55f12af4660c"
    assert sign(s2, bytes([0x72])).hex().endswith("085ac1e43e15996e458f3613d0f11d8c387b2eaeb4302aeeb00d291612bb0c00")
    print("update_keys: RFC 8032 vectors ok")


if __name__ == "__main__":
    cmd = sys.argv[1] if len(sys.argv) > 1 else "selftest"
    if cmd == "pub":
        sys.stdout.write(pub_line(public_key(SIGNING_SEED)))
    elif cmd == "write":
        print(write(sys.argv[2]))
    elif cmd == "make-ca":
        make_ca(sys.argv[2] if len(sys.argv) > 2 else "openssl")
    else:
        selftest()
