"""host_crypto - the few functions lumilang-interfaces/tools/mcppanel.py takes from the Python package `cryptography`, from the system's libcrypto
instead: the host tests run where that package is not installed. Nothing is computed here, only called.
"""
import ctypes
import ctypes.util
import hashlib
import hmac
import sys
import types

X25519 = 1034   # NID_X25519
GCM_GET_TAG, GCM_SET_TAG = 16, 17


class Refused(Exception):
    pass


def library():
    name = ctypes.util.find_library("crypto")
    if not name:
        sys.exit("host_crypto: no libcrypto on this machine (Debian: libssl3)")
    lib = ctypes.CDLL(name)
    for function in ("EVP_PKEY_new_raw_private_key", "EVP_PKEY_new_raw_public_key", "EVP_PKEY_CTX_new", "EVP_CIPHER_CTX_new", "EVP_aes_256_gcm"):
        getattr(lib, function).restype = ctypes.c_void_p
    return lib


LIB = library()


def pointer(value):
    return ctypes.c_void_p(value)


def must(good):
    if good != 1:
        raise Refused


def private_key(scalar):
    return pointer(LIB.EVP_PKEY_new_raw_private_key(X25519, None, bytes(scalar), ctypes.c_size_t(32)))


def x25519_public(scalar):
    key, out, size = private_key(scalar), ctypes.create_string_buffer(32), ctypes.c_size_t(32)
    must(LIB.EVP_PKEY_get_raw_public_key(key, out, ctypes.byref(size)))
    LIB.EVP_PKEY_free(key)
    return out.raw


def multiply(scalar, point):
    key, other = private_key(scalar), pointer(LIB.EVP_PKEY_new_raw_public_key(X25519, None, bytes(point), ctypes.c_size_t(32)))
    context, out, size = pointer(LIB.EVP_PKEY_CTX_new(key, None)), ctypes.create_string_buffer(32), ctypes.c_size_t(32)
    try:
        must(LIB.EVP_PKEY_derive_init(context))
        must(LIB.EVP_PKEY_derive_set_peer(context, other))
        must(LIB.EVP_PKEY_derive(context, out, ctypes.byref(size)))
    finally:
        LIB.EVP_PKEY_CTX_free(context)
        LIB.EVP_PKEY_free(other)
        LIB.EVP_PKEY_free(key)
    return out.raw


class Gcm:
    """AES-256-GCM as `cryptography`'s AESGCM offers it: the tag stands behind the text."""

    def __init__(self, key):
        self.key = bytes(key)

    def run(self, sealing, nonce, text, known, tag):
        context, out, count = pointer(LIB.EVP_CIPHER_CTX_new()), ctypes.create_string_buffer(len(text) + 16), ctypes.c_int(0)
        try:
            must(LIB.EVP_CipherInit_ex(context, pointer(LIB.EVP_aes_256_gcm()), None, self.key, bytes(nonce), int(sealing)))
            if known:
                must(LIB.EVP_CipherUpdate(context, None, ctypes.byref(count), bytes(known), len(known)))
            must(LIB.EVP_CipherUpdate(context, out, ctypes.byref(count), bytes(text), len(text)))
            if not sealing:
                must(LIB.EVP_CIPHER_CTX_ctrl(context, GCM_SET_TAG, 16, tag))
            must(LIB.EVP_CipherFinal_ex(context, ctypes.byref(out, len(text)), ctypes.byref(count)))
            made = ctypes.create_string_buffer(16)
            if sealing:
                must(LIB.EVP_CIPHER_CTX_ctrl(context, GCM_GET_TAG, 16, made))
        finally:
            LIB.EVP_CIPHER_CTX_free(context)
        return out.raw[:len(text)] + (made.raw if sealing else b"")

    def encrypt(self, nonce, text, known):
        return self.run(True, nonce, text, known, None)

    def decrypt(self, nonce, sealed, known):
        return self.run(False, nonce, sealed[:-16], known, bytes(sealed[-16:]))


def hkdf(chain, material):
    """RFC 5869 with SHA-256, no info, 64 bytes, as Noise's HKDF with two outputs."""
    secret = hmac.digest(chain, material, hashlib.sha256)
    first = hmac.digest(secret, b"\x01", hashlib.sha256)
    return first, hmac.digest(secret, first + b"\x02", hashlib.sha256)


def lend(tool):
    """Makes the module mcppanel use these."""
    tool.multiply, tool.x25519_public, tool.hkdf = multiply, x25519_public, hkdf
    tool.aead = lambda key, number: (Gcm(key), bytes(4) + number.to_bytes(8, "big"))
    package, exceptions = types.ModuleType("cryptography"), types.ModuleType("cryptography.exceptions")
    exceptions.InvalidTag = Refused
    package.exceptions = exceptions
    sys.modules["cryptography"], sys.modules["cryptography.exceptions"] = package, exceptions
