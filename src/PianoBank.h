#pragma once

#include <juce_audio_formats/juce_audio_formats.h>

#include <array>
#include <atomic>
#include <thread>
#include <vector>

namespace sp
{

/** One decoded piano note, kept as 16-bit stereo to hold memory use down. */
struct PianoSample
{
    std::vector<int16_t> frames;     // interleaved left, right
    int numFrames = 0;
    double sampleRate = 48000.0;
    int rootNote = 60;
    float tuningRatio = 1.0f;        // corrects each root to concert pitch
    std::atomic<bool> ready { false };
};

/**
    The built-in Salamander piano: 30 notes at 4 velocities.

    The samples are stored compressed inside the exe and decoded on background
    threads at launch. Notes can play before loading finishes, because lookups fall
    back to whichever velocity layer is ready.
*/
class PianoBank
{
public:
    static constexpr int numRoots = 30;
    static constexpr int numLayers = 4;
    static constexpr int lowestRoot = 21;
    static constexpr int rootStep = 3;

    PianoBank() = default;
    ~PianoBank();

    /** Starts loading. The data must stay valid for the lifetime of this object. */
    void startLoading (const void* packData, size_t packSize);

    /** Returns the sample, or the closest ready layer of the same root, or nullptr. Audio-thread safe. */
    const PianoSample* find (int rootIndex, int layer) const noexcept;

    /** Returns the root index closest to a note. */
    static int rootIndexForNote (int note) noexcept;

    int numLoaded() const noexcept { return loaded.load(); }
    bool isFullyLoaded() const noexcept { return loaded.load() >= numRoots * numLayers; }

private:
    std::array<std::array<PianoSample, numLayers>, numRoots> samples;
    std::vector<std::thread> workers;
    std::atomic<int> loaded { 0 };
    std::atomic<bool> stopping { false };
};

/** The sample pack compiled into this exe's resources. */
const void* getEmbeddedPianoPack (size_t& sizeInBytes);

} // namespace sp
