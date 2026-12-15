// Every test: ProRefTests [filter]
//
// They need JUCE's message loop (the store's replies come back on it) but no display: no window is put
// on screen, and nothing reaches the network or the user's own settings.

#include "TestFramework.h"

#include <juce_gui_basics/juce_gui_basics.h>

int main (int argc, char* argv[])
{
   #if JUCE_LINUX || JUCE_BSD
    // As in the snapshot tool: JUCE's own X error handlers, should anything touch the display.
    juce::JUCEApplicationBase::createInstance = [] () -> juce::JUCEApplicationBase* { return nullptr; };
   #endif

    const juce::ScopedJuceInitialiser_GUI gui;
    return test::runAll (argc, argv);
}
