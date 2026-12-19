#include "Look.h"

#if JUCE_WINDOWS
 #include <windows.h>
 #include <dwmapi.h>
 #pragma comment (lib, "dwmapi.lib")
#endif

namespace sp
{

Look::Look()
{
    using namespace theme;

    setDefaultSansSerifTypefaceName ("Bahnschrift");
    setColourScheme ({ background, raise, raise, line, ink, signal, ink, signal, ink });

    setColour (juce::TextButton::buttonColourId, background);
    setColour (juce::TextButton::buttonOnColourId, signal);
    setColour (juce::TextButton::textColourOffId, soft);
    setColour (juce::TextButton::textColourOnId, ink);
    setColour (juce::ToggleButton::textColourId, soft);
    setColour (juce::ComboBox::backgroundColourId, background);
    setColour (juce::ComboBox::outlineColourId, line);
    setColour (juce::ComboBox::textColourId, ink);
    setColour (juce::ComboBox::arrowColourId, soft);
    setColour (juce::Label::textColourId, dim);
    setColour (juce::PopupMenu::backgroundColourId, raise);
    setColour (juce::PopupMenu::textColourId, ink);
    setColour (juce::PopupMenu::headerTextColourId, dim);
    setColour (juce::PopupMenu::highlightedBackgroundColourId, signal);
    setColour (juce::PopupMenu::highlightedTextColourId, juce::Colours::white);
    setColour (juce::TooltipWindow::backgroundColourId, raise);
    setColour (juce::TooltipWindow::textColourId, ink);
    setColour (juce::TooltipWindow::outlineColourId, line);
    setColour (juce::ListBox::backgroundColourId, background);
    setColour (juce::ListBox::textColourId, ink);
    setColour (juce::ListBox::outlineColourId, line);
    setColour (juce::Slider::trackColourId, ink);
    setColour (juce::Slider::backgroundColourId, line);
    setColour (juce::Slider::thumbColourId, ink);
    setColour (juce::Slider::textBoxTextColourId, ink);
    setColour (juce::Slider::textBoxBackgroundColourId, background);
    setColour (juce::Slider::textBoxOutlineColourId, line);
    setColour (juce::ScrollBar::thumbColourId, lineStrong);
    setColour (juce::AlertWindow::backgroundColourId, background);
    setColour (juce::AlertWindow::textColourId, ink);
    setColour (juce::AlertWindow::outlineColourId, line);
    setColour (juce::ResizableWindow::backgroundColourId, background);
    setColour (juce::DocumentWindow::textColourId, ink);
}

void Look::drawLinearSlider (juce::Graphics& g, int x, int y, int width, int height, float sliderPos,
                             float, float, juce::Slider::SliderStyle, juce::Slider& slider)
{
    const auto centre = std::floor ((float) y + (float) height * 0.5f);
    const auto left = (float) x + 1.0f;
    const auto right = (float) (x + width) - 1.0f;

    g.setColour (theme::lineStrong.withAlpha (0.6f));
    g.fillRect (left, centre, right - left, 1.0f);
    g.setColour (slider.findColour (juce::Slider::trackColourId));
    g.fillRect (left, centre - 0.5f, juce::jmax (0.0f, sliderPos - left), 2.0f);

    theme::drawDiamond (g, { sliderPos, centre + 0.5f }, slider.isMouseOverOrDragging() ? 14.0f : 12.0f, theme::ink);
}

void Look::drawButtonBackground (juce::Graphics& g, juce::Button& button, const juce::Colour&, bool highlighted, bool down)
{
    theme::drawBox (g, button.getLocalBounds().toFloat(), button.getToggleState(), highlighted, down);
}

void Look::drawButtonText (juce::Graphics& g, juce::TextButton& button, bool highlighted, bool)
{
    const auto on = button.getToggleState();
    g.setColour (! button.isEnabled() ? theme::faint : (on || highlighted ? theme::ink : theme::soft));
    g.setFont (getTextButtonFont (button, button.getHeight()));
    g.drawFittedText (button.getButtonText().toUpperCase(), button.getLocalBounds().reduced (6, 0),
                      juce::Justification::centred, 1, 0.75f);
}

void Look::drawToggleButton (juce::Graphics& g, juce::ToggleButton& button, bool highlighted, bool down)
{
    const auto size = 14.0f;
    drawTickBox (g, button, 3.0f, ((float) button.getHeight() - size) * 0.5f, size, size,
                 button.getToggleState(), button.isEnabled(), highlighted, down);

    // Short toggles on the main screen wear capitals; sentences in settings don't.
    const auto capitals = (bool) button.getProperties()["caps"];
    g.setColour (highlighted || button.getToggleState() ? theme::ink : theme::soft);
    g.setFont (capitals ? theme::caps (12.0f) : theme::font (13.5f));
    g.drawFittedText (capitals ? button.getButtonText().toUpperCase() : button.getButtonText(),
                      button.getLocalBounds().withTrimmedLeft (24), juce::Justification::centredLeft, 2, 0.85f);
}

void Look::drawTickBox (juce::Graphics& g, juce::Component&, float x, float y, float w, float h,
                        bool ticked, bool enabled, bool highlighted, bool)
{
    const auto centre = juce::Rectangle<float> (x, y, w, h).getCentre();
    const auto size = juce::jmin (w, h);

    if (ticked)
        theme::drawDiamond (g, centre, size, theme::signal);

    theme::drawDiamond (g, centre, size, ticked ? theme::signalLit : (enabled && highlighted ? theme::ink : theme::lineStrong), false);
}

void Look::drawComboBox (juce::Graphics& g, int width, int height, bool down, int, int, int, int, juce::ComboBox& box)
{
    theme::drawBox (g, { 0.0f, 0.0f, (float) width, (float) height }, false, box.isMouseOver (true), down);

    juce::Path chevron;
    const auto x = (float) width - 16.0f, y = (float) height * 0.5f;
    chevron.startNewSubPath (x - 4.0f, y - 2.0f);
    chevron.lineTo (x, y + 2.0f);
    chevron.lineTo (x + 4.0f, y - 2.0f);
    g.setColour (theme::soft);
    g.strokePath (chevron, juce::PathStrokeType (1.2f));
}

void Look::drawPopupMenuBackgroundWithOptions (juce::Graphics& g, int width, int height, const juce::PopupMenu::Options&)
{
    g.fillAll (theme::raise);
    g.setColour (theme::lineStrong);
    g.drawRect (0, 0, width, height, 1);
}

void Look::drawTooltip (juce::Graphics& g, const juce::String& text, int width, int height)
{
    g.fillAll (theme::raise);
    g.setColour (theme::lineStrong);
    g.drawRect (0, 0, width, height, 1);

    g.setColour (theme::ink);
    g.setFont (theme::font (13.0f));
    g.drawFittedText (text, juce::Rectangle<int> (width, height).reduced (6, 2), juce::Justification::centred, 4, 0.9f);
}

void Look::drawScrollbar (juce::Graphics& g, juce::ScrollBar&, int x, int y, int width, int height, bool vertical,
                          int thumbStart, int thumbSize, bool mouseOver, bool mouseDown)
{
    if (thumbSize <= 0)
        return;

    g.setColour (mouseOver || mouseDown ? theme::dim : theme::lineStrong);

    if (vertical)
        g.fillRect (x + width / 2 - 1, thumbStart, 3, thumbSize);
    else
        g.fillRect (thumbStart, y + height / 2 - 1, thumbSize, 3);
}

//==============================================================================
void styleTitleBar (juce::Component& window)
{
   #if JUCE_WINDOWS
    if (auto* handle = (HWND) window.getWindowHandle())
    {
        const BOOL dark = TRUE;
        DwmSetWindowAttribute (handle, 20 /* immersive dark mode */, &dark, sizeof (dark));

        // Windows 11 only; older versions refuse these and keep the dark bar.
        const auto toColorRef = [] (juce::Colour c) { return (COLORREF) RGB (c.getRed(), c.getGreen(), c.getBlue()); };
        const COLORREF caption = toColorRef (theme::background), border = toColorRef (theme::line);
        DwmSetWindowAttribute (handle, 35 /* caption colour */, &caption, sizeof (caption));
        DwmSetWindowAttribute (handle, 34 /* border colour */, &border, sizeof (border));
    }
   #else
    juce::ignoreUnused (window);
   #endif
}

bool animationsAllowed()
{
   #if JUCE_WINDOWS
    BOOL enabled = TRUE;
    SystemParametersInfoW (SPI_GETCLIENTAREAANIMATION, 0, &enabled, 0);
    return enabled != FALSE;
   #else
    return true;
   #endif
}

} // namespace sp
