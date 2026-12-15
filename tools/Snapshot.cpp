// The UI snapshot tool: ProRefSnapshot <output folder>
//
// Renders the interface to PNG files without putting a window on screen: the whole window as it
// opens, the window waiting for a licence key, and the knob on its own (the part the rest of the
// skin is built around). Nothing reaches the network or the user's own settings.

#include "PluginProcessor.h"
#include "licensing/Activation.h"
#include "licensing/MachineId.h"
#include "ui/Editor.h"
#include "ui/Knob.h"
#include "ui/LookAndFeel.h"

#include <juce_gui_basics/juce_gui_basics.h>

#include <cstdio>
#include <memory>

namespace
{
    bool writePng (const juce::Image& image, const juce::File& file)
    {
        file.deleteFile();
        juce::FileOutputStream stream (file);

        if (! stream.openedOk())
            return false;

        juce::PNGImageFormat png;
        const auto ok = png.writeImageToStream (image, stream);
        std::printf ("%s  %d x %d  %s\n", ok ? "wrote" : "FAILED", image.getWidth(), image.getHeight(), file.getFullPathName().toRawUTF8());
        return ok;
    }

    void pump (int milliseconds)
    {
        juce::MessageManager::getInstance()->runDispatchLoopUntil (milliseconds);
    }

    /** A transport that is never asked: the locked window is only drawn. */
    struct NoTransport final : public proref::licensing::Transport
    {
        proref::licensing::Reply post (const juce::String&, const juce::String&, int) override   { return {}; }
        void cancel() override {}
    };

    //==============================================================================
    /** A piece of the chassis with knobs on it, each showing a value. */
    class KnobSheet final : public juce::Component
    {
    public:
        struct Entry
        {
            proref::ui::KnobSize size;
            const char* caption;
            double value;
            const char* suffix;
        };

        KnobSheet (int width, int height, std::initializer_list<Entry> entries, int spacing)
        {
            setLookAndFeel (&lookAndFeel);
            setOpaque (true);
            setSize (width, height);

            auto index = 0;
            const auto first = width / 2 - spacing * (static_cast<int> (entries.size()) - 1) / 2;

            for (const auto& entry : entries)
            {
                auto* knob = knobs.add (new proref::ui::KnobSlider (entry.size, entry.caption));
                addAndMakeVisible (knob);
                knob->setRange (0.0, 100.0, 0.1);
                knob->setGlowFollowsValue (true);

                const juce::String suffix (entry.suffix);
                knob->textFromValueFunction = [suffix] (double v) { return juce::String (juce::roundToInt (v)) + suffix; };
                knob->setValue (entry.value, juce::dontSendNotification);
                knob->updateText();
                knob->setRingCentre ({ first + spacing * index++, height / 2 - 8 });
            }

            // The knobs make their value boxes in the look they are told of here.
            sendLookAndFeelChange();

            for (auto* knob : knobs)
                knob->updateText();
        }

        ~KnobSheet() override
        {
            knobs.clear();
            setLookAndFeel (nullptr);
        }

        void paint (juce::Graphics& g) override
        {
            lookAndFeel.getSkin().fillPanel (g, getLocalBounds());
            lookAndFeel.getSkin().drawPanelEdge (g, getLocalBounds());
        }

    private:
        proref::ui::ProRefLookAndFeel lookAndFeel;
        juce::OwnedArray<proref::ui::KnobSlider> knobs;
    };
}

int main (int argc, char* argv[])
{
   #if JUCE_LINUX || JUCE_BSD
    // JUCE's own X error handlers, should anything touch the display.
    juce::JUCEApplicationBase::createInstance = [] () -> juce::JUCEApplicationBase* { return nullptr; };
   #endif

    const juce::ScopedJuceInitialiser_GUI gui;

    if (argc < 2)
    {
        std::printf ("usage: ProRefSnapshot <output folder>\n");
        return 2;
    }

    const auto folder = juce::File::getCurrentWorkingDirectory().getChildFile (juce::String::fromUTF8 (argv[1]));

    if (! folder.createDirectory())
    {
        std::printf ("cannot create %s\n", folder.getFullPathName().toRawUTF8());
        return 1;
    }

    auto ok = true;

    // The knob, alone and large, as it would look on a high-density display.
    {
        KnobSheet sheet (360, 320, { { proref::ui::KnobSize::large, "TONE", 50.0, "%" } }, 0);
        ok = writePng (sheet.createComponentSnapshot (sheet.getLocalBounds(), true, 3.0f), folder.getChildFile ("knob.png")) && ok;
    }

    // The same knob through its travel, and the small one beside it.
    {
        using Size = proref::ui::KnobSize;
        KnobSheet sheet (1120, 320, { { Size::large, "OFF", 0.0, "%" },
                                      { Size::large, "TONE", 50.0, "%" },
                                      { Size::large, "FULL", 100.0, "%" },
                                      { Size::small, "SMOOTH", 33.0, "%" },
                                      { Size::small, "CEILING", 80.0, "%" } }, 216);
        ok = writePng (sheet.createComponentSnapshot (sheet.getLocalBounds(), true, 2.0f), folder.getChildFile ("knob-states.png")) && ok;
    }

    // The window as it opens.
    {
        proref::Processor processor;
        std::unique_ptr<juce::AudioProcessorEditor> editor (processor.createEditor());
        editor->setSize (proref::Editor::baseWidth, proref::Editor::baseHeight);
        pump (50);
        ok = writePng (editor->createComponentSnapshot (editor->getLocalBounds(), true, 2.0f), folder.getChildFile ("window.png")) && ok;
    }

    // The window waiting for a licence key.
    {
        const auto scratch = juce::File::getSpecialLocation (juce::File::tempDirectory)
                                 .getNonexistentChildFile ("proref-snapshot", "", false);
        scratch.createDirectory();

        {
            proref::licensing::Activation::Options options;
            options.transport = std::make_shared<NoTransport>();
            options.file = scratch.getChildFile ("ProRef.activation");
            options.serverBaseUrl = "https://store.invalid";
            options.machineId = proref::licensing::thisMachineId();

            proref::Processor processor (std::make_shared<proref::licensing::Activation> (options));
            std::unique_ptr<juce::AudioProcessorEditor> editor (processor.createEditor());
            editor->setSize (proref::Editor::baseWidth, proref::Editor::baseHeight);
            pump (50);
            ok = writePng (editor->createComponentSnapshot (editor->getLocalBounds(), true, 2.0f), folder.getChildFile ("window-locked.png")) && ok;
        }

        scratch.deleteRecursively();
    }

    return ok ? 0 : 1;
}
