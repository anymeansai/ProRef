#pragma once

#include <juce_core/juce_core.h>

#include <array>
#include <cstdint>
#include <optional>
#include <vector>

namespace proref::licensing
{

using PublicKey = std::array<std::uint8_t, 32>;
using SignatureBytes = std::array<std::uint8_t, 64>;

/** Exactly 64 hex digits (either case) as 32 bytes; nothing for anything else. */
std::optional<PublicKey> publicKeyFromHex (const juce::String& hex);

/** Strict standard base64 (RFC 4648, the "+/" alphabet, with "=" padding, no white space, no
    stray bits): the bytes, or nothing if the text is anything else.
*/
std::optional<std::vector<std::uint8_t>> decodeBase64 (const juce::String& text);

/** Standard base64 with padding. (The store's encoding: used by the tests to make replies.) */
juce::String encodeBase64 (const void* data, size_t numBytes);

/** Plain Ed25519 (RFC 8032, with SHA-512): true if the signature is valid for the message under
    the public key. Verification only: the plug-in never signs anything.
*/
bool verifyEd25519 (const SignatureBytes& signature, const PublicKey& publicKey,
                    const void* message, size_t messageSize) noexcept;

} // namespace proref::licensing
