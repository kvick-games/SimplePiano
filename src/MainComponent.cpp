#include "MainComponent.h"

#include "Arrival.h"
#include "Look.h"

namespace sp
{

static juce::String middleDot()
{
    return juce::String::fromUTF8 (" \xc2\xb7 ");
}

static juce::String formatDuration (double seconds)
{
    if (seconds < 60.0)
        return juce::String (seconds, 1) + " s";

    const auto whole = (int) seconds;
    return juce::String (whole / 60) + ":" + juce::String (whole % 60).paddedLeft ('0', 2);
}

//==============================================================================
/** The keyboard, drawn flat, with deep blue on the keys being played. */
class PianoKeys : public juce::MidiKeyboardComponent
{
public:
    using juce::MidiKeyboardComponent::MidiKeyboardComponent;

private:
    void drawWhiteNote (int, juce::Graphics& g, juce::Rectangle<float> area, bool isDown, bool isOver,
                        juce::Colour, juce::Colour) override
    {
        g.setColour (isDown ? theme::signal : juce::Colour (isOver ? 0xffffffff : 0xffdadada));
        g.fillRect (area.withTrimmedRight (1.0f));
    }

    void drawBlackNote (int, juce::Graphics& g, juce::Rectangle<float> area, bool isDown, bool isOver, juce::Colour) override
    {
        g.setColour (theme::background);
        g.fillRect (area);
        g.setColour (isDown ? theme::signalLit : juce::Colour (isOver ? 0xff2c2c2c : 0xff161616));
        g.fillRect (area.reduced (1.0f, 0.0f).withTrimmedBottom (1.0f));
    }
};

//==============================================================================
/** A flat button that shows one sound. */
class TileButton : public juce::Button
{
public:
    explicit TileButton (const juce::String& name) : juce::Button (name) {}

    void setDetail (const juce::String& newDetail)
    {
        detail = newDetail;
        repaint();
    }

    void paintButton (juce::Graphics& g, bool highlighted, bool down) override
    {
        const auto bounds = getLocalBounds().toFloat();
        const auto on = getToggleState();

        theme::drawBox (g, bounds, on, highlighted, down);

        if (on)
        {
            g.setColour (theme::signal);
            g.fillRect (bounds.withTrimmedTop (bounds.getHeight() - 3.0f));
            theme::drawCorners (g, bounds, theme::signalLit);
        }

        g.setColour (on || highlighted ? theme::ink : theme::soft);
        auto area = getLocalBounds().reduced (6, 0);
        const auto airy = theme::caps (14.0f, 0.18f);
        const auto fits = juce::GlyphArrangement::getStringWidthInt (airy, getName().toUpperCase()) <= area.getWidth();
        g.setFont (fits ? airy : theme::caps (13.0f, 0.02f));

        if (detail.isNotEmpty())
        {
            auto lower = area.removeFromBottom (area.getHeight() / 2 - 2);
            g.drawFittedText (getName().toUpperCase(), area.withTrimmedTop (5), juce::Justification::centredBottom, 1, 0.7f);
            g.setColour (on ? theme::soft : theme::dim);
            g.setFont (theme::font (12.0f));
            g.drawFittedText (detail, lower.withTrimmedBottom (5), juce::Justification::centredTop, 1, 0.8f);
        }
        else
        {
            g.drawFittedText (getName().toUpperCase(), area, juce::Justification::centred, 1, 0.7f);
        }
    }

private:
    juce::String detail;
};

//==============================================================================
/** A label you can click to find the file, or drag into another app. */
class DragPill : public juce::Component,
                 public juce::SettableTooltipClient
{
public:
    std::function<juce::File()> fileForDrag;
    std::function<void()> onClick;

    explicit DragPill (const juce::String& labelText) : label (labelText)
    {
        setMouseCursor (juce::MouseCursor::DraggingHandCursor);
    }

    void setHighlighted (bool shouldHighlight)
    {
        if (highlighted != shouldHighlight)
        {
            highlighted = shouldHighlight;
            repaint();
        }
    }

    void paint (juce::Graphics& g) override
    {
        theme::drawBox (g, getLocalBounds().toFloat(), highlighted, isMouseOver());
        theme::drawCaps (g, label, getLocalBounds(), juce::Justification::centred, 12.0f,
                         highlighted || isMouseOver() ? theme::ink : theme::soft);
    }

    void mouseEnter (const juce::MouseEvent&) override { repaint(); }
    void mouseExit (const juce::MouseEvent&) override { repaint(); }

    void mouseDown (const juce::MouseEvent&) override { dragged = false; }

    void mouseDrag (const juce::MouseEvent& event) override
    {
        if (dragged || event.getDistanceFromDragStart() < 5 || fileForDrag == nullptr)
            return;

        dragged = true;

        if (const auto file = fileForDrag(); file.existsAsFile())
            juce::DragAndDropContainer::performExternalDragDropOfFiles ({ file.getFullPathName() }, false, this);
    }

    void mouseUp (const juce::MouseEvent&) override
    {
        if (! dragged && onClick != nullptr)
            onClick();
    }

private:
    juce::String label;
    bool highlighted = false, dragged = false;
};

//==============================================================================
/** One take: play button, waveform, some facts, and the files to drag out. */
class TakeRow : public juce::Component
{
public:
    TakeRow (Engine& engineToUse, TakePtr takeToShow, std::function<void (TakeRow&)> onDeleted,
             std::function<void (TakePtr, double)> onShowNotes)
        : engine (engineToUse), take (std::move (takeToShow)), deleted (std::move (onDeleted)), showNotes (std::move (onShowNotes))
    {
        addAndMakeVisible (wavPill);
        addAndMakeVisible (midiPill);

        wavPill.setTooltip ("Drag this WAV into a DAW or sampler. Click to show the file.");
        midiPill.setTooltip ("Drag this MIDI into a DAW. Click to show the file.");

        wavPill.fileForDrag = [this] { return exportFile (false); };
        midiPill.fileForDrag = [this] { return exportFile (true); };
        wavPill.onClick = [this] { take->wav.revealToUser(); };
        midiPill.onClick = [this] { take->mid.revealToUser(); };
    }

    ~TakeRow() override
    {
        // The oldest row can drop off the list while it is playing.
        if (engine.getPreviewFile() == take->file())
            engine.stopPreview();
    }

    const TakePtr& getTake() const noexcept { return take; }

    void refresh()
    {
        const auto live = take->live.load();
        wavPill.setVisible (! live && take->hasAudio());
        midiPill.setVisible (! live);

        const auto previewing = isThisPreviewing();

        if (previewing != wasPreviewing || live != wasLive || live || previewing)
            repaint();

        // Previews stop themselves at the end of their range.
        if (wasPreviewing && ! previewing && engine.getPreviewFile() == take->file())
            engine.stopPreview();

        wasPreviewing = previewing;
        wasLive = live;
    }

    void paint (juce::Graphics& g) override
    {
        const auto live = take->live.load();

        if (isMouseOver (true))
        {
            g.setColour (theme::raise.withAlpha (0.7f));
            g.fillRect (getLocalBounds().reduced (0, 1));
        }

        g.setColour (theme::line);
        g.fillRect (0, getHeight() - 1, getWidth(), 1);

        if (live || isThisPreviewing())
        {
            g.setColour (live ? theme::recording : theme::signal);
            g.fillRect (0, 6, 2, getHeight() - 12);
        }

        paintPlayButton (g);
        paintWave (g);

        auto info = infoArea();
        const auto today = take->started.formatted ("%Y%m%d") == juce::Time::getCurrentTime().formatted ("%Y%m%d");
        const auto when = live ? juce::String ("Recording")
                               : take->started.formatted (today ? "%H:%M" : "%b %d, %H:%M");
        theme::drawCaps (g, when, info.removeFromTop (info.getHeight() / 2).withTrimmedTop (2),
                         juce::Justification::bottomLeft, 14.0f, live ? theme::recording : theme::ink, 0.1f);

        juce::String facts;

        if (hasSelection())
            facts = formatDuration (selectionEnd - selectionStart) + " selected";
        else
            facts = formatDuration (take->seconds.load()) + (live ? juce::String() : middleDot() + juce::String (take->notes.load()) + " notes");

        theme::drawCaps (g, facts, info.withTrimmedBottom (2), juce::Justification::topLeft, 11.5f,
                         hasSelection() ? theme::signalLit : theme::dim, 0.08f);
    }

    void mouseEnter (const juce::MouseEvent&) override { repaint(); }
    void mouseExit (const juce::MouseEvent&) override { repaint(); }

    void resized() override
    {
        auto pills = getLocalBounds().reduced (0, 13).removeFromRight (108).withTrimmedRight (12);
        midiPill.setBounds (pills.removeFromRight (44));
        pills.removeFromRight (6);
        wavPill.setBounds (pills.removeFromRight (44));
    }

    void mouseDown (const juce::MouseEvent& event) override
    {
        if (event.mods.isPopupMenu())
        {
            showMenu();
            return;
        }

        if (playArea().contains (event.getPosition()))
        {
            togglePlay();
            return;
        }

        if (! waveArea().contains (event.getPosition()))
            return;

        if (! take->live.load())
        {
            dragStart = secondsAt (event.x);
            draggingWave = true;
        }
        else if (! take->hasAudio())
        {
            showNotes (take, secondsAt (event.x));
        }
    }

    void mouseMove (const juce::MouseEvent& event) override
    {
        const auto opensNotes = ! take->hasAudio() && waveArea().contains (event.getPosition());
        setMouseCursor (opensNotes ? juce::MouseCursor::PointingHandCursor : juce::MouseCursor::NormalCursor);
    }

    void mouseDrag (const juce::MouseEvent& event) override
    {
        if (! draggingWave || std::abs (event.getDistanceFromDragStartX()) < clickDistance)
            return;

        const auto here = secondsAt (event.x);
        selectionStart = juce::jmin (dragStart, here);
        selectionEnd = juce::jmax (dragStart, here);
        updatePills();
        repaint();
    }

    void mouseUp (const juce::MouseEvent& event) override
    {
        if (! draggingWave)
            return;

        draggingWave = false;

        if (std::abs (event.getDistanceFromDragStartX()) < clickDistance || ! hasSelection())
        {
            // A plain click clears any selection, then opens the notes or plays from there.
            const auto from = dragStart;
            selectionStart = selectionEnd = 0.0;
            updatePills();

            if (take->hasAudio())
                engine.playPreview (take->file(), from, take->seconds.load());
            else
                showNotes (take, from);
        }
        else
        {
            engine.playPreview (take->file(), selectionStart, selectionEnd);
        }

        repaint();
    }

private:
    static constexpr int clickDistance = 4;

    bool isThisPreviewing() const { return engine.getPreviewFile() == take->file() && engine.isPreviewing(); }
    bool hasSelection() const noexcept { return selectionEnd > selectionStart; }

    juce::Rectangle<int> playArea() const { return getLocalBounds().withWidth (44); }

    juce::Rectangle<int> waveArea() const
    {
        return getLocalBounds().withTrimmedLeft (48).withTrimmedRight (256).reduced (0, 11);
    }

