#pragma once

#include <juce_audio_utils/juce_audio_utils.h>

#include "Capture.h"
#include "PianoBank.h"
#include "Synth.h"

namespace sp
{

/** One hosted VST3: either the instrument that makes the sound, or an effect after it. */
struct PluginSlot
{
    std::unique_ptr<juce::AudioPluginInstance> instance;
    juce::AudioBuffer<float> buffer;
    juce::MidiBuffer midi;
    juce::File file;
    int mainInputs = 0, mainOutputs = 0;
};

/**
    Everything that makes or moves sound. Runs without a window, and renderBlock works
    without an audio device, so the tests drive the same code the app does.
*/
class Engine : private juce::AudioIODeviceCallback
{
public:
    explicit Engine (juce::File takesFolder);
    ~Engine() override;

    //==========================================================================
    // Audio and MIDI devices

    /** Opens saved devices, or picks the best available. Returns an error, or an empty string. */
    juce::String openDevices (const juce::XmlElement* savedAudioState, const juce::StringArray& disabledMidi);
    void closeDevices();

    juce::AudioDeviceManager& getDeviceManager() noexcept { return deviceManager; }
    juce::MidiKeyboardState& getKeyboardState() noexcept { return keyboardState; }

    /** The MIDI inputs that are open, and any that could not be opened. */
    juce::StringArray getOpenMidiNames() const;
    juce::StringArray getFailedMidiNames() const;
    juce::StringArray getDisabledMidiNames() const;

    /** Call after the settings panel closes, with the names that were open before it opened. */
    void rememberMidiChoices (const juce::StringArray& openBefore);

    /** Tries again on inputs another app was holding. */
    void retryMidiDevices();

    /** Goes up by one for each MIDI message received, so the UI can flash a light. */
    uint32_t getMidiActivity() const noexcept { return midiActivity.load (std::memory_order_relaxed); }

    /** "ASIO · 128 samples · 2.7 ms", for display. */
    juce::String describeOutput() const;

    //==========================================================================
    // Sound

    struct ChorusParams
    {
        bool enabled = false;
        float mix = 0.35f;
        float rateHz = 0.8f;
        float depth = 0.45f;
    };

    struct DelayParams
    {
        bool enabled = false;
        float mix = 0.30f;
        float timeMs = 320.0f;
        float feedback = 0.35f;
    };

    struct ReverbParams
    {
        bool enabled = true;
        float mix = 0.30f;
        float size = 0.62f;
        float damping = 0.55f;
    };

    void setPreset (Preset) noexcept;
    Preset getPreset() const noexcept { return synth.getPreset(); }
    void setInvertSustain (bool invert) noexcept { synth.setInvertSustain (invert); }
    static constexpr float maxVolumePosition = 2.0f;
    static float monitorGainForPosition (float position) noexcept
    {
        const auto value = juce::jlimit (0.0f, maxVolumePosition, position);
        return 1.6f * (value <= 1.0f ? value * value : value);
    }

    void setVolume (float linearGain) noexcept { volume.store (linearGain); }
    uint32_t getMidiVolumeRevision() const noexcept { return midiVolumeRevision.load (std::memory_order_relaxed); }
    float getMidiVolume() const noexcept { return midiVolumeValue.load (std::memory_order_relaxed); }
    void setChorus (const ChorusParams&) noexcept;
    void setDelay (const DelayParams&) noexcept;
    void setReverb (const ReverbParams&) noexcept;
    void setReverb (float amount) noexcept;
    float getPianoLoadProgress() const noexcept;

    //==========================================================================
    // Plugins. All of these belong on the message thread.

    struct PluginEntry { juce::String name; juce::File file; };

    /** Lists installed VST3s by file, which is instant because nothing gets loaded. */
    static std::vector<PluginEntry> listInstalledPlugins();

    enum class SlotKind { instrument, effect };

    /** Loads a plugin and puts it in the right slot. Sets kind on success. Returns an error, or an empty string. */
    juce::String loadPlugin (const juce::File& file, SlotKind& kind);
    void removePlugin (SlotKind);
    juce::AudioPluginInstance* getPlugin (SlotKind) const noexcept;
    juce::File getPluginFile (SlotKind) const;

    /** Saves plugin settings next to the app's settings, so patches survive a restart. */
    void savePluginState (SlotKind);

    //==========================================================================
    // Recording and previews

    Capture& getCapture() noexcept { return capture; }

    /** Plays part of a take. A WAV plays as recorded, and a MIDI file plays through the current sound. */
    void playPreview (const juce::File&, double startSeconds, double endSeconds);
    void stopPreview();
    bool isPreviewing() const noexcept;
    double getPreviewPosition() const noexcept;
    const juce::File& getPreviewFile() const noexcept { return previewFile; }

    //==========================================================================
    // Device-free entry points. These are what the device callback uses too.

