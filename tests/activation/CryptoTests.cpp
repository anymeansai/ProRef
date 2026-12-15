// Ed25519 (the vendored Monocypher, through licensing/Signature) against RFC 8032, and the
// encodings the store's replies use.

#include "Support.h"

#include <algorithm>
#include <cstring>

using namespace activationtest;

namespace
{
    std::vector<std::uint8_t> fromHex (const juce::String& hex)
    {
        juce::MemoryBlock block;
        block.loadFromHexString (hex);
        const auto* data = static_cast<const std::uint8_t*> (block.getData());
        return { data, data + block.getSize() };
    }

    template <size_t N>
    std::array<std::uint8_t, N> arrayFromHex (const juce::String& hex)
    {
        const auto bytes = fromHex (hex);
        std::array<std::uint8_t, N> out {};
        jassert (bytes.size() == N);
        std::copy (bytes.begin(), bytes.begin() + static_cast<std::ptrdiff_t> (juce::jmin (N, bytes.size())), out.begin());
        return out;
    }

    /** RFC 8032, section 7.1: secret key, public key, message, signature. */
    struct Vector { const char* secret; const char* publicKey; const char* message; const char* signature; };

    const Vector rfc8032[] =
    {
        { // TEST 1
          "9d61b19deffd5a60ba844af492ec2cc44449c5697b326919703bac031cae7f60",
          "d75a980182b10ab7d54bfed3c964073a0ee172f3daa62325af021a68f707511a",
          "",
          "e5564300c360ac729086e2cc806e828a84877f1eb8e5d974d873e065224901555fb8821590a33bacc61e39701cf9b46bd25bf5f0595bbe24655141438e7a100b" },
        { // TEST 2
          "4ccd089b28ff96da9db6c346ec114e0f5b8a319f35aba624da8cf6ed4fb8a6fb",
          "3d4017c3e843895a92b70aa74d1b7ebc9c982ccf2ec4968cc0cd55f12af4660c",
          "72",
          "92a009a9f0d4cab8720e820b5f642540a2b27b5416503f8fb3762223ebdb69da085ac1e43e15996e458f3613d0f11d8c387b2eaeb4302aeeb00d291612bb0c00" },
        { // TEST 3
          "c5aa8df43f9f837bedb7442f31dcb7b166d38535076f094b85ce3a2e0b4458f7",
          "fc51cd8e6218a1a38da47ed00230f0580816ed13ba3303ac5deb911548908025",
          "af82",
          "6291d657deec24024827e69c3abe01a30ce548a284743a445e3680d7db5ac3ac18ff9b538d16f290ae67f760984dc6594a7c15e9716ed28dc027beceea1ec40a" },
        { // TEST SHA(abc)
          "833fe62409237b9d62ec77587520911e9a759cec1d19755b7da901b96dca3d42",
          "ec172b93ad5e563bf4932c70e1245034c35467ef2efd4d64ebf819683467e2bf",
          "ddaf35a193617abacc417349ae20413112e6fa4e89a97ea20a9eeee64b55d39a2192992a274fc1a836ba3c23a3feebbd454d4423643ce80e2a9ac94fa54ca49f",
          "dc2a4459e7369633a52b1bf277839a00201009a3efbf3ecb69bea2186c26b58909351fc9ac90b3ecfdfbc7c66431e0303dca179c138ac17ad9bef1177331a704" },
    };
}

PROREF_TEST (ed25519VerifiesTheRfc8032Vectors)
{
    for (const auto& v : rfc8032)
    {
        const auto publicKey = arrayFromHex<32> (v.publicKey);
        const auto signature = arrayFromHex<64> (v.signature);
        const auto message = fromHex (v.message);

        CHECK_MSG (verifyEd25519 (signature, publicKey, message.data(), message.size()), v.publicKey);

        // The test key pair's signing (Monocypher, tests only) gives the RFC's signatures too.
        std::uint8_t seed[32], secret[64];
        PublicKey derived {};
        const auto secretBytes = fromHex (v.secret);
        std::copy (secretBytes.begin(), secretBytes.end(), seed);
        crypto_ed25519_key_pair (secret, derived.data(), seed);
        CHECK (derived == publicKey);

        SignatureBytes made {};
        crypto_ed25519_sign (made.data(), secret, message.data(), message.size());
        CHECK (made == signature);

        // Any one bit changed, in the message, the signature or the key, and it no longer verifies.
        if (! message.empty())
        {
            auto altered = message;
            altered[0] ^= 1;
            CHECK (! verifyEd25519 (signature, publicKey, altered.data(), altered.size()));
        }

        for (size_t byte : { size_t (0), size_t (31), size_t (32), size_t (63) })
        {
            auto altered = signature;
            altered[byte] ^= 0x10;
            CHECK (! verifyEd25519 (altered, publicKey, message.data(), message.size()));
        }

        auto otherKey = publicKey;
        otherKey[5] ^= 1;
        CHECK (! verifyEd25519 (signature, otherKey, message.data(), message.size()));

        const std::uint8_t extra[] = { 0 };
        auto longer = message;
        longer.push_back (extra[0]);
        CHECK (! verifyEd25519 (signature, publicKey, longer.data(), longer.size()));
    }
}