    juce::Rectangle<int> infoArea() const
    {
        return getLocalBounds().withTrimmedRight (108).removeFromRight (136).reduced (0, 8);
    }

    double secondsAt (int x) const
    {
        const auto area = waveArea();
        const auto proportion = juce::jlimit (0.0, 1.0, (double) (x - area.getX()) / juce::jmax (1, area.getWidth()));
        return proportion * take->seconds.load();
    }

    void updatePills()
    {
        wavPill.setHighlighted (hasSelection());
        midiPill.setHighlighted (hasSelection());
    }

    void togglePlay()
    {
        if (take->live.load())
            return;

        if (isThisPreviewing())
            engine.stopPreview();
        else if (hasSelection())
            engine.playPreview (take->file(), selectionStart, selectionEnd);
        else
            engine.playPreview (take->file(), 0.0, take->seconds.load());

        repaint();
    }

    void paintPlayButton (juce::Graphics& g)
    {
        const auto centre = playArea().getCentre().toFloat().translated (2.0f, 0.0f);

        if (take->live.load())
        {
            theme::drawDiamond (g, centre, 13.0f, theme::recording);
            return;
        }

        const auto playing = isThisPreviewing();
        const auto frame = juce::Rectangle<float> (28.0f, 28.0f).withCentre (centre);

        if (playing)
        {
            g.setColour (theme::signal);
            g.fillRect (frame);
            g.setColour (juce::Colours::white);
            g.fillRect (juce::Rectangle<float> (9.0f, 9.0f).withCentre (centre));
            return;
        }

        g.setColour (theme::line);
        g.drawRect (frame, 1.0f);
        g.setColour (theme::ink);

        juce::Path triangle;
        triangle.addTriangle (centre.x - 3.5f, centre.y - 5.5f, centre.x - 3.5f, centre.y + 5.5f, centre.x + 5.5f, centre.y);
        g.fillPath (triangle);
    }

    void paintWave (juce::Graphics& g)
    {
        const auto area = waveArea();
        const auto seconds = take->seconds.load();

        if (area.isEmpty())
            return;

        const auto width = area.getWidth();

        if (hasSelection() && seconds > 0.0)
        {
            const auto x1 = area.getX() + (float) (selectionStart / seconds) * (float) width;
            const auto x2 = area.getX() + (float) (selectionEnd / seconds) * (float) width;
            const juce::Rectangle<float> chosen (x1, (float) area.getY() - 3.0f, x2 - x1, (float) area.getHeight() + 6.0f);
            g.setColour (theme::signalWash);
            g.fillRect (chosen);
            g.setColour (theme::signal);
            g.fillRect (chosen.withWidth (1.0f));
            g.fillRect (chosen.withTrimmedLeft (chosen.getWidth() - 1.0f));
        }

        const auto playing = isThisPreviewing() && seconds > 0.0;
        const auto playedTo = playing ? (float) area.getX() + (float) (engine.getPreviewPosition() / seconds) * (float) width : 0.0f;

        if (! take->hasAudio())
        {
            paintRoll (g, area, seconds);
        }
        else
        {
            const juce::ScopedLock lock (take->peaks->lock);
            const auto& values = take->peaks->values;
            const auto count = (int) values.size();
            const auto live = take->live.load();

            if (count > 0)
            {
                const auto middle = (float) area.getCentreY();
                const auto halfHeight = (float) area.getHeight() * 0.5f;

                // Short takes draw only as wide as they have data for, so a new take grows.
                const auto drawWidth = live ? juce::jmin (width, count) : width;

                for (int x = 0; x < drawWidth; ++x)
                {
                    const auto first = (int) ((juce::int64) x * count / drawWidth);
                    const auto last = juce::jmax (first + 1, (int) ((juce::int64) (x + 1) * count / drawWidth));
                    float peak = 0.0f;

                    for (int i = first; i < last && i < count; ++i)
                        peak = juce::jmax (peak, values[(size_t) i]);

                    // A gentle curve keeps quiet playing visible without flattening the dynamics.
                    const auto extent = juce::jmax (0.5f, std::pow (juce::jlimit (0.0f, 1.0f, peak), 0.7f) * halfHeight);
                    const auto left = (float) (area.getX() + x);
                    g.setColour (live ? theme::recording : (playing && left < playedTo ? theme::ink : theme::wave));
                    g.fillRect (left, middle - extent, 1.0f, extent * 2.0f);
                }
            }
        }

        if (playing)
        {
            g.setColour (theme::signalLit);
            g.fillRect (playedTo, (float) area.getY() - 3.0f, 2.0f, (float) area.getHeight() + 6.0f);
        }
    }

    void paintRoll (juce::Graphics& g, juce::Rectangle<int> area, double seconds)
    {
        const juce::ScopedLock lock (take->roll.lock);
        const auto& notes = take->roll.notes;

        if (notes.empty())
            return;

        auto lowest = 127, highest = 0;

        for (const auto& note : notes)
        {
            lowest = juce::jmin (lowest, (int) note.note);
            highest = juce::jmax (highest, (int) note.note);
        }

        // A narrow range still sits in the middle of the row, rather than filling it with fat bars.
        const auto missing = juce::jmax (0, 24 - (highest - lowest));
        lowest -= missing / 2;
        highest += missing - missing / 2;

        // A new take grows from the left rather than squeezing its first notes across the whole row.
        const auto live = take->live.load();
        const auto span = juce::jmax (0.001, live ? juce::jmax (seconds, 20.0) : seconds);
        const auto xPerSecond = (double) area.getWidth() / span;
        const auto noteHeight = juce::jmax (1.5f, (float) area.getHeight() / (float) (highest - lowest + 1));
        const auto position = isThisPreviewing() ? engine.getPreviewPosition() : -1.0;

        for (const auto& note : notes)
        {
            const auto end = note.endSeconds >= 0.0 ? note.endSeconds : seconds;
            const auto x = (float) area.getX() + (float) (note.startSeconds * xPerSecond);
            const auto width = juce::jmax (1.5f, (float) ((end - note.startSeconds) * xPerSecond));
            const auto y = (float) area.getY() + (float) (highest - note.note) * (float) area.getHeight() / (float) (highest - lowest + 1);
            const auto sounding = position >= note.startSeconds && position < end;

            // Notes light up blue as playback reaches them.
            g.setColour (sounding ? theme::signalLit
                                  : (live ? theme::recording : theme::ink).withAlpha (0.35f + 0.55f * note.velocity));
            g.fillRect (x, y, juce::jmin (width, (float) area.getRight() - x), noteHeight);
        }
    }

    juce::File exportFile (bool midi)
    {
        if (! hasSelection())
            return midi ? take->mid : take->wav;

        const auto clip = takeFiles::exportClip (*take, selectionStart, selectionEnd, takeFiles::clipsFolder());
        return midi ? clip.mid : clip.wav;
    }

    void showMenu()
    {
        // A new take can push this row off the list while its menu is open.
        juce::PopupMenu menu;
        menu.addItem ("Show notes", [safe = juce::Component::SafePointer<TakeRow> (this)]
        {
            if (safe != nullptr)
                safe->showNotes (safe->take, 0.0);
        });
        menu.addItem ("Show in Explorer", [file = take->file()] { file.revealToUser(); });
        menu.addItem ("Move to Recycle Bin", ! take->live.load(), false, [safe = juce::Component::SafePointer<TakeRow> (this)]
        {
            if (safe != nullptr)
                safe->moveToRecycleBin();
        });
        menu.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (this));
    }

    void moveToRecycleBin()
    {
        if (engine.getPreviewFile() == take->file())
            engine.stopPreview();

        if (! take->file().moveToTrash())
        {
            juce::AlertWindow::showMessageBoxAsync (juce::MessageBoxIconType::WarningIcon, "Couldn't move this take",
                                                    take->file().getFileName() + " may be open in another app.");
            return;
        }

        if (take->hasAudio())
            take->mid.moveToTrash();

        deleted (*this);
    }

    Engine& engine;
    TakePtr take;
    std::function<void (TakeRow&)> deleted;
    std::function<void (TakePtr, double)> showNotes;
    DragPill wavPill { "WAV" }, midiPill { "MIDI" };

    double selectionStart = 0.0, selectionEnd = 0.0, dragStart = 0.0;
    bool draggingWave = false, wasPreviewing = false, wasLive = false;
};

//==============================================================================
class TakeList : public juce::Component
{
public:
    std::function<void (TakePtr, double)> onShowNotes;

    explicit TakeList (Engine& engineToUse) : engine (engineToUse)
    {
        viewport.setViewedComponent (&content, false);
        viewport.setScrollBarsShown (true, false);
        viewport.setScrollBarThickness (8);
        addAndMakeVisible (viewport);
    }

    void addTake (TakePtr take, bool atTop)
    {
        auto* row = new TakeRow (engine, std::move (take), [this] (TakeRow& gone)
        {
            // The row is still on the call stack, so remove it on the next message.
            auto* target = &gone;
            juce::MessageManager::callAsync ([safe = juce::Component::SafePointer<TakeList> (this), target]
            {
                if (safe != nullptr)
                {
                    safe->rows.removeObject (target);
                    safe->layoutRows();
                }
            });
        },
        [this] (TakePtr toShow, double aroundSeconds)
        {
            if (onShowNotes != nullptr)
                onShowNotes (std::move (toShow), aroundSeconds);
        });

        if (atTop)
            rows.insert (0, row);
        else
            rows.add (row);

        content.addAndMakeVisible (row);

        while (rows.size() > maxRows)
            rows.removeLast();

        layoutRows();
    }

    void refresh()
    {
        for (auto* row : rows)
            row->refresh();
    }

    bool isEmpty() const noexcept { return rows.isEmpty(); }
    int size() const noexcept { return rows.size(); }

    /** The first finished take with no audio, for the offscreen check. */
    TakePtr firstFinishedMidiTake() const
    {
        for (auto* row : rows)
            if (! row->getTake()->live.load() && ! row->getTake()->hasAudio())
                return row->getTake();

        return {};
    }

    void paint (juce::Graphics& g) override
    {
        if (! rows.isEmpty())
            return;

        auto area = getLocalBounds().withTrimmedTop (getHeight() / 5);
        theme::drawDiamond (g, area.removeFromTop (16).toFloat().getCentre(), 12.0f, theme::lineStrong, false);
        area.removeFromTop (10);
        theme::drawCaps (g, "Just play", area.removeFromTop (22), juce::Justification::centred, 17.0f, theme::ink, 0.34f);
        area.removeFromTop (4);
        g.setColour (theme::dim);
        g.setFont (theme::font (13.5f));
        g.drawText ("Your first note starts a take.", area.removeFromTop (20), juce::Justification::centred, true);
    }

    void resized() override
    {
        viewport.setBounds (getLocalBounds());
        layoutRows();
    }

private:
    void layoutRows()
    {
        constexpr int rowHeight = 60;
        const auto width = viewport.getWidth() - (rows.size() * rowHeight > viewport.getHeight() ? 12 : 0);
        content.setSize (juce::jmax (0, width), rows.size() * rowHeight);

        int y = 0;

        for (auto* row : rows)
        {
            row->setBounds (0, y, width, rowHeight);
            y += rowHeight;
        }

        repaint();
    }

