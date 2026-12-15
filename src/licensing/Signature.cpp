#include "Signature.h"

#include "monocypher-ed25519.h"

namespace proref::licensing
{
namespace
{
    constexpr const char* base64Alphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

    int hexValue (juce::juce_wchar c) noexcept
    {
        if (c >= '0' && c <= '9') return static_cast<int> (c - '0');
        if (c >= 'a' && c <= 'f') return static_cast<int> (c - 'a') + 10;
        if (c >= 'A' && c <= 'F') return static_cast<int> (c - 'A') + 10;
        return -1;
    }

    int base64Value (juce::juce_wchar c) noexcept
    {
        if (c >= 'A' && c <= 'Z') return static_cast<int> (c - 'A');
        if (c >= 'a' && c <= 'z') return static_cast<int> (c - 'a') + 26;
        if (c >= '0' && c <= '9') return static_cast<int> (c - '0') + 52;
        if (c == '+') return 62;
        if (c == '/') return 63;
        return -1;
    }
}

std::optional<PublicKey> publicKeyFromHex (const juce::String& hex)
{
    PublicKey key {};

    if (hex.length() != static_cast<int> (2 * key.size()))
        return std::nullopt;

    for (size_t i = 0; i < key.size(); ++i)
    {
        const auto high = hexValue (hex[static_cast<int> (2 * i)]);
        const auto low = hexValue (hex[static_cast<int> (2 * i + 1)]);

        if (high < 0 || low < 0)
            return std::nullopt;

        key[i] = static_cast<std::uint8_t> (high * 16 + low);
    }

    return key;
}

std::optional<std::vector<std::uint8_t>> decodeBase64 (const juce::String& text)
{
    const auto length = text.length();

    if (length % 4 != 0)
        return std::nullopt;

    const auto padding = text.endsWith ("==") ? 2 : text.endsWith ("=") ? 1 : 0;
    std::vector<std::uint8_t> bytes;
    bytes.reserve (static_cast<size_t> (length / 4 * 3));

    juce::uint32 bits = 0;
    int numBits = 0;

    for (int i = 0; i < length - padding; ++i)
    {
        const auto value = base64Value (text[i]);

        if (value < 0)
            return std::nullopt;    // a stray character, or "=" before the end

        bits = (bits << 6) | static_cast<juce::uint32> (value);
        numBits += 6;

        if (numBits >= 8)
        {
            numBits -= 8;
            bytes.push_back (static_cast<std::uint8_t> ((bits >> numBits) & 0xffu));
        }
    }

    // What is left over must be the zero bits that pad out the last character.
    if (numBits >= 6 || (bits & ((1u << numBits) - 1u)) != 0)
        return std::nullopt;

    return bytes;
}

juce::String encodeBase64 (const void* data, size_t numBytes)
{
    const auto* bytes = static_cast<const std::uint8_t*> (data);
    juce::String text;
    text.preallocateBytes ((numBytes + 2) / 3 * 4 + 1);

    for (size_t i = 0; i < numBytes; i += 3)
    {
        const auto remaining = numBytes - i;
        const auto group = (static_cast<juce::uint32> (bytes[i]) << 16)
                         | (remaining > 1 ? static_cast<juce::uint32> (bytes[i + 1]) << 8 : 0u)
                         | (remaining > 2 ? static_cast<juce::uint32> (bytes[i + 2]) : 0u);

        for (int j = 0; j < 4; ++j)
        {
            const auto used = j < 2 || static_cast<size_t> (j) <= remaining;
            text += used ? juce::String::charToString (static_cast<juce::juce_wchar> (base64Alphabet[(group >> (18 - 6 * j)) & 63u]))
                         : juce::String ("=");
        }
    }

    return text;
}

bool verifyEd25519 (const SignatureBytes& signature, const PublicKey& publicKey,
                    const void* message, size_t messageSize) noexcept
{
    return crypto_ed25519_check (signature.data(), publicKey.data(),
                                 static_cast<const std::uint8_t*> (message), messageSize) == 0;
}

} // namespace proref::licensing
