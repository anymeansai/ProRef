#include "Preferences.h"

#include "SettingsFile.h"

#include <cmath>

namespace proref::ui
{
namespace
{
    constexpr const char* themeKey = "theme";
    constexpr const char* scaleKey = "windowScale";

    constexpr const char* themeNames[numThemes] = { "ember" };     // a look stored by an older version that is gone now reads as this one

    juce::PropertiesFile::Options fileOptions (juce::InterProcessLock& lock)
    {
        auto options = settings::fileOptions();
        options.processLock = &lock;             // several hosts may run the plug-in at once
        return options;
    }

    float sanitiseScale (double scale) noexcept
    {
        if (! std::isfinite (scale))
            return 1.0f;

        // Kept to three decimals, which is how it is stored.
        const auto rounded = static_cast<float> (std::round (scale * 1000.0) / 1000.0);
        return juce::jlimit (Preferences::minWindowScale, Preferences::maxWindowScale, rounded);
    }
}

Preferences::Preferences()
    : fileLock (settings::lockName)
{
    JUCE_ASSERT_MESSAGE_THREAD

    file = std::make_unique<juce::PropertiesFile> (fileOptions (fileLock));
    read();
}

Preferences::~Preferences()
{
    JUCE_ASSERT_MESSAGE_THREAD
}

void Preferences::read()
{
    const auto storedTheme = file->getValue (themeKey);

    for (int i = 0; i < numThemes; ++i)
        if (storedTheme == themeNames[i])
            theme = static_cast<ThemeId> (i);

    windowScale = sanitiseScale (file->getDoubleValue (scaleKey, static_cast<double> (windowScale)));
}

void Preferences::write (const char* key, const juce::String& value)
{
    // Pick up whatever another process has stored since, and change only this one value.
    // If an earlier choice could not be saved, the file is left out of it: what was chosen
    // here stands for the rest of the session.
    const auto fileIsCurrent = ! file->needsToBeSaved() && file->reload();

    file->setValue (key, value);
    file->saveIfNeeded();   // failure (a read-only profile, say) just means the choice lasts for this session

    // The other value is now the one from the file. Nobody is told: it is there for new windows.
    if (fileIsCurrent)
        read();
}

void Preferences::setTheme (ThemeId newTheme)
{
    JUCE_ASSERT_MESSAGE_THREAD

    if (newTheme != theme)
    {
        theme = newTheme;
        write (themeKey, themeNames[juce::jlimit (0, numThemes - 1, static_cast<int> (theme))]);
    }

    // Always passed on: a look that was picked up from the file is not on show anywhere yet.
    listeners.call ([newTheme] (Listener& l) { l.themePreferenceChanged (newTheme); });
}

void Preferences::setWindowScale (float newScale, bool notifyListeners)
{
    JUCE_ASSERT_MESSAGE_THREAD

    const auto scale = sanitiseScale (newScale);

    if (std::abs (scale - windowScale) > 1.0e-4f)
    {
        windowScale = scale;
        write (scaleKey, juce::String (windowScale, 3));
    }

    // Always passed on: a window that was resized by hand may need to snap back to the stored size.
    if (notifyListeners)
        listeners.call ([scale] (Listener& l) { l.windowScalePreferenceChanged (scale); });
}

void Preferences::addListener (Listener* listener)        { listeners.add (listener); }
void Preferences::removeListener (Listener* listener)     { listeners.remove (listener); }

} // namespace proref::ui