    static constexpr int maxRows = 60;

    Engine& engine;
    juce::Viewport viewport;
    juce::Component content;
    juce::OwnedArray<TakeRow> rows;
};

//==============================================================================
/** One take, zoomed in far enough to see each note. It opens in place of the list. */
class NoteView : public juce::Component,
                 private juce::ScrollBar::Listener
{
public:
    std::function<void()> onClose;

    explicit NoteView (Engine& engineToUse) : engine (engineToUse)
    {
        setWantsKeyboardFocus (true);

        backButton.onClick = [this] { close(); };
        playButton.onClick = [this] { togglePlay(); };
        zoomOutButton.onClick = [this] { zoomAroundCentre (1.0 / 1.5); };
        zoomInButton.onClick = [this] { zoomAroundCentre (1.5); };

        zoomOutButton.setTooltip ("Zoom out. Ctrl + scroll also zooms.");
        zoomInButton.setTooltip ("Zoom in. Ctrl + scroll also zooms.");

        wavPill.setTooltip ("Drag this WAV into a DAW or sampler. Click to show the file.");
        midiPill.setTooltip ("Drag this MIDI into a DAW. Click to show the file.");
        wavPill.fileForDrag = [this] { return exportFile (false); };
        midiPill.fileForDrag = [this] { return exportFile (true); };
        wavPill.onClick = [this] { take->wav.revealToUser(); };
        midiPill.onClick = [this] { take->mid.revealToUser(); };

        scrollBar.setAutoHide (true);
        scrollBar.addListener (this);

        for (auto* child : std::initializer_list<juce::Component*> { &backButton, &playButton, &zoomOutButton, &zoomInButton,
                                                                     &wavPill, &midiPill, &scrollBar })
            addAndMakeVisible (child);
    }

    void show (TakePtr takeToShow, double aroundSeconds)
    {
        if (engine.isPreviewing() && engine.getPreviewFile() != takeToShow->file())
            engine.stopPreview();

        take = std::move (takeToShow);
        selectionStart = selectionEnd = 0.0;
        updatePills();

        // Far enough in to tell the notes apart, unless the whole take already fits.
        pixelsPerSecond = juce::jmax (fitPixelsPerSecond(), startingPixelsPerSecond);
        viewStart = aroundSeconds - visibleSeconds() * 0.5;
        updateView();

        wasPreviewing = isThisPreviewing();
        refresh();
        setVisible (true);
        grabKeyboardFocus();
    }

    void refresh()
    {
        if (take == nullptr)
            return;

        const auto live = take->live.load();
        const auto previewing = isThisPreviewing();

        playButton.setEnabled (! live);
        playButton.setButtonText (previewing ? "Stop" : "Play");
        wavPill.setVisible (! live && take->hasAudio());
        midiPill.setVisible (! live);

        // Previews stop themselves at the end of their range.
        if (wasPreviewing && ! previewing && engine.getPreviewFile() == take->file())
            engine.stopPreview();

        if (previewing)
        {
            const auto position = engine.getPreviewPosition();

            if (position < viewStart || position > viewStart + visibleSeconds())
                viewStart = position;
        }
        else if (live && take->seconds.load() > viewStart + visibleSeconds())
        {
            viewStart = take->seconds.load() - visibleSeconds() * 0.8;
        }

        if (live || previewing || wasPreviewing != previewing || wasLive != live)
        {
            pixelsPerSecond = juce::jmax (pixelsPerSecond, fitPixelsPerSecond());
            updateView();
        }

        wasPreviewing = previewing;
        wasLive = live;
    }

    void resized() override
    {
        auto toolbar = getLocalBounds().removeFromTop (toolbarHeight).withTrimmedBottom (6);
        backButton.setBounds (toolbar.removeFromLeft (84));
        toolbar.removeFromLeft (6);
        playButton.setBounds (toolbar.removeFromLeft (62));

        midiPill.setBounds (toolbar.removeFromRight (46));
        toolbar.removeFromRight (6);
        wavPill.setBounds (toolbar.removeFromRight (46));
        toolbar.removeFromRight (12);
        zoomInButton.setBounds (toolbar.removeFromRight (28));
        toolbar.removeFromRight (4);
        zoomOutButton.setBounds (toolbar.removeFromRight (28));

        scrollBar.setBounds (rollArea().withY (rollArea().getBottom() + 3).withHeight (scrollBarHeight - 3));

        if (take != nullptr)
        {
            pixelsPerSecond = juce::jmax (pixelsPerSecond, fitPixelsPerSecond());
            updateView();
        }
    }

    void paint (juce::Graphics& g) override
    {
        if (take == nullptr)
            return;

        const auto roll = rollArea();
        const auto keys = roll.withX (roll.getX() - gutterWidth).withWidth (gutterWidth);
        const auto ruler = roll.withY (roll.getY() - rulerHeight).withHeight (rulerHeight);

        paintFacts (g);

        const juce::ScopedLock lock (take->roll.lock);
        const auto& notes = take->roll.notes;
        const auto seconds = take->seconds.load();

        auto lowest = 127, highest = 0;

        for (const auto& note : notes)
        {
            lowest = juce::jmin (lowest, (int) note.note);
            highest = juce::jmax (highest, (int) note.note);
        }

        if (notes.empty())
        {
            lowest = 48;
            highest = 72;
        }

        // A little room above and below, and at least two octaves so one phrase isn't all fat bars.
        const auto missing = juce::jmax (0, 24 - (highest - lowest));
        lowest = juce::jmax (0, lowest - juce::jmax (1, missing / 2));
        highest = juce::jmin (127, highest + juce::jmax (1, missing - missing / 2));

        const auto rowHeight = (float) roll.getHeight() / (float) (highest - lowest + 1);
        const auto rowY = [&] (int pitch) { return (float) roll.getY() + (float) (highest - pitch) * rowHeight; };

        paintPitchRows (g, roll, keys, lowest, highest, rowHeight);
        paintTimeGrid (g, ruler);

        {
            const juce::Graphics::ScopedSaveState clip (g);
            g.reduceClipRegion (roll);


            if (hasSelection())
            {
                const auto x1 = xAt (selectionStart), x2 = xAt (selectionEnd);
                g.setColour (theme::signalWash);
                g.fillRect (x1, (float) roll.getY(), x2 - x1, (float) roll.getHeight());
                g.setColour (theme::signal);
                g.fillRect (x1, (float) roll.getY(), 1.0f, (float) roll.getHeight());
                g.fillRect (x2 - 1.0f, (float) roll.getY(), 1.0f, (float) roll.getHeight());
            }

            const auto live = take->live.load();
            const auto position = isThisPreviewing() ? engine.getPreviewPosition() : -1.0;

            for (const auto& note : notes)
            {
                const auto end = note.endSeconds >= 0.0 ? note.endSeconds : seconds;
                const auto x1 = xAt (note.startSeconds);
                const auto width = juce::jmax (2.0f, xAt (end) - x1);

                if (x1 > (float) roll.getRight() || x1 + width < (float) roll.getX())
                    continue;

                const juce::Rectangle<float> bar (x1, rowY (note.note) + 0.5f, width, juce::jmax (1.5f, rowHeight - 1.0f));
                const auto sounding = position >= note.startSeconds && position < end;

                g.setColour (sounding ? theme::signal
                                      : (live ? theme::recording : theme::ink).withAlpha (0.4f + 0.6f * note.velocity));
                g.fillRect (bar);

                if (rowHeight >= 10.0f && width >= 26.0f)
                {
                    g.setColour (sounding ? juce::Colours::white : theme::background);
                    g.setFont (theme::font (11.0f));
                    g.drawText (juce::MidiMessage::getMidiNoteName (note.note, true, true, 4), bar.reduced (4.0f, 0.0f),
                                juce::Justification::centredLeft, false);
                }
            }

            if (isThisPreviewing())
            {
                g.setColour (theme::signalLit);
                g.fillRect (xAt (engine.getPreviewPosition()), (float) roll.getY(), 2.0f, (float) roll.getHeight());
            }
        }

        const auto frame = roll.getUnion (keys).getUnion (ruler).toFloat();
        g.setColour (theme::line);
        g.drawRect (frame, 1.0f);
        theme::drawCorners (g, frame, theme::lineStrong);

        if (notes.empty())
        {
            g.setColour (theme::dim);
            g.setFont (theme::font (14.0f));
            g.drawText ("This take has no notes to show.", roll, juce::Justification::centred, true);
        }
    }

    void mouseDown (const juce::MouseEvent& event) override
    {
        dragging = rollArea().contains (event.getPosition()) && ! take->live.load();

        if (dragging)
            dragStart = secondsAt (event.x);
    }

    void mouseDrag (const juce::MouseEvent& event) override
    {
        if (! dragging || std::abs (event.getDistanceFromDragStartX()) < clickDistance)
            return;

        const auto here = secondsAt (event.x);
        selectionStart = juce::jmin (dragStart, here);
        selectionEnd = juce::jmax (dragStart, here);
        updatePills();
        repaint();
    }

    void mouseUp (const juce::MouseEvent& event) override
    {
        if (! dragging)
            return;

        dragging = false;

        if (std::abs (event.getDistanceFromDragStartX()) < clickDistance || ! hasSelection())
        {
            // A plain click plays from there and clears any selection.
            selectionStart = selectionEnd = 0.0;
            updatePills();
            engine.playPreview (take->file(), dragStart, take->seconds.load());
        }
        else
        {
            engine.playPreview (take->file(), selectionStart, selectionEnd);
        }

        repaint();
    }

    void mouseWheelMove (const juce::MouseEvent& event, const juce::MouseWheelDetails& wheel) override
    {
        if (take == nullptr)
            return;

        if (event.mods.isCtrlDown() || event.mods.isCommandDown())
        {
            zoomAround (event.x, std::exp ((double) wheel.deltaY * 1.5));
            return;
        }

        const auto delta = std::abs (wheel.deltaX) > std::abs (wheel.deltaY) ? wheel.deltaX : wheel.deltaY;
        viewStart -= (double) delta * visibleSeconds() * 0.5;
        updateView();
    }

    void mouseMagnify (const juce::MouseEvent& event, float scale) override
    {
        if (take != nullptr)
            zoomAround (event.x, (double) scale);
    }

    bool keyPressed (const juce::KeyPress& key) override
    {
        if (key == juce::KeyPress::escapeKey)
        {
            close();
            return true;
        }

        return false;
    }

private:
    static constexpr int toolbarHeight = 34, rulerHeight = 20, gutterWidth = 40, scrollBarHeight = 12, clickDistance = 4;
    static constexpr double startingPixelsPerSecond = 80.0, maximumPixelsPerSecond = 1200.0;

    void close()
    {
        setVisible (false);

        if (onClose != nullptr)
            onClose();
    }

    bool isThisPreviewing() const { return take != nullptr && engine.getPreviewFile() == take->file() && engine.isPreviewing(); }
    bool hasSelection() const noexcept { return selectionEnd > selectionStart; }

    juce::Rectangle<int> rollArea() const
    {
        return getLocalBounds().withTrimmedTop (toolbarHeight + rulerHeight)
                               .withTrimmedLeft (gutterWidth)
                               .withTrimmedBottom (scrollBarHeight);
    }

    /** A take still being recorded keeps some room to grow, like its row does. */
    double totalSeconds() const
    {
        const auto seconds = take->seconds.load();
        return juce::jmax (0.001, take->live.load() ? juce::jmax (seconds, 20.0) : seconds);
    }

    double fitPixelsPerSecond() const { return juce::jlimit (0.001, maximumPixelsPerSecond, (double) juce::jmax (1, rollArea().getWidth()) / totalSeconds()); }
    double visibleSeconds() const { return (double) rollArea().getWidth() / pixelsPerSecond; }
    float xAt (double seconds) const { return (float) rollArea().getX() + (float) ((seconds - viewStart) * pixelsPerSecond); }

    double secondsAt (int x) const
    {
        return juce::jlimit (0.0, take->seconds.load(), viewStart + (double) (x - rollArea().getX()) / pixelsPerSecond);
    }

    void updateView()
    {
        viewStart = juce::jlimit (0.0, juce::jmax (0.0, totalSeconds() - visibleSeconds()), viewStart);
        scrollBar.setRangeLimits (0.0, totalSeconds(), juce::dontSendNotification);
        scrollBar.setCurrentRange (viewStart, visibleSeconds(), juce::dontSendNotification);
        repaint();
    }

    void zoomAround (int x, double factor)
    {
        const auto anchor = viewStart + (double) (x - rollArea().getX()) / pixelsPerSecond;
        pixelsPerSecond = juce::jlimit (fitPixelsPerSecond(), juce::jmax (fitPixelsPerSecond(), maximumPixelsPerSecond), pixelsPerSecond * factor);
        viewStart = anchor - (double) (x - rollArea().getX()) / pixelsPerSecond;
        updateView();
    }

    void zoomAroundCentre (double factor)
    {
        zoomAround (rollArea().getCentreX(), factor);
    }

    void scrollBarMoved (juce::ScrollBar*, double newStart) override
    {
        viewStart = newStart;
        repaint();
    }

    void updatePills()
    {
        wavPill.setHighlighted (hasSelection());
        midiPill.setHighlighted (hasSelection());
    }

    void togglePlay()
    {
        if (take->live.load())
            return;

        if (isThisPreviewing())
            engine.stopPreview();
        else if (hasSelection())
            engine.playPreview (take->file(), selectionStart, selectionEnd);
        else
            engine.playPreview (take->file(), 0.0, take->seconds.load());
    }

    juce::File exportFile (bool midi)
    {
        if (! hasSelection())
            return midi ? take->mid : take->wav;

        const auto clip = takeFiles::exportClip (*take, selectionStart, selectionEnd, takeFiles::clipsFolder());
        return midi ? clip.mid : clip.wav;
    }

    void paintFacts (juce::Graphics& g)
    {
        auto area = getLocalBounds().removeFromTop (toolbarHeight).withTrimmedBottom (6).withTrimmedLeft (84 + 6 + 62 + 14)
                                                                  .withTrimmedRight (46 + 6 + 46 + 12 + 28 + 4 + 28 + 12);
        const auto live = take->live.load();
        const auto today = take->started.formatted ("%Y%m%d") == juce::Time::getCurrentTime().formatted ("%Y%m%d");
        const auto when = live ? juce::String ("Recording") : take->started.formatted (today ? "%H:%M" : "%b %d, %H:%M");
        theme::drawCaps (g, when, area.removeFromLeft (live ? 96 : (today ? 56 : 124)), juce::Justification::centredLeft,
                         14.0f, live ? theme::recording : theme::ink, 0.1f);

        const auto facts = hasSelection() ? formatDuration (selectionEnd - selectionStart) + " selected"
                                          : formatDuration (take->seconds.load()) + middleDot() + juce::String (take->notes.load()) + " notes";
        theme::drawCaps (g, facts, area, juce::Justification::centredLeft, 11.5f, theme::dim, 0.08f);
    }

    void paintPitchRows (juce::Graphics& g, juce::Rectangle<int> roll, juce::Rectangle<int> keys, int lowest, int highest, float rowHeight)
    {
        for (int pitch = lowest; pitch <= highest; ++pitch)
        {
            const auto y = (float) roll.getY() + (float) (highest - pitch) * rowHeight;
            const auto black = juce::MidiMessage::isMidiNoteBlack (pitch);
            const auto isC = pitch % 12 == 0;

            if (! black)
            {
                g.setColour (juce::Colour (0xff0d0d0d));
                g.fillRect ((float) roll.getX(), y, (float) roll.getWidth(), rowHeight);
            }

            g.setColour (black ? juce::Colour (0xff0a0a0a) : juce::Colour (0xff1b1b1b));
            g.fillRect ((float) keys.getX() + 4.0f, y, (float) keys.getWidth() - 6.0f, juce::jmax (1.0f, rowHeight - 0.5f));

            // The line under each C marks the octaves.
            if (isC)
            {
                g.setColour (theme::line);
                g.fillRect ((float) keys.getX() + 4.0f, y + rowHeight - 1.0f, (float) (roll.getRight() - keys.getX() - 4), 1.0f);
            }

            if (isC || rowHeight >= 10.0f)
            {
                const juce::Rectangle<float> label ((float) keys.getX() + 4.0f, y + rowHeight * 0.5f - 7.0f, (float) keys.getWidth() - 10.0f, 14.0f);
                g.setColour (isC ? theme::ink : theme::dim);
                g.setFont (theme::font (11.0f, isC));
                g.drawText (juce::MidiMessage::getMidiNoteName (pitch, true, true, 4), label, juce::Justification::centredRight, false);
            }
        }
    }

    void paintTimeGrid (juce::Graphics& g, juce::Rectangle<int> ruler)
    {
        // The smallest step that leaves room for its label.
        constexpr double steps[] = { 0.05, 0.1, 0.25, 0.5, 1.0, 2.0, 5.0, 10.0, 15.0, 30.0, 60.0, 120.0, 300.0, 600.0 };
        auto step = steps[std::size (steps) - 1];

        for (const auto candidate : steps)
        {
            if (candidate * pixelsPerSecond >= 64.0)
            {
                step = candidate;
                break;
            }
        }

        g.setFont (theme::font (11.0f));

        for (auto tick = std::ceil (viewStart / step); tick * step <= viewStart + visibleSeconds(); tick += 1.0)
        {
            const auto seconds = tick * step;
            const auto x = xAt (seconds);

            g.setColour (theme::lineStrong);
            g.fillRect (x, (float) ruler.getBottom() - 6.0f, 1.0f, 6.0f);

            const auto whole = (int) seconds;
            auto label = juce::String (whole / 60) + ":" + juce::String (whole % 60).paddedLeft ('0', 2);

            if (step < 1.0)
                label += juce::String (seconds - std::floor (seconds), step < 0.1 ? 2 : (step < 0.5 ? 2 : 1)).fromFirstOccurrenceOf (".", true, false);

            g.setColour (theme::dim);
            g.drawText (label, juce::Rectangle<float> (x + 4.0f, (float) ruler.getY(), 60.0f, (float) ruler.getHeight()),
                        juce::Justification::centredLeft, false);
        }
    }

    Engine& engine;
    TakePtr take;

    juce::TextButton backButton { juce::String::fromUTF8 ("\xe2\x80\xb9  Takes") }, playButton { "Play" };
    juce::TextButton zoomOutButton { juce::String::fromUTF8 ("\xe2\x88\x92") }, zoomInButton { "+" };
    DragPill wavPill { "WAV" }, midiPill { "MIDI" };
    juce::ScrollBar scrollBar { false };

    double pixelsPerSecond = startingPixelsPerSecond, viewStart = 0.0;
    double selectionStart = 0.0, selectionEnd = 0.0, dragStart = 0.0;
    bool dragging = false, wasPreviewing = false, wasLive = false;
};

