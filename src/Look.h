#pragma once

#include "Theme.h"

namespace sp
{

/** How the standard JUCE widgets are drawn: buttons, sliders, menus, the device settings. */
class Look : public juce::LookAndFeel_V4
{
public:
    Look();

    void drawLinearSlider (juce::Graphics&, int x, int y, int width, int height, float sliderPos,
                           float minPos, float maxPos, juce::Slider::SliderStyle, juce::Slider&) override;
    int getSliderThumbRadius (juce::Slider&) override { return 7; }

    void drawButtonBackground (juce::Graphics&, juce::Button&, const juce::Colour&, bool highlighted, bool down) override;
    void drawButtonText (juce::Graphics&, juce::TextButton&, bool highlighted, bool down) override;
    void drawToggleButton (juce::Graphics&, juce::ToggleButton&, bool highlighted, bool down) override;
    void drawTickBox (juce::Graphics&, juce::Component&, float x, float y, float w, float h,
                      bool ticked, bool enabled, bool highlighted, bool down) override;

    void drawComboBox (juce::Graphics&, int width, int height, bool down, int buttonX, int buttonY,
                       int buttonW, int buttonH, juce::ComboBox&) override;
    void drawPopupMenuBackgroundWithOptions (juce::Graphics&, int width, int height, const juce::PopupMenu::Options&) override;
    void drawTooltip (juce::Graphics&, const juce::String& text, int width, int height) override;
    void drawScrollbar (juce::Graphics&, juce::ScrollBar&, int x, int y, int width, int height, bool vertical,
                        int thumbStart, int thumbSize, bool mouseOver, bool mouseDown) override;

    juce::Font getTextButtonFont (juce::TextButton&, int) override { return theme::caps (12.5f); }
    juce::Font getLabelFont (juce::Label&) override { return theme::font (13.5f); }
    juce::Font getPopupMenuFont() override { return theme::font (14.5f); }
    juce::Font getComboBoxFont (juce::ComboBox&) override { return theme::font (14.0f); }
};

/** Colours a native title bar to match, so the window reads as one surface. */
void styleTitleBar (juce::Component&);

/** False when Windows has its animation effects turned off. */
bool animationsAllowed();

} // namespace sp
