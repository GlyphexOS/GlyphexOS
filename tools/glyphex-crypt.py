#!/usr/bin/env python3
"""Open an encrypted GlyphexOS home folder on a computer.

GlyphexOS encrypts a home folder in the gocryptfs format (v2: scrypt, AES-256-GCM
with 128-bit IVs, HKDF, EME file names, per-directory IVs, long names, raw
base64). So the simplest way to open one on Linux or macOS is gocryptfs itself:

    gocryptfs /path/to/card/home/<user>.crypt /mnt/<user>      # asks for the PIN or password

On Windows, cppcryptfs opens the same folder. This script needs only Python 3 and
the "cryptography" package (pip install cryptography) and works everywhere:

    glyphex-crypt.py list    <home>.crypt                     # what is inside
    glyphex-crypt.py extract <home>.crypt <output folder>     # decrypt everything
    glyphex-crypt.py extract <home>.crypt <out> --masterkey HEX   # with the recovery key

It asks for the PIN or password (or use --password-file). Nothing in the
encrypted folder is changed.
"""
import argparse
import base64
import getpass
import hashlib
import json
import os
import struct
import sys

try:
    from cryptography.hazmat.primitives.ciphers import Cipher, algorithms, modes
    from cryptography.hazmat.primitives.ciphers.aead import AESGCM
    from cryptography.hazmat.primitives.kdf.hkdf import HKDF
    from cryptography.hazmat.primitives import hashes
except ImportError:
    sys.exit("This needs the Python package 'cryptography': pip install cryptography")

BLOCK = 4096
HEADER = 18          # 2-byte version + 16-byte file ID
IV = 16
TAG = 16


def b64d(s):
    s = s.strip()
    return base64.b64decode(s + "=" * (-len(s) % 4))


def b64url_raw(b):
    return base64.urlsafe_b64encode(b).rstrip(b"=").decode()


def b64url_raw_d(s):
    return base64.urlsafe_b64decode(s + "=" * (-len(s) % 4))


def hkdf(key, info):
    return HKDF(algorithm=hashes.SHA256(), length=32, salt=None, info=info.encode()).derive(key)


# ------------------------------------------------------------ EME (Halevi-Rogaway), as rfjakob/eme

def _xor(a, b):
    return bytes(x ^ y for x, y in zip(a, b))


def _mul2(b):
    out = bytearray(16)
    out[0] = (2 * b[0]) & 0xFF
    if b[15] >= 128:
        out[0] ^= 135
    for j in range(1, 16):
        out[j] = (2 * b[j]) & 0xFF
        if b[j - 1] >= 128:
            out[j] = (out[j] + 1) & 0xFF
    return bytes(out)


def eme(key, tweak, data, encrypt):
    ecb = Cipher(algorithms.AES(key), modes.ECB())
    enc = lambda x: ecb.encryptor().update(x)
    dec = lambda x: ecb.decryptor().update(x)
    tr = enc if encrypt else dec
    m = len(data) // 16
    assert len(data) % 16 == 0 and 0 < m <= 128
    L = []
    li = enc(bytes(16))
    for _ in range(m):
        li = _mul2(li)
        L.append(li)
    C = [tr(_xor(data[j * 16:(j + 1) * 16], L[j])) for j in range(m)]
    MP = _xor(C[0], tweak)
    for j in range(1, m):
        MP = _xor(MP, C[j])
    MC = tr(MP)
    M = _xor(MP, MC)
    for j in range(1, m):
        M = _mul2(M)
        C[j] = _xor(C[j], M)
    CCC1 = _xor(MC, tweak)
    for j in range(1, m):
        CCC1 = _xor(CCC1, C[j])
    C[0] = CCC1
    return b"".join(_xor(tr(C[j]), L[j]) for j in range(m))


# ------------------------------------------------------------ the volume