//==============================================================================
class PluginWindow : public juce::DocumentWindow
{
public:
    PluginWindow (juce::AudioPluginInstance& plugin, std::function<void()> onClose)
        : juce::DocumentWindow (plugin.getName(), theme::background, juce::DocumentWindow::closeButton),
          closed (std::move (onClose))
    {
        setUsingNativeTitleBar (true);

        auto* editor = plugin.hasEditor() ? plugin.createEditorAndMakeActive() : nullptr;

        if (editor == nullptr)
            editor = new juce::GenericAudioProcessorEditor (plugin);

        setContentOwned (editor, true);
        setResizable (editor->isResizable(), false);
        centreWithSize (getWidth(), getHeight());
        setVisible (true);
        styleTitleBar (*this);
    }

    void closeButtonPressed() override
    {
        if (closed != nullptr)
            closed();
    }

private:
    std::function<void()> closed;
};

//==============================================================================
/** Audio and MIDI devices, plus the few recording options. */
class SettingsPanel : public juce::Component
{
public:
    SettingsPanel (Engine& engineToUse, juce::PropertiesFile& settingsToUse)
        : engine (engineToUse),
          settings (settingsToUse),
          selector (engineToUse.getDeviceManager(), 0, 0, 1, 2, true, false, true, false)
    {
        addAndMakeVisible (selector);

        gapSlider.setSliderStyle (juce::Slider::LinearHorizontal);
        gapSlider.setTextBoxStyle (juce::Slider::TextBoxRight, false, 60, 22);
        gapSlider.setRange (1.0, 30.0, 0.5);
        gapSlider.setTextValueSuffix (" s");
        gapSlider.setValue (engine.getCapture().getGapSeconds(), juce::dontSendNotification);
        gapSlider.onValueChange = [this]
        {
            engine.getCapture().setGapSeconds (gapSlider.getValue());
            settings.setValue ("gapSeconds", gapSlider.getValue());
        };
        addAndMakeVisible (gapSlider);

        gapLabel.setText ("Start a new take after this long without playing", juce::dontSendNotification);
        addAndMakeVisible (gapLabel);

        invertSustainButton.setButtonText ("Invert sustain pedal (for normally-closed pedals)");
        invertSustainButton.setToggleState (settings.getBoolValue ("invertSustain", false), juce::dontSendNotification);
        invertSustainButton.onClick = [this]
        {
            const auto invert = invertSustainButton.getToggleState();
            engine.setInvertSustain (invert);
            settings.setValue ("invertSustain", invert);
        };
        addAndMakeVisible (invertSustainButton);

        storageLabel.setText ("Takes are saved in " + takeFiles::rootFolder().getFullPathName()
                                  + ". Past 10 GB, the oldest are deleted. Clips you drag out are kept.",
                              juce::dontSendNotification);
        storageLabel.setJustificationType (juce::Justification::topLeft);
        storageLabel.setMinimumHorizontalScale (1.0f);   // wrap rather than squeeze
        addAndMakeVisible (storageLabel);

        setSize (540, 580);
    }

    void paint (juce::Graphics& g) override { g.fillAll (theme::background); }

