#pragma once

#include <juce_audio_utils/juce_audio_utils.h>

#include "TakeRecorder.h"

namespace sp
{

/** A low-resolution waveform that grows while a take is being written. */
struct Peaks
{
    static constexpr int framesPerPeak = 512;

    juce::CriticalSection lock;
    std::vector<float> values;
    double sampleRate = 48000.0;
};

/** The notes of a take, for drawing. A note with no end yet has endSeconds below zero. */
struct NoteRoll
{
    struct Note { double startSeconds, endSeconds; uint8_t note; float velocity; };

    juce::CriticalSection lock;
    std::vector<Note> notes;
};

/**
    One recorded take. Fields that change while recording are atomic so the UI can read them.
    Every take has a MIDI file. It has a WAV only if audio was being recorded when it started.
*/
struct Take
{
    juce::File wav, mid;
    bool hasAudio() const noexcept { return wav != juce::File() && ! audioFailed.load(); }

    /** What this take plays back from. */
    const juce::File& file() const noexcept { return hasAudio() ? wav : mid; }

    juce::Time started;
    std::atomic<double> seconds { 0.0 };
    std::atomic<int> notes { 0 };
    std::atomic<bool> live { false };
    std::atomic<bool> audioFailed { false };   // the WAV couldn't be written, so this is now a MIDI take
    std::atomic<bool> peaksLoaded { false };
    std::shared_ptr<Peaks> peaks = std::make_shared<Peaks>();
    NoteRoll roll;
};

using TakePtr = std::shared_ptr<Take>;

/** Where takes live on disk, and how old ones are found, exported and pruned. */
namespace takeFiles
{
    juce::File rootFolder();
    juce::File clipsFolder();

    /** Newest first. */
    std::vector<TakePtr> loadRecent (const juce::File& root, int maxTakes);

    /** Reads what a take's row draws: its waveform, or its notes. Safe on a background thread. */
    void loadDisplayData (Take&);

    /** The events in a range of a MIDI file, in seconds from the start of that range. Notes and
        pedal already down at the start are restored at time zero. */
    juce::MidiMessageSequence readMidiRange (const juce::File& mid, double startSeconds, double endSeconds);

    /** Deletes the oldest takes until the folder is under the limit. Clips are never deleted. */
    void pruneOldest (const juce::File& root, juce::int64 maxBytes);

    struct Clip { juce::File wav, mid; };

    /** Writes the chosen range of a take to the clips folder. */
    Clip exportClip (const Take&, double startSeconds, double endSeconds, const juce::File& clipsFolder);
}

/**
    Moves audio and MIDI off the audio thread and turns it into takes on disk.

    The audio thread only copies into lock-free rings. A background thread drains them
    through a TakeRecorder. Each take's MIDI file is rewritten every few seconds, so a crash
    loses very little, and takes with audio also stream to a 24-bit WAV.
*/
class Capture : private juce::Thread,
                private TakeSink
{
public:
    explicit Capture (juce::File rootFolder);
    ~Capture() override;

    /** Call while no audio is being pushed. Finishes any take if the sample rate changes. */
    void prepare (double sampleRate, bool runBackgroundThread = true);

    /** Stops the thread and closes any take. */
    void shutdown();

    /** Audio thread. Never blocks or allocates. */
    void push (const float* left, const float* right, int numFrames, const juce::MidiBuffer& midi, int midiDelayFrames = 0) noexcept;

    /** The UI calls this to collect takes that have started since it last asked. */
    std::vector<TakePtr> takeNewTakes();

    void setGapSeconds (double);
    double getGapSeconds() const noexcept { return gapSeconds.load(); }

    /** Takes that start after this also record audio. Off by default. */
    void setRecordAudio (bool shouldRecord) noexcept { recordAudio = shouldRecord; }
    bool getRecordAudio() const noexcept { return recordAudio.load(); }

    bool isRecording() const noexcept { return recordingFlag.load(); }
    bool hasWriteError() const noexcept { return writeError.load(); }

    /** For tests, which run without the background thread. */
    void drainOnce();
    void finishTake();

private:
    void run() override;

    void takeStarted (double sampleRate, bool withAudio) override;
    void takeAudio (const float* left, const float* right, int numFrames) override;
    void takeProgress (const std::vector<TakeMidi>& midi, int64_t framesSoFar, int noteCount) override;
    void takeFinished (const std::vector<TakeMidi>& midi, int64_t totalFrames, int noteCount) override;
    void addToRoll (const std::vector<TakeMidi>& midi);
    void writeTakeMidi (const std::vector<TakeMidi>& midi, int64_t totalFrames);

    static constexpr int ringSeconds = 20;
    static constexpr int midiRingSize = 8192;

    juce::File root;
    TakeRecorder recorder { *this };
    TakeConfig config;

    std::unique_ptr<juce::AbstractFifo> audioFifo;
    juce::AudioBuffer<float> audioRing;
    juce::AbstractFifo midiFifo { midiRingSize };
    std::vector<MidiStamp> midiRing;

    int64_t pushPosition = 0;
    int64_t readPosition = 0;
    std::atomic<int64_t> droppedFrames { 0 };
    std::atomic<double> gapSeconds { 4.0 };
    double appliedGap = 4.0;
    std::atomic<bool> recordAudio { false };
    bool appliedRecordAudio = false;

    juce::AudioBuffer<float> readBuffer;
    std::vector<MidiStamp> readEvents;
    bool haveHeldEvent = false;
    MidiStamp heldEvent;

    std::unique_ptr<juce::AudioFormatWriter> writer;
    TakePtr currentTake;
    int64_t writtenFrames = 0;
    int64_t framesSinceFlush = 0;
    float peakAccumulator = 0.0f;
    int peakCounter = 0;
    size_t rollCursor = 0;
    int64_t savedAtFrame = 0;

    juce::CriticalSection newTakesLock;
    std::vector<TakePtr> newTakes;

    std::atomic<bool> recordingFlag { false };
    std::atomic<bool> writeError { false };
};

} // namespace sp
