#include "Ember.h"

#include <cmath>
#include <cstddef>

namespace ember
{

namespace
{
    constexpr float pi = juce::MathConstants<float>::pi;

    juce::Colour white (float alpha) noexcept   { return juce::Colours::white.withAlpha (alpha); }
    juce::Colour black (float alpha) noexcept   { return juce::Colours::black.withAlpha (alpha); }

    juce::Rectangle<float> circle (juce::Point<float> centre, float radius) noexcept
    {
        return { centre.x - radius, centre.y - radius, radius * 2.0f, radius * 2.0f };
    }

    // Written for C++17, so the same file builds in every AnyMeans plug-in.
    template <size_t count>
    juce::Colour ramp (const juce::uint32 (&stops)[count], float position) noexcept
    {
        const auto scaled = juce::jlimit (0.0f, 1.0f, position) * (float) (count - 1);
        const auto index = juce::jmin ((size_t) scaled, count - 2);
        return juce::Colour (stops[index]).interpolatedWith (juce::Colour (stops[index + 1]), scaled - (float) index);
    }

    /** A top-lit inner shadow: darkens the first `depth` units inside the top edge of `shape`. */
    void innerShadowTop (juce::Graphics& g, const juce::Path& shape, juce::Rectangle<float> bounds, float depth, float alpha)
    {
        const juce::Graphics::ScopedSaveState state (g);
        g.reduceClipRegion (shape);
        g.setGradientFill (juce::ColourGradient (black (alpha), 0.0f, bounds.getY(),
                                                 black (0.0f), 0.0f, bounds.getY() + depth, false));
        g.fillRect (bounds.withHeight (depth + 1.0f));
    }

    /** The lit top edge of a raised part: a 1-unit line that fades out down the sides. */
    void topHighlight (juce::Graphics& g, juce::Rectangle<float> bounds, float radius, float alpha)
    {
        g.setGradientFill (juce::ColourGradient (white (alpha), 0.0f, bounds.getY(),
                                                 white (0.0f), 0.0f, bounds.getY() + juce::jmax (2.0f, radius * 0.6f), false));
        g.drawRoundedRectangle (bounds.reduced (0.5f), juce::jmax (0.5f, radius - 0.5f), 1.0f);
    }

    //==============================================================================
    struct ConicStop
    {
        float position;
        juce::uint32 argb;
    };

    template <size_t count>
    juce::Colour conicColour (const ConicStop (&stops)[count], float t) noexcept
    {
        for (size_t i = 1; i < count; ++i)
        {
            if (t <= stops[i].position)
            {
                const auto width = stops[i].position - stops[i - 1].position;
                const auto amount = width > 0.0f ? (t - stops[i - 1].position) / width : 0.0f;
                return juce::Colour (stops[i - 1].argb).interpolatedWith (juce::Colour (stops[i].argb), amount);
            }
        }

        return juce::Colour (stops[count - 1].argb);
    }

    /** A ring painted with colours that run round it, clockwise from `fromDegrees` past 12 o'clock:
        the turned-metal look of a knob collar. */
    template <size_t count>
    void fillConicRing (juce::Graphics& g, juce::Point<float> centre, float radius, float innerProportion,
                        float fromDegrees, const ConicStop (&stops)[count], int steps)
    {
        juce::Path wedge;
        const auto start = juce::degreesToRadians (fromDegrees);
        const auto step = 2.0f * pi / (float) steps;

        for (int i = 0; i < steps; ++i)
        {
            wedge.clear();
            // Each wedge runs half a step under the next one, so no seams show between them.
            wedge.addPieSegment (circle (centre, radius), start + step * (float) i, start + step * ((float) i + 1.5f), innerProportion);
            g.setColour (conicColour (stops, ((float) i + 0.5f) / (float) steps));
            g.fillPath (wedge);
        }
    }

    constexpr ConicStop collar[] = {
        { 0.00f, 0xff22252c }, { 0.12f, 0xff5b606c }, { 0.24f, 0xff262931 }, { 0.38f, 0xff14161a }, { 0.50f, 0xff2a2d35 },
        { 0.60f, 0xff4a4e59 }, { 0.62f, 0xff5b606c }, { 0.74f, 0xff23262d }, { 0.88f, 0xff121317 }, { 1.00f, 0xff22252c } };

    constexpr ConicStop collarLarge[] = {
        { 0.00f, 0xff23262d }, { 0.11f, 0xff666b78 }, { 0.24f, 0xff282b33 }, { 0.38f, 0xff131519 }, { 0.50f, 0xff2b2e36 },
        { 0.59f, 0xff50545f }, { 0.62f, 0xff666b78 }, { 0.75f, 0xff24272e }, { 0.88f, 0xff111216 }, { 1.00f, 0xff23262d } };