    void resized() override
    {
        auto area = getLocalBounds().reduced (16);
        auto storage = area.removeFromBottom (40);
        storageLabel.setBounds (storage);
        area.removeFromBottom (8);
        invertSustainButton.setBounds (area.removeFromBottom (24));
        area.removeFromBottom (8);
        gapSlider.setBounds (area.removeFromBottom (26));
        gapLabel.setBounds (area.removeFromBottom (24));
        area.removeFromBottom (10);
        selector.setBounds (area);
    }

private:
    Engine& engine;
    juce::PropertiesFile& settings;
    juce::AudioDeviceSelectorComponent selector;
    juce::Slider gapSlider;
    juce::Label gapLabel, storageLabel;
    juce::ToggleButton invertSustainButton;
};

//==============================================================================
/** Inline 3-stage processing chain drawer: Chorus -> Delay -> Reverb. */
class FxChainPanel : public juce::Component
{
public:
    FxChainPanel()
    {
        auto initParam = [this] (ParamRow& row, const juce::String& name, double minVal, double maxVal,
                                 double step, double initial, std::function<juce::String (double)> fmt)
        {
            row.format = std::move (fmt);
            row.label.setText (name.toUpperCase(), juce::dontSendNotification);
            row.label.setFont (theme::caps (11.0f, 0.04f));
            row.label.setColour (juce::Label::textColourId, theme::dim);
            row.label.setJustificationType (juce::Justification::centredLeft);
            addAndMakeVisible (row.label);

            row.slider.setSliderStyle (juce::Slider::LinearHorizontal);
            row.slider.setTextBoxStyle (juce::Slider::NoTextBox, true, 0, 0);
            row.slider.setRange (minVal, maxVal, step);
            row.slider.setValue (initial, juce::dontSendNotification);
            row.slider.onValueChange = [this, &row]
            {
                row.valueLabel.setText (row.format (row.slider.getValue()), juce::dontSendNotification);
                if (onChange) onChange();
            };
            addAndMakeVisible (row.slider);

            row.valueLabel.setText (row.format (initial), juce::dontSendNotification);
            row.valueLabel.setFont (theme::font (12.5f));
            row.valueLabel.setColour (juce::Label::textColourId, theme::ink);
            row.valueLabel.setJustificationType (juce::Justification::centredRight);
            addAndMakeVisible (row.valueLabel);
        };

        auto pctFmt = [] (double v) { return juce::String (juce::roundToInt (v * 100.0)) + "%"; };
        auto hzFmt  = [] (double v) { return juce::String (v, 1) + " Hz"; };
        auto msFmt  = [] (double v) { return juce::String (juce::roundToInt (v)) + " ms"; };

        initParam (chorusMix,   "Mix",      0.0, 1.0,  0.01, 0.35,  pctFmt);
        initParam (chorusRate,  "Rate",     0.1, 4.0,  0.05, 0.8,   hzFmt);
        initParam (chorusDepth, "Depth",    0.0, 1.0,  0.01, 0.45,  pctFmt);

        initParam (delayMix,      "Mix",      0.0,  1.0,   0.01, 0.30,  pctFmt);
        initParam (delayTime,     "Time",     50.0, 800.0, 1.0,  320.0, msFmt);
        initParam (delayFeedback, "Feedback", 0.0,  0.75,  0.01, 0.35,  pctFmt);

        initParam (reverbMix,     "Mix",     0.0, 1.0, 0.01, 0.30, pctFmt);
        initParam (reverbSize,    "Size",    0.0, 1.0, 0.01, 0.62, pctFmt);
        initParam (reverbDamping, "Damping", 0.0, 1.0, 0.01, 0.55, pctFmt);
    }

    void loadFromSettings (juce::PropertiesFile& settings)
    {
        chorusMix.slider.setValue (settings.getDoubleValue ("chorusMix", 0.35), juce::dontSendNotification);
        chorusRate.slider.setValue (settings.getDoubleValue ("chorusRate", 0.8), juce::dontSendNotification);
        chorusDepth.slider.setValue (settings.getDoubleValue ("chorusDepth", 0.45), juce::dontSendNotification);

        delayMix.slider.setValue (settings.getDoubleValue ("delayMix", 0.30), juce::dontSendNotification);
        delayTime.slider.setValue (settings.getDoubleValue ("delayTime", 320.0), juce::dontSendNotification);
        delayFeedback.slider.setValue (settings.getDoubleValue ("delayFeedback", 0.35), juce::dontSendNotification);

        reverbMix.slider.setValue (settings.getDoubleValue ("reverb", 0.30), juce::dontSendNotification);
        reverbSize.slider.setValue (settings.getDoubleValue ("reverbSize", 0.62), juce::dontSendNotification);
        reverbDamping.slider.setValue (settings.getDoubleValue ("reverbDamping", 0.55), juce::dontSendNotification);

        for (auto* row : { &chorusMix, &chorusRate, &chorusDepth,
                           &delayMix, &delayTime, &delayFeedback,
                           &reverbMix, &reverbSize, &reverbDamping })
            row->valueLabel.setText (row->format (row->slider.getValue()), juce::dontSendNotification);
    }

    void saveToSettings (juce::PropertiesFile& settings) const
    {
        settings.setValue ("chorusMix", chorusMix.slider.getValue());
        settings.setValue ("chorusRate", chorusRate.slider.getValue());
        settings.setValue ("chorusDepth", chorusDepth.slider.getValue());

        settings.setValue ("delayMix", delayMix.slider.getValue());
        settings.setValue ("delayTime", delayTime.slider.getValue());
        settings.setValue ("delayFeedback", delayFeedback.slider.getValue());

        settings.setValue ("reverb", reverbMix.slider.getValue());
        settings.setValue ("reverbSize", reverbSize.slider.getValue());
        settings.setValue ("reverbDamping", reverbDamping.slider.getValue());
    }

    void setActiveStates (bool chorusOn, bool delayOn, bool reverbOn)
    {
        chorusActive = chorusOn;
        delayActive = delayOn;
        reverbActive = reverbOn;
        repaint();
    }

    Engine::ChorusParams getChorusParams (bool enabled) const noexcept
    {
        return { enabled, (float) chorusMix.slider.getValue(), (float) chorusRate.slider.getValue(), (float) chorusDepth.slider.getValue() };
    }

    Engine::DelayParams getDelayParams (bool enabled) const noexcept
    {
        return { enabled, (float) delayMix.slider.getValue(), (float) delayTime.slider.getValue(), (float) delayFeedback.slider.getValue() };
    }

    Engine::ReverbParams getReverbParams (bool enabled) const noexcept
    {
        return { enabled, (float) reverbMix.slider.getValue(), (float) reverbSize.slider.getValue(), (float) reverbDamping.slider.getValue() };
    }

    void paint (juce::Graphics& g) override
    {
        auto area = getLocalBounds();
        const int gap = 8;
        const int cardW = (area.getWidth() - gap * 2) / 3;

        const struct CardInfo { const char* title; bool active; } cards[3] = {
            { "Chorus", chorusActive },
            { "Delay",  delayActive },
            { "Reverb", reverbActive }
        };

        for (int i = 0; i < 3; ++i)
        {
            auto card = (i < 2) ? area.removeFromLeft (cardW) : area;
            if (i < 2) area.removeFromLeft (gap);

            g.setColour (theme::line);
            g.drawRect (card.toFloat(), 1.0f);

            if (cards[i].active)
            {
                g.setColour (theme::signal);
                g.fillRect (card.withHeight (2));
            }

            auto header = card.reduced (10, 6).removeFromTop (18);
            theme::drawDiamond (g, header.removeFromRight (12).toFloat().getCentre(), 9.0f,
                                cards[i].active ? theme::signalLit : theme::lineStrong, cards[i].active);
            theme::drawCaps (g, cards[i].title, header, juce::Justification::centredLeft, 13.0f,
                             cards[i].active ? theme::ink : theme::dim, 0.22f);
        }
    }

    void resized() override
    {
        auto area = getLocalBounds();
        const int gap = 8;
        const int cardW = (area.getWidth() - gap * 2) / 3;

        auto layoutCard = [] (juce::Rectangle<int> card, ParamRow& r1, ParamRow& r2, ParamRow& r3)
        {
            auto inner = card.reduced (10, 6);
            inner.removeFromTop (20); // header

            for (auto* row : { &r1, &r2, &r3 })
            {
                auto line = inner.removeFromTop (20);
                row->label.setBounds (line.removeFromLeft (70));
                row->valueLabel.setBounds (line.removeFromRight (52));
                row->slider.setBounds (line);
            }
        };

        auto c1 = area.removeFromLeft (cardW);
        area.removeFromLeft (gap);
        auto c2 = area.removeFromLeft (cardW);
        area.removeFromLeft (gap);
        auto c3 = area;

        layoutCard (c1, chorusMix, chorusRate, chorusDepth);
        layoutCard (c2, delayMix, delayTime, delayFeedback);
        layoutCard (c3, reverbMix, reverbSize, reverbDamping);
    }

    std::function<void()> onChange;

private:
    struct ParamRow
    {
        juce::Label label, valueLabel;
        juce::Slider slider;
        std::function<juce::String (double)> format;
    };

    ParamRow chorusMix, chorusRate, chorusDepth;
    ParamRow delayMix, delayTime, delayFeedback;
    ParamRow reverbMix, reverbSize, reverbDamping;
    bool chorusActive = false, delayActive = false, reverbActive = true;
};

