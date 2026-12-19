#include "Arrival.h"

namespace sp
{

static constexpr float panelTime = 260.0f;
static constexpr float keyTime = 200.0f;

static float eased (float t) { return 1.0f - std::pow (1.0f - juce::jlimit (0.0f, 1.0f, t), 3.0f); }

Arrival::Arrival()
{
    setInterceptsMouseClicks (false, false);
    setVisible (false);
}

void Arrival::hold()
{
    items.clear();
    elapsed = 0.0f;
    setVisible (true);
    toFront (false);
}

void Arrival::schedule (std::vector<Item> newItems)
{
    items = std::move (newItems);
    length = 0.0f;

    const auto width = (float) juce::jmax (1, getWidth());
    const auto height = (float) juce::jmax (1, getHeight());

    for (auto& item : items)
    {
        if (item.kind != Kind::key)
            item.delay = 30.0f + (float) item.area.getY() / height * 300.0f + (float) item.area.getX() / width * 110.0f;

        length = juce::jmax (length, item.delay + (item.kind == Kind::key ? keyTime : panelTime));
    }
}

void Arrival::run (std::vector<Item> newItems, std::function<void()> onDone)
{
    done = std::move (onDone);

    if (! isVisible())
    {
        finish();
        return;
    }

    schedule (std::move (newItems));
    lastTimestamp = 0.0;
    vblank = std::make_unique<juce::VBlankAttachment> (this, [this] (double timestamp) { frame (timestamp); });
}

void Arrival::seek (std::vector<Item> newItems, float milliseconds)
{
    schedule (std::move (newItems));
    elapsed = milliseconds;
    setVisible (true);
    toFront (false);
}

void Arrival::frame (double timestamp)
{
    // A stall on the message thread, such as a slow plugin, pauses the motion instead of skipping it.
    if (lastTimestamp > 0.0)
        elapsed += juce::jmin (34.0f, (float) ((timestamp - lastTimestamp) * 1000.0));

    lastTimestamp = timestamp;

    if (elapsed >= length)
        finish();
    else
        repaint();
}

void Arrival::finish()
{
    setVisible (false);

    // Finishing can happen inside the vblank callback, so the attachment is dropped on the next message.
    if (vblank != nullptr)
        juce::MessageManager::callAsync ([safe = juce::Component::SafePointer<Arrival> (this)]
        {
            if (safe != nullptr && ! safe->isVisible())
                safe->vblank.reset();
        });

    if (auto callback = std::exchange (done, nullptr))
        callback();
}

// What shows while the audio driver opens. The window can't animate then, so it is a still frame.
void Arrival::paintTitleFrame (juce::Graphics& g)
{
    const auto alpha = 1.0f - juce::jlimit (0.0f, 1.0f, elapsed / 170.0f);

    if (alpha <= 0.0f)
        return;

    const auto frame = getLocalBounds().withSizeKeepingCentre (300, 92);
    theme::drawCorners (g, frame.toFloat(), theme::lineStrong.withAlpha (alpha), 12.0f);

    auto area = frame.reduced (0, 14);
    theme::drawDiamond (g, area.removeFromTop (14).toFloat().getCentre(), 13.0f, theme::signal.withAlpha (alpha));
    area.removeFromTop (8);
    theme::drawCaps (g, "SimplePiano", area.removeFromTop (24), juce::Justification::centred, 20.0f,
                     theme::ink.withAlpha (alpha), 0.4f);
    theme::drawCaps (g, "Opening audio", area.removeFromTop (18), juce::Justification::centred, 11.0f,
                     theme::dim.withAlpha (alpha), 0.24f);
}

void Arrival::paint (juce::Graphics& g)
{
    {
        const juce::Graphics::ScopedSaveState state (g);

        for (const auto& item : items)
        {
            const auto t = (elapsed - item.delay) / (item.kind == Kind::key ? keyTime : panelTime);

            if (t <= 0.0f)
                continue;

            const auto width = item.kind == Kind::key ? item.area.getWidth()
                                                      : juce::roundToInt ((float) item.area.getWidth() * eased (t));
            g.excludeClipRegion (item.area.withWidth (width));
        }

        g.fillAll (theme::background);
    }

    paintTitleFrame (g);

    for (const auto& item : items)
    {
        const auto t = (elapsed - item.delay) / (item.kind == Kind::key ? keyTime : panelTime);

        if (t <= 0.0f || t >= 1.0f)
            continue;

        const auto area = item.area.toFloat();

        if (item.kind == Kind::key)
        {
            g.setColour (theme::background.withAlpha (1.0f - eased (t)));
            g.fillRect (area);
            g.setColour (theme::signal.withAlpha ((1.0f - t) * 0.8f));
            g.fillRect (area.reduced (1.0f, 0.0f));
            continue;
        }

        const auto edge = area.getX() + area.getWidth() * eased (t);
        g.setColour (theme::signal.withAlpha (1.0f - t * t));
        g.fillRect (edge - 2.0f, area.getY(), 2.0f, area.getHeight());

        if (item.kind == Kind::panel)
            theme::drawCorners (g, area, theme::signalLit.withAlpha (1.0f - t));
    }

    // A wave of dots runs ahead of the panels and fades out behind them.
    constexpr int spacing = 24;
    const auto front = elapsed * 2.6f;

    for (int y = spacing / 2; y < getHeight(); y += spacing)
        for (int x = spacing / 2; x < getWidth(); x += spacing)
        {
            const auto behind = front - (float) (x + y);

            if (behind < 0.0f || behind > 260.0f)
                continue;

            g.setColour (theme::signalLit.withAlpha (0.55f * (1.0f - behind / 260.0f)));
            g.fillRect (x, y, 2, 2);
        }
}

} // namespace sp
