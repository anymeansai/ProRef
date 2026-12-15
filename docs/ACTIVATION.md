# Licence activation: what the plug-in expects from the store

The store is at `https://store.anymeansaudio.com` (the `anymeans-store` Cloudflare Worker); every call the plug-in makes to it, `/api/activate`, `/api/deactivate` and `/api/version`, goes there, and nowhere else. It signs a licence on every successful activation, and the plug-in checks it offline every time it loads. This page describes the store as deployed since 18 November 2026 (format "AMLIC1", the AnyMeans signed-licence format shared by all AnyMeans plug-ins).

**One machine per key.** Every key activates on one computer at a time. To move it, deactivate it on the old computer first (in the plug-in's settings menu). The plug-in does not count machines itself: the store refuses a second one, and the plug-in shows the store's text.

## The store's replies

**`POST /api/activate` with `{"key", "machineId", "productId"}`**

A 200 reply (a new activation, or the same machine activating again):

```json
{ "ok": true,
  "activationToken": "<64 hex: an HMAC only the server can check; stored, never trusted>",
  "license": "AMLIC1|<productId>|<KEY>|<machineId>|<ISO 8601 signing time>",
  "signature": "<standard base64, with padding, of the 64-byte Ed25519 signature over the UTF-8 bytes of license>",
  "activationsUsed": 1, "maxActivations": 1, "alreadyActive": false }
```

- The signature in `signature` is plain Ed25519 (RFC 8032, SHA-512), made with WebCrypto.
- If the store has no signing key, the reply has no `license` or `signature`. **The plug-in treats that as not activated.**

The other replies:

| Status | `code` |
| --- | --- |
| 409 | `activation_limit`: the key is already active on another machine (1 machine per key) |
| 403 | `invalid_key`, `unknown_key` or `wrong_product` |
| 400 | `bad_request` |

Every failure is `{ "ok": false, "code", "error" }`. `error` is text that can be shown to the user as it is. The 409 today reads, word for word:

> This key is already active on another machine. Deactivate it there first (or write to support@anymeansaudio.com).

The plug-in shows it as it is. (It adds "Deactivate it on the other computer, or contact support@anymeansaudio.com." only to a 409 text that does not already name the support address.)

**`POST /api/deactivate` with `{"key", "machineId"}`**

This returns 200, or 403. A 403 with `code: "not_active_here"` means this machine no longer holds the key.

**`GET /api/version?product=prod_VogR9uRJf6XFHl`** (the daily update check, not part of activation)

The reply for ProRef in the shape the store's Worker writes for every product (`handleVersion`: compact), shown with no installer links set at the store:

```json
{"ok":true,"product":"ProRef","latestVersion":"0.1.0","downloadUrl":null,"downloadUrlMac":null,"notesUrl":"https://anymeansaudio.com/proref","message":null}
```

`downloadUrl` (the Windows installer) and `downloadUrlMac` are the store's `DOWNLOAD_URL_PROREF` and `DOWNLOAD_URL_PROREF_MAC` settings, or `null` when they are not set; which of the two the live store has set could not be checked from the build machine, which cannot reach it. The notice's Download button opens `downloadUrlMac` on a Mac and `downloadUrl` on Windows (on any other system, nothing), and only if that link is on anymeansaudio.com or one of its subdomains: a link elsewhere, such as GitHub, counts as none. If it is `null`, or refused, there is no Download button; `notesUrl` is never opened in its place. `latestVersion: null` means no release, and an empty or `null` `message` means the plug-in writes its own text ("ProRef 0.2.0 is available"). Any other reply, such as the 404 `{"ok":false,"code":"unknown_product",...}`, is ignored.

## What the plug-in checks, at activation and at every load (offline)

1. The signature verifies over the UTF-8 bytes of the stored `license` string. The Ed25519 public key is raw 32 bytes, hex `7acdbd078095b8d36a9c91dfaa2166c820fbb382bc71d8659bfd1153231e2307`.
2. The `license` splits on `|` into exactly five fields:
   - `"AMLIC1"`;
   - the product ID, which must be ProRef's, `prod_VogR9uRJf6XFHl`;
   - the key, which must equal the stored key (normalised);
   - the machine ID, which must equal **this** computer's ID, worked out again at load;
   - a signing time, which is not checked.

The plug-in is activated only if all of that holds. Otherwise it shows the key panel; it never locks the user out for good.

- **Key normalisation:** upper case; every character outside 0–9 and A–Z removed; and the look-alikes O → 0, I and L → 1. This is done before sending, and the key is stored exactly as sent.
- **Machine ID:** `SHA-256("AnyMeans:" + juce::SystemStats::getUniqueDeviceID())` as lower-case hex. The raw ID is never sent or stored.
- **Stored** in the per-user settings, never in DAW projects: the key, the token, the license and the signature. Deactivating deletes all four, but only after the store confirms with 200, or with a 403 `not_active_here`.

## Where ProRef stands at the store

ProRef's product ID is `prod_VogR9uRJf6XFHl`. The store's activation spec lists it (checked on 15 December 2026), and ProRef accepts only this ID.

So builds are made with the lock on (`PROREF_REQUIRE_ACTIVATION=ON`, the default): until this computer is activated the plug-in passes the audio through untouched and shows the key panel. `-DPROREF_REQUIRE_ACTIVATION=OFF` makes a development build that works without a key; it is never what ships.

Not yet done: a real activation and deactivation with a ProRef test key against the live store. The plug-in's side is covered by the tests in `tests/activation/`, which use a stand-in for the store. No test key is kept in this repository.