//==============================================================================
MainComponent::MainComponent (Engine& engineToUse, juce::PropertiesFile& settingsToUse, bool demoMode)
    : engine (engineToUse), settings (settingsToUse), demo (demoMode)
{
    look = std::make_unique<Look>();
    juce::LookAndFeel::setDefaultLookAndFeel (look.get());

    for (int i = 0; i < (int) Preset::count; ++i)
    {
        const auto preset = (Preset) i;
        auto* tile = presetTiles.add (new TileButton (presetName (preset)));
        tile->setClickingTogglesState (false);
        tile->onClick = [this, preset] { selectPreset (preset); };
        addAndMakeVisible (tile);
    }

    pluginTile = std::make_unique<TileButton> ("VST");
    pluginTile->setTooltip ("Play through a VST3 plugin. An instrument replaces the sound; an effect goes after it.");
    pluginTile->onClick = [this] { showPluginMenu(); };
    addAndMakeVisible (*pluginTile);

    pluginEdit.onClick = [this] { openPluginEditor (Engine::SlotKind::instrument); };
    pluginRemove.onClick = [this] { removePlugin (Engine::SlotKind::instrument); };
    addChildComponent (pluginEdit);
    addChildComponent (pluginRemove);

    effectChip.onClick = [this] { openPluginEditor (Engine::SlotKind::effect); };
    effectChip.setTooltip ("Open this effect's window");
    effectRemove.onClick = [this] { removePlugin (Engine::SlotKind::effect); };
    addChildComponent (effectChip);
    addChildComponent (effectRemove);

    const auto setUpSlider = [this] (juce::Slider& slider, juce::Label& label, const juce::String& text, double value, double maxValue)
    {
        slider.setSliderStyle (juce::Slider::LinearHorizontal);
        slider.setTextBoxStyle (juce::Slider::NoTextBox, true, 0, 0);
        slider.setRange (0.0, maxValue);
        slider.setValue (value, juce::dontSendNotification);
        addAndMakeVisible (slider);

        label.setText (text, juce::dontSendNotification);
        label.setJustificationType (juce::Justification::centredLeft);
        addAndMakeVisible (label);
    };

    setUpSlider (volumeSlider, volumeLabel, "Volume", settings.getDoubleValue ("volume", 0.8), Engine::maxVolumePosition);
    volumeSlider.setTooltip ("Monitoring volume. The top half adds up to 6 dB above the previous maximum.");

    volumeSlider.onValueChange = [this]
    {
        const auto value = (float) volumeSlider.getValue();
        engine.setVolume (Engine::monitorGainForPosition (value));
    };

    volumeSlider.onValueChange();

    fxChainPanel = std::make_unique<FxChainPanel>();
    fxChainPanel->loadFromSettings (settings);
    fxChainPanel->onChange = [this] { pushFxToEngine(); };
    addChildComponent (*fxChainPanel);

    const auto setUpChainToggle = [this] (juce::TextButton& button, const juce::String& tooltip, bool initialState)
    {
        button.setClickingTogglesState (true);
        button.setToggleState (initialState, juce::dontSendNotification);
        button.setTooltip (tooltip);
        button.onClick = [this] { pushFxToEngine(); };
        addAndMakeVisible (button);
    };

    setUpChainToggle (chorusToggle, "Toggle Chorus effect", settings.getBoolValue ("chorusEnabled", false));
    setUpChainToggle (delayToggle,  "Toggle Delay effect",  settings.getBoolValue ("delayEnabled",  false));
    setUpChainToggle (reverbToggle, "Toggle Reverb effect", settings.getBoolValue ("reverbEnabled", true));

    const auto fxOpen = settings.getBoolValue ("fxOpen", false);
    fxOptionsButton.setClickingTogglesState (true);
    fxOptionsButton.setToggleState (fxOpen, juce::dontSendNotification);
    fxOptionsButton.setTooltip ("Show or hide Chorus, Delay, and Reverb options");
    fxOptionsButton.onClick = [this]
    {
        const auto open = fxOptionsButton.getToggleState();
        fxChainPanel->setVisible (open);
        resized();
    };
    fxOptionsButton.setButtonText ("Options");
    fxChainPanel->setVisible (fxOpen);
    addAndMakeVisible (fxOptionsButton);

    pushFxToEngine();
    engine.setInvertSustain (settings.getBoolValue ("invertSustain", false));

    keyboard = std::make_unique<PianoKeys> (engine.getKeyboardState(), juce::MidiKeyboardComponent::horizontalKeyboard);
    keyboard->setAvailableRange (21, 108);
    keyboard->setScrollButtonsVisible (false);
    keyboard->setWantsKeyboardFocus (false);
    keyboard->setBlackNoteLengthProportion (0.62f);
    keyboard->setColour (juce::MidiKeyboardComponent::whiteNoteColourId, theme::background);
    keyboard->setColour (juce::MidiKeyboardComponent::keySeparatorLineColourId, theme::background);
    keyboard->setColour (juce::MidiKeyboardComponent::textLabelColourId, juce::Colours::transparentBlack);
    keyboard->setColour (juce::MidiKeyboardComponent::shadowColourId, juce::Colour (0x00000000));
    addAndMakeVisible (*keyboard);

    takeList = std::make_unique<TakeList> (engine);
    addAndMakeVisible (*takeList);

    noteView = std::make_unique<NoteView> (engine);
    addChildComponent (*noteView);
    noteView->onClose = [this] { takeList->setVisible (true); };
    takeList->onShowNotes = [this] (TakePtr take, double aroundSeconds)
    {
        takeList->setVisible (false);
        noteView->show (std::move (take), aroundSeconds);
    };

    settingsButton.onClick = [this] { openSettings(); };
    addAndMakeVisible (settingsButton);

    folderButton.onClick = []
    {
        const auto root = takeFiles::rootFolder();
        root.createDirectory();
        root.startAsProcess();
    };
    addAndMakeVisible (folderButton);

    engine.getCapture().setGapSeconds (settings.getDoubleValue ("gapSeconds", 4.0));
    engine.getCapture().setRecordAudio (settings.getBoolValue ("recordAudio", false));

    // Takes are always MIDI. This adds a WAV to them, and stays on until it's turned off.
    recordAudioButton.setToggleState (engine.getCapture().getRecordAudio(), juce::dontSendNotification);
    recordAudioButton.setTooltip ("Also save a WAV of each take, about 16 MB a minute. Starts with the next take.");
    recordAudioButton.onClick = [this]
    {
        engine.getCapture().setRecordAudio (recordAudioButton.getToggleState());
        settings.setValue ("recordAudio", recordAudioButton.getToggleState());
        settings.saveIfNeeded();
    };
    recordAudioButton.getProperties().set ("caps", true);
    addAndMakeVisible (recordAudioButton);

    selectPreset ((Preset) juce::jlimit (0, (int) Preset::count - 1, settings.getIntValue ("preset", 0)));
    updateSoundControls();

    if (demo)
        addDemoContent();
    else
        loadExistingTakes();

    // Above everything else. It covers the window until startAudio() sets it going.
    arrival = std::make_unique<Arrival>();
    addChildComponent (*arrival);
    addMouseListener (this, true);

    if (! demo && animationsAllowed())
        arrival->hold();

    setSize (900, 600);
    startTimerHz (30);
}

MainComponent::~MainComponent()
{
    stopTimer();
    backgroundJobs.removeAllJobs (true, 4000);

    // A Windows logoff can quit with settings open, and the dialog must go before the engine.
    delete settingsDialog.getComponent();

    pluginWindows[0].reset();
    pluginWindows[1].reset();

    juce::LookAndFeel::setDefaultLookAndFeel (nullptr);
}

void MainComponent::startAudio()
{
    const auto saved = settings.getXmlValue ("audioDevice");
    juce::StringArray disabledMidi;
    disabledMidi.addTokens (settings.getValue ("disabledMidi"), "\n", "");
    disabledMidi.removeEmptyStrings();

    engine.openDevices (saved.get(), disabledMidi);
    updateSoundControls();

    // Any plugin still marked as loading brought the app down last time. Only that one is skipped.
    const auto crashed = pluginsInFlight();
    settings.removeValue ("pluginLoadInProgress");

    std::vector<juce::File> restore;

    for (const auto* key : { "lastInstrument", "lastEffect" })
    {
        const juce::File file (settings.getValue (key));

        if (crashed.contains (file.getFullPathName()))
        {
            pluginMessage = file.getFileNameWithoutExtension() + " crashed last time, so it wasn't reloaded.";
            settings.removeValue (key);
        }
        else if (file.exists())
        {
            restore.push_back (file);
        }
    }

    settings.saveIfNeeded();
    arrivalDeadline = juce::Time::getMillisecondCounter() + 2500;

    arrival->run (arrivalItems(), [safe = juce::Component::SafePointer<MainComponent> (this), restore]
    {
        if (safe != nullptr)
            for (const auto& file : restore)
                safe->loadPlugin (file);
    });
}

std::vector<Arrival::Item> MainComponent::arrivalItems()
{
    using Kind = Arrival::Kind;
    std::vector<Arrival::Item> items;

    const auto add = [&items] (juce::Rectangle<int> area, Kind kind, float delay = 0.0f)
    {
        if (! area.isEmpty())
            items.push_back ({ area, kind, delay });
    };

    add (topBar.withWidth (topBar.getWidth() - 320), Kind::plain);
    add (topBar.withTrimmedLeft (topBar.getWidth() - 320), Kind::plain);
    add ({ 0, topBar.getBottom() + 3, getWidth(), 3 }, Kind::plain);

    for (auto* tile : presetTiles)
        add (tile->getBounds(), Kind::panel);

    add (pluginTile->getBounds(), Kind::panel);

    if (pluginEdit.isVisible())
        add (pluginEdit.getBounds().getUnion (pluginRemove.getBounds()), Kind::plain);

    add (volumeLabel.getBounds().getUnion (volumeSlider.getBounds()), Kind::plain);
    add (chorusToggle.getBounds().getUnion (reverbToggle.getBounds()), Kind::plain);
    add (fxOptionsButton.getBounds(), Kind::plain);

    if (effectChip.isVisible())
        add (effectChip.getBounds().getUnion (effectRemove.getBounds()), Kind::plain);

    if (fxChainPanel->isVisible())
        add (fxChainPanel->getBounds(), Kind::panel);

    // The keys come up one after another, left to right.
    const auto keys = keyboard->getBounds().withTop (keyboard->getY() - strikeHeight - 1);
    const auto keyWidth = (float) keys.getWidth() / 52.0f;

    for (int i = 0; i < 52; ++i)
    {
        const auto left = keys.getX() + juce::roundToInt ((float) i * keyWidth);
        const auto right = keys.getX() + juce::roundToInt ((float) (i + 1) * keyWidth);
        add (keys.withX (left).withWidth (right - left), Kind::key, 190.0f + (float) i * 8.0f);
    }

    add (takesHeader, Kind::plain);

    // One sweep per take. An empty list, which may still be filling, comes up in one piece.
    auto rows = takeList->getBounds();

    for (int i = 0; i < takeList->size() && ! rows.isEmpty(); ++i)
        add (rows.removeFromTop (60), Kind::plain);

    if (takeList->size() == 0)
        add (rows, Kind::plain);

    return items;
}

juce::Image MainComponent::snapshotArrival (float milliseconds)
{
    arrival->seek (arrivalItems(), milliseconds);
    auto image = createComponentSnapshot (getLocalBounds(), true, 1.0f);
    arrival->finish();
    return image;
}

juce::StringArray MainComponent::pluginsInFlight() const
{
    juce::StringArray paths;
    paths.addTokens (settings.getValue ("pluginLoadInProgress"), "\n", "");
    paths.removeEmptyStrings();
    return paths;
}

void MainComponent::markPluginInFlight (const juce::File& file, bool inFlight)
{
    auto paths = pluginsInFlight();

    if (inFlight)
        paths.addIfNotAlreadyThere (file.getFullPathName());
    else
        paths.removeString (file.getFullPathName());

    settings.setValue ("pluginLoadInProgress", paths.joinIntoString ("\n"));
    settings.saveIfNeeded();
}

void MainComponent::pushFxToEngine()
{
    const auto chorusOn = chorusToggle.getToggleState();
    const auto delayOn  = delayToggle.getToggleState();
    const auto reverbOn = reverbToggle.getToggleState();

    engine.setChorus (fxChainPanel->getChorusParams (chorusOn));
    engine.setDelay  (fxChainPanel->getDelayParams  (delayOn));
    engine.setReverb (fxChainPanel->getReverbParams (reverbOn));
    fxChainPanel->setActiveStates (chorusOn, delayOn, reverbOn);
}