    void prepare (double sampleRate, int maximumBlockSize, bool runCaptureThread = true);
    void renderBlock (float* const* outputs, int numOutputs, int numSamples, const juce::MidiBuffer& midi) noexcept;

    static juce::File settingsFolder();

private:
    void audioDeviceIOCallbackWithContext (const float* const*, int, float* const*, int, int,
                                           const juce::AudioIODeviceCallbackContext&) override;
    void audioDeviceAboutToStart (juce::AudioIODevice*) override;
    void audioDeviceStopped() override;
    void audioDeviceError (const juce::String&) override {}

    void renderChunk (float* const* outputs, int numOutputs, int offset, int numSamples, const juce::MidiBuffer& midi) noexcept;
    void mergeMidiPreview (const juce::MidiBuffer& live, int numSamples) noexcept;
    void trackPreviewEvent (const TakeMidi&) noexcept;
    void releasePreviewNotes (int samplePosition) noexcept;
    void startMidiPreview (const juce::File&, double startSeconds, double endSeconds);
    void refreshMidiDevices();
    void selectBestAudioDevice();
    void preparePlugin (PluginSlot&);
    juce::File stateFileFor (const juce::File& pluginFile) const;
    PluginSlot& slotFor (SlotKind) noexcept;
    const PluginSlot& slotFor (SlotKind) const noexcept;

    PianoBank pianoBank;
    BuiltinSynth synth { pianoBank };
    juce::Reverb reverb;
    Capture capture;

    juce::AudioDeviceManager deviceManager;
    juce::MidiMessageCollector midiCollector;
    juce::MidiKeyboardState keyboardState;
    juce::MidiDeviceListConnection midiListConnection;
    juce::StringArray knownMidiIdentifiers, disabledMidiNames;
    bool devicesOpen = false;

    juce::AudioPluginFormatManager pluginFormats;
    juce::SpinLock pluginLock;
    PluginSlot instrument, effect;
    std::atomic<bool> releaseBuiltinVoices { false };
    juce::MidiBuffer emptyMidi;

    void processChorus (float* left, float* right, int numSamples) noexcept;
    void processDelay (float* left, float* right, int numSamples) noexcept;

    juce::AudioBuffer<float> mixBuffer, previewBuffer, chorusBuffer, delayBuffer;
    juce::MidiBuffer deviceMidi, sliceMidi, deferredMidi;
    int pluginLatency = 0;
    double currentSampleRate = 48000.0;
    int currentBlockSize = 512;

    std::atomic<float> volume { 0.8f };
    std::atomic<float> midiVolumeValue { 0.8f };
    std::atomic<uint32_t> midiVolumeRevision { 0 };
    float appliedVolume = 0.8f;

    std::atomic<bool> chorusEnabled { false };
    std::atomic<float> chorusMix { 0.35f }, chorusRateHz { 0.8f }, chorusDepth { 0.45f };
    int chorusWritePos = 0;
    double chorusPhase = 0.0;
    bool wasChorusEnabled = false;

    std::atomic<bool> delayEnabled { false };
    std::atomic<float> delayMix { 0.30f }, delayTimeMs { 320.0f }, delayFeedback { 0.35f };
    int delayWritePos = 0;
    float smoothedDelaySamples = 0.0f;
    float delayDampL = 0.0f, delayDampR = 0.0f;
    bool wasDelayEnabled = false;

    std::atomic<bool> reverbEnabled { true };
    std::atomic<float> reverbMix { 0.30f }, reverbSize { 0.62f }, reverbDamping { 0.55f };
    float appliedReverbMix = -1.0f, appliedReverbSize = -1.0f, appliedReverbDamping = -1.0f;
    bool wasReverbEnabled = true;

    std::atomic<uint32_t> midiActivity { 0 };

    juce::AudioFormatManager previewFormats;
    juce::TimeSliceThread previewThread { "SimplePiano preview" };
    juce::AudioTransportSource previewTransport;
    std::unique_ptr<juce::AudioFormatReaderSource> previewSource;
    juce::File previewFile;
    std::atomic<bool> previewActive { false };
    std::atomic<int64_t> previewFramesLeft { 0 };

    // The MIDI preview's events are swapped under pluginLock and read only inside it.
    std::vector<TakeMidi> midiPreviewEvents;
    size_t midiPreviewIndex = 0;
    int64_t midiPreviewLength = 0;
    double midiPreviewStart = 0.0;
    std::atomic<int64_t> midiPreviewPosition { 0 };
    std::atomic<bool> midiPreviewActive { false }, midiPreviewNeedsNotesOff { false };
    juce::MidiBuffer mergedMidi;

    // What the preview has turned on, so ending it lets go of those and nothing the player is holding.
    std::array<uint16_t, 128> previewHeldNotes {};
    uint16_t previewPedalChannels = 0, previewModWheelChannels = 0;
};

} // namespace sp
