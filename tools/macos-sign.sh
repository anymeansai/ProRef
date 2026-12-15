#!/bin/bash
# Developer ID signing and Apple notarisation for the macOS build (GitHub Actions).
#
#   macos-sign.sh setup                 import the certificates into a temporary keychain and write
#                                       the notary key; prints signed=true|false to $GITHUB_OUTPUT and
#                                       the identities' full names to $GITHUB_ENV (see below)
#   macos-sign.sh sign <bundle>...      sign plug-in bundles (hardened runtime, secure timestamp)
#   macos-sign.sh notarize <file>       submit a .zip or .pkg to Apple and wait for "Accepted"
#   macos-sign.sh staple <path>...      staple the notarisation ticket and check it
#   macos-sign.sh cleanup               delete the keychain and every decoded key file
#
# setup reads these repository secrets from the environment (never printed):
#   MACOS_APP_CERT_P12_BASE64, MACOS_INSTALLER_CERT_P12_BASE64, MACOS_CERT_P12_PASSWORD,
#   ASC_API_KEY_ID, ASC_API_ISSUER_ID, ASC_API_KEY_P8_BASE64
# If any is missing, setup names the missing ones, prints signed=false and the build carries on
# with the unsigned (ad hoc) packages as before.
#
# The repository names the team only by its ID. The identities' full names ("Developer ID Application:
# <name> (TEAM_ID)" and "Developer ID Installer: <name> (TEAM_ID)", <name> being the one Apple registered
# for the team, which the certificates carry) are read from the keychain once the certificates are in it,
# and setup hands them to the later steps as MACOS_APP_IDENTITY and MACOS_INSTALLER_IDENTITY ($GITHUB_ENV).
set -euo pipefail

TEAM_ID="2UX2878V62"
APP_IDENTITY="${MACOS_APP_IDENTITY:-}"
INSTALLER_IDENTITY="${MACOS_INSTALLER_IDENTITY:-}"

work="${RUNNER_TEMP:-/tmp}/proref-signing"
keychain="$work/app-signing.keychain-db"
notary_key="$work/AuthKey.p8"

output() { if [ -n "${GITHUB_OUTPUT:-}" ]; then echo "$1" >> "$GITHUB_OUTPUT"; fi; }
environment() { if [ -n "${GITHUB_ENV:-}" ]; then echo "$1" >> "$GITHUB_ENV"; fi; }

decode() # <secret name> <destination>: base64 from the named variable, nothing echoed
{
    local name="$1" destination="$2"
    if ! printf '%s' "${!name}" | base64 --decode > "$destination" 2> /dev/null || [ ! -s "$destination" ]; then
        echo "::error::The secret $name could not be decoded from base64. Ask Nova to upload it again."
        return 1
    fi
}

find_identity() # <kind> <secret name> [security find-identity options]: the full name of the one valid
{               # "<kind>: <name> (TEAM_ID)" identity in the keychain, or an error saying what is wrong
    local kind="$1" secret="$2" listing matches count
    shift 2
    # security find-identity -v lists the valid identities as:  1) <SHA-1> "Developer ID Application: <name> (<team>)"
    if ! listing="$(security find-identity -v "$@" "$keychain")"; then
        echo "::error::Could not list the identities in the signing keychain." >&2
        return 1
    fi
    matches="$(printf '%s\n' "$listing" \
        | sed -n -E 's/^[[:space:]]*[0-9]+\)[[:space:]]+([0-9A-Fa-f]{40})[[:space:]]+"(.*)"[[:space:]]*$/\1 \2/p' \
        | awk -v prefix="$kind: " -v suffix=" ($TEAM_ID)" '{
              name = substr($0, 42)
              if (length(name) > length(prefix) + length(suffix) &&
                  substr(name, 1, length(prefix)) == prefix &&
                  substr(name, length(name) - length(suffix) + 1) == suffix)
                  print
          }' \
        | sort -u)"
    count="$(printf '%s' "$matches" | grep -c '^' || true)"
    if [ "$count" -eq 0 ]; then
        echo "::error::The keychain has no valid \"$kind: ... ($TEAM_ID)\" identity: check $secret." >&2
        return 1
    fi
    if [ "$count" -gt 1 ]; then
        echo "::error::The keychain has $count different valid \"$kind: ... ($TEAM_ID)\" identities, so it is not clear which one to sign with: $secret should hold exactly one." >&2
        return 1
    fi
    printf '%s\n' "${matches#* }"
}

