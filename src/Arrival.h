#pragma once

#include "Theme.h"

namespace sp
{

/**
    The window assembling itself on launch: panels wipe in behind a blue edge along one diagonal,
    and the keys light up from left to right. It is a cover that lifts off the finished window,
    so nothing moves, it takes no input, and finish() is all it takes to be done with it.
*/
class Arrival : public juce::Component
{
public:
    enum class Kind { panel, plain, key };

    struct Item
    {
        juce::Rectangle<int> area;
        Kind kind = Kind::plain;
        float delay = 0.0f;   // milliseconds; keys set their own, panels get one from where they sit
    };

    Arrival();

    /** Covers the window until run() is called. */
    void hold();

    /** Starts lifting the cover. `onDone` runs once, however the arrival ends. */
    void run (std::vector<Item>, std::function<void()> onDone);

    void finish();
    bool isRunning() const noexcept { return isVisible() && vblank != nullptr; }

    /** Sets the moment to draw, for the offscreen check. */
    void seek (std::vector<Item>, float milliseconds);

    void paint (juce::Graphics&) override;

private:
    void schedule (std::vector<Item>);
    void paintTitleFrame (juce::Graphics&);
    void frame (double timestampSeconds);

    std::vector<Item> items;
    std::function<void()> done;
    std::unique_ptr<juce::VBlankAttachment> vblank;
    double lastTimestamp = 0.0;
    float elapsed = 0.0f, length = 0.0f;
};

} // namespace sp
