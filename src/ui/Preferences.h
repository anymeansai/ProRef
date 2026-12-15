#pragma once

#include "Editor.h"

namespace proref::ui
{

/** The user's global interface preferences: the look and the window size.

    These are not session state. They live in a small settings file in the user's
    application-data folder and are shared by every ProRef instance in the process:
    hold this through a juce::SharedResourcePointer and register as a Listener to
    follow changes made from another window.

    Everything here, including all file access, happens on the message thread.
*/
class Preferences final
{
public:
    Preferences();
    ~Preferences();

    class Listener
    {
    public:
        virtual ~Listener() = default;
        virtual void themePreferenceChanged (ThemeId) = 0;
        virtual void windowScalePreferenceChanged (float) = 0;
    };

    static constexpr float minWindowScale = 0.75f;
    static constexpr float maxWindowScale = 2.5f;

    ThemeId getTheme() const noexcept          { return theme; }
    float getWindowScale() const noexcept      { return windowScale; }

    /** Stores the look and tells every listener. */
    void setTheme (ThemeId);

    /** Stores the window size. Listeners are only told when asked to: a window that is
        being dragged to a new size should not drag every other window along with it.
    */
    void setWindowScale (float newScale, bool notifyListeners);

    void addListener (Listener*);
    void removeListener (Listener*);

private:
    void read();
    void write (const char* key, const juce::String& value);

    juce::InterProcessLock fileLock;
    std::unique_ptr<juce::PropertiesFile> file;
    juce::ListenerList<Listener> listeners;

    ThemeId theme = defaultTheme;
    float windowScale = 1.0f;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (Preferences)
};

} // namespace proref::ui
