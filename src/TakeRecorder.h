#pragma once

#include <array>
#include <cstdint>
#include <vector>

namespace sp
{

/** A short MIDI channel message stamped with an absolute sample position. */
struct MidiStamp
{
    int64_t sample = 0;
    uint8_t length = 0;
    uint8_t bytes[3] {};
};

/** A MIDI message positioned relative to the first frame of its take. */
struct TakeMidi
{
    int64_t frame = 0;
    uint8_t length = 0;
    uint8_t bytes[3] {};
};

struct TakeConfig
{
    double sampleRate = 48000.0;
    double gapSeconds = 4.0;          // this long with nothing being played ends the take
    bool recordAudio = false;         // takes are MIDI unless this is on when they start
    double silenceDb = -55.0;         // below this, with no keys down, counts as silence
    double droneLimitSeconds = 30.0;  // a sound that never dies still ends this long after the last note event
    double tailSeconds = 0.25;        // silence kept (faded) at the end of a take
    double maxTakeSeconds = 3600.0;   // safety cap, for example a stuck key
};

/** Receives takes as they happen. Called on whichever thread calls TakeRecorder::feed. */
class TakeSink
{
public:
    virtual ~TakeSink() = default;
    virtual void takeStarted (double sampleRate, bool withAudio) = 0;

    /** Only called for takes that have audio. */
    virtual void takeAudio (const float* left, const float* right, int numFrames) = 0;

    /** Called about every 10 ms during a take, with everything played so far. */
    virtual void takeProgress (const std::vector<TakeMidi>& midi, int64_t framesSoFar, int noteCount) = 0;

    virtual void takeFinished (const std::vector<TakeMidi>& midi, int64_t totalFrames, int noteCount) = 0;
};

/**
    Turns a continuous stream of audio and MIDI into takes, leaving out idle time.

    A take starts on the exact sample of the first note-on. Rests shorter than the
    gap stay in the take. A take is MIDI by default. It ends once the keys have been
    up for the gap, and the sustain pedal doesn't hold it open.

    With audio on, the output has to be silent for the gap as well. Silence is held in
    memory until that decision is made, so nothing idle ever reaches the sink.

    This class knows nothing about threads, files or devices, so it is tested directly.
*/
class TakeRecorder
{
public:
    explicit TakeRecorder (TakeSink& sinkToUse) : sink (sinkToUse) {}

    void configure (const TakeConfig&);
    void setGapSeconds (double seconds);

    /** Applies from the next take. A take never changes kind halfway through. */
    void setRecordAudio (bool shouldRecordAudio);

    /** Feeds consecutive audio. Events must be sorted and fall inside this block's sample range. */
    void feed (const float* left, const float* right, int numFrames, const MidiStamp* events, int numEvents);

    /** Ends any take in progress, keeping what has been played so far. */
    void finish();

    /** Ends any take and moves the clock, used when audio frames were lost. */
    void resync (int64_t absolutePosition);

    bool isRecording() const noexcept { return recording; }
    int64_t position() const noexcept { return streamPosition; }

private:
    void applyEvent (const MidiStamp&);
    void trackIdleEvent (const MidiStamp&);
    void beginTake (int64_t atSample);
    void endTake (bool keepTail);
    void flushPending();
    void updateNoiseFloor (const float* left, const float* right, int numFrames);
    float silenceThreshold() const noexcept;

    TakeSink& sink;
    TakeConfig config;

    bool recording = false;
    bool takeHasAudio = false;
    int64_t streamPosition = 0;
    int64_t takeStartSample = 0;
    int64_t framesWritten = 0;
    int64_t lastNoteEventSample = 0;
    int noteCount = 0;

    std::array<uint16_t, 128> heldChannels {};   // bit per channel, per note
    int heldKeys = 0;
    bool noteOnInChunk = false;

    int64_t pendingFrames = 0;   // idle frames that may yet be cut
    std::vector<float> pendingLeft, pendingRight;
    std::vector<float> fadeLeft, fadeRight;
    std::vector<TakeMidi> midi;

    float noiseFloor = 0.0f;
    int idleController64 = -1;
    int idleController1 = -1;
    uint8_t idlePedalChannel = 0, idleModWheelChannel = 0;
};

} // namespace sp
