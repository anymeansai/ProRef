#pragma once

// The licence store, the key its licences are checked with, and the site updates are downloaded
// from. These are the only copies of these values: change them here. docs/ACTIVATION.md describes
// the store and the licence format.

namespace proref::licensing::config
{

/** The AnyMeans store, for every call to it: /api/activate, /api/deactivate and /api/version.
    HTTPS, with the certificate checked.
*/
inline constexpr const char* serverBaseUrl = "https://store.anymeansaudio.com";

/** The only site the update notice's Download button opens (update/UpdateProtocol.h, isSafeUrl):
    AnyMeans's own, officialDomain or any subdomain of it (dl.anymeansaudio.com, ...). A link from
    the store to anywhere else is never shown or opened.
*/
inline constexpr const char* officialDomain = "anymeansaudio.com";

/** ProRef's product ID at the store. A key activates only the product it was sold for. */
inline constexpr const char* productId = "prod_VogR9uRJf6XFHl";

/** Where users are sent when something goes wrong. */
inline constexpr const char* supportEmail = "support@anymeansaudio.com";

/** The store's Ed25519 public key (RFC 8032): the raw 32 bytes, in hex. It checks the signature
    on every licence the store hands out; the private half never leaves the store.
*/
inline constexpr const char* publicKeyHex = "7acdbd078095b8d36a9c91dfaa2166c820fbb382bc71d8659bfd1153231e2307";

} // namespace proref::licensing::config