    juce::Font makeFont (const juce::Typeface::Ptr& typeface, float size, float tracking)
    {
        juce::Font font ((typeface != nullptr ? juce::FontOptions (typeface) : juce::FontOptions()).withPointHeight (size));

        // JUCE spaces letters in proportion to the font's height, a design tool in ems.
        if (! juce::approximatelyEqual (tracking, 0.0f) && font.getHeight() > 0.0f)
            font.setExtraKerningFactor (tracking * size / font.getHeight());

        return font;
    }

    juce::Typeface::Ptr load (FontSources::Data source)
    {
        return source.data != nullptr ? juce::Typeface::createSystemTypefaceFor (source.data, source.size) : nullptr;
    }
}

//==============================================================================
juce::Colour heat (float position) noexcept
{
    static constexpr juce::uint32 stops[] = { 0xffa23084, 0xffd2466c, 0xfff0683f, 0xfff9a13a, 0xfffce7a0 };
    return ramp (stops, position);
}

juce::ColourGradient heatFill (float topY, float bottomY)
{
    juce::ColourGradient gradient (juce::Colour (0xff0a0610), 0.0f, bottomY, juce::Colour (0xfffce7a0), 0.0f, topY, false);
    gradient.addColour (0.24, juce::Colour (0xff2a0f45));
    gradient.addColour (0.48, juce::Colour (0xff7a1f7f));
    gradient.addColour (0.61, juce::Colour (0xffb83a6e));
    gradient.addColour (0.75, juce::Colour (0xffe8664a));
    gradient.addColour (0.89, juce::Colour (0xfff9a13a));
    return gradient;
}

//==============================================================================
Typefaces::Typefaces()
{
    const auto sources = fontSources();

    labelRegular  = load (sources.labelRegular);
    labelMedium   = load (sources.labelMedium);
    labelSemibold = load (sources.labelSemibold);
    monoLight     = load (sources.monoLight);
    monoRegular   = load (sources.monoRegular);
    monoMedium    = load (sources.monoMedium);

    jassert (labelRegular != nullptr && labelMedium != nullptr && labelSemibold != nullptr
             && monoLight != nullptr && monoRegular != nullptr && monoMedium != nullptr);
}

juce::Font label (float size, Weight weight, float tracking)
{
    const juce::SharedResourcePointer<Typefaces> typefaces;

    return makeFont (weight == Weight::semibold ? typefaces->labelSemibold
                     : weight == Weight::medium ? typefaces->labelMedium
                                                : typefaces->labelRegular,
                     size, tracking);
}

juce::Font mono (float size, Weight weight, float tracking)
{
    const juce::SharedResourcePointer<Typefaces> typefaces;

    return makeFont (weight == Weight::light ? typefaces->monoLight
                     : weight == Weight::regular ? typefaces->monoRegular
                                                 : typefaces->monoMedium,
                     size, tracking);
}

float textWidth (const juce::Font& font, const juce::String& string)
{
    return juce::GlyphArrangement::getStringWidth (font, string);
}

namespace
{
    /** Lays `string` out with its baseline at (x, baseline) and returns how far to move it for
        the alignment. Centred text ignores the letter space after the last letter. */
    float layOut (juce::GlyphArrangement& glyphs, const juce::Font& font, const juce::String& string, Align align)
    {
        glyphs.addLineOfText (font, string, 0.0f, 0.0f);

        if (align == Align::left)
            return 0.0f;

        const auto width = glyphs.getBoundingBox (0, glyphs.getNumGlyphs(), true).getWidth();
        const auto trailing = font.getExtraKerningFactor() * font.getHeight();

        return align == Align::right ? -width : -(width - trailing) * 0.5f;
    }
}

void text (juce::Graphics& g, const juce::Font& font, const juce::String& string, float x, float baseline, Align align)
{
    if (string.isEmpty())
        return;

    juce::GlyphArrangement glyphs;
    const auto shift = layOut (glyphs, font, string, align);
    glyphs.draw (g, juce::AffineTransform::translation (x + shift, baseline));
}

void glowText (juce::Graphics& g, const juce::Font& font, const juce::String& string, float x, float baseline, Align align,
               juce::Colour colour, juce::Colour halo, int haloRadius)
{
    if (string.isEmpty())
        return;

    juce::GlyphArrangement glyphs;
    const auto shift = layOut (glyphs, font, string, align);
    const auto place = juce::AffineTransform::translation (x + shift, baseline);

    juce::Path outline;
    glyphs.createPath (outline);
    outline.applyTransform (place);
    shadow (g, outline, halo, haloRadius);

    g.setColour (colour);
    glyphs.draw (g, place);
}

juce::String withMinus (const juce::String& number)
{
    return number.replaceCharacter ('-', (juce::juce_wchar) 0x2212);
}

//==============================================================================
void chassis (juce::Graphics& g, juce::Rectangle<float> bounds)
{
    // An ellipse of light from the top edge: 130 % of the width, 95 % of the height.
    const auto centreX = bounds.getCentreX();
    const auto radiusY = bounds.getHeight() * 0.95f;
    const auto radiusX = bounds.getWidth() * 1.3f;

    juce::ColourGradient light (col::chassisHi, centreX, bounds.getY(), col::chassisLo, centreX, bounds.getY() + radiusY, true);
    light.addColour (0.52, col::chassis);

    juce::FillType fill (light);
    fill.transform = juce::AffineTransform::scale (radiusX / radiusY, 1.0f, centreX, bounds.getY());
    g.setFillType (fill);
    g.fillRect (bounds);

    // Brushing: a faint vertical line every third unit.
    g.setColour (white (0.013f));

    for (auto x = bounds.getX(); x < bounds.getRight(); x += 3.0f)
        g.fillRect (x, bounds.getY(), 1.0f, bounds.getHeight());
}

void grooveH (juce::Graphics& g, float x, float y, float width)
{
    g.setColour (juce::Colour (0xff06070a));
    g.fillRect (x, y, width, 1.0f);
    g.setColour (white (0.06f));
    g.fillRect (x, y + 1.0f, width, 1.0f);
}

void grooveV (juce::Graphics& g, float x, float y, float height)
{
    g.setColour (juce::Colour (0xff06070a));
    g.fillRect (x, y, 1.0f, height);
    g.setColour (white (0.055f));
    g.fillRect (x + 1.0f, y, 1.0f, height);
}

void grooveDashed (juce::Graphics& g, float x, float y, float width)
{
    const float dashes[] = { 3.0f, 2.0f };
    g.setColour (white (0.17f));
    g.drawDashedLine ({ x, y + 0.5f, x + width, y + 0.5f }, dashes, 2, 1.0f);
}

void shadow (juce::Graphics& g, const juce::Path& shape, juce::Colour colour, int blur, juce::Point<int> offset)
{
    juce::DropShadow (colour, juce::jmax (1, blur), offset).drawForPath (g, shape);
}

//==============================================================================
void key (juce::Graphics& g, juce::Rectangle<float> bounds, KeyState state, float radius)
{
    const auto pressed = state.on || state.down;

    juce::Path shape;
    shape.addRoundedRectangle (bounds, radius);

    if (pressed)
        shadow (g, shape, black (0.4f), 1, { 0, 1 });
    else
        shadow (g, shape, black (0.55f), 4, { 0, 2 });

    g.setColour (black (pressed ? 0.85f : 0.75f));
    g.fillRoundedRectangle (bounds.expanded (1.0f), radius + 1.0f);

    if (pressed)
    {
        g.setGradientFill (juce::ColourGradient (juce::Colour (0xff17191e), 0.0f, bounds.getY(),
                                                 juce::Colour (0xff20232a), 0.0f, bounds.getBottom(), false));
        g.fillPath (shape);
        innerShadowTop (g, shape, bounds, 4.0f, 0.65f);
    }
    else
    {
        g.setGradientFill (juce::ColourGradient (juce::Colour (state.hot ? 0xff353a46 : 0xff2c303a), 0.0f, bounds.getY(),
                                                 juce::Colour (state.hot ? 0xff22252d : 0xff1c1f26), 0.0f, bounds.getBottom(), false));
        g.fillPath (shape);
        topHighlight (g, bounds, radius, 0.13f);
    }
}

juce::Colour keyTextColour (KeyState state, bool alertWhenOn) noexcept
{
    if (state.on)
        return alertWhenOn ? col::alert : col::lit;

    return state.hot ? col::ink : col::keyText;
}

void lamp (juce::Graphics& g, juce::Point<float> centre, bool on, juce::Colour light)
{
    const auto body = circle (centre, 2.5f);

    if (! on)
    {
        g.setColour (col::lampOff);
        g.fillEllipse (body);
        g.setColour (black (0.35f));
        g.drawEllipse (body.reduced (0.5f), 1.0f);
        return;
    }

    const auto halo = light == col::lamp ? col::glow : light;

    juce::Path shape;
    shape.addEllipse (body.expanded (1.0f));
    shadow (g, shape, halo.withAlpha (0.95f), 4);

    g.setColour (halo.withAlpha (0.45f));
    g.fillEllipse (body.expanded (1.0f));
    g.setColour (light);
    g.fillEllipse (body);
}

void well (juce::Graphics& g, juce::Rectangle<float> bounds, float radius)
{
    g.setColour (white (0.075f));
    g.fillRoundedRectangle (bounds.translated (0.0f, 1.0f), radius);
    g.setColour (juce::Colour (0xff090a0d));
    g.fillRoundedRectangle (bounds, radius);

    juce::Path shape;
    shape.addRoundedRectangle (bounds, radius);
    innerShadowTop (g, shape, bounds, 4.0f, 0.9f);
}

void wellSegment (juce::Graphics& g, juce::Rectangle<float> bounds, float radius)
{
    juce::Path shape;
    shape.addRoundedRectangle (bounds, radius);
    shadow (g, shape, black (0.7f), 3, { 0, 1 });

    g.setGradientFill (juce::ColourGradient (juce::Colour (0xff333843), 0.0f, bounds.getY(),
                                             juce::Colour (0xff22252d), 0.0f, bounds.getBottom(), false));
    g.fillPath (shape);
    topHighlight (g, bounds, radius, 0.15f);
}

void powerSwitch (juce::Graphics& g, juce::Rectangle<float> bounds, bool on, bool hot)
{
    const auto radius = bounds.getHeight() * 0.5f;

    g.setColour (white (0.085f));
    g.fillRoundedRectangle (bounds.translated (0.0f, 1.0f), radius);
    g.setColour (col::well);
    g.fillRoundedRectangle (bounds, radius);

    juce::Path track;
    track.addRoundedRectangle (bounds, radius);
    innerShadowTop (g, track, bounds, 3.0f, 0.95f);

    if (on)
    {
        g.setColour (col::glow.withAlpha (0.5f));
        g.drawRoundedRectangle (bounds.reduced (0.5f), radius - 0.5f, 1.0f);
    }
    else if (hot)
    {
        g.setColour (white (0.12f));
        g.drawRoundedRectangle (bounds.reduced (0.5f), radius - 0.5f, 1.0f);
    }

    const auto thumbSize = bounds.getHeight() - 4.0f;
    const auto thumb = juce::Rectangle<float> (on ? bounds.getRight() - 2.0f - thumbSize : bounds.getX() + 2.0f,
                                               bounds.getY() + 2.0f, thumbSize, thumbSize);
    juce::Path thumbShape;
    thumbShape.addEllipse (thumb);

    if (on)
        shadow (g, thumbShape, col::glow.withAlpha (0.8f), 5);

    shadow (g, thumbShape, black (0.8f), 2, { 0, 1 });

    const auto lightX = thumb.getX() + thumb.getWidth() * 0.35f;
    const auto lightY = thumb.getY() + thumb.getHeight() * 0.3f;

    if (on)
    {
        juce::ColourGradient lit (juce::Colour (0xfffff3d0), lightX, lightY, juce::Colour (0xffc7602a), lightX + thumbSize * 0.9f, lightY, true);
        lit.addColour (0.55, col::glow);
        g.setGradientFill (lit);
    }
    else
    {
        g.setGradientFill (juce::ColourGradient (juce::Colour (hot ? 0xff7a8090 : 0xff666b78), lightX, lightY,
                                                 juce::Colour (0xff2a2d35), lightX + thumbSize * 0.9f, lightY, true));
    }

    g.fillPath (thumbShape);
}

void activityBar (juce::Graphics& g, juce::Rectangle<float> bounds, float proportion)
{
    const auto radius = bounds.getHeight() * 0.5f;

    g.setColour (white (0.075f));
    g.fillRoundedRectangle (bounds.translated (0.0f, 1.0f), radius);
    g.setColour (col::well);
    g.fillRoundedRectangle (bounds, radius);

    const auto width = bounds.getWidth() * juce::jlimit (0.0f, 1.0f, proportion);

    if (width < 0.5f)
        return;

    const auto fill = bounds.withWidth (juce::jmax (bounds.getHeight(), width));

    juce::Path shape;
    shape.addRoundedRectangle (fill, radius);
    shadow (g, shape, col::glow.withAlpha (0.55f), 4);

    g.setGradientFill (juce::ColourGradient (juce::Colour (0xffb83a6e), bounds.getX(), 0.0f,
                                             col::glow, bounds.getRight(), 0.0f, false));
    g.fillPath (shape);
}

void softKey (juce::Graphics& g, juce::Rectangle<float> bounds, KeyState state)
{
    const auto radius = 4.0f;
    const auto edge = bounds.reduced (0.5f);

    if (state.on)
    {
        juce::Path shape;
        shape.addRoundedRectangle (bounds, radius);
        shadow (g, shape, col::glow.withAlpha (0.18f), 6);

        g.setColour (col::glow.withAlpha (state.down ? 0.26f : state.hot ? 0.21f : 0.15f));
        g.fillRoundedRectangle (bounds, radius);
        g.setColour (col::glow.withAlpha (0.8f));
        g.drawRoundedRectangle (edge, radius - 0.5f, 1.0f);
        return;
    }

    if (state.down || state.hot)
    {
        g.setColour (white (state.down ? 0.12f : 0.05f));
        g.fillRoundedRectangle (bounds, radius);
    }

    g.setColour (white (state.hot ? 0.42f : 0.22f));
    g.drawRoundedRectangle (edge, radius - 0.5f, 1.0f);
}

juce::Colour softKeyTextColour (KeyState state) noexcept
{
    return state.on ? col::lit : (state.hot ? col::screenInk : col::screenSoft);
}

//==============================================================================
void knobBody (juce::Graphics& g, juce::Point<float> centre, float size, bool knurled)
{
    // The well the knob sits in, lit along its lower edge.
    const auto wellRadius = size * 0.39f;
    g.setColour (white (0.085f));
    g.fillEllipse (circle (centre.translated (0.0f, 1.0f), wellRadius));
    g.setColour (juce::Colour (0xff07080b));
    g.fillEllipse (circle (centre, wellRadius));

    // The knob stands proud of the panel: a long soft shadow and a short dark one.
    const auto capRadius = size * 0.325f;
    juce::Path cap;
    cap.addEllipse (circle (centre, capRadius));
    shadow (g, cap, black (0.72f), juce::roundToInt (size * 0.14f), { 0, juce::roundToInt (size * 0.1f) });
    shadow (g, cap, black (0.65f), juce::jmax (1, juce::roundToInt (size * 0.04f)), { 0, juce::jmax (1, juce::roundToInt (size * 0.025f)) });

    // The metal collar.
    const auto innerRadius = capRadius * (knurled ? 0.8f : 0.78f);
    const auto steps = size > 100.0f ? 240 : 144;

    if (knurled)
        fillConicRing (g, centre, capRadius, 0.74f, 20.0f, collarLarge, steps);
    else
        fillConicRing (g, centre, capRadius, 0.7f, 20.0f, collar, steps);

    if (knurled)
    {
        juce::Path tooth;
        const auto step = juce::degreesToRadians (1.5f);

        for (int i = 0; i < 240; ++i)
        {
            tooth.clear();
            tooth.addPieSegment (circle (centre, capRadius), step * (float) i, step * (float) (i + 1), 0.76f);
            g.setColour (i % 2 == 0 ? white (0.075f) : black (0.3f));
            g.fillPath (tooth);
        }
    }

    g.setColour (black (0.55f));
    g.drawEllipse (circle (centre, capRadius - 0.5f), 1.0f);

    // The cap.
    if (knurled)
    {
        g.setColour (black (0.25f));
        g.fillEllipse (circle (centre, innerRadius + 3.0f));
    }

    g.setColour (black (knurled ? 0.7f : 0.6f));
    g.fillEllipse (circle (centre, innerRadius + 1.0f));

    const auto inner = circle (centre, innerRadius);
    const auto diameter = innerRadius * 2.0f;

    if (knurled)
    {
        // Slightly dished: darker in the middle, a soft light from the top left.
        const juce::Point<float> low (inner.getX() + diameter * 0.5f, inner.getY() + diameter * 0.56f);
        juce::ColourGradient dish (juce::Colour (0xff191b20), low.x, low.y, juce::Colour (0xff30343e), low.x + diameter * 0.751f, low.y, true);
        dish.addColour (0.62, juce::Colour (0xff23262d));
        g.setGradientFill (dish);
        g.fillEllipse (inner);

        const juce::Point<float> light (inner.getX() + diameter * 0.37f, inner.getY() + diameter * 0.24f);
        juce::ColourGradient sheen (white (0.13f), light.x, light.y, white (0.0f), light.x + diameter * 0.987f * 0.46f, light.y, true);
        g.setGradientFill (sheen);
        g.fillEllipse (inner);
    }
    else
    {
        const juce::Point<float> light (inner.getX() + diameter * 0.36f, inner.getY() + diameter * 0.26f);
        juce::ColourGradient soft (juce::Colour (0xff3d424d), light.x, light.y, juce::Colour (0xff17191e), light.x + diameter * 0.978f, light.y, true);
        soft.addColour (0.42, juce::Colour (0xff252830));
        g.setGradientFill (soft);
        g.fillEllipse (inner);
    }

    // Lit top edge, shaded lower edge.
    const auto shade = juce::jmax (1.5f, size * 0.04f);
    g.setGradientFill (juce::ColourGradient (black (0.0f), 0.0f, inner.getY() + diameter * 0.55f,
                                             black (knurled ? 0.5f : 0.45f), 0.0f, inner.getBottom(), false));
    g.drawEllipse (inner.reduced (shade * 0.5f), shade);

    g.setGradientFill (juce::ColourGradient (white (knurled ? 0.2f : 0.17f), 0.0f, inner.getY(),
                                             white (0.0f), 0.0f, inner.getY() + diameter * 0.3f, false));
    g.drawEllipse (inner.reduced (0.5f), 1.0f);
}

void drawKnobBody (juce::Graphics& g, juce::Point<float> centre, int size, bool knurled)
{
    juce::SharedResourcePointer<Typefaces> shared;

    const auto scaleKey = juce::jlimit (32, 192, juce::roundToInt (pixelScale (g) * 64.0f));
    const auto scale = (float) scaleKey / 64.0f;
    const auto area = juce::Rectangle<float> ((float) size, (float) size * 1.1f);   // the square, and the shadow below it

    auto& images = shared->knobBodies;
    const auto key = std::make_tuple (size, knurled, scaleKey);
    auto found = images.find (key);

    if (found == images.end())
    {
        if (images.size() > 20)   // the window is being resized: forget the sizes passed through
            images.clear();

        juce::Image image (juce::Image::ARGB, juce::roundToInt (std::ceil (area.getWidth() * scale)),
                           juce::roundToInt (std::ceil (area.getHeight() * scale)), true);
        {
            juce::Graphics ig (image);
            ig.addTransform (juce::AffineTransform::scale (scale));
            knobBody (ig, { (float) size * 0.5f, (float) size * 0.5f }, (float) size, knurled);
        }

        found = images.emplace (key, std::move (image)).first;
    }

    const auto& image = found->second;
    drawScaled (g, image, juce::Rectangle<float> ((float) image.getWidth() / scale, (float) image.getHeight() / scale)
                              .withPosition (centre.x - (float) size * 0.5f, centre.y - (float) size * 0.5f));
}

void ledRing (juce::Graphics& g, juce::Point<float> centre, float size, float proportion,
              int segments, float strokeWidth, bool hot)
{
    const auto radius = size * 0.47f;
    const auto span = (knobEnd - knobStart) / (float) segments;
    const auto length = span * 0.58f;
    const juce::PathStrokeType stroke (strokeWidth, juce::PathStrokeType::curved, juce::PathStrokeType::rounded);

    auto isLit = [&] (int i)
    {
        return proportion > 0.0f && (float) i / (float) (segments - 1) <= proportion + 1.0e-6f;
    };

    auto segment = [&] (juce::Path& path, int i, juce::Point<float> c)
    {
        const auto from = knobStart + span * (float) i + (span - length) * 0.5f;
        path.clear();
        path.addCentredArc (c.x, c.y, radius, radius, 0.0f, from, from + length, true);
    };

    juce::Path path;
    int numLit = 0;

    g.setColour (hot ? col::ledOff.brighter (0.22f) : col::ledOff);

    for (int i = 0; i < segments; ++i)
    {
        if (isLit (i))
        {
            ++numLit;
            continue;
        }

        segment (path, i, centre);
        g.strokePath (path, stroke);
    }

    if (numLit == 0)
        return;

    // The light the lit LEDs throw on the panel: the same segments, blurred.
    {
        const auto blur = juce::jlimit (2.5f, 6.0f, size * 0.04f);
        const auto pad = (int) std::ceil (blur * 2.5f);
        const auto extent = (int) std::ceil (size) + 2 * pad;
        juce::Image haze (juce::Image::ARGB, extent, extent, true);
        {
            juce::Graphics hg (haze);
            const juce::Point<float> c ((float) extent * 0.5f, (float) extent * 0.5f);

            for (int i = 0; i < segments && isLit (i); ++i)
            {
                segment (path, i, c);
                hg.setColour (heat ((float) i / (float) (segments - 1)));
                hg.strokePath (path, stroke);
            }
        }

        haze.getPixelData()->applyGaussianBlurEffect (blur);
        g.setOpacity (0.8f);
        g.drawImage (haze, juce::Rectangle<float> ((float) extent, (float) extent).withCentre (centre));
        g.setOpacity (1.0f);
    }

    for (int i = 0; i < segments && isLit (i); ++i)
    {
        segment (path, i, centre);
        g.setColour (heat ((float) i / (float) (segments - 1)));
        g.strokePath (path, stroke);
    }
}

void knobPointer (juce::Graphics& g, juce::Point<float> centre, float size, float proportion, bool knurled)
{
    const auto capDiameter = size * 0.65f;
    const auto outer = capDiameter * (knurled ? 0.35f : 0.36f);
    const auto inner = capDiameter * (knurled ? 0.13f : 0.12f);
    const auto width = size * 0.02f + 1.6f;
    const auto angle = knobStart + juce::jlimit (0.0f, 1.0f, proportion) * (knobEnd - knobStart);

    juce::Path line;
    line.addRoundedRectangle (centre.x - width * 0.5f, centre.y - outer, width, outer - inner, juce::jmin (3.0f, width * 0.5f));
    line.applyTransform (juce::AffineTransform::rotation (angle, centre.x, centre.y));

    shadow (g, line, col::glow.withAlpha (0.95f), juce::jmax (2, juce::roundToInt (size * 0.05f)));
    g.setColour (col::pointer);
    g.fillPath (line);
}

//==============================================================================
void faderTrack (juce::Graphics& g, juce::Rectangle<float> bounds)
{
    g.setColour (white (0.07f));
    g.fillRoundedRectangle (bounds.translated (1.0f, 0.0f), 2.0f);
    g.setColour (white (0.045f));
    g.fillRoundedRectangle (bounds.expanded (1.0f), 3.0f);
    g.setColour (juce::Colour (0xff040506));
    g.fillRoundedRectangle (bounds, 2.0f);
}

void faderCap (juce::Graphics& g, juce::Rectangle<float> bounds, bool hot)
{
    juce::Path shape;
    shape.addRoundedRectangle (bounds, 3.0f);
    shadow (g, shape, black (0.7f), 9, { 0, 6 });
    shadow (g, shape, black (0.75f), 2, { 0, 1 });

    g.setColour (black (0.65f));
    g.fillRoundedRectangle (bounds.expanded (1.0f), 4.0f);

    juce::ColourGradient metal (juce::Colour (hot ? 0xff7b8090 : 0xff6a6f7c), 0.0f, bounds.getY(),
                                juce::Colour (0xff17191d), 0.0f, bounds.getBottom(), false);
    metal.addColour (0.16, juce::Colour (hot ? 0xff4b505b : 0xff41454f));
    metal.addColour (0.48, juce::Colour (0xff24272e));
    metal.addColour (0.84, juce::Colour (0xff30343d));
    g.setGradientFill (metal);
    g.fillPath (shape);
    topHighlight (g, bounds, 3.0f, 0.28f);

    // The lit index line.
    const auto line = juce::Rectangle<float> (bounds.getX() + 5.0f, bounds.getCentreY() - 2.0f, bounds.getWidth() - 10.0f, 2.0f);
    juce::Path lineShape;
    lineShape.addRoundedRectangle (line, 1.0f);
    shadow (g, lineShape, col::glow.withAlpha (0.95f), 4);
    g.setColour (juce::Colour (0xfffff3d6));
    g.fillPath (lineShape);
}

//==============================================================================
void bezel (juce::Graphics& g, juce::Rectangle<float> bounds)
{
    const auto radius = glassRadius + bezelInset;

    g.setColour (white (0.11f));
    g.fillRoundedRectangle (bounds.translated (0.0f, 1.0f), radius);
    g.setColour (black (0.7f));
    g.fillRoundedRectangle (bounds.expanded (1.0f), radius + 1.0f);
    g.setColour (juce::Colour (0xff020203));
    g.fillRoundedRectangle (bounds, radius);
}

void glass (juce::Graphics& g, juce::Rectangle<float> bounds, float radius)
{
    // The backlight: an ellipse of 85 % x 60 % from a quarter of the way along the top edge.
    const auto x = bounds.getX() + bounds.getWidth() * 0.26f;
    const auto radiusX = bounds.getWidth() * 0.85f;
    const auto radiusY = bounds.getHeight() * 0.6f;

    juce::ColourGradient light (col::glassHi, x, bounds.getY(), col::glassLo, x, bounds.getY() + radiusY, true);
    light.addColour (0.48, col::glass);

    juce::FillType fill (light);
    fill.transform = juce::AffineTransform::scale (radiusX / radiusY, 1.0f, x, bounds.getY());
    g.setFillType (fill);
    g.fillRoundedRectangle (bounds, radius);
}

juce::Image glassOverlay (int width, int height, float scale, float radius)
{
    const auto pixelsWide = juce::jmax (1, juce::roundToInt (std::ceil ((float) width * scale)));
    const auto pixelsHigh = juce::jmax (1, juce::roundToInt (std::ceil ((float) height * scale)));

    juce::Image image (juce::Image::ARGB, pixelsWide, pixelsHigh, true);
    juce::Graphics g (image);

    juce::Path shape;
    shape.addRoundedRectangle (0.0f, 0.0f, (float) pixelsWide, (float) pixelsHigh, radius * scale);
    g.reduceClipRegion (shape);

    // The pixel grid, on whole pixels: one dark line per three units each way. Where the zoom
    // makes that an uneven share of the pitch, the line is made lighter or darker to match.
    {
        const auto pitch = juce::jmax (2, juce::roundToInt (3.0f * scale));
        const auto line = juce::jlimit (1, pitch - 1, juce::roundToInt (scale));
        const auto correction = (1.0f / 3.0f) / ((float) line / (float) pitch);

        g.setColour (black (juce::jmin (0.5f, 0.24f * correction)));

        for (int y = 0; y < pixelsHigh; y += pitch)
            g.fillRect (0, y, pixelsWide, line);

        g.setColour (black (juce::jmin (0.4f, 0.17f * correction)));

        for (int x = 0; x < pixelsWide; x += pitch)
            g.fillRect (x, 0, line, pixelsHigh);
    }

    g.addTransform (juce::AffineTransform::scale (scale));
    const auto bounds = juce::Rectangle<float> ((float) width, (float) height);

    // A diagonal sheen from the top left (116 degrees).
    {
        const auto angle = juce::degreesToRadians (116.0f);
        const juce::Point<float> direction (std::sin (angle), -std::cos (angle));
        const auto half = (std::abs ((float) width * direction.x) + std::abs ((float) height * direction.y)) * 0.5f;
        const auto from = bounds.getCentre() - direction * half;
        const auto to = bounds.getCentre() + direction * half;

        juce::ColourGradient sheen (white (0.085f), from.x, from.y, white (0.022f), to.x, to.y, false);
        sheen.addColour (0.16, white (0.03f));
        sheen.addColour (0.31, white (0.0f));
        sheen.addColour (0.74, white (0.0f));
        g.setGradientFill (sheen);
        g.fillRect (bounds);
    }

    // Darker towards the corners.
    {
        const juce::Point<float> centre (bounds.getWidth() * 0.5f, bounds.getHeight() * 0.42f);
        const auto radiusX = bounds.getWidth() * 1.25f;
        const auto radiusY = bounds.getHeight() * 1.25f;

        juce::ColourGradient vignette (black (0.0f), centre.x, centre.y, black (0.5f), centre.x, centre.y + radiusY, true);
        vignette.addColour (0.58, black (0.0f));

        juce::FillType fill (vignette);
        fill.transform = juce::AffineTransform::scale (radiusX / radiusY, 1.0f, centre.x, centre.y);
        g.setFillType (fill);
        g.fillRect (bounds);
    }

    // The edge of the glass catches a little light.
    g.setColour (white (0.06f));
    g.drawRoundedRectangle (bounds.reduced (0.5f), radius - 0.5f, 1.0f);
    topHighlight (g, bounds, radius, 0.1f);

    return image;
}

void drawScaled (juce::Graphics& g, const juce::Image& image, juce::Rectangle<float> area)
{
    if (image.isValid())
        g.drawImage (image, area, juce::RectanglePlacement::stretchToFit);
}

float pixelScale (juce::Graphics& g) noexcept
{
    return g.getInternalContext().getPhysicalPixelScaleFactor();
}

void lcd (juce::Graphics& g, juce::Rectangle<float> bounds, float radius)
{
    g.setColour (white (0.09f));
    g.fillRoundedRectangle (bounds.translated (0.0f, 1.0f), radius);
    g.setColour (black (0.7f));
    g.fillRoundedRectangle (bounds.expanded (1.0f), radius + 1.0f);

    const auto x = bounds.getX() + bounds.getWidth() * 0.3f;
    const auto radiusY = bounds.getHeight() * 1.2f;

    juce::FillType fill (juce::ColourGradient (juce::Colour (0xff12151c), x, bounds.getY(),
                                               juce::Colour (0xff07080b), x, bounds.getY() + radiusY, true));
    fill.transform = juce::AffineTransform::scale (bounds.getWidth() * 0.8f / radiusY, 1.0f, x, bounds.getY());
    g.setFillType (fill);
    g.fillRoundedRectangle (bounds, radius);

    juce::Path shape;
    shape.addRoundedRectangle (bounds, radius);
    innerShadowTop (g, shape, bounds, 4.0f, 0.9f);
}

//==============================================================================
void icon (juce::Graphics& g, Icon which, juce::Rectangle<float> area, float strokeWidth)
{
    const char* data = "";

    switch (which)
    {
        case Icon::previous: data = "M14.5 5.5 L8 12 L14.5 18.5"; break;
        case Icon::next:     data = "M9.5 5.5 L16 12 L9.5 18.5"; break;
        case Icon::down:     data = "M6 9.5 L12 15.5 L18 9.5"; break;
        case Icon::save:     data = "M12 4 L12 14 M7.5 10 L12 14.5 L16.5 10 M5 17.5 L5 20 L19 20 L19 17.5"; break;
        case Icon::about:    data = "M12 11 L12 17.5 M12 7 L12 7.4"; break;
        case Icon::power:    data = "M12 3.5 L12 11.5 M6.6 7 A7.6 7.6 0 1 0 17.4 7"; break;
        case Icon::reset:    data = "M5.5 12 A6.5 6.5 0 1 0 7.5 7.3 M5 4.5 L5 8.3 L8.8 8.3"; break;
        case Icon::expand:   data = "M13.5 5 L19 5 L19 10.5 M19 5 L13 11 M10.5 19 L5 19 L5 13.5 M5 19 L11 13"; break;
        case Icon::close:    data = "M6.5 6.5 L17.5 17.5 M17.5 6.5 L6.5 17.5"; break;
    }

    const auto scale = area.getWidth() / 24.0f;
    auto path = juce::Drawable::parseSVGPath (data);
    path.applyTransform (juce::AffineTransform::scale (scale).translated (area.getX(), area.getY()));
    g.strokePath (path, juce::PathStrokeType (strokeWidth * scale, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
}

void cornerGrip (juce::Graphics& g, juce::Rectangle<float> area, bool hot)
{
    const auto size = juce::jmin (area.getWidth(), area.getHeight());
    const auto right = area.getRight() - 1.0f, bottom = area.getBottom() - 1.0f;

    g.setColour (hot ? col::inkSoft : col::tick);

    for (auto reach : { 0.8f, 0.45f, 0.1f })
        g.drawLine (right, bottom - size * reach, right - size * reach, bottom, 1.0f);
}

} // namespace ember
