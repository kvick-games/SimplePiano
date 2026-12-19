#pragma once

#include <juce_audio_basics/juce_audio_basics.h>

#include "PianoBank.h"

namespace sp
{

enum class Preset
{
    grand,
    felt,
    bright,
    electric,
    organ,
    pad,
    count
};

inline const char* presetName (Preset preset) noexcept
{
    switch (preset)
    {
        case Preset::grand:    return "Grand";
        case Preset::felt:     return "Felt";
        case Preset::bright:   return "Bright";
        case Preset::electric: return "Electric";
        case Preset::organ:    return "Organ";
        case Preset::pad:      return "Pad";
        case Preset::count:    break;
    }

    return "";
}

/**
    The built-in sound engine: three voicings of the sampled piano, plus three small
    synth voices. A note keeps the preset it started with, so changing preset while
    notes ring out doesn't cut them off.
*/
class BuiltinSynth
{
public:
    explicit BuiltinSynth (const PianoBank& bankToUse) : bank (bankToUse) {}

    void prepare (double sampleRate);

    /** Any thread. New notes use the new preset. */
    void setPreset (Preset preset) noexcept { nextPreset.store (preset); }
    Preset getPreset() const noexcept { return nextPreset.load(); }
    void setInvertSustain (bool invert) noexcept { invertSustain.store (invert, std::memory_order_relaxed); }

    /** Audio thread. Adds into the buffers, which the caller has cleared. */
    void render (float* left, float* right, int numSamples, const juce::MidiBuffer& midi) noexcept;

    /** Audio thread. Releases every note. */
    void allNotesOff() noexcept;

    int activeVoices() const noexcept;

private:
    static constexpr int maxVoices = 96;

    enum class Stage { off, attack, sustain, release };

    struct Voice
    {
        Stage stage = Stage::off;
        Preset preset = Preset::grand;
        int note = 0;
        float velocity = 0.0f;
        bool keyDown = false;
        bool sustained = false;
        uint64_t startOrder = 0;

        float envelope = 0.0f;
        float attackStep = 0.0f;
        float decayCoefficient = 1.0f;
        float releaseCoefficient = 0.999f;
        float gain = 1.0f;

        // Sampled piano
        const PianoSample* sampleA = nullptr;
        const PianoSample* sampleB = nullptr;
        float gainA = 0.0f, gainB = 0.0f;
        double position = 0.0;
        double increment = 1.0;
        float filterCoefficient = 0.0f;
        float brightAmount = 0.0f;
        float lowLeft = 0.0f, lowRight = 0.0f;

        // Synth voices
        float baseIncrement = 0.0f;
        float phases[7] {};
        float modulationEnvelope = 0.0f;
        float modulationDecay = 1.0f;
        float tineEnvelope = 0.0f;
        float tineDecay = 1.0f;
        float clickEnvelope = 0.0f;
    };

    void startNote (int note, float velocity) noexcept;
    void releaseKey (int note) noexcept;
    void setSustain (bool down) noexcept;
    void beginRelease (Voice&) noexcept;
    Voice& allocateVoice() noexcept;
    void renderRange (float* left, float* right, int numSamples) noexcept;
    void setupPiano (Voice&, int note, float velocity) noexcept;
    void setupSynth (Voice&, int note, float velocity) noexcept;

    void renderPiano (Voice&, float* left, float* right, int numSamples) noexcept;
    void renderElectric (Voice&, float* left, float* right, int numSamples) noexcept;
    void renderOrgan (Voice&, float* left, float* right, int numSamples) noexcept;
    void renderPad (Voice&, float* left, float* right, int numSamples) noexcept;

    float timeToCoefficient (float seconds) const noexcept;

    const PianoBank& bank;
    double sampleRate = 48000.0;
    std::array<Voice, maxVoices> voices;
    std::atomic<Preset> nextPreset { Preset::grand };
    std::atomic<bool> invertSustain { false };
    uint64_t noteCounter = 0;
    bool sustainDown = false;
    float targetExpression = 1.0f;
    float currentExpression = 1.0f;
    float expressionSmoothing = 0.005f;
    uint32_t noiseState = 0x13579bdf;
    float slowPhase = 0.0f;   // shared tremolo and vibrato clock, in radians
};

} // namespace sp