void MainComponent::saveState()
{
    settings.setValue ("volume", volumeSlider.getValue());
    settings.setValue ("chorusEnabled", chorusToggle.getToggleState());
    settings.setValue ("delayEnabled",  delayToggle.getToggleState());
    settings.setValue ("reverbEnabled", reverbToggle.getToggleState());
    settings.setValue ("fxOpen", fxOptionsButton.getToggleState());
    fxChainPanel->saveToSettings (settings);
    settings.setValue ("preset", (int) engine.getPreset());
    settings.setValue ("disabledMidi", engine.getDisabledMidiNames().joinIntoString ("\n"));

    if (const auto state = engine.getDeviceManager().createStateXml())
        settings.setValue ("audioDevice", state.get());

    engine.savePluginState (Engine::SlotKind::instrument);
    engine.savePluginState (Engine::SlotKind::effect);
    settings.saveIfNeeded();
}

//==============================================================================
void MainComponent::paint (juce::Graphics& g)
{
    g.fillAll (theme::background);

    auto bar = topBar;

    theme::drawDiamond (g, bar.removeFromLeft (14).toFloat().getCentre(), 12.0f, theme::signal);
    bar.removeFromLeft (8);
    theme::drawCaps (g, "SimplePiano", bar.removeFromLeft (158), juce::Justification::centredLeft, 17.0f, theme::ink, 0.26f);

    // The mark shows the keyboard is there, and turns blue on every incoming message.
    const auto light = (midiOk ? theme::ink : theme::faint).interpolatedWith (theme::signalLit, midiLight);
    theme::drawDiamond (g, bar.removeFromLeft (18).toFloat().getCentre(), 9.0f, light, midiOk || midiLight > 0.0f);

    auto rightSide = bar.withTrimmedRight (104);
    theme::drawCaps (g, outputStatus, rightSide.removeFromRight (190), juce::Justification::centredRight, 12.0f, theme::dim);
    theme::drawCaps (g, midiStatus, rightSide.withTrimmedRight (8), juce::Justification::centredLeft, 12.0f, theme::dim);

    g.setColour (theme::line);
    g.fillRect (0, topBar.getBottom() + 4, getWidth(), 1);

    // A mark above each key being played, fading after it lifts.
    for (int note = 21; note <= 108; ++note)
    {
        const auto level = strikes[(size_t) note];

        if (level <= 0.0f)
            continue;

        const auto key = keyboard->getRectangleForKey (note) + keyboard->getPosition().toFloat();
        g.setColour (theme::signalLit.withAlpha (level));
        g.fillRect (key.getX() + 1.0f, (float) (keyboard->getY() - strikeHeight - 1), key.getWidth() - 2.0f, (float) strikeHeight);
    }

    auto header = takesHeader;
    theme::drawCaps (g, "Takes", header.removeFromLeft (74), juce::Justification::centredLeft, 14.0f, theme::ink, 0.26f);

    auto status = header.withTrimmedRight (256);
    const auto failed = ! demo && engine.getCapture().hasWriteError();
    const auto statusColour = recordingNow || failed ? theme::recording : theme::dim;

    if (recordingNow || failed)
        theme::drawDiamond (g, status.removeFromLeft (16).toFloat().getCentre(), 9.0f, theme::recording);

    theme::drawCaps (g, recordStatus, status, juce::Justification::centredLeft, 12.0f, statusColour);

    // While the piano loads, a line fills beside the words.
    if (const auto loaded = demo ? 1.0f : engine.getPianoLoadProgress(); loaded < 1.0f && ! recordingNow)
    {
        const auto textWidth = juce::GlyphArrangement::getStringWidthInt (theme::caps (12.0f), recordStatus.toUpperCase());
        const auto meter = status.withTrimmedLeft (textWidth + 12).withSizeKeepingCentre (juce::jmin (90, juce::jmax (0, status.getWidth() - textWidth - 12)), 2)
                                 .withX (status.getX() + textWidth + 12);
        g.setColour (theme::line);
        g.fillRect (meter);
        g.setColour (theme::signalLit);
        g.fillRect (meter.withWidth (juce::roundToInt ((float) meter.getWidth() * loaded)));
    }

    // The three effects run in this order.
    g.setColour (theme::lineStrong);

    for (const auto* left : { &chorusToggle, &delayToggle })
        g.fillRect (left->getRight() + 2, left->getBounds().getCentreY(), 8, 1);
}

void MainComponent::resized()
{
    auto area = getLocalBounds().reduced (16, 10);

    topBar = area.removeFromTop (30);
    settingsButton.setBounds (topBar.getRight() - 94, topBar.getY() + 3, 94, 24);

    area.removeFromTop (8);

    auto sounds = area.removeFromTop (48);
    const auto hasInstrument = engine.getPlugin (Engine::SlotKind::instrument) != nullptr;
    const auto tileGap = 6;

    if (hasInstrument)
    {
        auto buttons = sounds.removeFromRight (70);
        pluginRemove.setBounds (buttons.removeFromBottom (22));
        buttons.removeFromBottom (4);
        pluginEdit.setBounds (buttons);
        sounds.removeFromRight (tileGap);
    }

    const auto pluginWidth = juce::jmax (120, sounds.getWidth() / 4);
    pluginTile->setBounds (sounds.removeFromRight (pluginWidth));
    sounds.removeFromRight (tileGap);

    const auto tiles = presetTiles.size();
    const auto tileWidth = (sounds.getWidth() - tileGap * (tiles - 1)) / tiles;

    for (auto* tile : presetTiles)
    {
        tile->setBounds (sounds.removeFromLeft (tileWidth));
        sounds.removeFromLeft (tileGap);
    }

    area.removeFromTop (8);

    auto sliders = area.removeFromTop (26);

    if (engine.getPlugin (Engine::SlotKind::effect) != nullptr)
    {
        effectRemove.setBounds (sliders.removeFromRight (66));
        sliders.removeFromRight (4);
        effectChip.setBounds (sliders.removeFromRight (juce::jmin (180, sliders.getWidth() / 3)));
        sliders.removeFromRight (16);
    }

    auto volumeArea = sliders.removeFromLeft (juce::jmin (260, sliders.getWidth() * 2 / 5));
    volumeLabel.setBounds (volumeArea.removeFromLeft (54));
    volumeSlider.setBounds (volumeArea);
    sliders.removeFromLeft (16);

    fxOptionsButton.setBounds (sliders.removeFromRight (96));
    sliders.removeFromRight (8);

    const int arrowGap = 12;
    const int toggleW = juce::jmin (74, juce::jmax (48, (sliders.getWidth() - arrowGap * 2) / 3));
    chorusToggle.setBounds (sliders.removeFromLeft (toggleW));
    sliders.removeFromLeft (arrowGap);
    delayToggle.setBounds (sliders.removeFromLeft (toggleW));
    sliders.removeFromLeft (arrowGap);
    reverbToggle.setBounds (sliders.removeFromLeft (toggleW));

    area.removeFromTop (8);

    if (fxChainPanel->isVisible())
    {
        fxChainPanel->setBounds (area.removeFromTop (94));
        area.removeFromTop (8);
    }

    auto keys = area.removeFromTop (juce::jlimit (56, 84, getHeight() / 8));
    keyboard->setBounds (keys);
    keyboard->setKeyWidth ((float) keys.getWidth() / 52.0f);

    area.removeFromTop (8);

    takesHeader = area.removeFromTop (26);
    folderButton.setBounds (takesHeader.getRight() - 108, takesHeader.getY() + 1, 108, 24);
    recordAudioButton.setBounds (folderButton.getX() - 142, takesHeader.getY() + 1, 134, 24);

    area.removeFromTop (2);
    takeList->setBounds (area);
    noteView->setBounds (area);

    // A resize part way through would leave the cover out of line with the window.
    if (arrival != nullptr && arrival->getBounds() != getLocalBounds())
    {
        if (arrival->isRunning())
            arrival->finish();

        arrival->setBounds (getLocalBounds());
    }
}

void MainComponent::mouseDown (const juce::MouseEvent&)
{
    if (arrival->isRunning())
        arrival->finish();
}

void MainComponent::mouseWheelMove (const juce::MouseEvent&, const juce::MouseWheelDetails&)
{
    if (arrival->isRunning())
        arrival->finish();
}

void MainComponent::timerCallback()
{
    for (auto& take : engine.getCapture().takeNewTakes())
        takeList->addTake (std::move (take), true);

    takeList->refresh();

    if (noteView->isVisible())
        noteView->refresh();

    updateStrikes();

    // MIDI light
    const auto activity = engine.getMidiActivity();
    const auto previousLight = midiLight;

    if (activity != lastMidiActivity)
    {
        lastMidiActivity = activity;
        midiLight = 1.0f;

        // Playing comes first.
        if (arrival->isRunning())
            arrival->finish();
    }
    else
    {
        midiLight = juce::jmax (0.0f, midiLight - 0.09f);
    }

    const auto volRev = engine.getMidiVolumeRevision();

    if (volRev != lastMidiVolumeRevision)
    {
        lastMidiVolumeRevision = volRev;
        volumeSlider.setValue (engine.getMidiVolume() * Engine::maxVolumePosition, juce::dontSendNotification);
    }

    // In case the window never got a frame to draw.
    if (arrival->isRunning() && juce::Time::getMillisecondCounter() > arrivalDeadline)
        arrival->finish();

    const auto wasRecording = recordingNow;
    const auto previousRecordStatus = recordStatus;
    recordingNow = engine.getCapture().isRecording();

    if (recordingNow && ! pluginLoading)
        pluginMessage = {};

    if (demo)
    {
        recordingNow = true;
        recordStatus = juce::String::fromUTF8 ("Recording");
    }
    else if (engine.getCapture().hasWriteError())
        recordStatus = "Can't write takes. The drive may be full.";
    else if (pluginMessage.isNotEmpty())
        recordStatus = pluginMessage;
    else if (recordingNow)
        recordStatus = "Recording";
    else if (engine.getPianoLoadProgress() < 1.0f)
        recordStatus = "Loading piano " + juce::String (juce::roundToInt (engine.getPianoLoadProgress() * 100.0f)) + "%";
    else
        recordStatus = "Waiting for your first note";

    if (++ticks % 15 == 1 || midiLight != previousLight || wasRecording != recordingNow || previousRecordStatus != recordStatus)
    {
        if (! demo)
        {
            const auto open = engine.getOpenMidiNames();
            const auto failed = engine.getFailedMidiNames();
            midiOk = ! open.isEmpty();

            if (! open.isEmpty())
                midiStatus = open.size() == 1 ? open[0] : open[0] + " +" + juce::String (open.size() - 1);
            else if (! failed.isEmpty())
                midiStatus = failed[0] + " is in use by another app";
            else
                midiStatus = "No MIDI keyboard found";

            outputStatus = engine.describeOutput();
        }

        repaint (topBar.getUnion (takesHeader));
    }

    if (ticks % 90 == 0 && ! demo)
        engine.retryMidiDevices();
}

void MainComponent::updateStrikes()
{
    const auto& state = engine.getKeyboardState();
    auto changed = false;

    for (int note = 21; note <= 108; ++note)
    {
        auto& level = strikes[(size_t) note];
        const auto next = state.isNoteOnForChannels (0xffff, note) ? 1.0f : juce::jmax (0.0f, level - 0.12f);

        if (! juce::exactlyEqual (next, level))
        {
            level = next;
            changed = true;
        }
    }

    if (changed)
        repaint (keyboard->getX(), keyboard->getY() - strikeHeight - 1, keyboard->getWidth(), strikeHeight);
}

