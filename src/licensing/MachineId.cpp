#include "MachineId.h"

#include <juce_cryptography/juce_cryptography.h>

namespace proref::licensing
{

juce::String machineIdFromDeviceId (const juce::String& deviceId)
{
    if (deviceId.trim().isEmpty())
        return {};

    const auto salted = "AnyMeans:" + deviceId;
    return juce::SHA256 (salted.toRawUTF8(), salted.getNumBytesAsUTF8()).toHexString();
}

juce::String thisMachineId()
{
    static const auto id = machineIdFromDeviceId (juce::SystemStats::getUniqueDeviceID());
    return id;
}

bool isWellFormedMachineId (const juce::String& id)
{
    return id.length() == 64 && id.containsOnly ("0123456789abcdef");
}

} // namespace proref::licensing
