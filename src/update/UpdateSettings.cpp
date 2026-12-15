#include "UpdateSettings.h"

#include "SettingsFile.h"
#include "Version.h"

namespace proref::update
{
namespace
{
    constexpr const char* enabledKey   = "checkForUpdates";
    constexpr const char* lastCheckKey = "updateLastCheck";
    constexpr const char* versionKey   = "updateVersion";
    constexpr const char* productKey   = "updateProduct";
    constexpr const char* messageKey   = "updateMessage";
    constexpr const char* downloadKey  = "updateDownloadUrl";
    constexpr const char* dismissedKey = "updateDismissed";

    constexpr int maximumStoredVersionLength = 40;

    juce::PropertiesFile::Options fileOptions (juce::InterProcessLock* lock)
    {
        auto options = settings::fileOptions();
        options.processLock = lock;
        return options;
    }

    juce::String safeUrl (const juce::String& url)
    {
        return isSafeUrl (url) ? url : juce::String();
    }
}

UpdateSettings::UpdateSettings (const juce::File& settingsFile, const juce::String& lockName)
    : lock (lockName.isNotEmpty() ? std::make_unique<juce::InterProcessLock> (lockName) : nullptr)
{
    file = std::make_unique<juce::PropertiesFile> (settingsFile, fileOptions (lock.get()));
}

UpdateSettings::~UpdateSettings()
{
    file.reset();       // (it saves anything unsaved, under the lock, on the way out)
}

bool UpdateSettings::reloadIfCurrent()
{
    // If an earlier change could not be saved (a read-only profile, say), what is here stands for
    // as long as this object lives: the file is left out of it.
    return ! file->needsToBeSaved() && file->reload();
}

void UpdateSettings::save()
{
    file->saveIfNeeded();   // failure just means the change lasts for this session
}

bool UpdateSettings::isDue (std::optional<juce::int64> lastCheckMs, juce::int64 nowMs, juce::int64 intervalMs) noexcept
{
    // A last check in the future means that the clock has been put back since: due.
    return ! lastCheckMs.has_value() || nowMs < *lastCheckMs || nowMs - *lastCheckMs >= intervalMs;
}

UpdateState UpdateSettings::read()
{
    reloadIfCurrent();

    UpdateState state;
    state.enabled = file->getValue (enabledKey).trim() != "0";

    const auto last = file->getValue (lastCheckKey).trim();

    if (last.isNotEmpty() && last.length() <= 18 && last.containsOnly ("0123456789"))
        state.lastCheckMs = last.getLargeIntValue();

    const auto version = file->getValue (versionKey).trim();

    if (version.length() <= maximumStoredVersionLength && parseVersion (version).has_value())
    {
        state.release.version = version;
        state.release.product = oneLine (file->getValue (productKey), maximumProductLength);
        state.release.message = oneLine (file->getValue (messageKey), maximumMessageLength);
        state.release.downloadUrl = safeUrl (file->getValue (downloadKey).trim());
    }

    state.dismissed = oneLine (file->getValue (dismissedKey), maximumStoredVersionLength);
    return state;
}

void UpdateSettings::setEnabled (bool shouldBeEnabled)
{
    reloadIfCurrent();
    file->setValue (enabledKey, shouldBeEnabled ? "1" : "0");
    save();
}

void UpdateSettings::setRelease (const Release& release)
{
    const auto known = release.version.isNotEmpty();

    reloadIfCurrent();
    file->setValue (versionKey, known ? release.version : juce::String());
    file->setValue (productKey, known ? release.product : juce::String());
    file->setValue (messageKey, known ? release.message : juce::String());
    file->setValue (downloadKey, known ? release.downloadUrl : juce::String());
    save();
}

void UpdateSettings::setDismissed (const juce::String& version)
{
    reloadIfCurrent();
    file->setValue (dismissedKey, version);
    save();
}

bool UpdateSettings::claimCheckIfDue (juce::int64 nowMs, juce::int64 intervalMs)
{
    // Held across reading the time and writing the new one. (The file's own reading and saving take
    // the same lock again, which they may: it counts.) If it cannot be had, the check goes ahead.
    std::unique_ptr<juce::InterProcessLock::ScopedLockType> held;

    if (lock != nullptr)
        held = std::make_unique<juce::InterProcessLock::ScopedLockType> (*lock);

    const auto state = read();

    if (! state.enabled || ! isDue (state.lastCheckMs, nowMs, intervalMs))
        return false;

    file->setValue (lastCheckKey, juce::String (nowMs));
    save();
    return true;
}

} // namespace proref::update
