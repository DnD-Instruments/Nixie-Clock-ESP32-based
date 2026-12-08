#!/usr/bin/env python3
"""Подпись образа прошивки (стандарт CRYPTO, схема open: подпись есть, часы проверяют её добровольно).

Только стандартная библиотека Python: ECDSA P-256 + SHA-256, детерминированный nonce по RFC 6979.
Сторонние пакеты не нужны — подпись работает на ПК без интернета.

    python scripts/sign_image.py genkey --id 1        # новый ключ: keys/fw_sign_k1.key (секрет, вне git)
    python scripts/sign_image.py pubheader            # include/fw_pubkeys.h из открытых частей keys/*.key
    python scripts/sign_image.py sign <image.bin>     # подписать (ключ из keys/active.txt), на месте
    python scripts/sign_image.py verify <image.bin>   # проверить по include/fw_pubkeys.h

Подпись дописывается в конец образа блоком из 80 байт (после образа, его загрузчик не читает):
    "NXSG" | ver=1 | key_id | 2 байта 0 | r (32, big-endian) | s (32) | image_len (uint32 LE) | "GSXN"
Подписывается SHA-256 от байт [0, image_len) — ровно файл, который выдаёт esptool elf2image.
"""
import hashlib
import hmac
import os
import re
import struct
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
KEYS = os.path.join(ROOT, "keys")
PUBHDR = os.path.join(ROOT, "include", "fw_pubkeys.h")

MAGIC, MAGIC_END = b"NXSG", b"GSXN"
TRAILER_LEN = 80

# ---- NIST P-256 (secp256r1)
P = 0xffffffff00000001000000000000000000000000ffffffffffffffffffffffff
A = P - 3
B = 0x5ac635d8aa3a93e7b3ebbd55769886bc651d06b0cc53b0f63bce3c3e27d2604b
N = 0xffffffff00000000ffffffffffffffffbce6faada7179e84f3b9cac2fc632551
G = (0x6b17d1f2e12c4247f8bce6e563a440f277037d812deb33a0f4a13945d898c296,
     0x4fe342e2fe1a7f9b8ee7eb4a7c0f9e162bce33576b315ececbb6406837bf51f5)


def _add(p1, p2):
    if p1 is None:
        return p2
    if p2 is None:
        return p1
    (x1, y1), (x2, y2) = p1, p2
    if x1 == x2 and (y1 + y2) % P == 0:
        return None
    if p1 == p2:
        lam = (3 * x1 * x1 + A) * pow(2 * y1, -1, P) % P
    else:
        lam = (y2 - y1) * pow(x2 - x1, -1, P) % P
    x3 = (lam * lam - x1 - x2) % P
    return x3, (lam * (x1 - x3) - y1) % P


def _mul(k, pt):
    acc = None
    while k:
        if k & 1:
            acc = _add(acc, pt)
        pt = _add(pt, pt)
        k >>= 1
    return acc


def _on_curve(pt):
    x, y = pt
    return (y * y - (x * x * x + A * x + B)) % P == 0


def _bits2int(b):
    return int.from_bytes(b, "big")


def _rfc6979_k(d, h1):
    """Детерминированный nonce (RFC 6979 §3.2, HMAC-SHA256, qlen = 256)."""
    x = d.to_bytes(32, "big")
    h = (_bits2int(h1) % N).to_bytes(32, "big")
    v, k = b"\x01" * 32, b"\x00" * 32
    k = hmac.new(k, v + b"\x00" + x + h, hashlib.sha256).digest()
    v = hmac.new(k, v, hashlib.sha256).digest()
    k = hmac.new(k, v + b"\x01" + x + h, hashlib.sha256).digest()
    v = hmac.new(k, v, hashlib.sha256).digest()
    while True:
        v = hmac.new(k, v, hashlib.sha256).digest()
        cand = _bits2int(v)
        if 1 <= cand < N:
            return cand
        k = hmac.new(k, v + b"\x00", hashlib.sha256).digest()
        v = hmac.new(k, v, hashlib.sha256).digest()


def ecdsa_sign(d, digest):
    e = _bits2int(digest) % N
    while True:
        k = _rfc6979_k(d, digest)
        r = _mul(k, G)[0] % N
        s = pow(k, -1, N) * (e + r * d) % N
        if r and s:
            return r, s


def ecdsa_verify(q, digest, r, s):
    if not (1 <= r < N and 1 <= s < N) or not _on_curve(q):
        return False
    e = _bits2int(digest) % N
    w = pow(s, -1, N)
    pt = _add(_mul(e * w % N, G), _mul(r * w % N, q))
    return pt is not None and pt[0] % N == r


# ---- ключи
def key_path(kid):
    return os.path.join(KEYS, "fw_sign_k%d.key" % kid)


def load_key(kid):
    txt = open(key_path(kid), encoding="utf-8").read()
    m = re.search(r"^d=([0-9a-f]{64})$", txt, re.M)
    if not m:
        sys.exit("sign_image: неверный файл ключа %s" % key_path(kid))
    return int(m.group(1), 16)


def all_key_ids():
    if not os.path.isdir(KEYS):
        return []
    return sorted(int(m.group(1)) for f in os.listdir(KEYS) for m in [re.match(r"fw_sign_k(\d+)\.key$", f)] if m)


