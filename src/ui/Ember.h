#pragma once

#include <map>
#include <tuple>

#include <juce_gui_basics/juce_gui_basics.h>

/** Ember: the AnyMeans hardware look, shared by every AnyMeans plug-in.

    A near-black anodised chassis, dark knobs with a machined metal collar, LED-segment value
    rings and glass screens. Colour appears only as light: the heat ramp (plum, magenta, coral,
    orange, pale yellow) on rings, meters and screens, and a warm glow on anything switched on.

    This file knows nothing about a particular plug-in. It holds the palette, the two typefaces
    (Space Grotesk for labels, DM Mono for numbers) and the drawing of every shared part: chassis,
    grooves, keys, lamps, switches, knobs, faders, screen bezels and glass. A plug-in lays its
    controls out and calls these; to reuse the look in another plug-in, copy Ember.h / Ember.cpp
    and provide ember::fontSources() (see below).

    All sizes are in editor units. Everything here runs on the message thread.
*/
namespace ember
{

//==============================================================================
namespace col
{
    // Chassis
    inline const juce::Colour chassisHi   { 0xff1d2029 };
    inline const juce::Colour chassis     { 0xff13151a };
    inline const juce::Colour chassisLo   { 0xff0c0d11 };
    inline const juce::Colour panel       { 0xff171a20 };   ///< cards over the chassis (dialogs, menus)
    inline const juce::Colour panelEdge   { 0xff2b2f39 };

    // Printing on the chassis
    inline const juce::Colour ink         { 0xffe8ebf2 };   ///< values and titles
    inline const juce::Colour inkSoft     { 0xff98a0b2 };   ///< captions
    inline const juce::Colour inkFaint    { 0xff848b9c };   ///< scale numbers, tags
    inline const juce::Colour keyText     { 0xffa7aebe };
    inline const juce::Colour tick        { 0xff5a6070 };

    // Light
    inline const juce::Colour glow        { 0xfff9a13a };   ///< the ember: every glow is this colour
    inline const juce::Colour lit         { 0xfffce7a0 };   ///< text and marks of something switched on
    inline const juce::Colour lamp        { 0xffffe2b0 };
    inline const juce::Colour lampOff     { 0xff3a3f4b };
    inline const juce::Colour ledOff      { 0xff272b35 };
    inline const juce::Colour pointer     { 0xfffff6dc };
    inline const juce::Colour alert       { 0xffff8a66 };   ///< ceiling line, overs, bypass

    // Screens
    inline const juce::Colour screenInk   { 0xfffff1d6 };
    inline const juce::Colour screenSoft  { 0xffa2a9b8 };
    inline const juce::Colour screenFaint { 0xff7f8798 };
    inline const juce::Colour hot         { 0xfffff6e2 };   ///< white-hot lines
    inline const juce::Colour glassHi     { 0xff141821 };
    inline const juce::Colour glass       { 0xff0b0d12 };
    inline const juce::Colour glassLo     { 0xff06070a };
    inline const juce::Colour well        { 0xff07080a };
}

/** The LED ramp, 0 (plum) to 1 (pale yellow): value rings and segment meters. */
juce::Colour heat (float position) noexcept;

/** The screen fill: a vertical gradient from nearly black at `bottomY` through the heat ramp to
    pale yellow at `topY`. Level drawings on a screen are filled with it. */
juce::ColourGradient heatFill (float topY, float bottomY);

//==============================================================================
// Type

/** The six font files. Each plug-in defines ember::fontSources() once and returns its embedded
    copies (binary data); Ember loads them on first use and keeps them while any editor is open. */
struct FontSources
{
    struct Data { const void* data = nullptr; size_t size = 0; };

    Data labelRegular, labelMedium, labelSemibold;   ///< Space Grotesk
    Data monoLight, monoRegular, monoMedium;          ///< DM Mono
};

FontSources fontSources();   // defined by the plug-in

enum class Weight { light, regular, medium, semibold };

/** Space Grotesk at `size` (the em size, as in a design tool). `tracking` is extra letter spacing
    in ems: captions use 0.12 to 0.18. Making a Font allocates: keep them, do not build them in
    paint code that runs every frame. */
juce::Font label (float size, Weight = Weight::semibold, float tracking = 0.0f);

/** DM Mono at `size`, for numbers. */
juce::Font mono (float size, Weight = Weight::regular, float tracking = 0.0f);

/** Keeps the typefaces (and the knob images drawKnobBody() has made) loaded. An editor holds a
    juce::SharedResourcePointer<ember::Typefaces> for as long as it is open. */
struct Typefaces
{
    Typefaces();

    juce::Typeface::Ptr labelRegular, labelMedium, labelSemibold, monoLight, monoRegular, monoMedium;