class Volume:
    def __init__(self, cipherdir, password=None, masterkey=None):
        self.dir = cipherdir
        with open(os.path.join(cipherdir, "gocryptfs.conf")) as f:
            self.conf = json.load(f)
        flags = set(self.conf.get("FeatureFlags", []))
        need = {"GCMIV128", "DirIV", "EMENames", "HKDF", "Raw64"}
        if not need <= flags:
            sys.exit("unsupported gocryptfs volume (needs %s, has %s)" % (sorted(need), sorted(flags)))
        self.longnames = "LongNames" in flags
        if masterkey:
            mk = bytes.fromhex(masterkey.replace("-", "").replace(" ", ""))
        else:
            so = self.conf["ScryptObject"]
            kek = hashlib.scrypt(password.encode(), salt=b64d(so["Salt"]), n=so["N"], r=so["R"], p=so["P"],
                                 dklen=so["KeyLen"], maxmem=2 ** 31 - 1)
            ek = b64d(self.conf["EncryptedKey"])
            try:
                mk = AESGCM(hkdf(kek, "AES-GCM file content encryption")).decrypt(ek[:16], ek[16:], struct.pack(">Q", 0))
            except Exception:
                sys.exit("Wrong PIN or password.")
        self.master = mk
        self.gcm = AESGCM(hkdf(mk, "AES-GCM file content encryption"))
        self.emekey = hkdf(mk, "EME filename encryption")

    def diriv(self, cdir):
        with open(os.path.join(cdir, "gocryptfs.diriv"), "rb") as f:
            return f.read(16)

    def decrypt_name(self, cname, iv, cdir):
        if cname.startswith("gocryptfs.longname.") and not cname.endswith(".name"):
            with open(os.path.join(cdir, cname + ".name")) as f:
                cname = f.read().strip()
        p = eme(self.emekey, iv, b64url_raw_d(cname), False)
        n = p[-1]
        if n < 1 or n > 16 or p[-n:] != bytes([n]) * n:
            raise ValueError("bad padding")
        return p[:-n].decode()

    def decrypt_content(self, data):
        if len(data) <= HEADER:
            return b""
        ver, fid = struct.unpack(">H", data[:2])[0], data[2:HEADER]
        if ver != 2:
            raise ValueError("unknown file header version %d" % ver)
        out, off, n = [], HEADER, 0
        while off < len(data):
            blk = data[off:off + BLOCK + IV + TAG]
            if blk == bytes(len(blk)):                       # a hole
                out.append(bytes(len(blk) - IV - TAG))
            else:
                out.append(self.gcm.decrypt(blk[:IV], blk[IV:], struct.pack(">Q", n) + fid))
            off += len(blk)
            n += 1
        return b"".join(out)

    def decrypt_link(self, target):
        b = b64url_raw_d(target)
        return self.gcm.decrypt(b[:IV], b[IV:], struct.pack(">Q", 0)).decode()

    def walk(self, cdir=None, rel=""):
        cdir = cdir or self.dir
        iv = self.diriv(cdir)
        for cname in sorted(os.listdir(cdir)):
            if cname in ("gocryptfs.conf", "gocryptfs.diriv") or cname.endswith(".name") and cname.startswith("gocryptfs.longname."):
                continue
            try:
                name = self.decrypt_name(cname, iv, cdir)
            except Exception as e:
                print("  cannot decrypt the name %s (%s)" % (cname, e), file=sys.stderr)
                continue
            cp = os.path.join(cdir, cname)
            yield cp, os.path.join(rel, name)
            if os.path.isdir(cp) and not os.path.islink(cp):
                yield from self.walk(cp, os.path.join(rel, name))


def main():
    ap = argparse.ArgumentParser(description="Open an encrypted GlyphexOS home folder (gocryptfs format).")
    ap.add_argument("command", choices=["list", "extract"])
    ap.add_argument("cipherdir")
    ap.add_argument("out", nargs="?")
    ap.add_argument("--password-file")
    ap.add_argument("--masterkey", help="the recovery key shown in Settings > Users (64 hex digits)")
    a = ap.parse_args()
    pw = None
    if not a.masterkey:
        pw = open(a.password_file).read().rstrip("\n") if a.password_file else getpass.getpass("PIN or password: ")
    v = Volume(a.cipherdir, pw, a.masterkey)
    if a.command == "list":
        for cp, rel in v.walk():
            kind = "link" if os.path.islink(cp) else "dir " if os.path.isdir(cp) else "file"
            print(kind, rel)
        return
    if not a.out:
        sys.exit("extract needs an output folder")
    errors = 0
    for cp, rel in v.walk():
        dst = os.path.join(a.out, rel)
        try:
            if os.path.islink(cp):
                os.makedirs(os.path.dirname(dst), exist_ok=True)
                if os.path.lexists(dst):
                    os.remove(dst)
                os.symlink(v.decrypt_link(os.readlink(cp)), dst)
            elif os.path.isdir(cp):
                os.makedirs(dst, exist_ok=True)
            else:
                os.makedirs(os.path.dirname(dst), exist_ok=True)
                with open(cp, "rb") as f, open(dst, "wb") as o:
                    o.write(v.decrypt_content(f.read()))
                print(rel)
        except Exception as e:
            errors += 1
            print("ERROR %s: %s" % (rel, e), file=sys.stderr)
    print("done, %d error(s)" % errors)
    sys.exit(1 if errors else 0)


if __name__ == "__main__":
    main()