def active_key_id():
    p = os.path.join(KEYS, "active.txt")
    if not os.path.exists(p):
        return None
    return int(open(p, encoding="ascii").read().strip())


def cmd_genkey(kid):
    os.makedirs(KEYS, exist_ok=True)
    if os.path.exists(key_path(kid)):
        sys.exit("sign_image: ключ %d уже есть — не перезаписываю" % kid)
    d = int.from_bytes(os.urandom(32), "big") % (N - 1) + 1
    q = _mul(d, G)
    with open(key_path(kid), "w", encoding="utf-8") as f:
        f.write("# Ключ подписи прошивки %d (ECDSA P-256). СЕКРЕТ: не в git, не в чат, хранить в резервной копии.\n" % kid)
        f.write("d=%064x\nqx=%064x\nqy=%064x\n" % (d, q[0], q[1]))
    if active_key_id() is None:
        open(os.path.join(KEYS, "active.txt"), "w", encoding="ascii").write("%d\n" % kid)
    print("sign_image: ключ %d создан: %s" % (kid, key_path(kid)))


def cmd_pubheader():
    ids = all_key_ids()
    if not ids:
        sys.exit("sign_image: в keys/ нет ключей")
    lines = ["// Открытые ключи подписи прошивки (ECDSA P-256). Создаётся: python scripts/sign_image.py pubheader",
             "// Закрытые части — в keys/ (вне git). Доверяем всем ключам списка (ротация, стандарт CRYPTO §2).",
             "#pragma once", "#include <stdint.h>", "",
             "struct FwPubKey { uint8_t id; uint8_t x[32]; uint8_t y[32]; };", "",
             "static const FwPubKey kFwPubKeys[] = {"]
    for kid in ids:
        d = load_key(kid)
        q = _mul(d, G)
        hx = ", ".join("0x%02x" % b for b in q[0].to_bytes(32, "big"))
        hy = ", ".join("0x%02x" % b for b in q[1].to_bytes(32, "big"))
        lines.append("    {%d, {%s},\n        {%s}}," % (kid, hx, hy))
    lines += ["};", ""]
    open(PUBHDR, "w", encoding="utf-8", newline="\n").write("\n".join(lines))
    print("sign_image: %s — ключи %s" % (PUBHDR, ids))


def strip_trailer(data):
    if len(data) >= TRAILER_LEN and data[-4:] == MAGIC_END and data[-TRAILER_LEN:-TRAILER_LEN + 4] == MAGIC:
        return data[:-TRAILER_LEN]
    return data


def make_trailer(image, kid, d):
    r, s = ecdsa_sign(d, hashlib.sha256(image).digest())
    return (MAGIC + bytes([1, kid, 0, 0]) + r.to_bytes(32, "big") + s.to_bytes(32, "big")
            + struct.pack("<I", len(image)) + MAGIC_END)


def sign_file(path, quiet=False):
    kid = active_key_id()
    if kid is None or not os.path.exists(key_path(kid)):
        print("sign_image: ключа подписи нет (keys/active.txt) — образ НЕ подписан: %s" % os.path.basename(path))
        return False
    image = strip_trailer(open(path, "rb").read())
    d = load_key(kid)
    tr = make_trailer(image, kid, d)
    if not verify_bytes(image + tr, {kid: _mul(d, G)}):
        sys.exit("sign_image: самопроверка подписи не прошла")
    open(path, "wb").write(image + tr)
    if not quiet:
        print("sign_image: подписан ключом %d: %s (%d байт образа)" % (kid, os.path.basename(path), len(image)))
    return True


def verify_bytes(data, pubkeys):
    if len(data) < TRAILER_LEN or data[-4:] != MAGIC_END or data[-TRAILER_LEN:-TRAILER_LEN + 4] != MAGIC:
        return None
    tr = data[-TRAILER_LEN:]
    kid = tr[5]
    r = int.from_bytes(tr[8:40], "big")
    s = int.from_bytes(tr[40:72], "big")
    ilen = struct.unpack("<I", tr[72:76])[0]
    if ilen != len(data) - TRAILER_LEN or kid not in pubkeys:
        return False
    return ecdsa_verify(pubkeys[kid], hashlib.sha256(data[:ilen]).digest(), r, s)


def header_pubkeys():
    txt = open(PUBHDR, encoding="utf-8").read()
    out = {}
    for m in re.finditer(r"\{(\d+), \{([^}]*)\},\s*\{([^}]*)\}\}", txt):
        x = bytes(int(v, 16) for v in m.group(2).split(","))
        y = bytes(int(v, 16) for v in m.group(3).split(","))
        out[int(m.group(1))] = (int.from_bytes(x, "big"), int.from_bytes(y, "big"))
    return out


def main(argv):
    if len(argv) >= 2 and argv[0] == "genkey" and argv[1] == "--id":
        cmd_genkey(int(argv[2]))
    elif argv[:1] == ["pubheader"]:
        cmd_pubheader()
    elif len(argv) == 2 and argv[0] == "sign":
        sign_file(argv[1])
    elif len(argv) == 2 and argv[0] == "verify":
        res = verify_bytes(open(argv[1], "rb").read(), header_pubkeys())
        print({None: "подписи нет", False: "ПОДПИСЬ НЕВЕРНА", True: "подпись верна"}[res])
        return 0 if res else 1
    else:
        print(__doc__)
        return 2
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
