#!/usr/bin/env python3
"""The other end for wg_test.c: a WireGuard responder written from the protocol
description (https://www.wireguard.com/protocol/), with Python's cryptography."""
import hashlib, hmac, os, struct, subprocess, sys
from cryptography.hazmat.primitives.asymmetric.x25519 import X25519PrivateKey, X25519PublicKey
from cryptography.hazmat.primitives.ciphers.aead import ChaCha20Poly1305
from cryptography.hazmat.primitives import serialization as s

raw = lambda k: k.public_key().public_bytes(s.Encoding.Raw, s.PublicFormat.Raw)
prv = lambda k: k.private_bytes(s.Encoding.Raw, s.PrivateFormat.Raw, s.NoEncryption())
H = lambda *a: hashlib.blake2s(b"".join(a)).digest()
mac = lambda k, d: hashlib.blake2s(d, key=k, digest_size=16).digest()
hm = lambda k, d: hmac.new(k, d, hashlib.blake2s).digest()
def kdf(n, k, d):
    t0 = hm(k, d); out = []; t = b""
    for i in range(n):
        t = hm(t0, t + bytes([i + 1])); out.append(t)
    return out
nonce = lambda c: bytes(4) + struct.pack("<Q", c)
dh = lambda k, p: k.exchange(X25519PublicKey.from_public_bytes(p))

dev, me, psk = X25519PrivateKey.generate(), X25519PrivateKey.generate(), os.urandom(32)
p = subprocess.Popen([sys.argv[1]], stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True)
def send(b): p.stdin.write(b.hex() + "\n"); p.stdin.flush()
def recv(): return bytes.fromhex(p.stdout.readline().strip())
send(prv(dev)); send(raw(me)); send(psk)

m = recv()
assert len(m) == 148 and m[0] == 1, "initiation"
sender, eph = m[4:8], m[8:40]
assert mac(H(b"mac1----", raw(me)), m[:116]) == m[116:132], "mac1"
C = H(b"Noise_IKpsk2_25519_ChaChaPoly_BLAKE2s")
h = H(H(C, b"WireGuard v1 zx2c4 Jason@zx2c4.com"), raw(me))
C, = kdf(1, C, eph); h = H(h, eph)
C, k = kdf(2, C, dh(me, eph))
static = ChaCha20Poly1305(k).decrypt(nonce(0), m[40:88], h)
assert static == raw(dev), "the reader's public key"
h = H(h, m[40:88])
C, k = kdf(2, C, dh(me, static))
ts = ChaCha20Poly1305(k).decrypt(nonce(0), m[88:116], h)
assert struct.unpack(">Q", ts[:8])[0] > 0x4000000065000000, "timestamp"
h = H(h, m[88:116])
# response
e = X25519PrivateKey.generate(); idx = os.urandom(4)
C, = kdf(1, C, raw(e)); h = H(h, raw(e))
C, = kdf(1, C, dh(e, eph)); C, = kdf(1, C, dh(e, static))
C, tau, k = kdf(3, C, psk); h = H(h, tau)
empty = ChaCha20Poly1305(k).encrypt(nonce(0), b"", h)
r = bytes([2, 0, 0, 0]) + idx + sender + raw(e) + empty
r += mac(H(b"mac1----", raw(dev)), r) + bytes(16)
send(r)
rx, tx = kdf(2, C, b"")           # initiator sends with the first
d = recv()
assert d[0] == 4 and d[4:8] == idx, "transport header"
plain = ChaCha20Poly1305(rx).decrypt(nonce(struct.unpack("<Q", d[8:16])[0]), d[16:], b"")
assert plain.startswith(b"a packet from the reader"), plain
back = b"an answer from the server".ljust(48, b"\0")
send(bytes([4, 0, 0, 0]) + sender + struct.pack("<Q", 0) + ChaCha20Poly1305(tx).encrypt(nonce(0), back, b""))
assert recv() == back, "answer"
assert p.wait() == 0
print("WireGuard: handshake with pre-shared key and data both ways: OK")