void MainComponent::selectPreset (Preset preset)
{
    engine.setPreset (preset);

    if (engine.getPlugin (Engine::SlotKind::instrument) != nullptr)
        removePlugin (Engine::SlotKind::instrument);

    updateSoundControls();
}

void MainComponent::updateSoundControls()
{
    const auto* instrument = engine.getPlugin (Engine::SlotKind::instrument);
    const auto* effect = engine.getPlugin (Engine::SlotKind::effect);

    for (int i = 0; i < presetTiles.size(); ++i)
        presetTiles[i]->setToggleState (instrument == nullptr && (Preset) i == engine.getPreset(), juce::dontSendNotification);

    pluginTile->setToggleState (instrument != nullptr, juce::dontSendNotification);
    pluginTile->setName (instrument != nullptr ? instrument->getName() : juce::String ("VST"));
    pluginTile->setDetail (pluginLoading ? juce::String ("Loading...") : (instrument == nullptr ? juce::String ("Choose a plugin") : juce::String()));

    pluginEdit.setVisible (instrument != nullptr);
    pluginRemove.setVisible (instrument != nullptr);

    effectChip.setVisible (effect != nullptr);
    effectRemove.setVisible (effect != nullptr);

    if (effect != nullptr)
        effectChip.setButtonText ("FX: " + effect->getName());

    resized();
    repaint();
}

void MainComponent::addRecentPlugin (const juce::File& file)
{
    juce::StringArray recent;
    recent.addTokens (settings.getValue ("recentPlugins"), "\n", "");
    recent.removeEmptyStrings();
    recent.removeString (file.getFullPathName());
    recent.insert (0, file.getFullPathName());

    while (recent.size() > 5)
        recent.remove (recent.size() - 1);

    settings.setValue ("recentPlugins", recent.joinIntoString ("\n"));
}

void MainComponent::showPluginMenu()
{
    const auto installed = Engine::listInstalledPlugins();

    juce::PopupMenu menu;
    juce::StringArray recent;
    recent.addTokens (settings.getValue ("recentPlugins"), "\n", "");
    recent.removeEmptyStrings();

    if (! recent.isEmpty())
    {
        menu.addSectionHeader ("Recent");

        for (const auto& path : recent)
        {
            const juce::File file (path);

            if (file.exists())
                menu.addItem (file.getFileNameWithoutExtension(), [this, file] { loadPlugin (file); });
        }
    }

    menu.addSectionHeader ("Instruments replace the sound. Effects go after it.");

    for (const auto& entry : installed)
        menu.addItem (entry.name, [this, file = entry.file] { loadPlugin (file); });

    menu.addSeparator();
    menu.addItem ("Browse for a .vst3...", [this]
    {
        auto chooser = std::make_shared<juce::FileChooser> ("Choose a VST3 plugin", juce::File(), "*.vst3");
        chooser->launchAsync (juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
                              [this, chooser] (const juce::FileChooser& fc)
        {
            if (fc.getResult().exists())
                loadPlugin (fc.getResult());
        });
    });

    menu.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (pluginTile.get()).withMaximumNumColumns (2));
}

void MainComponent::loadPlugin (const juce::File& file)
{
    pluginLoading = true;
    pluginMessage = "Loading " + file.getFileNameWithoutExtension() + "...";
    updateSoundControls();

    // Plugins load on this thread and can take a while. Let the status text paint first.
    // Sound keeps playing throughout, because the audio thread isn't involved.
    juce::Timer::callAfterDelay (30, [safe = juce::Component::SafePointer<MainComponent> (this), file]
    {
        if (safe == nullptr)
            return;

        auto& self = *safe;
        self.markPluginInFlight (file, true);

        // The new plugin's slot isn't known until it loads, and an editor must never outlive its plugin.
        self.closePluginEditor (Engine::SlotKind::instrument);
        self.closePluginEditor (Engine::SlotKind::effect);

        auto kind = Engine::SlotKind::instrument;
        const auto error = self.engine.loadPlugin (file, kind);

        self.pluginLoading = false;
        self.pluginMessage = {};

        if (error.isNotEmpty())
        {
            self.markPluginInFlight (file, false);
            juce::AlertWindow::showMessageBoxAsync (juce::MessageBoxIconType::WarningIcon, "Couldn't load plugin", error);
        }
        else
        {
            self.settings.setValue (kind == Engine::SlotKind::instrument ? "lastInstrument" : "lastEffect", file.getFullPathName());
            self.addRecentPlugin (file);

            // Plugins often crash in their first audio blocks, so give it a moment before trusting it.
            juce::Timer::callAfterDelay (3000, [safe, file]
            {
                if (safe != nullptr)
                    safe->markPluginInFlight (file, false);
            });
        }

        self.settings.saveIfNeeded();
        self.updateSoundControls();
    });
}

void MainComponent::removePlugin (Engine::SlotKind kind)
{
    closePluginEditor (kind);
    engine.removePlugin (kind);
    settings.removeValue (kind == Engine::SlotKind::instrument ? "lastInstrument" : "lastEffect");
    updateSoundControls();
}

void MainComponent::openPluginEditor (Engine::SlotKind kind)
{
    auto* plugin = engine.getPlugin (kind);

    if (plugin == nullptr)
        return;

    auto& window = pluginWindows[(size_t) kind];

    if (window != nullptr)
    {
        window->toFront (true);
        return;
    }

    window = std::make_unique<PluginWindow> (*plugin, [this, kind]
    {
        // Closing from inside the window's own callback, so finish on the next message.
        juce::MessageManager::callAsync ([safe = juce::Component::SafePointer<MainComponent> (this), kind]
        {
            if (safe != nullptr)
                safe->closePluginEditor (kind);
        });
    });
}

void MainComponent::closePluginEditor (Engine::SlotKind kind)
{
    auto& window = pluginWindows[(size_t) kind];

    if (window != nullptr)
    {
        window.reset();
        engine.savePluginState (kind);
    }
}

void MainComponent::openSettings()
{
    openMidiBeforeSettings = engine.getOpenMidiNames();

    juce::DialogWindow::LaunchOptions options;
    options.content.setOwned (new SettingsPanel (engine, settings));
    options.dialogTitle = "Settings";
    options.dialogBackgroundColour = theme::background;
    options.escapeKeyTriggersCloseButton = true;
    options.useNativeTitleBar = true;
    options.resizable = false;
    options.componentToCentreAround = this;

    auto* dialog = options.launchAsync();
    settingsDialog = dialog;

    if (dialog != nullptr)
        styleTitleBar (*dialog);

    if (dialog != nullptr)
    {
        juce::ModalComponentManager::getInstance()->attachCallback (dialog, juce::ModalCallbackFunction::create (
            [safe = juce::Component::SafePointer<MainComponent> (this)] (int)
            {
                if (safe != nullptr)
                {
                    safe->engine.rememberMidiChoices (safe->openMidiBeforeSettings);
                    safe->saveState();
                }
            }));
    }
}

juce::Image MainComponent::snapshotNotes()
{
    if (const auto take = takeList->firstFinishedMidiTake())
    {
        takeList->setVisible (false);
        noteView->show (take, take->seconds.load() * 0.5);
    }

    return createComponentSnapshot (getLocalBounds(), true, 1.0f);
}

juce::Image MainComponent::snapshotSettings (int width, int height)
{
    SettingsPanel panel (engine, settings);
    panel.setSize (width, height);
    return panel.createComponentSnapshot (panel.getLocalBounds(), true, 1.0f);
}

void MainComponent::loadExistingTakes()
{
    backgroundJobs.addJob ([safe = juce::Component::SafePointer<MainComponent> (this)]
    {
        const auto root = takeFiles::rootFolder();
        takeFiles::pruneOldest (root, (juce::int64) 10 * 1024 * 1024 * 1024);

        const auto takes = takeFiles::loadRecent (root, 40);

        // Show the list straight away, then fill in waveforms and notes as they're read.
        juce::MessageManager::callAsync ([safe, takes]
        {
            if (safe != nullptr)
                for (const auto& take : takes)
                    safe->takeList->addTake (take, false);
        });

        for (const auto& take : takes)
        {
            if (juce::Thread::currentThreadShouldExit())
                return;

            takeFiles::loadDisplayData (*take);
            take->peaksLoaded = true;

            juce::MessageManager::callAsync ([safe]
            {
                if (safe != nullptr)
                    safe->takeList->repaint();
            });
        }
    });
}

void MainComponent::addDemoContent()
{
    // Made-up takes, so the layout can be checked without playing anything.
    juce::Random random (7);
    const auto now = juce::Time::getCurrentTime();

    const auto addMidiTake = [&] (double seconds, int notes, int minutesAgo, bool live)
    {
        auto take = std::make_shared<Take>();
        take->mid = juce::File::getCurrentWorkingDirectory().getChildFile ("demo.mid");
        take->started = now - juce::RelativeTime::minutes (minutesAgo);
        take->seconds = seconds;
        take->notes = notes;
        take->live = live;

        auto pitch = 60;

        for (int i = 0; i < notes; ++i)
        {
            pitch = juce::jlimit (36, 88, pitch + random.nextInt ({ -5, 6 }));
            const auto start = seconds * (double) i / (double) notes;
            const auto length = 0.1 + 0.6 * random.nextDouble();
            take->roll.notes.push_back ({ start, juce::jmin (seconds, start + length), (uint8_t) pitch, 0.3f + 0.7f * random.nextFloat() });
        }

        takeList->addTake (take, false);
    };

    const auto addAudioTake = [&] (double seconds, int notes, int minutesAgo)
    {
        const auto live = false;
        auto take = std::make_shared<Take>();
        take->wav = juce::File::getCurrentWorkingDirectory().getChildFile ("demo.wav");
        take->mid = take->wav.withFileExtension ("mid");
        take->started = now - juce::RelativeTime::minutes (minutesAgo);
        take->seconds = seconds;
        take->notes = notes;
        take->live = live;

        const auto count = (int) (seconds * 48000.0 / Peaks::framesPerPeak);
        take->peaks->values.resize ((size_t) count);
        float level = 0.0f;

        for (int i = 0; i < count; ++i)
        {
            if (random.nextFloat() < 0.012f)
                level = juce::jmax (level, 0.3f + 0.5f * random.nextFloat());

            level *= 0.994f;
            take->peaks->values[(size_t) i] = level * (0.75f + 0.25f * random.nextFloat());
        }

        takeList->addTake (take, false);
    };

    addMidiTake (12.4, 28, 0, true);
    addMidiTake (38.2, 142, 3, false);
    addAudioTake (7.6, 18, 9);
    addMidiTake (94.0, 411, 21, false);
    addMidiTake (21.5, 63, 47, false);

    midiOk = true;
    midiStatus = "Focusrite USB MIDI";
    outputStatus = "ASIO" + middleDot() + "2.7 ms";
    recordingNow = true;
    recordStatus = "Recording";
    takeList->refresh();

    // A held chord, to show what playing looks like. No audio runs here, so nothing sounds or records.
    for (const auto note : { 48, 60, 64, 67 })
        engine.getKeyboardState().noteOn (1, note, 0.8f);

    updateStrikes();
}

} // namespace sp
