#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

/** The Dreamatron look: near-black, hairlines, square corners, spaced capitals, diamonds for state.
    Deep blue is only for what is selected, live or arriving. Every colour the window uses is here. */
namespace sp::theme
{

const juce::Colour background { 0xff070707 };
const juce::Colour raise      { 0xff101010 };   // hover, menus, pressed
const juce::Colour line       { 0xff242424 };   // hairlines
const juce::Colour lineStrong { 0xff4c4c4c };   // hovered hairlines, idle marks
const juce::Colour ink        { 0xffececec };
const juce::Colour soft       { 0xffb9b9b9 };
const juce::Colour dim        { 0xff8b8b8b };
const juce::Colour faint      { 0xff5c5c5c };
const juce::Colour wave       { 0xff909090 };
const juce::Colour signal     { 0xff1c2fff };   // fills and edges
const juce::Colour signalLit  { 0xff5c6bff };   // thin marks, which the deep blue is too dark for
const juce::Colour signalWash { 0x301c2fff };
const juce::Colour recording  { 0xffef5350 };

inline juce::Font font (float height, bool bold = false)
{
    return juce::Font (juce::FontOptions ("Bahnschrift", height, bold ? juce::Font::bold : juce::Font::plain));
}

/** Capitals with air between them, for names, labels and buttons. */
inline juce::Font caps (float height, float spacing = 0.14f, bool bold = false)
{
    return font (height, bold).withExtraKerningFactor (spacing);
}

inline void drawCaps (juce::Graphics& g, const juce::String& text, juce::Rectangle<int> area,
                      juce::Justification justification, float height, juce::Colour colour, float spacing = 0.14f)
{
    g.setColour (colour);
    g.setFont (caps (height, spacing));
    g.drawText (text.toUpperCase(), area, justification, true);
}

inline juce::Path diamond (juce::Point<float> centre, float size)
{
    juce::Path path;
    const auto half = size * 0.5f;
    path.addQuadrilateral (centre.x, centre.y - half, centre.x + half, centre.y,
                           centre.x, centre.y + half, centre.x - half, centre.y);
    return path;
}

/** Filled means on; an outline means off. */
inline void drawDiamond (juce::Graphics& g, juce::Point<float> centre, float size, juce::Colour colour, bool filled = true)
{
    g.setColour (colour);

    if (filled)
        g.fillPath (diamond (centre, size));
    else
        g.strokePath (diamond (centre, size - 1.0f), juce::PathStrokeType (1.0f));
}

/** A square box: a hairline, filled and edged in blue when it is the chosen one. */
inline void drawBox (juce::Graphics& g, juce::Rectangle<float> bounds, bool selected, bool hovered, bool pressed = false)
{
    if (selected || pressed || hovered)
    {
        g.setColour (selected ? signalWash : raise);
        g.fillRect (bounds);
    }

    g.setColour (selected ? signal : (hovered ? lineStrong : line));
    g.drawRect (bounds, 1.0f);
}

/** The marks on the corners of a panel. */
inline void drawCorners (juce::Graphics& g, juce::Rectangle<float> r, juce::Colour colour, float arm = 7.0f)
{
    g.setColour (colour);

    for (const auto right : { false, true })
        for (const auto bottom : { false, true })
        {
            g.fillRect (right ? r.getRight() - arm : r.getX(), bottom ? r.getBottom() - 1.0f : r.getY(), arm, 1.0f);
            g.fillRect (right ? r.getRight() - 1.0f : r.getX(), bottom ? r.getBottom() - arm : r.getY(), 1.0f, arm);
        }
}

} // namespace sp::theme
