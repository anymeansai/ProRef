# Monocypher 4.0.3

From https://github.com/LoupVaillant/Monocypher, tag `4.0.3` (commit ab2b16dd619ad5f6979a4fbe69cfa324a6fcc35f), unchanged:

- `src/monocypher.c`, `src/monocypher.h`
- `src/optional/monocypher-ed25519.c`, `src/optional/monocypher-ed25519.h` (Ed25519 with SHA-512, as in RFC 8032)
- `LICENCE.md`: dual-licensed, BSD-2-Clause or CC0-1.0.

Crème uses one function of it, `crypto_ed25519_check`, to check the signature on a licence
(`src/licensing/Signature.cpp`). The tests also use `crypto_ed25519_key_pair` and `crypto_ed25519_sign`
with a key pair of their own; the plug-in never signs anything.
