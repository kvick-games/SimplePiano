#pragma once

#include <juce_audio_utils/juce_audio_utils.h>

#include "Arrival.h"
#include "Engine.h"

namespace sp
{

class Look;
class TakeList;
class NoteView;
class TileButton;
class PianoKeys;
class PluginWindow;
class FxChainPanel;

/** The whole window. There is one screen, and settings open over it. */
class MainComponent : public juce::Component,
                      private juce::Timer
{
public:
    MainComponent (Engine&, juce::PropertiesFile&, bool demoMode);
    ~MainComponent() override;

    void paint (juce::Graphics&) override;
    void resized() override;
    void mouseDown (const juce::MouseEvent&) override;
    void mouseWheelMove (const juce::MouseEvent&, const juce::MouseWheelDetails&) override;

    /** Opens devices and restores the last sound. Runs after the window first paints. */
    void startAudio();

    /** Saves everything worth keeping. Call before the engine stops. */
    void saveState();

    /** Renders the settings panel, for the offscreen check. */
    juce::Image snapshotSettings (int width, int height);

    /** Opens a demo take's notes and renders the window, for the offscreen check. */
    juce::Image snapshotNotes();

    /** Renders one moment of the launch animation, for the offscreen check. */
    juce::Image snapshotArrival (float milliseconds);

private:
    void timerCallback() override;
    void selectPreset (Preset);
    void showPluginMenu();
    void loadPlugin (const juce::File&);
    void removePlugin (Engine::SlotKind);
    void openPluginEditor (Engine::SlotKind);
    void closePluginEditor (Engine::SlotKind);
    void openSettings();
    void updateSoundControls();
    void pushFxToEngine();
    void updateStrikes();
    std::vector<Arrival::Item> arrivalItems();
    void addRecentPlugin (const juce::File&);
    juce::StringArray pluginsInFlight() const;
    void markPluginInFlight (const juce::File&, bool inFlight);
    void loadExistingTakes();
    void addDemoContent();

    Engine& engine;
    juce::PropertiesFile& settings;
    const bool demo;

    std::unique_ptr<Look> look;

    juce::OwnedArray<TileButton> presetTiles;
    std::unique_ptr<TileButton> pluginTile;
    juce::TextButton pluginEdit { "Edit" }, pluginRemove { "Remove" };
    juce::TextButton effectChip, effectRemove { "Remove" };
    juce::TextButton settingsButton { "Settings" }, folderButton { "Open folder" };
    juce::ToggleButton recordAudioButton { "Record audio" };
    juce::Slider volumeSlider;
    juce::Label volumeLabel;
    juce::TextButton chorusToggle { "Chorus" }, delayToggle { "Delay" }, reverbToggle { "Reverb" };
    juce::TextButton fxOptionsButton { "Options" };
    std::unique_ptr<FxChainPanel> fxChainPanel;
    std::unique_ptr<PianoKeys> keyboard;
    std::unique_ptr<TakeList> takeList;
    std::unique_ptr<NoteView> noteView;
    juce::TooltipWindow tooltips { this, 500 };

    std::array<std::unique_ptr<PluginWindow>, 2> pluginWindows;

    juce::Rectangle<int> topBar, takesHeader;
    juce::String midiStatus, outputStatus, recordStatus, pluginMessage;
    uint32_t lastMidiActivity = 0;
    uint32_t lastMidiVolumeRevision = 0;
    float midiLight = 0.0f;
    bool midiOk = false, recordingNow = false;
    int ticks = 0;
    static constexpr int strikeHeight = 3;
    std::array<float, 128> strikes {};
    std::unique_ptr<Arrival> arrival;
    uint32_t arrivalDeadline = 0;
    bool pluginLoading = false;

    juce::ThreadPool backgroundJobs { 1 };
    juce::StringArray openMidiBeforeSettings;
    juce::Component::SafePointer<juce::Component> settingsDialog;
};

} // namespace sp