setup()
{
    local missing=()
    for name in MACOS_APP_CERT_P12_BASE64 MACOS_INSTALLER_CERT_P12_BASE64 MACOS_CERT_P12_PASSWORD \
                ASC_API_KEY_ID ASC_API_ISSUER_ID ASC_API_KEY_P8_BASE64; do
        if [ -z "${!name:-}" ]; then missing+=("$name"); fi
    done

    if [ "${#missing[@]}" -gt 0 ]; then
        echo "::warning::Not signing or notarising: these repository secrets are missing or empty: ${missing[*]}. Ask Nova to add them to this repository (Settings > Secrets and variables > Actions). The macOS downloads are built unsigned, as before."
        output "signed=false"
        return 0
    fi

    rm -rf "$work"
    mkdir -p "$work"
    chmod 700 "$work"

    local password
    password="$(uuidgen)"
    security create-keychain -p "$password" "$keychain"
    security set-keychain-settings -lut 21600 "$keychain"
    security unlock-keychain -p "$password" "$keychain"

    decode MACOS_APP_CERT_P12_BASE64 "$work/app.p12"
    decode MACOS_INSTALLER_CERT_P12_BASE64 "$work/installer.p12"
    for p12 in app installer; do
        if ! security import "$work/$p12.p12" -P "$MACOS_CERT_P12_PASSWORD" -A -t cert -f pkcs12 -k "$keychain" > /dev/null; then
            echo "::error::Importing the $p12 certificate failed: MACOS_CERT_P12_PASSWORD may not match, or the .p12 is damaged. Ask Nova to check both."
            return 1
        fi
    done
    rm -f "$work/app.p12" "$work/installer.p12"

    security list-keychains -d user -s "$keychain" $(security list-keychains -d user | tr -d '"')
    security set-key-partition-list -S apple-tool:,apple:,codesign: -s -k "$password" "$keychain" > /dev/null

    # The same checks as always (code signing for the application identity, any valid identity for the
    # installer one), now also reading the exact names that the signing steps then use.
    APP_IDENTITY="$(find_identity "Developer ID Application" MACOS_APP_CERT_P12_BASE64 -p codesigning)" || return 1
    INSTALLER_IDENTITY="$(find_identity "Developer ID Installer" MACOS_INSTALLER_CERT_P12_BASE64)" || return 1
    environment "MACOS_APP_IDENTITY=$APP_IDENTITY"
    environment "MACOS_INSTALLER_IDENTITY=$INSTALLER_IDENTITY"

    decode ASC_API_KEY_P8_BASE64 "$notary_key"
    chmod 600 "$notary_key"

    echo "Signing identities imported for team $TEAM_ID."
    output "signed=true"
}

sign()
{
    if [ -z "$APP_IDENTITY" ]; then
        APP_IDENTITY="$(find_identity "Developer ID Application" MACOS_APP_CERT_P12_BASE64 -p codesigning)"
    fi
    for bundle in "$@"; do
        codesign --force --options runtime --timestamp --sign "$APP_IDENTITY" --keychain "$keychain" "$bundle"
        codesign --verify --strict --verbose=2 "$bundle"
    done
}

notarize()
{
    local file="$1" result status id
    result="$(xcrun notarytool submit "$file" --key "$notary_key" --key-id "$ASC_API_KEY_ID" \
                --issuer "$ASC_API_ISSUER_ID" --wait --timeout 45m --output-format json)" || true
    status="$(printf '%s' "$result" | python3 -c 'import json,sys; print(json.load(sys.stdin).get("status",""))' 2> /dev/null || true)"
    id="$(printf '%s' "$result" | python3 -c 'import json,sys; print(json.load(sys.stdin).get("id",""))' 2> /dev/null || true)"
    echo "Notarisation of $(basename "$file"): ${status:-no answer} (submission ${id:-unknown})"

    if [ "$status" != "Accepted" ]; then
        printf '%s\n' "$result"
        if [ -n "$id" ]; then
            xcrun notarytool log "$id" --key "$notary_key" --key-id "$ASC_API_KEY_ID" --issuer "$ASC_API_ISSUER_ID" || true
        fi
        echo "::error::Apple did not accept $(basename "$file") for notarisation (status: ${status:-none}). If the message is about the API key's role or permissions, tell Nova: she can issue the key with a higher role."
        return 1
    fi
}

staple()
{
    for path in "$@"; do
        xcrun stapler staple "$path"
        xcrun stapler validate "$path"
    done
}

cleanup()
{
    if [ -f "$keychain" ]; then
        security delete-keychain "$keychain" || true
    fi
    rm -rf "$work"
}

command="${1:-}"
shift || true
case "$command" in
    setup)    setup ;;
    sign)     sign "$@" ;;
    notarize) notarize "$@" ;;
    staple)   staple "$@" ;;
    cleanup)  cleanup ;;
    *)        echo "usage: $0 setup|sign|notarize|staple|cleanup" >&2; exit 2 ;;
esac