    std::map<std::tuple<int, bool, int>, juce::Image> knobBodies;   // size, knurled, scale * 64
};

enum class Align { left, centre, right };

float textWidth (const juce::Font&, const juce::String&);

/** One line of text placed by its baseline, in the current colour. */
void text (juce::Graphics&, const juce::Font&, const juce::String&, float x, float baseline, Align = Align::left);

/** The same with a soft halo of `halo` behind it, as lit text on a screen has. */
void glowText (juce::Graphics&, const juce::Font&, const juce::String&, float x, float baseline, Align,
               juce::Colour colour, juce::Colour halo, int haloRadius);

/** "-3.0" with a real minus sign, as numbers are printed everywhere in this look. */
juce::String withMinus (const juce::String& number);

//==============================================================================
// Chassis

void chassis (juce::Graphics&, juce::Rectangle<float> bounds);

void grooveH (juce::Graphics&, float x, float y, float width);
void grooveV (juce::Graphics&, float x, float y, float height);
void grooveDashed (juce::Graphics&, float x, float y, float width);

/** A blurred shadow of `shape`. */
void shadow (juce::Graphics&, const juce::Path& shape, juce::Colour, int blur, juce::Point<int> offset = {});

//==============================================================================
// Keys and switches

/** How far a key's shadow reaches past it: components that draw a key are this much larger
    than the key on every side. */
inline constexpr int keyMargin = 6;

struct KeyState
{
    bool on = false, hot = false, down = false;
};

/** A raised key; pressed in while `on` or `down`. */
void key (juce::Graphics&, juce::Rectangle<float> bounds, KeyState, float radius = 6.0f);

/** The text colour that goes with key(). */
juce::Colour keyTextColour (KeyState, bool alertWhenOn = false) noexcept;

void lamp (juce::Graphics&, juce::Point<float> centre, bool on, juce::Colour light = col::lamp);

/** The recessed well of a segmented selector, and the raised segment of the chosen option. */
void well (juce::Graphics&, juce::Rectangle<float> bounds, float radius = 7.0f);
void wellSegment (juce::Graphics&, juce::Rectangle<float> bounds, float radius = 5.0f);

/** A 26 x 14 slide switch. */
void powerSwitch (juce::Graphics&, juce::Rectangle<float> bounds, bool on, bool hot);

/** A slim bar that fills from the left, 0..1, for small activity read-outs. */
void activityBar (juce::Graphics&, juce::Rectangle<float> bounds, float proportion);

/** A flat key on a screen: an outline, lit while `on`. */
void softKey (juce::Graphics&, juce::Rectangle<float> bounds, KeyState);
juce::Colour softKeyTextColour (KeyState) noexcept;

//==============================================================================
// Knobs

/** The angles of a knob's travel, clockwise from 12 o'clock: 7:30 to 4:30. */
inline constexpr float knobStart = juce::MathConstants<float>::pi * 1.25f;
inline constexpr float knobEnd   = juce::MathConstants<float>::pi * 2.75f;

/** Shadow, well, metal collar and cap of a knob whose LED ring fits a square of `size` around
    `centre`. `knurled`: the large collar with a milled edge. The shadow falls up to 8 % of
    `size` below the square. Slow (hundreds of small fills): draw it into an image once. */
void knobBody (juce::Graphics&, juce::Point<float> centre, float size, bool knurled);

/** The body above as an image at `scale` pixels per unit, made once and kept. Draw it with
    drawKnobBody(), which puts it in the right place. */
void drawKnobBody (juce::Graphics&, juce::Point<float> centre, int size, bool knurled);

/** The value ring: `segments` LEDs, lit up to `proportion` (0..1). */
void ledRing (juce::Graphics&, juce::Point<float> centre, float size, float proportion,
              int segments, float strokeWidth, bool hot);

/** The lit pointer line on the cap. */
void knobPointer (juce::Graphics&, juce::Point<float> centre, float size, float proportion, bool knurled);

//==============================================================================
// Faders

void faderTrack (juce::Graphics&, juce::Rectangle<float> bounds);
void faderCap (juce::Graphics&, juce::Rectangle<float> bounds, bool hot);

//==============================================================================
// Screens

/** The black frame a screen sits in. The glass is `bounds` reduced by bezelInset. */
inline constexpr float bezelInset = 4.0f;
inline constexpr float glassRadius = 10.0f;

void bezel (juce::Graphics&, juce::Rectangle<float> bounds);

/** The unlit glass: a dark backlight gradient. Draw the screen's content over it. */
void glass (juce::Graphics&, juce::Rectangle<float> bounds, float radius = glassRadius);

/** What lies over a screen's content: the pixel grid, a diagonal sheen and darkened corners.
    Returns an image of `width` x `height` units at `scale` pixels per unit; the grid is drawn on
    whole pixels so it stays even at any zoom. Make it once per size and draw it last. */
juce::Image glassOverlay (int width, int height, float scale, float radius = glassRadius);

/** Draws an image made at `scale` pixels per unit so that it covers `area`. */
void drawScaled (juce::Graphics&, const juce::Image&, juce::Rectangle<float> area);

/** Pixels per editor unit of what `g` draws to (zoom and display density together). */
float pixelScale (juce::Graphics&) noexcept;

/** A small recessed display (a preset name, a read-out) without the pixel grid. */
void lcd (juce::Graphics&, juce::Rectangle<float> bounds, float radius = 6.0f);

//==============================================================================
// Icons, stroked in the current colour on a 24-unit grid scaled to `area`.

enum class Icon { previous, next, down, save, about, power, reset, expand, close };

void icon (juce::Graphics&, Icon, juce::Rectangle<float> area, float strokeWidth = 1.8f);

/** The corner grip of a resizable window. */
void cornerGrip (juce::Graphics&, juce::Rectangle<float> area, bool hot);

} // namespace ember