PROREF_TEST (ed25519RejectsAMalleableSignature)
{
    // S + L (the group order) verifies in a lax implementation; RFC 8032 says reject it.
    const auto& v = rfc8032[1];
    const auto publicKey = arrayFromHex<32> (v.publicKey);
    auto signature = arrayFromHex<64> (v.signature);
    const auto message = fromHex (v.message);

    const auto order = arrayFromHex<32> ("edd3f55c1a631258d69cf7a2def9de1400000000000000000000000000000010");   // L, little-endian
    unsigned carry = 0;

    for (size_t i = 0; i < 32; ++i)
    {
        const auto sum = static_cast<unsigned> (signature[32 + i]) + order[i] + carry;
        signature[32 + i] = static_cast<std::uint8_t> (sum & 0xff);
        carry = sum >> 8;
    }

    CHECK (! verifyEd25519 (signature, publicKey, message.data(), message.size()));
}

PROREF_TEST (theStoresPublicKeyIsReadable)
{
    const auto key = publicKeyFromHex (config::publicKeyHex);
    CHECK (key.has_value());

    if (key.has_value())
        CHECK (juce::String::toHexString (key->data(), static_cast<int> (key->size()), 0) == config::publicKeyHex);

    CHECK (! publicKeyFromHex ("7acd").has_value());
    CHECK (! publicKeyFromHex (juce::String (config::publicKeyHex).replaceSection (10, 1, "g")).has_value());
    CHECK (publicKeyFromHex (juce::String (config::publicKeyHex).toUpperCase()) == key);

    // The real key does not accept the test key pair's signatures.
    if (key.has_value())
    {
        const juce::String text ("AMLIC1|prod_VogR9uRJf6XFHl|X|Y|Z");
        const auto signature = testKeys().signBytes (text.toRawUTF8(), text.getNumBytesAsUTF8());
        CHECK (! verifyEd25519 (signature, *key, text.toRawUTF8(), text.getNumBytesAsUTF8()));
        CHECK (verifyEd25519 (signature, testKeys().publicKey, text.toRawUTF8(), text.getNumBytesAsUTF8()));
    }
}

PROREF_TEST (base64IsStrictStandardBase64)
{
    // RFC 4648's examples.
    const std::pair<const char*, const char*> examples[] =
        { { "", "" }, { "f", "Zg==" }, { "fo", "Zm8=" }, { "foo", "Zm9v" }, { "foob", "Zm9vYg==" }, { "fooba", "Zm9vYmE=" }, { "foobar", "Zm9vYmFy" } };

    for (const auto& [plain, encoded] : examples)
    {
        const auto length = std::strlen (plain);
        CHECK (encodeBase64 (plain, length) == encoded);

        const auto decoded = decodeBase64 (encoded);
        CHECK (decoded.has_value() && decoded->size() == length
               && std::equal (decoded->begin(), decoded->end(), reinterpret_cast<const std::uint8_t*> (plain)));
    }

    // Every byte value, through both alphabets' special characters.
    std::vector<std::uint8_t> all (256);
    for (size_t i = 0; i < all.size(); ++i)
        all[i] = static_cast<std::uint8_t> (i);

    const auto encodedAll = encodeBase64 (all.data(), all.size());
    CHECK (encodedAll.containsChar ('+') && encodedAll.containsChar ('/'));
    CHECK (decodeBase64 (encodedAll) == all);

    for (const auto* bad : { "Zg", "Zg=", "Zg===", "Z===", "Zm9v YmFy", "Zm9v\nYmFy", "Zm-v", "Zm_v", "Zm=v", "=Zm9",
                             "Zh==",      // stray bits in the last character
                             "Zm9=" })    // likewise
        CHECK_MSG (! decodeBase64 (bad).has_value(), bad);
}
