#pragma once

#include <juce_core/juce_core.h>

namespace proref::licensing
{

/** The anonymous ID of a computer that a licence is tied to: SHA-256 of "AnyMeans:" followed by
    the device's own ID, as 64 lower-case hex digits. The device's ID itself is never sent or
    stored. Returns an empty string if there is no device ID to start from.
*/
juce::String machineIdFromDeviceId (const juce::String& deviceId);

/** This computer's ID, from juce::SystemStats::getUniqueDeviceID() (the IOPlatformUUID on a Mac).
    Worked out once per process; any thread. Empty if the system gives no device ID.
*/
juce::String thisMachineId();

/** True for 64 lower-case hex digits. */
bool isWellFormedMachineId (const juce::String&);

} // namespace proref::licensing
