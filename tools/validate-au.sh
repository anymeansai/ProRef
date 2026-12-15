#!/bin/bash
# Validates the ProRef Audio Unit that is installed on this Mac with Apple's auval, the check
# Logic Pro runs before it loads an Audio Unit. Used by the build workflow; it can be run by
# hand too:  bash tools/validate-au.sh
set -uo pipefail

unit="aufx PrRf Anym"   # type, subtype (PLUGIN_CODE) and manufacturer (PLUGIN_MANUFACTURER_CODE)

# The system keeps a registry of Audio Units. Restarting its registrar makes it look at the
# Components folders again; then wait until the unit is listed.
killall -9 AudioComponentRegistrar 2> /dev/null || true

listed=0
for attempt in $(seq 1 20); do
    # Taken whole before it is searched: a search that stops at the first match would cut
    # auval off in mid-list, and that counts as a failure.
    list=$(auval -a 2> /dev/null || true)

    if grep -q "$unit" <<< "$list"; then
        listed=1
        break
    fi
    sleep 3
done

if [ "$listed" -ne 1 ]; then
    echo "The Audio Unit ($unit) is not registered with the system." >&2
    tail -n 20 <<< "$list" >&2
    exit 1
fi

# shellcheck disable=SC2086
auval -v $unit || exit 1

# The plug-in is universal. On an Apple Silicon Mac the check above loaded its arm64 half only,
# so load the Intel half too, under Rosetta, where there is one. (auvaltool itself, so that the
# choice of architecture is not left to the auval launcher.)
if [ "$(uname -m)" = arm64 ] && arch -x86_64 /usr/bin/true 2> /dev/null; then
    echo "Validating the Intel half under Rosetta."
    # shellcheck disable=SC2086
    arch -x86_64 /usr/bin/auvaltool -v $unit || exit 1
fi
