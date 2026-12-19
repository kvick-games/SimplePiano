#include <juce_audio_utils/juce_audio_utils.h>
#include "Engine.h"
#include "Render.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <vector>

namespace
{

int gChecks = 0;
int gFailed = 0;

constexpr double kRate = 48000.0;

void check (bool ok, const juce::String& message)
{
    ++gChecks;
    std::cout << (ok ? "PASS " : "FAIL ") << message << "\n";

    if (! ok)
        ++gFailed;
}

int64_t frames (double seconds)
{
    return (int64_t) std::llround (seconds * kRate);
}

float dbToAmp (double db)
{
    return (float) std::pow (10.0, db / 20.0);
}

double ampToDb (double amplitude)
{
    return 20.0 * std::log10 (std::max (amplitude, 1.0e-12));
}

juce::String secs (double seconds)
{
    return juce::String (seconds, 3) + " s";
}

//==============================================================================
struct RecordedTake
{
    std::vector<float> left, right;
    std::vector<sp::TakeMidi> midi;
    int64_t totalFrames = 0;
    int noteCount = 0;
    bool finished = false;
    bool withAudio = false;
    int progressCalls = 0;
    int64_t lastProgress = 0;
};

struct FakeSink : sp::TakeSink
{
    std::vector<RecordedTake> takes;
    int64_t audioFrames = 0;

    void takeStarted (double, bool withAudio) override
    {
        takes.push_back ({});
        takes.back().withAudio = withAudio;
    }

    void takeProgress (const std::vector<sp::TakeMidi>&, int64_t framesSoFar, int) override
    {
        if (! takes.empty())
        {
            ++takes.back().progressCalls;
            takes.back().lastProgress = framesSoFar;
        }
    }

    void takeAudio (const float* left, const float* right, int numFrames) override
    {
        audioFrames += numFrames;

        if (takes.empty() || numFrames <= 0)
            return;

        auto& take = takes.back();
        take.left.insert (take.left.end(), left, left + numFrames);
        take.right.insert (take.right.end(), right, right + numFrames);
    }

    void takeFinished (const std::vector<sp::TakeMidi>& midi, int64_t totalFrames, int noteCount) override
    {
        if (takes.empty())
            takes.push_back ({});

        auto& take = takes.back();
        take.midi = midi;
        take.totalFrames = totalFrames;
        take.noteCount = noteCount;
        take.finished = true;
    }

    int finishedCount() const
    {
        int count = 0;

        for (const auto& take : takes)
            if (take.finished)
                ++count;

        return count;
    }

    const RecordedTake* finished (int index) const
    {
        int seen = 0;

        for (const auto& take : takes)
            if (take.finished && seen++ == index)
                return &take;

        return nullptr;
    }
};

struct TakeHarness
{
    FakeSink sink;
    sp::TakeRecorder recorder;

    TakeHarness() : recorder (sink) {}

    void setup (double maxTakeSeconds = 3600.0, bool recordAudio = true)
    {
        sp::TakeConfig config;
        config.sampleRate = kRate;
        config.recordAudio = recordAudio;
        config.gapSeconds = 4.0;
        config.silenceDb = -55.0;
        config.droneLimitSeconds = 30.0;
        config.tailSeconds = 0.25;
        config.maxTakeSeconds = maxTakeSeconds;
        recorder.configure (config);
    }
};

struct AudioStream
{
    std::vector<float> left, right;
    std::vector<sp::MidiStamp> events;

    int64_t size() const { return (int64_t) left.size(); }

    void event (int64_t sample, int status, int data1, int data2)
    {
        sp::MidiStamp stamp;
        stamp.sample = sample;
        stamp.length = 3;
        stamp.bytes[0] = (uint8_t) status;
        stamp.bytes[1] = (uint8_t) data1;
        stamp.bytes[2] = (uint8_t) data2;
        events.push_back (stamp);
    }

    void noteOn (int64_t sample, int note, int velocity, int channel = 1)
    {
        event (sample, 0x90 | ((channel - 1) & 0x0f), note, velocity);
    }

    void noteOff (int64_t sample, int note, int channel = 1)
    {
        event (sample, 0x80 | ((channel - 1) & 0x0f), note, 0);
    }

    void silence (int64_t count)
    {
        if (count <= 0)
            return;

        left.insert (left.end(), (size_t) count, 0.0f);
        right.insert (right.end(), (size_t) count, 0.0f);
    }

    void constant (int64_t count, float amplitude)
    {
        if (count <= 0)
            return;

        left.insert (left.end(), (size_t) count, amplitude);
        right.insert (right.end(), (size_t) count, amplitude);
    }

    void sine (int64_t count, float amplitude, double hz, double phase0 = 0.0)
    {
        for (int64_t i = 0; i < count; ++i)
        {
            const auto sample = (float) (amplitude * std::sin (juce::MathConstants<double>::twoPi * hz * (double) i / kRate + phase0));
            left.push_back (sample);
            right.push_back (sample);
        }
    }
};

void holdNote (AudioStream& stream, int note, int64_t length, float decibels)
{
    const auto start = stream.size();
    stream.noteOn (start, note, 100);
    stream.sine (length, dbToAmp (decibels), 440.0);
    stream.noteOff (start + length, note);
}

void feedStream (sp::TakeRecorder& recorder, const AudioStream& stream, int blockSize)
{
    auto events = stream.events;
    std::stable_sort (events.begin(), events.end(), [] (const sp::MidiStamp& a, const sp::MidiStamp& b)
    {
        return a.sample < b.sample;
    });

    const auto total = (int) stream.left.size();
    int eventIndex = 0;

    for (int offset = 0; offset < total; offset += blockSize)
    {
        const auto count = std::min (blockSize, total - offset);
        const auto blockStart = (int64_t) offset;
        const auto blockEnd = blockStart + count;
        std::vector<sp::MidiStamp> blockEvents;

        while (eventIndex < (int) events.size() && events[(size_t) eventIndex].sample < blockEnd)
        {
            if (events[(size_t) eventIndex].sample >= blockStart)
                blockEvents.push_back (events[(size_t) eventIndex]);

            ++eventIndex;
        }

        recorder.feed (stream.left.data() + offset,
                       stream.right.data() + offset,
                       count,
                       blockEvents.empty() ? nullptr : blockEvents.data(),
                       (int) blockEvents.size());
    }
}

bool isRecordedNoteOn (const sp::TakeMidi& message)
{
    return message.length == 3 && (message.bytes[0] & 0xf0) == 0x90 && message.bytes[2] > 0;
}

bool isRecordedNoteOff (const sp::TakeMidi& message)
{
    if (message.length != 3)
        return false;

    const auto status = message.bytes[0] & 0xf0;
    return status == 0x80 || (status == 0x90 && message.bytes[2] == 0);
}

//==============================================================================
void testSilenceDoesNotRecord()
{
    TakeHarness harness;
    harness.setup();

    AudioStream stream;
    stream.silence (frames (2.0));
    stream.event (100, 0xB0, 64, 127);
    stream.event (400, 0xB0, 1, 20);
    feedStream (harness.recorder, stream, 128);
    harness.recorder.finish();

    check (harness.sink.takes.empty(),
           "silence and CC only produce no takes (got " + juce::String ((int) harness.sink.takes.size()) + ")");
    check (harness.sink.audioFrames == 0,
           "silence and CC only send no audio (got " + juce::String (harness.sink.audioFrames) + " frames)");
}

void testTakeStartsOnTheNote()
{
    TakeHarness harness;
    harness.setup();

    constexpr int64_t noteAt = 48123;
    AudioStream stream;
    stream.silence (noteAt);
    stream.noteOn (noteAt, 60, 100);
    stream.sine (frames (0.3), dbToAmp (-12.0), 440.0, juce::MathConstants<double>::halfPi);
    feedStream (harness.recorder, stream, 128);
    harness.recorder.finish();

    check (harness.sink.finishedCount() == 1, "note after silence opens one take");

    const auto* take = harness.sink.finished (0);

    if (take == nullptr || take->left.empty())
    {
        check (false, "first delivered frame matches the tone's first sample");
        check (false, "note-on is at MIDI frame 0");
        return;
    }

    int mismatch = -1;

    for (int i = 0; i < 32 && i < (int) take->left.size(); ++i)
    {
        const auto expected = stream.left[(size_t) (noteAt + i)];

        if (std::abs (take->left[(size_t) i] - expected) > 1.0e-6f
            || std::abs (take->right[(size_t) i] - expected) > 1.0e-6f)
        {
            mismatch = i;
            break;
        }
    }

    check (mismatch < 0,
           "first delivered frame matches the tone's first sample (got "
               + juce::String (take->left[0], 6) + ", tone "
               + juce::String (stream.left[(size_t) noteAt], 6) + ")");

    int64_t noteFrame = -1;

    for (const auto& message : take->midi)
        if (isRecordedNoteOn (message))
        {
            noteFrame = message.frame;
            break;
        }

    check (noteFrame == 0, "note-on is at MIDI frame 0 (got " + juce::String (noteFrame) + ")");
}

void testShortRestStays()
{
    TakeHarness harness;
    harness.setup();

    AudioStream stream;
    holdNote (stream, 60, frames (1.0), -12.0f);
    stream.silence (frames (2.0));
    holdNote (stream, 64, frames (1.0), -12.0f);
    stream.silence (frames (10.0));
    feedStream (harness.recorder, stream, 128);

    check (harness.sink.finishedCount() == 1,
           "rest shorter than the gap stays one take (got " + juce::String (harness.sink.finishedCount()) + ")");
    check (! harness.recorder.isRecording(), "short-rest take has finished");

    const auto* take = harness.sink.finished (0);

    if (take == nullptr)
    {
        check (false, "short-rest length is 4 s plus a 0.25 s tail");
        check (false, "second note-on is exactly 3 s after the first");
        return;
    }

    const auto expected = frames (4.0 + 0.25);
    check (std::llabs (take->totalFrames - expected) <= 480,
           "short-rest length is 4 s plus a 0.25 s tail, within one 480-frame chunk (got "
               + secs ((double) take->totalFrames / kRate) + ")");

    std::vector<int64_t> noteOns;

    for (const auto& message : take->midi)
        if (isRecordedNoteOn (message))
            noteOns.push_back (message.frame);

    const auto gap = noteOns.size() >= 2 ? noteOns[1] - noteOns[0] : (int64_t) -1;
    check (gap == frames (3.0),
           "second note-on is exactly 3 s after the first (got " + juce::String (gap) + " frames)");
}

void testLongRestSplits()
{
    TakeHarness harness;
    harness.setup();

    AudioStream stream;
    holdNote (stream, 60, frames (1.0), -12.0f);
    stream.silence (frames (6.0));
    holdNote (stream, 64, frames (1.0), -12.0f);
    stream.silence (frames (10.0));
    feedStream (harness.recorder, stream, 128);

    check (harness.sink.finishedCount() == 2,
           "rest longer than the gap splits into 2 takes (got " + juce::String (harness.sink.finishedCount()) + ")");

    int64_t sum = 0;
    const auto expected = frames (1.0 + 0.25);

    for (int i = 0; i < 2; ++i)
    {
        const auto* take = harness.sink.finished (i);

        if (take == nullptr)
        {
            check (false, "split take " + juce::String (i + 1) + " is 1 s plus a 0.25 s tail");
            continue;
        }

        sum += take->totalFrames;
        check (std::llabs (take->totalFrames - expected) <= 1000,
               "split take " + juce::String (i + 1) + " is 1 s plus a 0.25 s tail, within 1000 frames (got "
                   + secs ((double) take->totalFrames / kRate) + ")");
    }

    check (sum < frames (4.0),
           "sum of split takes is far below the 8+ s played (sum " + secs ((double) sum / kRate)
               + ", stream " + secs ((double) stream.size() / kRate) + ")");
}

void testTailFades()
{
    TakeHarness harness;
    harness.setup();

    const auto hush = dbToAmp (-60.0);
    AudioStream stream;
    holdNote (stream, 60, frames (1.0), -12.0f);
    stream.constant (frames (6.0), hush);
    holdNote (stream, 64, frames (1.0), -12.0f);
    stream.constant (frames (10.0), hush);
    feedStream (harness.recorder, stream, 128);

    check (harness.sink.finishedCount() == 2, "quiet-tail phrase still splits into 2 takes");

    for (int i = 0; i < harness.sink.finishedCount(); ++i)
    {
        const auto* take = harness.sink.finished (i);

        if (take == nullptr || take->left.empty() || take->right.empty())
        {
            check (false, "tail take " + juce::String (i + 1) + " has a last sample");
            continue;
        }

        const auto last = std::max (std::abs (take->left.back()), std::abs (take->right.back()));
        check (last < 1.0e-4f,
               "last sample of tail take " + juce::String (i + 1) + " is about zero (abs " + juce::String (last, 8) + ")");
    }
}

void testHeldKeyKeepsRecording()
{
    TakeHarness harness;
    harness.setup();

    AudioStream stream;
    stream.noteOn (0, 60, 100);
    stream.silence (frames (10.0));
    stream.noteOff (stream.size(), 60);
    stream.silence (frames (10.0));
    feedStream (harness.recorder, stream, 128);

    check (harness.sink.finishedCount() == 1, "a held key across silence stays one take");

    const auto* take = harness.sink.finished (0);
    const auto total = take != nullptr ? take->totalFrames : (int64_t) 0;
    check (total >= frames (10.0),
           "held-key take is at least 10 s (got " + secs ((double) total / kRate) + ")");
}

void testDroneLimit()
{
    TakeHarness harness;
    harness.setup();

    const auto noteOffAt = frames (0.1);
    AudioStream stream;
    stream.noteOn (0, 60, 100);
    stream.sine (noteOffAt, dbToAmp (-12.0), 440.0);
    stream.noteOff (noteOffAt, 60);
    stream.sine (frames (40.0), dbToAmp (-20.0), 440.0);
    feedStream (harness.recorder, stream, 128);

    check (harness.sink.finishedCount() == 1, "a drone ends as one take");
    check (! harness.recorder.isRecording(), "recording is finished after the drone limit");

    const auto* take = harness.sink.finished (0);
    const auto after = take != nullptr ? (double) (take->totalFrames - noteOffAt) / kRate : -1.0;
    check (take != nullptr && std::abs (after - 30.0) <= 0.1,
           "drone take ends about 30 s after note-off (got " + secs (after) + ")");
}

void testNoiseFloor()
{
    TakeHarness harness;
    harness.setup();

    AudioStream stream;
    stream.sine (frames (3.0), dbToAmp (-50.0), 1000.0);
    const auto noteAt = stream.size();
    stream.noteOn (noteAt, 60, 100);
    stream.sine (frames (1.0), dbToAmp (-6.0), 440.0);
    stream.noteOff (stream.size(), 60);
    stream.sine (frames (10.0), dbToAmp (-50.0), 1000.0);
    feedStream (harness.recorder, stream, 128);

    check (harness.sink.finishedCount() == 1,
           "hiss around one note produces one take (got " + juce::String (harness.sink.finishedCount()) + ")");

    const auto* take = harness.sink.finished (0);
    const auto total = take != nullptr ? take->totalFrames : (int64_t) 0;
    check (take != nullptr && total < frames (6.5),
           "hiss does not keep the take open (got " + secs ((double) total / kRate) + ", limit 6.5 s)");
}

void testMidiDetails()
{
    TakeHarness harness;
    harness.setup();

    AudioStream stream;
    stream.silence (frames (0.5));
    stream.event (100, 0xB0, 64, 127); // MIDI channel 1, before the first note
    const auto origin = frames (0.5);
    stream.noteOn (origin, 60, 100);
    stream.noteOn (origin + 2000, 64, 80);
    stream.noteOn (origin + 5000, 60, 0);
    stream.silence (frames (0.5));
    feedStream (harness.recorder, stream, 128);
    harness.recorder.finish();

    const auto* take = harness.sink.finished (0);
    check (take != nullptr, "MIDI phrase produces a take");

    if (take == nullptr)
        return;

    auto hasPedal = false;

    for (const auto& message : take->midi)
    {
        if (message.frame == 0 && message.length == 3 && message.bytes[0] == 0xB0
            && message.bytes[1] == 64 && message.bytes[2] == 127)
            hasPedal = true;
    }

    check (hasPedal, "CC64=127 on channel 1 is present at frame 0");
    check (take->noteCount == 2,
           "note count ignores the velocity-0 note-on (got " + juce::String (take->noteCount) + ")");

    auto closedHeld = false;
    auto closedReleased = false;

    for (const auto& message : take->midi)
    {
        if (! isRecordedNoteOff (message) || message.frame != take->totalFrames)
            continue;

        if (message.bytes[1] == 64)
            closedHeld = true;

        if (message.bytes[1] == 60)
            closedReleased = true;
    }

    check (closedHeld && ! closedReleased,
           "finish() writes a closing note-off for the held note at the last frame, and velocity 0 already released the other");
}

void testMaxTake()
{
    TakeHarness harness;
    harness.setup (2.0);

    AudioStream stream;
    stream.noteOn (0, 60, 100);
    stream.sine (frames (5.0), dbToAmp (-12.0), 440.0);
    feedStream (harness.recorder, stream, 128);

    check (harness.sink.finishedCount() == 1, "a stuck key stops at the max length and does not start again");
    check (! harness.recorder.isRecording(), "recording stays off after the max length without another note-on");

    const auto* take = harness.sink.finished (0);
    const auto seconds = take != nullptr ? (double) take->totalFrames / kRate : -1.0;
    check (take != nullptr && std::abs (seconds - 2.0) <= 0.02,
           "max take ends at about 2 s (got " + secs (seconds) + ")");
}

void testMidBlockRestart()
{
    TakeHarness harness;
    harness.setup();

    AudioStream stream;
    stream.left.reserve ((size_t) frames (12.0));
    stream.right.reserve ((size_t) frames (12.0));
    holdNote (stream, 60, frames (0.5), -12.0f);
    stream.silence (frames (7.0) - stream.size());
    holdNote (stream, 64, frames (0.5), -12.0f);
    stream.silence (frames (12.0) - stream.size());

    auto events = stream.events;
    std::stable_sort (events.begin(), events.end(), [] (const sp::MidiStamp& a, const sp::MidiStamp& b)
    {
        return a.sample < b.sample;
    });

    harness.recorder.feed (stream.left.data(), stream.right.data(), (int) stream.left.size(),
                           events.data(), (int) events.size());

    check (harness.sink.finishedCount() == 2,
           "one large feed ends a take and a later note starts a second (got "
               + juce::String (harness.sink.finishedCount()) + ")");
    check (! harness.recorder.isRecording(), "both takes in the large feed have finished");

    const auto* second = harness.sink.finished (1);
    auto secondOrigin = (int64_t) -1;

    if (second != nullptr)
        for (const auto& message : second->midi)
            if (isRecordedNoteOn (message))
            {
                secondOrigin = message.frame;
                break;
            }

    check (secondOrigin == 0, "the note later in the same feed starts its take at MIDI frame 0");
}

//==============================================================================
bool hasPedalEvent (const RecordedTake& take, int value, int64_t frame)
{
    for (const auto& message : take.midi)
        if (message.length == 3 && (message.bytes[0] & 0xf0) == 0xB0 && message.bytes[1] == 64
            && message.bytes[2] == value && message.frame == frame)
            return true;

    return false;
}

int countPedalEvents (const RecordedTake& take)
{
    auto count = 0;

    for (const auto& message : take.midi)
        if (message.length == 3 && (message.bytes[0] & 0xf0) == 0xB0 && message.bytes[1] == 64)
            ++count;

    return count;
}

void testMidiTakeIgnoresAudio()
{
    TakeHarness harness;
    harness.setup (3600.0, false);

    // The output stays loud long after the key is up, as a long reverb or drone would.
    AudioStream stream;
    stream.sine (frames (10.0), 0.5f, 440.0);
    stream.noteOn (frames (0.5), 60, 100);
    stream.noteOff (frames (1.5), 60);
    feedStream (harness.recorder, stream, 128);
    harness.recorder.finish();

    const auto* take = harness.sink.finished (0);
    check (harness.sink.finishedCount() == 1 && take != nullptr, "a MIDI take is one take");

    if (take == nullptr)
        return;

    check (! take->withAudio && harness.sink.audioFrames == 0,
           "a MIDI take sends no audio (got " + juce::String (harness.sink.audioFrames) + " frames)");

    const auto length = (double) take->totalFrames / kRate;
    check (std::abs (length - 1.25) < 0.02,
           "loud output doesn't hold a MIDI take open, which ends 0.25 s after the key (got " + secs (length) + ")");
    check (take->progressCalls > 100 && take->lastProgress > frames (4.0),
           "progress is reported during the take (" + juce::String (take->progressCalls) + " calls, last at "
               + secs ((double) take->lastProgress / kRate) + ")");

    auto noteOffFrame = (int64_t) -1;

    for (const auto& message : take->midi)
        if (isRecordedNoteOff (message))
            noteOffFrame = message.frame;

    check (noteOffFrame == frames (1.0), "note-off is 1 s into the take (got frame " + juce::String (noteOffFrame) + ")");
}

void testMidiGap()
{
    TakeHarness harness;
    harness.setup (3600.0, false);

    AudioStream stream;
    stream.silence (frames (20.0));
    stream.noteOn (frames (1.0), 60, 100);
    stream.noteOff (frames (2.0), 60);
    stream.noteOn (frames (5.0), 62, 100);     // 3 s later: same take
    stream.noteOff (frames (6.0), 62);
    stream.noteOn (frames (11.0), 64, 100);    // 5 s later: new take
    stream.noteOff (frames (12.0), 64);
    feedStream (harness.recorder, stream, 128);
    harness.recorder.finish();

    check (harness.sink.finishedCount() == 2,
           "a 3 s rest stays in a MIDI take and a 5 s rest splits it (got "
               + juce::String (harness.sink.finishedCount()) + " takes)");

    if (const auto* first = harness.sink.finished (0))
        check (first->noteCount == 2, "the first MIDI take has both notes (got " + juce::String (first->noteCount) + ")");
}

void testHeldKeyHoldsMidiTake()
{
    TakeHarness harness;
    harness.setup (3600.0, false);

    AudioStream stream;
    stream.silence (frames (15.0));
    stream.noteOn (frames (1.0), 60, 100);
    stream.noteOff (frames (9.0), 60);
    feedStream (harness.recorder, stream, 128);
    harness.recorder.finish();

    const auto* take = harness.sink.finished (0);
    check (harness.sink.finishedCount() == 1 && take != nullptr, "a held key keeps a MIDI take going through silence");

    if (take != nullptr)
        check (std::abs ((double) take->totalFrames / kRate - 8.25) < 0.02,
               "it ends 0.25 s after the key comes up (got " + secs ((double) take->totalFrames / kRate) + ")");
}

void testPedalCarriesAcrossTakes()
{
    TakeHarness harness;
    harness.setup (3600.0, false);

    AudioStream stream;
    stream.silence (frames (30.0));
    stream.event (frames (0.5), 0xB0, 64, 127);    // down before the first note
    stream.noteOn (frames (1.0), 60, 100);
    stream.noteOff (frames (2.0), 60);
    stream.noteOn (frames (10.0), 62, 100);        // the pedal never came up
    stream.noteOff (frames (11.0), 62);
    stream.event (frames (11.5), 0xB0, 64, 0);
    stream.noteOn (frames (20.0), 64, 100);        // the pedal is up now
    stream.noteOff (frames (21.0), 64);
    feedStream (harness.recorder, stream, 128);
    harness.recorder.finish();

    check (harness.sink.finishedCount() == 3,
           "the pedal doesn't hold a MIDI take open (got " + juce::String (harness.sink.finishedCount()) + " takes)");

    if (harness.sink.finishedCount() != 3)
        return;

    const auto& first = *harness.sink.finished (0);
    const auto& second = *harness.sink.finished (1);
    const auto& third = *harness.sink.finished (2);

    check (hasPedalEvent (first, 127, 0), "a pedal pressed before the first note is at frame 0");
    check (hasPedalEvent (first, 0, first.totalFrames), "a take that ends with the pedal down lets go of it in its last frame");
    check (hasPedalEvent (second, 127, 0), "the next take starts with that pedal still down");
    check (countPedalEvents (second) == 2, "that take has just one pedal release (got " + juce::String (countPedalEvents (second) - 1) + ")");
    check (countPedalEvents (third) == 0, "a take after the pedal came up has no pedal events (got " + juce::String (countPedalEvents (third)) + ")");
}

void testRecordAudioAppliesToNextTake()
{
    TakeHarness harness;
    harness.setup (3600.0, false);

    AudioStream first;
    first.sine (frames (1.0), 0.5f, 440.0);
    first.noteOn (frames (0.1), 60, 100);
    feedStream (harness.recorder, first, 128);

    // Turned on in the middle of a take.
    harness.recorder.setRecordAudio (true);

    harness.recorder.finish();
    check (harness.sink.finishedCount() == 1 && ! harness.sink.finished (0)->withAudio && harness.sink.audioFrames == 0,
           "turning audio on doesn't change the take in progress");

    AudioStream second;
    second.sine (frames (1.0), 0.5f, 440.0);
    second.noteOn (frames (0.1), 60, 100);
    harness.recorder.resync (0);
    feedStream (harness.recorder, second, 128);
    harness.recorder.finish();

    check (harness.sink.finishedCount() == 2 && harness.sink.finished (1)->withAudio,
           "the next take has audio");
}

void testLateNoteOffCounts()
{
    TakeHarness harness;
    harness.setup (3600.0, false);

    std::vector<float> quiet ((size_t) frames (1.0), 0.0f);
    const auto feed = [&] (std::vector<sp::MidiStamp> stamps)
    {
        harness.recorder.feed (quiet.data(), quiet.data(), (int) quiet.size(), stamps.empty() ? nullptr : stamps.data(), (int) stamps.size());
    };

    const auto stamp = [] (int64_t sample, uint8_t status, uint8_t note, uint8_t velocity)
    {
        sp::MidiStamp s;
        s.sample = sample;
        s.length = 3;
        s.bytes[0] = status;
        s.bytes[1] = note;
        s.bytes[2] = velocity;
        return s;
    };

    feed ({ stamp (100, 0x90, 60, 100) });

    // This note-off is stamped before the block it arrives in.
    feed ({ stamp (frames (0.5), 0x80, 60, 0) });

    for (int i = 0; i < 6; ++i)
        feed ({});

    check (harness.sink.finishedCount() == 1, "a note-off stamped before its block still lets the take end");
}

void testAllNotesOffWritesNoteOffs()
{
    TakeHarness harness;
    harness.setup (3600.0, false);

    AudioStream stream;
    stream.silence (frames (8.0));
    stream.noteOn (frames (1.0), 60, 100, 1);
    stream.noteOn (frames (1.0), 62, 100, 2);
    stream.event (frames (2.0), 0xB0, 123, 0);     // channel 1 only
    stream.noteOff (frames (3.0), 62, 2);
    feedStream (harness.recorder, stream, 128);

    const auto* take = harness.sink.finished (0);
    check (take != nullptr, "the take ends after all-notes-off");

    if (take == nullptr)
        return;

    auto offs60 = (int64_t) -1, offs62 = (int64_t) -1;

    for (const auto& message : take->midi)
    {
        if (isRecordedNoteOff (message) && message.bytes[1] == 60 && offs60 < 0)
            offs60 = message.frame;

        if (isRecordedNoteOff (message) && message.bytes[1] == 62 && offs62 < 0)
            offs62 = message.frame;
    }

    check (offs60 == frames (1.0), "all-notes-off writes a note-off for the held note (frame " + juce::String (offs60) + ")");
    check (offs62 == frames (2.0), "and leaves the other channel's note held (frame " + juce::String (offs62) + ")");
}

void testControllersKeepTheirChannels()
{
    TakeHarness harness;
    harness.setup (3600.0, false);

    AudioStream stream;
    stream.silence (frames (8.0));
    stream.event (frames (0.5), 0xB0, 64, 127);    // pedal on channel 1
    stream.event (frames (0.6), 0xB1, 1, 40);      // mod wheel on channel 2
    stream.noteOn (frames (1.0), 60, 100);
    stream.noteOff (frames (2.0), 60);
    feedStream (harness.recorder, stream, 128);

    const auto* take = harness.sink.finished (0);
    check (take != nullptr, "the take ends with the pedal down");

    if (take == nullptr)
        return;

    auto pedalDown = false, pedalUp = false, wheel = false;

    for (const auto& message : take->midi)
    {
        pedalDown = pedalDown || (message.bytes[0] == 0xB0 && message.bytes[1] == 64 && message.bytes[2] == 127 && message.frame == 0);
        pedalUp = pedalUp || (message.bytes[0] == 0xB0 && message.bytes[1] == 64 && message.bytes[2] == 0);
        wheel = wheel || (message.bytes[0] == 0xB1 && message.bytes[1] == 1 && message.bytes[2] == 40 && message.frame == 0);
    }

    check (pedalDown && pedalUp, "the pedal stays on its own channel at both ends of the take");
    check (wheel, "the mod wheel stays on its own channel");
}

void testTakeRecorder()
{
    std::cout << "\nA. TakeRecorder\n";
    testSilenceDoesNotRecord();
    testTakeStartsOnTheNote();
    testShortRestStays();
    testLongRestSplits();
    testTailFades();
    testHeldKeyKeepsRecording();
    testDroneLimit();
    testNoiseFloor();
    testMidiDetails();
    testMaxTake();
    testMidBlockRestart();
    testMidiTakeIgnoresAudio();
    testMidiGap();
    testHeldKeyHoldsMidiTake();
    testPedalCarriesAcrossTakes();
    testRecordAudioAppliesToNextTake();
    testLateNoteOffCounts();
    testAllNotesOffWritesNoteOffs();
    testControllersKeepTheirChannels();
}

//==============================================================================
struct Scheduled
{
    int64_t sample = 0;
    juce::MidiMessage message { 0xf8 };
};

void render (sp::Engine& engine, int64_t totalFrames, std::vector<Scheduled> events, juce::AudioBuffer<float>* recorded)
{
    std::stable_sort (events.begin(), events.end(), [] (const Scheduled& a, const Scheduled& b)
    {
        return a.sample < b.sample;
    });

    if (recorded != nullptr)
        recorded->setSize (2, (int) totalFrames, false, true, true);

    constexpr int block = 256;
    juce::AudioBuffer<float> buffer (2, block);
    int eventIndex = 0;

    for (int64_t cursor = 0; cursor < totalFrames;)
    {
        const auto count = (int) std::min<int64_t> (block, totalFrames - cursor);
        juce::MidiBuffer midi;

        while (eventIndex < (int) events.size() && events[(size_t) eventIndex].sample < cursor + count)
        {
            const auto& event = events[(size_t) eventIndex];

            if (event.sample >= cursor)
                midi.addEvent (event.message, (int) (event.sample - cursor));

            ++eventIndex;
        }

        buffer.clear();
        float* outputs[] = { buffer.getWritePointer (0), buffer.getWritePointer (1) };
        engine.renderBlock (outputs, 2, count, midi);
        engine.getCapture().drainOnce();

        if (recorded != nullptr)
        {
            recorded->copyFrom (0, (int) cursor, buffer, 0, 0, count);
            recorded->copyFrom (1, (int) cursor, buffer, 1, 0, count);
        }

        cursor += count;
    }
}

Scheduled noteOn (int64_t sample, int note, int velocity)
{
    return { sample, juce::MidiMessage::noteOn (1, note, (juce::uint8) velocity) };
}

Scheduled noteOff (int64_t sample, int note)
{
    return { sample, juce::MidiMessage::noteOff (1, note) };
}

Scheduled control (int64_t sample, int controller, int value)
{
    return { sample, juce::MidiMessage::controllerEvent (1, controller, value) };
}

struct WavData
{
    bool ok = false;
    double sampleRate = 0.0;
    int channels = 0;
    int bits = 0;
    int64_t length = 0;
    juce::AudioBuffer<float> audio;
};

WavData readWav (const juce::File& file)
{
    WavData data;
    juce::WavAudioFormat format;
    std::unique_ptr<juce::AudioFormatReader> reader (format.createReaderFor (file.createInputStream().release(), true));

    if (reader == nullptr || reader->lengthInSamples <= 0)
        return data;

    data.ok = true;
    data.sampleRate = reader->sampleRate;
    data.channels = (int) reader->numChannels;
    data.bits = (int) reader->bitsPerSample;
    data.length = reader->lengthInSamples;
    data.audio.setSize ((int) reader->numChannels, (int) std::min<int64_t> (reader->lengthInSamples, frames (120.0)));
    reader->read (&data.audio, 0, data.audio.getNumSamples(), 0, true, true);
    return data;
}

int countNoteOns (const juce::File& file, std::vector<double>* times)
{
    juce::FileInputStream stream (file);
    juce::MidiFile midi;

    if (! stream.openedOk() || ! midi.readFrom (stream))
        return -1;

    midi.convertTimestampTicksToSeconds();
    auto notes = 0;

    for (int track = 0; track < midi.getNumTracks(); ++track)
    {
        for (const auto* event : *midi.getTrack (track))
        {
            if (! event->message.isNoteOn())
                continue;

            ++notes;

            if (times != nullptr)
                times->push_back (event->message.getTimeStamp());
        }
    }

    return notes;
}

bool writeWav (const juce::File& file, const juce::AudioBuffer<float>& audio)
{
    file.deleteFile();
    juce::WavAudioFormat format;
    std::unique_ptr<juce::OutputStream> stream = file.createOutputStream();

    if (stream == nullptr)
        return false;

    const auto options = juce::AudioFormatWriterOptions{}.withSampleRate (kRate)
                                                         .withNumChannels ((unsigned int) audio.getNumChannels())
                                                         .withBitsPerSample (24);
    auto writer = format.createWriterFor (stream, options);

    if (writer == nullptr)
        return false;

    const auto wrote = writer->writeFromAudioSampleBuffer (audio, 0, audio.getNumSamples());
    writer->flush();
    return wrote;
}

float bufferPeak (const juce::AudioBuffer<float>& audio)
{
    if (audio.getNumSamples() <= 0)
        return 0.0f;

    return audio.getMagnitude (0, audio.getNumSamples());
}

bool bufferIsFinite (const juce::AudioBuffer<float>& audio)
{
    for (int channel = 0; channel < audio.getNumChannels(); ++channel)
    {
        const auto* samples = audio.getReadPointer (channel);

        for (int i = 0; i < audio.getNumSamples(); ++i)
            if (! std::isfinite (samples[i]))
                return false;
    }

    return true;
}

double bufferRms (const juce::AudioBuffer<float>& audio)
{
    if (audio.getNumSamples() <= 0 || audio.getNumChannels() <= 0)
        return 0.0;

    double sum = 0.0;
    auto count = 0;

    for (int channel = 0; channel < audio.getNumChannels(); ++channel)
    {
        const auto* samples = audio.getReadPointer (channel);

        for (int i = 0; i < audio.getNumSamples(); ++i)
        {
            sum += (double) samples[i] * (double) samples[i];
            ++count;
        }
    }

    return std::sqrt (sum / (double) std::max (1, count));
}

double rangeRms (const juce::AudioBuffer<float>& audio, int64_t start, int64_t end)
{
    if (audio.getNumChannels() <= 0)
        return 0.0;

    start = std::max<int64_t> (0, start);
    end = std::min<int64_t> (end, audio.getNumSamples());

    if (end <= start)
        return 0.0;

    double sum = 0.0;
    auto count = 0;

    for (int channel = 0; channel < audio.getNumChannels(); ++channel)
    {
        const auto* samples = audio.getReadPointer (channel);

        for (auto i = start; i < end; ++i)
        {
            sum += (double) samples[i] * (double) samples[i];
            ++count;
        }
    }

    return std::sqrt (sum / (double) std::max (1, count));
}

void testCapture (sp::Engine& engine, const juce::File& root)
{
    std::cout << "\nB. Capture\n";
    engine.getCapture().setRecordAudio (true);
    engine.setPreset (sp::Preset::grand);
    engine.setReverb (0.0f);
    engine.setVolume (1.0f);

    std::vector<Scheduled> events;
    events.push_back (noteOn (0, 60, 100));
    events.push_back (noteOn (frames (0.6), 64, 100));
    events.push_back (noteOn (frames (1.1), 67, 100));
    events.push_back (noteOff (frames (2.0), 60));
    events.push_back (noteOff (frames (2.0), 64));
    events.push_back (noteOff (frames (2.0), 67));
    events.push_back (noteOn (frames (27.0), 62, 100));
    events.push_back (noteOff (frames (28.0), 62));
    render (engine, frames (43.0), events, nullptr);
    engine.getCapture().finishTake();

    auto takes = engine.getCapture().takeNewTakes();
    auto countMessage = "capture returns 2 takes (got " + juce::String ((int) takes.size()) + ")";

    if (engine.getCapture().hasWriteError())
        countMessage += " (capture write error)";

    check ((int) takes.size() == 2, countMessage);

    double wavSum = 0.0;

    for (int i = 0; i < (int) takes.size() && i < 2; ++i)
    {
        const auto& take = takes[(size_t) i];
        const auto label = "take " + juce::String (i + 1);
        check (take->wav.existsAsFile(), label + " WAV exists (" + take->wav.getFullPathName() + ")");
        check (take->mid.existsAsFile(), label + " MID exists");
        check (! take->live.load(), label + " is not live");

        {
            const juce::ScopedLock lock (take->peaks->lock);
            check (! take->peaks->values.empty(), label + " peaks are non-empty");
        }

        const auto wav = readWav (take->wav);
        check (wav.ok && wav.sampleRate == kRate && wav.channels == 2 && wav.bits == 24,
               label + " WAV is 48000 Hz, stereo, 24-bit (got " + juce::String (wav.sampleRate, 0) + " Hz, "
                   + juce::String (wav.channels) + " ch, " + juce::String (wav.bits) + " bit)");

        const auto wavSeconds = wav.ok && wav.sampleRate > 0.0 ? (double) wav.length / wav.sampleRate : -1.0;
        wavSum += std::max (0.0, wavSeconds);
        check (wav.ok && std::abs (wavSeconds - take->seconds.load()) <= 0.01,
               label + " WAV length matches take seconds (wav " + secs (wavSeconds)
                   + ", take " + secs (take->seconds.load()) + ")");

        const auto peak = wav.ok ? bufferPeak (wav.audio) : 0.0f;
        check (peak > 0.01f, label + " peak is above 0.01 (got " + juce::String (ampToDb (peak), 1) + " dBFS)");

        const auto notes = countNoteOns (take->mid, nullptr);
        const auto expectedNotes = i == 0 ? 3 : 1;
        check (notes == expectedNotes,
               label + " MIDI has " + juce::String (expectedNotes) + " note-ons (got " + juce::String (notes) + ")");
    }

    if (takes.size() >= 2)
    {
        check (takes[0]->seconds.load() < 15.0,
               "first take is well below the 27 s rendered before the next note (got "
                   + secs (takes[0]->seconds.load()) + ")");

        const auto second = readWav (takes[1]->wav);
        const auto firstSecond = std::min (second.audio.getNumSamples(), (int) frames (1.0));
        const auto opening = second.ok ? second.audio.getMagnitude (0, std::max (1, firstSecond)) : 0.0f;
        check (opening > 0.01f,
               "second take's first second is non-silent (peak " + juce::String (ampToDb (opening), 1) + " dBFS)");
    }
    else
    {
        check (false, "first take is well below the time rendered");
        check (false, "second take's first second is non-silent");
    }

    check (wavSum < 30.0, "sum of WAV lengths is under 30 s (got " + secs (wavSum) + ")");

    auto loaded = sp::takeFiles::loadRecent (root, 10);
    check ((int) loaded.size() == 2,
           "loadRecent returns those 2 takes (got " + juce::String ((int) loaded.size()) + ")");

    if (loaded.size() == 2 && takes.size() >= 2)
    {
        check (takes[0]->wav.getFileName() != takes[1]->wav.getFileName(),
               "takes written in the same second have different names ("
                   + takes[0]->wav.getFileName() + ", " + takes[1]->wav.getFileName() + ")");

        juce::StringArray got, expect;

        for (const auto& take : loaded)
            got.add (take->wav.getFullPathName());

        expect.add (takes[0]->wav.getFullPathName());
        expect.add (takes[1]->wav.getFullPathName());
        got.sort (true);
        expect.sort (true);
        check (got == expect, "loadRecent finds the recorded take files");

        const auto firstTime = loaded[0]->wav.getLastModificationTime();
        const auto secondTime = loaded[1]->wav.getLastModificationTime();

        if (firstTime == secondTime)
            std::cout << "loadRecent modification times tie; compared as a set\n";
        else
            check (firstTime > secondTime, "loadRecent is newest first");

        for (const auto& item : loaded)
        {
            sp::TakePtr match;

            for (const auto& original : takes)
                if (original->wav == item->wav)
                    match = original;

            check (match != nullptr && item->notes.load() == match->notes.load() && item->notes.load() > 0,
                   item->wav.getFileName() + " notes are filled (got " + juce::String (item->notes.load()) + ")");
            check (match != nullptr && item->seconds.load() > 0.0
                       && std::abs (item->seconds.load() - match->seconds.load()) <= 0.02,
                   item->wav.getFileName() + " seconds are filled (got " + secs (item->seconds.load()) + ")");

            sp::takeFiles::loadDisplayData (*item);
            check (! item->peaks->values.empty(), item->wav.getFileName() + " loadDisplayData reads its waveform");
        }
    }

    if (! takes.empty())
    {
        const auto clips = root.getChildFile ("clips");
        const auto clip = sp::takeFiles::exportClip (*takes[0], 0.5, 1.5, clips);
        const auto clipWav = readWav (clip.wav);
        const auto clipSeconds = clipWav.ok && clipWav.sampleRate > 0.0
                                   ? (double) clipWav.length / clipWav.sampleRate : -1.0;
        check (clipWav.ok && std::abs (clipSeconds - 1.0) <= 0.001,
               "exported clip WAV is 1.0 s (got " + secs (clipSeconds) + ")");
        check (clip.mid.existsAsFile(), "exported clip MID exists");

        std::vector<double> times;
        const auto notes = countNoteOns (clip.mid, &times);
        auto inside = notes > 0;

        for (const auto time : times)
            if (time < -0.001 || time >= 1.001)
                inside = false;

        check (inside,
               "clip note-ons are inside the exported range (count " + juce::String (notes) + ")");

        if (clipWav.ok && clipWav.audio.getNumSamples() > 1)
        {
            float first = 0.0f, last = 0.0f;

            for (int channel = 0; channel < clipWav.audio.getNumChannels(); ++channel)
            {
                first = std::max (first, std::abs (clipWav.audio.getSample (channel, 0)));
                last = std::max (last, std::abs (clipWav.audio.getSample (channel, clipWav.audio.getNumSamples() - 1)));
            }

            // The fade's last step leaves about 1% of the signal, which is well under a click.
            check (first < 1.0e-3f, "clip first sample is about zero (abs " + juce::String (first, 8) + ")");
            check (last < 1.0e-3f, "clip last sample is about zero (abs " + juce::String (last, 8) + ")");
        }
        else
        {
            check (false, "clip first sample is about zero");
            check (false, "clip last sample is about zero");
        }

        sp::takeFiles::pruneOldest (root, 1);
        auto leftover = 0;

        for (const auto& day : root.findChildFiles (juce::File::findDirectories, false, "????-??-??"))
        {
            leftover += day.findChildFiles (juce::File::findFiles, false, "take-*.wav").size();
            leftover += day.findChildFiles (juce::File::findFiles, false, "take-*.mid").size();
        }

        check (leftover == 0, "pruneOldest deletes take WAV and MID files (left " + juce::String (leftover) + ")");
        check (clip.wav.existsAsFile() && clip.mid.existsAsFile(), "pruneOldest leaves the clip alone");
    }
}

//==============================================================================
double midiFileSeconds (const juce::File& file)
{
    juce::FileInputStream stream (file);
    juce::MidiFile midi;

    if (! stream.openedOk() || ! midi.readFrom (stream))
        return -1.0;

    midi.convertTimestampTicksToSeconds();
    return midi.getLastTimestamp();
}

int countFiles (const juce::File& root, const juce::String& pattern)
{
    auto count = 0;

    for (const auto& day : root.findChildFiles (juce::File::findDirectories, false, "????-??-??"))
        count += day.findChildFiles (juce::File::findFiles, false, pattern).size();

    return count;
}

void testMidiCapture (sp::Engine& engine, const juce::File& root)
{
    std::cout << "\nB2. MIDI takes\n";
    auto& capture = engine.getCapture();
    capture.setRecordAudio (false);
    engine.setPreset (sp::Preset::grand);

    std::vector<Scheduled> events;
    events.push_back (control (frames (1.0), 64, 127));
    events.push_back (noteOn (frames (1.0), 60, 100));
    events.push_back (noteOn (frames (2.0), 64, 64));
    events.push_back (control (frames (2.5), 64, 0));
    events.push_back (noteOff (frames (3.0), 60));
    events.push_back (noteOff (frames (3.0), 64));
    events.push_back (noteOn (frames (10.0), 62, 100));
    events.push_back (noteOff (frames (10.5), 62));
    render (engine, frames (16.0), events, nullptr);
    capture.finishTake();

    const auto takes = capture.takeNewTakes();
    check ((int) takes.size() == 2, "MIDI capture returns 2 takes (got " + juce::String ((int) takes.size()) + ")");
    check (! capture.hasWriteError(), "MIDI capture has no write error");
    check (countFiles (root, "take-*.wav") == 0, "no WAVs are written with audio off (got " + juce::String (countFiles (root, "take-*.wav")) + ")");
    check (countFiles (root, "*_temp*") == 0, "no temporary files are left behind");

    if (takes.size() != 2)
        return;

    const auto& first = *takes[0];
    check (! first.hasAudio() && first.file() == first.mid, "a MIDI take plays from its MIDI file");
    check (first.mid.existsAsFile(), "the MIDI file exists");
    check (std::abs (first.seconds.load() - 2.25) < 0.02, "the take lasts until 0.25 s after the last key (got " + secs (first.seconds.load()) + ")");
    check (std::abs (midiFileSeconds (first.mid) - first.seconds.load()) < 0.02,
           "the MIDI file keeps that length (got " + secs (midiFileSeconds (first.mid)) + ")");
    check (first.notes.load() == 2, "the take counts 2 notes (got " + juce::String (first.notes.load()) + ")");

    {
        const juce::ScopedLock lock (first.roll.lock);
        const auto& notes = first.roll.notes;
        check (notes.size() == 2, "the live roll has 2 notes (got " + juce::String ((int) notes.size()) + ")");

        if (notes.size() == 2)
        {
            check (notes[0].note == 60 && std::abs (notes[0].startSeconds) < 0.001 && std::abs (notes[0].endSeconds - 2.0) < 0.01,
                   "the first roll note is 60 from 0 to 2 s (ends " + secs (notes[0].endSeconds) + ")");
            check (std::abs (notes[1].velocity - 64.0f / 127.0f) < 0.01f,
                   "the roll keeps velocity (got " + juce::String (notes[1].velocity, 3) + ")");
        }
    }

    const auto loaded = sp::takeFiles::loadRecent (root, 10);
    check ((int) loaded.size() == 2, "loadRecent finds MIDI-only takes (got " + juce::String ((int) loaded.size()) + ")");

    for (const auto& item : loaded)
    {
        check (! item->hasAudio(), item->mid.getFileName() + " has no WAV");

        const auto& original = item->mid == takes[0]->mid ? takes[0] : takes[1];
        check (std::abs (item->seconds.load() - original->seconds.load()) < 0.02,
               item->mid.getFileName() + " keeps its length when reloaded (got " + secs (item->seconds.load()) + ", wanted "
                   + secs (original->seconds.load()) + ")");
        check (item->notes.load() == original->notes.load(), item->mid.getFileName() + " keeps its note count");

        sp::takeFiles::loadDisplayData (*item);
        const juce::ScopedLock lock (item->roll.lock);
        check ((int) item->roll.notes.size() == original->notes.load(), item->mid.getFileName() + " loads its roll from disk");

        for (const auto& note : item->roll.notes)
            check (note.endSeconds > note.startSeconds, item->mid.getFileName() + " roll note has an end");
    }

    // A range inside a held note, with the pedal down.
    {
        const auto range = sp::takeFiles::readMidiRange (first.mid, 0.5, 1.2);
        auto pedalAtZero = false, noteAtZero = false, noteEnds = false, pedalUp = false;

        for (const auto* event : range)
        {
            const auto& message = event->message;

            if (message.isController() && message.getControllerNumber() == 64)
            {
                if (message.getControllerValue() > 0 && message.getTimeStamp() == 0.0)
                    pedalAtZero = true;

                if (message.getControllerValue() == 0 && std::abs (message.getTimeStamp() - 0.7) < 0.001)
                    pedalUp = true;
            }

            if (message.isNoteOn() && message.getNoteNumber() == 60 && message.getTimeStamp() == 0.0)
                noteAtZero = true;

            if (message.isNoteOff() && message.getNoteNumber() == 60 && std::abs (message.getTimeStamp() - 0.7) < 0.001)
                noteEnds = true;
        }

        check (pedalAtZero, "a range restores the pedal at its start");
        check (noteAtZero, "a range restores a sounding note at its start");
        check (noteEnds, "a range cuts that note at its end");
        check (pedalUp, "a range lets go of the pedal at its end");
    }

    const auto clips = root.getChildFile ("clips");
    const auto clip = sp::takeFiles::exportClip (first, 0.5, 1.5, clips);
    check (clip.wav == juce::File() && clip.mid.existsAsFile(), "a MIDI take exports only a MIDI clip");
    check (std::abs (midiFileSeconds (clip.mid) - 1.0) < 0.01, "the clip is 1 s long (got " + secs (midiFileSeconds (clip.mid)) + ")");
    check (countNoteOns (clip.mid, nullptr) == 2, "the clip has 2 notes (got " + juce::String (countNoteOns (clip.mid, nullptr)) + ")");

    const auto second = sp::takeFiles::exportClip (first, 0.5, 1.5, clips);
    check (second.mid != clip.mid && second.mid.existsAsFile(), "a second clip gets its own name");

    // A checkpoint is on disk while the take is still going.
    {
        std::vector<Scheduled> playing;
        playing.push_back (noteOn (0, 60, 100));
        playing.push_back (noteOn (frames (6.0), 64, 100));
        render (engine, frames (7.0), playing, nullptr);

        const auto live = capture.takeNewTakes();
        check (live.size() == 1 && live[0]->live.load(), "a take is in progress");

        if (live.size() == 1)
        {
            check (live[0]->mid.existsAsFile(), "its MIDI is on disk within a few seconds");
            check (countNoteOns (live[0]->mid, nullptr) >= 1, "and that file can be read");
            check (live[0]->seconds.load() > 6.5, "its length grows while playing (got " + secs (live[0]->seconds.load()) + ")");
            const juce::ScopedLock lock (live[0]->roll.lock);
            check (live[0]->roll.notes.size() == 2 && live[0]->roll.notes[0].endSeconds < 0.0,
                   "its roll has both notes, still open");
        }

        std::vector<Scheduled> release;
        release.push_back (noteOff (0, 60));
        release.push_back (noteOff (0, 64));
        render (engine, frames (0.1), release, nullptr);
        capture.finishTake();

        if (live.size() == 1)
            check (countNoteOns (live[0]->mid, nullptr) == 2, "the finished file has both notes");
    }

    check (countFiles (root, "*_temp*") == 0, "checkpoints leave no temporary files");

    // A note shorter than a tick still has a length when it's read back.
    {
        std::vector<Scheduled> tiny;
        tiny.push_back (noteOn (0, 72, 100));
        tiny.push_back (noteOff (0, 72));
        tiny.push_back (noteOn (frames (1.0), 74, 100));
        tiny.push_back (noteOff (frames (1.5), 74));
        render (engine, frames (2.0), tiny, nullptr);
        capture.finishTake();

        const auto recorded = capture.takeNewTakes();
        check (recorded.size() == 1, "a very short note is recorded");

        if (recorded.size() == 1)
        {
            juce::FileInputStream stream (recorded[0]->mid);
            juce::MidiFile file;
            check (stream.openedOk() && file.readFrom (stream), "that file can be read");

            file.convertTimestampTicksToSeconds();
            juce::MidiMessageSequence all;

            for (int t = 0; t < file.getNumTracks(); ++t)
                all.addSequence (*file.getTrack (t), 0.0);

            all.updateMatchedPairs();
            auto shortEnough = false;

            for (const auto* event : all)
                if (event->message.isNoteOn() && event->message.getNoteNumber() == 72 && event->noteOffObject != nullptr)
                    shortEnough = event->noteOffObject->message.getTimeStamp() - event->message.getTimeStamp() < 0.01;

            check (shortEnough, "it isn't held to the end of the take when read back");
        }
    }

    // Audio on again: one take gives one row, with both files.
    capture.setRecordAudio (true);
    {
        std::vector<Scheduled> playing;
        playing.push_back (noteOn (0, 67, 100));
        playing.push_back (noteOff (frames (0.5), 67));
        render (engine, frames (1.0), playing, nullptr);
        capture.finishTake();
    }
    const auto withAudio = capture.takeNewTakes();
    check (withAudio.size() == 1 && withAudio[0]->hasAudio() && withAudio[0]->wav.existsAsFile() && withAudio[0]->mid.existsAsFile(),
           "turning audio on writes both files");

    const auto beforePrune = sp::takeFiles::loadRecent (root, 100);
    check (beforePrune.size() == 5, "a take with both files is listed once (got " + juce::String ((int) beforePrune.size()) + " takes)");

    sp::takeFiles::pruneOldest (root, 1);
    check (countFiles (root, "take-*") == 0, "pruneOldest deletes MIDI-only takes too (left " + juce::String (countFiles (root, "take-*")) + ")");
    check (clip.mid.existsAsFile(), "pruneOldest leaves MIDI clips alone");
    capture.setRecordAudio (false);
}

void testPreview (sp::Engine& engine)
{
    std::cout << "\nB3. Preview\n";
    auto& capture = engine.getCapture();
    engine.setPreset (sp::Preset::grand);
    engine.setReverb (0.0f);
    engine.setVolume (1.0f);
    capture.setRecordAudio (true);

    // Something to play back.
    std::vector<Scheduled> played;
    played.push_back (noteOn (0, 60, 110));
    played.push_back (noteOn (frames (0.5), 67, 110));
    played.push_back (noteOff (frames (1.5), 60));
    played.push_back (noteOff (frames (1.5), 67));
    render (engine, frames (6.5), played, nullptr);
    capture.finishTake();

    const auto takes = capture.takeNewTakes();
    check (takes.size() == 1, "a take to preview exists");

    if (takes.size() != 1)
        return;

    const auto& take = *takes[0];
    const auto length = take.seconds.load();
    std::vector<Scheduled> none;

    // MIDI through the current sound.
    {
        engine.playPreview (take.mid, 0.0, length);
        check (engine.isPreviewing(), "a MIDI preview is playing");
        check (engine.getPreviewFile() == take.mid, "it reports its file");

        juce::AudioBuffer<float> audio;
        render (engine, frames (0.5), none, &audio);
        check (ampToDb (bufferPeak (audio)) > -40.0, "a MIDI preview makes sound (peak " + juce::String (ampToDb (bufferPeak (audio)), 1) + " dBFS)");
        check (std::abs (engine.getPreviewPosition() - 0.5) < 0.02, "its position advances (got " + secs (engine.getPreviewPosition()) + ")");

        render (engine, frames (length), none, &audio);
        check (! engine.isPreviewing(), "a MIDI preview stops at its end");
        check (capture.takeNewTakes().empty() && ! capture.isRecording(), "a MIDI preview is not recorded");

        render (engine, frames (3.0), none, &audio);
        check (ampToDb (rangeRms (audio, frames (2.5), frames (3.0))) < -60.0,
               "no notes are left hanging after the end (" + juce::String (ampToDb (rangeRms (audio, frames (2.5), frames (3.0))), 1) + " dB)");
    }

    // Stopping it.
    {
        engine.playPreview (take.mid, 0.0, length);
        juce::AudioBuffer<float> audio;
        render (engine, frames (0.3), none, &audio);
        engine.stopPreview();
        check (! engine.isPreviewing(), "stopPreview stops a MIDI preview");
        render (engine, frames (2.5), none, &audio);
        check (ampToDb (rangeRms (audio, frames (2.0), frames (2.5))) < -60.0,
               "stopping a MIDI preview silences its notes (" + juce::String (ampToDb (rangeRms (audio, frames (2.0), frames (2.5))), 1) + " dB)");
    }

    // Playing a key takes over.
    {
        capture.setRecordAudio (false);
        engine.playPreview (take.mid, 0.0, length);
        render (engine, frames (0.1), none, nullptr);

        std::vector<Scheduled> live;
        live.push_back (noteOn (frames (0.1), 72, 100));
        live.push_back (noteOff (frames (0.4), 72));
        render (engine, frames (0.5), live, nullptr);
        check (! engine.isPreviewing(), "a live note stops a MIDI preview");
        capture.finishTake();

        const auto recorded = capture.takeNewTakes();
        check (recorded.size() == 1, "that live note starts a take");

        if (recorded.size() == 1)
        {
            check (countNoteOns (recorded[0]->mid, nullptr) == 1,
                   "only the live note is recorded (got " + juce::String (countNoteOns (recorded[0]->mid, nullptr)) + ")");
            recorded[0]->mid.deleteFile();
        }

        render (engine, frames (2.0), none, nullptr);
    }

    // A key held through a preview keeps sounding after the preview ends.
    {
        std::vector<Scheduled> hold;
        hold.push_back (noteOn (0, 48, 100));
        render (engine, frames (0.1), hold, nullptr);

        engine.playPreview (take.mid, 0.0, 0.5);
        juce::AudioBuffer<float> audio;
        render (engine, frames (1.0), none, &audio);
        check (! engine.isPreviewing(), "a short MIDI preview ended");

        const auto level = ampToDb (rangeRms (audio, frames (0.8), frames (1.0)));
        check (level > -50.0, "a key held through a preview keeps sounding (" + juce::String (level, 1) + " dB)");

        std::vector<Scheduled> letGo;
        letGo.push_back (noteOff (0, 48));
        render (engine, frames (2.0), letGo, nullptr);
        capture.finishTake();

        for (const auto& held : capture.takeNewTakes())
            held->mid.deleteFile();
    }

    // The WAV path.
    {
        engine.playPreview (take.wav, 0.0, 0.5);
        check (engine.isPreviewing(), "an audio preview is playing");

        juce::AudioBuffer<float> audio;
        juce::Thread::sleep (100);
        render (engine, frames (0.4), none, &audio);
        check (ampToDb (bufferPeak (audio)) > -40.0, "an audio preview makes sound (peak " + juce::String (ampToDb (bufferPeak (audio)), 1) + " dBFS)");

        render (engine, frames (0.3), none, &audio);
        check (! engine.isPreviewing(), "an audio preview stops at the end of its range");

        engine.stopPreview();
        check (take.wav.deleteFile(), "the WAV can be deleted after its preview stops");
        take.mid.deleteFile();
    }
}

//==============================================================================
void renderPresetChord (sp::Engine& engine, sp::Preset preset, juce::AudioBuffer<float>& audio)
{
    engine.setPreset (preset);
    engine.setReverb (0.0f);
    engine.setVolume (1.0f);
    engine.prepare (kRate, 256, false);

    std::vector<Scheduled> events;
    events.push_back (noteOn (0, 60, 110));
    events.push_back (noteOn (0, 64, 110));
    events.push_back (noteOn (0, 67, 110));
    events.push_back (noteOff (frames (2.0), 60));
    events.push_back (noteOff (frames (2.0), 64));
    events.push_back (noteOff (frames (2.0), 67));
    render (engine, frames (5.0), events, &audio);
}

float renderSinglePeak (sp::Engine& engine, sp::Preset preset, int velocity)
{
    engine.setPreset (preset);
    engine.setReverb (0.0f);
    engine.setVolume (1.0f);
    engine.prepare (kRate, 256, false);

    std::vector<Scheduled> events;
    events.push_back (noteOn (0, 60, velocity));
    events.push_back (noteOff (frames (1.0), 60));

    juce::AudioBuffer<float> audio;
    render (engine, frames (1.0), events, &audio);
    return bufferPeak (audio);
}

double estimateCents (const juce::AudioBuffer<float>& audio, int note, double& measuredHz)
{
    const auto start = (int) frames (0.2);
    const auto length = (int) frames (0.3);
    std::vector<float> mono ((size_t) length, 0.0f);

    for (int i = 0; i < length; ++i)
    {
        double sum = 0.0;

        for (int channel = 0; channel < audio.getNumChannels(); ++channel)
            sum += audio.getSample (channel, start + i);

        mono[(size_t) i] = (float) (sum / (double) std::max (1, audio.getNumChannels()));
    }

    const auto expectedHz = 440.0 * std::pow (2.0, (note - 69) / 12.0);
    const auto period = kRate / expectedHz;
    const auto lagMin = std::max (2, (int) std::floor (period * 0.95));
    const auto lagMax = std::max (lagMin, (int) std::ceil (period * 1.05));

    const auto correlate = [&] (int lag) -> double
    {
        const auto count = length - lag;

        if (count <= 8)
            return 0.0;

        double dot = 0.0, energy0 = 0.0, energy1 = 0.0;

        for (int i = 0; i < count; ++i)
        {
            const auto a = (double) mono[(size_t) i];
            const auto b = (double) mono[(size_t) (i + lag)];
            dot += a * b;
            energy0 += a * a;
            energy1 += b * b;
        }

        const auto denominator = std::sqrt (energy0 * energy1);
        return denominator > 0.0 ? dot / denominator : 0.0;
    };

    auto bestLag = lagMin;
    auto best = -2.0;

    for (int lag = lagMin; lag <= lagMax && lag < length - 8; ++lag)
    {
        const auto value = correlate (lag);

        if (value > best)
        {
            best = value;
            bestLag = lag;
        }
    }

    const auto left = correlate (std::max (1, bestLag - 1));
    const auto middle = best;
    const auto right = correlate (bestLag + 1);
    const auto denominator = left - 2.0 * middle + right;
    const auto delta = std::abs (denominator) > 1.0e-12 ? 0.5 * (left - right) / denominator : 0.0;
    const auto refined = std::max (1.0, (double) bestLag + delta);
    measuredHz = kRate / refined;
    return 1200.0 * std::log2 (measuredHz / expectedHz);
}

void checkPitch (sp::Engine& engine, sp::Preset preset, int note, const juce::String& label)
{
    engine.setPreset (preset);
    engine.setReverb (0.0f);
    engine.setVolume (1.0f);
    engine.prepare (kRate, 256, false);

    std::vector<Scheduled> events;
    events.push_back (noteOn (0, note, 80));

    juce::AudioBuffer<float> audio;
    render (engine, frames (0.5), events, &audio);

    double measured = 0.0;
    const auto cents = estimateCents (audio, note, measured);
    check (std::abs (cents) <= 12.0,
           label + " note " + juce::String (note) + " is within 12 cents (got " + juce::String (cents, 2)
               + " cents, " + juce::String (measured, 2) + " Hz)");
}

void testSound (sp::Engine& engine, const juce::File& outDir)
{
    std::cout << "\nC. Sound\n";

    for (int index = 0; index < (int) sp::Preset::count; ++index)
    {
        const auto preset = (sp::Preset) index;
        const auto name = juce::String (sp::presetName (preset));
        juce::AudioBuffer<float> audio;
        renderPresetChord (engine, preset, audio);

        const auto file = outDir.getChildFile (name + ".wav");
        check (writeWav (file, audio), name + " WAV written (" + file.getFullPathName() + ")");

        const auto peak = bufferPeak (audio);
        const auto rms = bufferRms (audio);
        std::cout << name << " chord peak " << juce::String (ampToDb (peak), 1)
                  << " dBFS, RMS " << juce::String (ampToDb (rms), 1) << " dBFS\n";

        check (bufferIsFinite (audio), name + " has no NaN or infinite samples");
        check (peak >= dbToAmp (-30.0) && peak < 1.0f,
               name + " peak is in -30..0 dBFS and below full scale (got " + juce::String (ampToDb (peak), 1) + " dBFS)");
    }

    for (int index = 0; index < (int) sp::Preset::count; ++index)
    {
        const auto preset = (sp::Preset) index;
        const auto name = juce::String (sp::presetName (preset));
        const auto quiet = renderSinglePeak (engine, preset, 30);
        const auto loud = renderSinglePeak (engine, preset, 120);
        const auto ratio = (double) loud / std::max ((double) quiet, 1.0e-12);
        const auto difference = ampToDb (loud) - ampToDb (quiet);
        std::cout << name << " velocity 30->120 peak ratio " << juce::String (ratio, 2)
                  << " (" << juce::String (difference, 1) << " dB)\n";

        if (preset != sp::Preset::organ)
            check (difference > 3.0,
                   name + " velocity 120 is more than 3 dB above velocity 30 (got "
                       + juce::String (difference, 1) + " dB)");
    }

    const int tunedNotes[] = { 33, 45, 57, 69, 81, 93, 70 };

    for (const auto note : tunedNotes)
        checkPitch (engine, sp::Preset::grand, note, note == 70 ? "Grand shifted" : "Grand");

    checkPitch (engine, sp::Preset::electric, 69, "Electric");
    checkPitch (engine, sp::Preset::organ, 69, "Organ");

    engine.setPreset (sp::Preset::grand);
    engine.setVolume (1.0f);

    juce::AudioBuffer<float> pedalled, released;
    {
        engine.setReverb (0.0f);
        engine.prepare (kRate, 256, false);
        std::vector<Scheduled> events;
        events.push_back (control (0, 64, 127));
        events.push_back (noteOn (0, 60, 100));
        events.push_back (noteOff (frames (0.2), 60));
        render (engine, frames (1.2), events, &pedalled);
    }
    {
        engine.setReverb (0.0f);
        engine.prepare (kRate, 256, false);
        std::vector<Scheduled> events;
        events.push_back (noteOn (0, 60, 100));
        events.push_back (noteOff (frames (0.2), 60));
        render (engine, frames (1.2), events, &released);
    }

    const auto early = rangeRms (pedalled, frames (0.3), frames (0.5));
    const auto late = rangeRms (pedalled, frames (1.0), frames (1.2));
    const auto dryLate = rangeRms (released, frames (1.0), frames (1.2));
    const auto pedalChange = ampToDb (late) - ampToDb (early);
    std::cout << "Sustain RMS early " << juce::String (ampToDb (early), 1)
              << " dBFS, late " << juce::String (ampToDb (late), 1)
              << " dBFS, no pedal late " << juce::String (ampToDb (dryLate), 1) << " dBFS\n";
    // The source sample itself falls 16.8 dB over this range, so this only allows for that.
    check (std::abs (pedalChange) <= 20.0,
           "held pedal lets the note decay naturally from 0.3 s to 1.1 s (change "
               + juce::String (pedalChange, 1) + " dB)");
    check (ampToDb (dryLate) <= ampToDb (late) - 20.0,
           "without the pedal the later RMS is at least 20 dB lower (difference "
               + juce::String (ampToDb (late) - ampToDb (dryLate), 1) + " dB)");

    engine.setPreset (sp::Preset::grand);
    engine.setReverb (0.0f);
    engine.setVolume (1.0f);
    engine.prepare (kRate, 256, false);

    std::vector<Scheduled> flurry;

    for (int i = 0; i < 120; ++i)
        flurry.push_back (noteOn (i, 21 + (i % 88), 100));

    const auto offAt = (int64_t) 256;
    flurry.push_back (control (offAt, 123, 0));

    juce::AudioBuffer<float> hang;
    render (engine, offAt + frames (3.0), flurry, &hang);

    constexpr float quiet = 3.1622776e-4f; // -70 dBFS
    int64_t lastLoud = -1;

    for (int channel = 0; channel < hang.getNumChannels(); ++channel)
    {
        const auto* samples = hang.getReadPointer (channel);

        for (auto i = offAt; i < hang.getNumSamples(); ++i)
            if (std::abs (samples[i]) >= quiet)
                lastLoud = std::max (lastLoud, i);
    }

    const auto fellAt = lastLoud < offAt ? 0.0 : (double) (lastLoud - offAt + 1) / kRate;
    const auto endIsQuiet = lastLoud < hang.getNumSamples() - (int) frames (0.05);
    std::cout << "All-notes-off level falls below -70 dBFS at " << juce::String (fellAt, 3) << " s\n";
    check (endIsQuiet && fellAt <= 3.0,
           "CC123 drops 120 notes below -70 dBFS within 3 s (fell at " + secs (fellAt) + ")");

    engine.prepare (kRate, 256, false);
    std::vector<Scheduled> chord;

    for (int note = 36; note < 96; ++note)
        chord.push_back (noteOn (0, note, 90));

    render (engine, 256, chord, nullptr);

    double renderMs = 0.0;
    const auto timedFrames = frames (10.0);
    juce::AudioBuffer<float> block (2, 256);

    for (int64_t cursor = 0; cursor < timedFrames;)
    {
        const auto count = (int) std::min<int64_t> (256, timedFrames - cursor);
        juce::MidiBuffer midi;
        block.clear();
        float* outputs[] = { block.getWritePointer (0), block.getWritePointer (1) };
        const auto started = juce::Time::getMillisecondCounterHiRes();
        engine.renderBlock (outputs, 2, count, midi);
        renderMs += juce::Time::getMillisecondCounterHiRes() - started;
        engine.getCapture().drainOnce();
        cursor += count;
    }

    const auto percent = renderMs / 10.0 / 10.0;
    std::cout << "60 held notes render at " << juce::String (percent, 1) << "% of real time\n";
    check (percent < 50.0,
           "10 s with 60 held notes renders in under 50% of real time (got " + juce::String (percent, 1) + "%)");

    const auto tailEnergy = [] (sp::Engine& engineToUse, float reverbAmount)
    {
        engineToUse.setPreset (sp::Preset::grand);
        engineToUse.setVolume (1.0f);
        engineToUse.setReverb (reverbAmount);
        engineToUse.prepare (kRate, 256, false);

        std::vector<Scheduled> events;
        events.push_back (noteOn (0, 60, 100));
        events.push_back (noteOff (frames (0.15), 60));

        juce::AudioBuffer<float> audio;
        render (engineToUse, frames (1.0), events, &audio);
        const auto rms = rangeRms (audio, frames (0.65), frames (0.85));
        return rms * rms;
    };

    const auto dryEnergy = tailEnergy (engine, 0.0f);
    const auto wetEnergy = tailEnergy (engine, 0.5f);
    std::cout << "Reverb tail energy dry " << juce::String (ampToDb (std::sqrt (dryEnergy)), 1)
              << " dBFS, reverb 0.5 " << juce::String (ampToDb (std::sqrt (wetEnergy)), 1) << " dBFS\n";
    check (wetEnergy > dryEnergy, "reverb 0.5 has more energy 0.5 s after a staccato release than reverb 0");

    // Delay echo energy test
    engine.setReverb ({ false, 0.0f, 0.62f, 0.55f });
    engine.setChorus ({ false, 0.0f, 0.8f, 0.45f });
    engine.setDelay ({ true, 0.6f, 250.0f, 0.5f });
    engine.setPreset (sp::Preset::electric);
    engine.setVolume (1.0f);
    engine.prepare (kRate, 256, false);

    std::vector<Scheduled> staccato;
    staccato.push_back (noteOn (0, 60, 100));
    staccato.push_back (noteOff (frames (0.05), 60));

    juce::AudioBuffer<float> delayAudio;
    render (engine, frames (0.8), staccato, &delayAudio);
    const auto echoRms = rangeRms (delayAudio, frames (0.50), frames (0.70));
    check (bufferIsFinite (delayAudio), "delay output has no NaN or infinite samples");
    check (echoRms > 0.001f, "delay produces audible echo 0.5 s after staccato note (RMS " + juce::String (ampToDb (echoRms), 1) + " dBFS)");

    // Chorus modulation test
    engine.setDelay ({ false, 0.0f, 320.0f, 0.35f });
    engine.setChorus ({ true, 0.6f, 1.5f, 0.7f });
    engine.prepare (kRate, 256, false);

    juce::AudioBuffer<float> chorusAudio;
    std::vector<Scheduled> held;
    held.push_back (noteOn (0, 60, 100));
    held.push_back (noteOff (frames (0.4), 60));
    render (engine, frames (0.5), held, &chorusAudio);
    check (bufferIsFinite (chorusAudio), "chorus output has no NaN or infinite samples");
    check (bufferPeak (chorusAudio) > 0.01f, "chorus produces non-silent output");
    engine.setChorus ({ false, 0.35f, 0.8f, 0.45f });

    // Expression pedal (CC 11) test
    engine.setReverb (0.0f);
    engine.setPreset (sp::Preset::organ);
    engine.setVolume (1.0f);
    engine.prepare (kRate, 256, false);

    std::vector<Scheduled> exprEvents;
    exprEvents.push_back ({ 0, juce::MidiMessage::controllerEvent (1, 11, 127) });
    exprEvents.push_back (noteOn (0, 69, 100));
    exprEvents.push_back ({ frames (0.3), juce::MidiMessage::controllerEvent (1, 11, 20) });
    exprEvents.push_back (noteOff (frames (0.65), 69));

    juce::AudioBuffer<float> exprAudio;
    render (engine, frames (0.7), exprEvents, &exprAudio);
    const auto loudRms = rangeRms (exprAudio, frames (0.10), frames (0.25));
    const auto softRms = rangeRms (exprAudio, frames (0.45), frames (0.60));
    check (loudRms > softRms * 4.0f, "CC11 expression pedal reduces output level when lowered");

    check (sp::Engine::monitorGainForPosition (0.0f) == 0.0f, "Monitor volume can mute");
    check (std::abs (sp::Engine::monitorGainForPosition (0.8f) - 0.8f * 0.8f * 1.6f) < 0.0001f,
           "Saved monitor positions retain their previous gain");
    check (std::abs (sp::Engine::monitorGainForPosition (sp::Engine::maxVolumePosition)
                     - 2.0f * sp::Engine::monitorGainForPosition (1.0f)) < 0.0001f,
           "Maximum monitor gain doubles the previous maximum");

    // MIDI Volume (CC 7) test
    std::vector<Scheduled> volEvents;
    volEvents.push_back ({ 0, juce::MidiMessage::controllerEvent (1, 7, 32) });
    volEvents.push_back ({ 0, juce::MidiMessage::controllerEvent (1, 11, 127) });
    volEvents.push_back (noteOn (0, 69, 100));
    volEvents.push_back (noteOff (frames (0.25), 69));

    juce::AudioBuffer<float> volAudio;
    render (engine, frames (0.3), volEvents, &volAudio);
    check (engine.getMidiVolumeRevision() > 0, "CC7 updates MIDI volume revision");
    check (std::abs (engine.getMidiVolume() - 32.0f / 127.0f) < 0.01f, "CC7 stores normalized MIDI volume");

    // Catching a release-tail note with sustain pedal
    engine.setVolume (1.0f);
    engine.setPreset (sp::Preset::organ);
    engine.prepare (kRate, 256, false);

    std::vector<Scheduled> catchEvents;
    catchEvents.push_back ({ 0, juce::MidiMessage::controllerEvent (1, 11, 127) });
    catchEvents.push_back (noteOn (0, 69, 100));
    catchEvents.push_back (noteOff (frames (0.05), 69));
    catchEvents.push_back ({ frames (0.07), juce::MidiMessage::controllerEvent (1, 64, 127) });

    juce::AudioBuffer<float> catchAudio;
    render (engine, frames (0.6), catchEvents, &catchAudio);
    const auto caughtRms = rangeRms (catchAudio, frames (0.35), frames (0.55));
    check (caughtRms > 0.002f, "pressing sustain pedal catches a ringing note in release (RMS " + juce::String (ampToDb (caughtRms), 1) + " dBFS)");
}

void testPlugin (sp::Engine& engine, const juce::File& pluginFile)
{
    std::cout << "\nD. Plugin\n";
    engine.prepare (kRate, 256, false);

    auto kind = sp::Engine::SlotKind::instrument;
    const auto error = engine.loadPlugin (pluginFile, kind);

    if (error.isNotEmpty())
    {
        check (false, "plugin loaded (" + error + ")");
        return;
    }

    check (true, "plugin loaded");
    auto* plugin = engine.getPlugin (kind);

    if (plugin == nullptr)
    {
        check (false, "loaded plugin can be queried");
        engine.removePlugin (kind);
        return;
    }

    const auto kindName = kind == sp::Engine::SlotKind::instrument ? "instrument" : "effect";
    std::cout << "Plugin " << plugin->getName()
              << " kind " << kindName
              << " inputs " << plugin->getTotalNumInputChannels()
              << " outputs " << plugin->getTotalNumOutputChannels() << "\n";

    std::vector<Scheduled> events;
    events.push_back (noteOn (0, 60, 100));
    events.push_back (noteOff (frames (1.0), 60));

    juce::AudioBuffer<float> audio;
    render (engine, frames (1.0), events, &audio);
    const auto peak = bufferPeak (audio);
    std::cout << "Plugin peak " << juce::String (ampToDb (peak), 1) << " dBFS\n";

    if (kind == sp::Engine::SlotKind::instrument)
        check (ampToDb (peak) > -80.0,
               "instrument plugin peak is above -80 dBFS (got " + juce::String (ampToDb (peak), 1) + " dBFS)");

    engine.removePlugin (kind);
}

void testRender (sp::Engine& engine, const juce::File& outDir)
{
    std::cout << "\nOffline render\n";

    // One note near the end of a one-second file, so only a wrapped tail can sound at the start.
    juce::MidiMessageSequence sequence;
    sequence.addEvent (juce::MidiMessage::tempoMetaEvent (500000), 0.0);
    sequence.addEvent (juce::MidiMessage::noteOn (1, 45, 0.8f), 0.5 * 1920.0);
    sequence.addEvent (juce::MidiMessage::noteOff (1, 45), 0.95 * 1920.0);
    sequence.addEvent (juce::MidiMessage::endOfTrack(), 1920.0);

    juce::MidiFile file;
    file.setTicksPerQuarterNote (960);
    file.addTrack (sequence);

    const auto mid = outDir.getChildFile ("render.mid");
    mid.deleteFile();

    {
        juce::FileOutputStream stream (mid);
        check (stream.openedOk() && file.writeTo (stream), "render MIDI written");
    }

    engine.setPreset (sp::Preset::grand);

    const auto render = [&] (bool loop, int64_t& length)
    {
        const auto wav = outDir.getChildFile (loop ? "render-loop.wav" : "render-once.wav");
        sp::RenderOptions options;
        options.sampleRate = kRate;
        options.loop = loop;
        options.tailSeconds = 1.0;

        const auto error = sp::renderMidiToWav (engine, mid, wav, options);
        check (error.isEmpty(), "render succeeds " + error);

        juce::WavAudioFormat format;
        std::unique_ptr<juce::AudioFormatReader> reader (format.createReaderFor (wav.createInputStream().release(), true));
        length = reader != nullptr ? reader->lengthInSamples : 0;

        juce::AudioBuffer<float> start (2, (int) (0.05 * kRate));
        start.clear();

        if (reader != nullptr)
            reader->read (&start, 0, start.getNumSamples(), 0, true, true);

        return start.getMagnitude (0, start.getNumSamples());
    };

    int64_t onceLength = 0, loopLength = 0;
    const auto onceStart = render (false, onceLength);
    const auto loopStart = render (true, loopLength);

    check (onceLength == (int64_t) (2.0 * kRate), "a single render is the file plus its tail");
    check (loopLength == (int64_t) kRate, "a loop render is exactly one cycle");
    check (onceStart < 0.0001f, "a single render starts silent");
    check (loopStart > 0.001f, "a loop render carries the tail across the join");
    check (sp::renderMidiToWav (engine, outDir.getChildFile ("missing.mid"), outDir.getChildFile ("x.wav"), {}).isNotEmpty(),
           "a missing file is reported");
}

} // namespace

int main (int argc, char** argv)
{
    juce::ScopedJuceInitialiser_GUI juceInitialiser;

    juce::String outArg, pluginArg;

    for (int i = 1; i < argc; ++i)
    {
        const juce::String arg (argv[i]);

        if (arg.startsWith ("--out="))
            outArg = arg.fromFirstOccurrenceOf ("=", false, false);
        else if (arg.startsWith ("--plugin="))
            pluginArg = arg.fromFirstOccurrenceOf ("=", false, false);
        else
            check (false, "unrecognised argument " + arg);
    }

    auto& random = juce::Random::getSystemRandom();
    const auto token = juce::String::toHexString (random.nextInt()) + juce::String::toHexString (random.nextInt());
    const auto tempRoot = juce::File::getSpecialLocation (juce::File::tempDirectory);
    const auto takesRoot = tempRoot.getChildFile ("SimplePianoTests-" + token);
    takesRoot.createDirectory();

    const auto deleteOut = outArg.isEmpty();
    const auto outDir = deleteOut ? tempRoot.getChildFile ("SimplePianoTests-" + token + "-out")
                                  : juce::File (outArg);
    outDir.createDirectory();

    std::cout << "Takes: " << takesRoot.getFullPathName() << "\n";
    std::cout << "WAV out: " << outDir.getFullPathName() << "\n";

    testTakeRecorder();

    {
        const auto started = juce::Time::getMillisecondCounterHiRes();
        sp::Engine engine (takesRoot);
        engine.prepare (kRate, 256, false);

        while (engine.getPianoLoadProgress() < 1.0f
               && juce::Time::getMillisecondCounterHiRes() - started < 20000.0)
            juce::Thread::sleep (20);

        const auto loadMs = juce::Time::getMillisecondCounterHiRes() - started;
        std::cout << "\nPiano load " << juce::String (loadMs, 0) << " ms, progress "
                  << juce::String (engine.getPianoLoadProgress() * 100.0f, 0) << "%\n";
        check (engine.getPianoLoadProgress() >= 1.0f && loadMs < 5000.0,
               "piano loaded in under 5000 ms (got " + juce::String (loadMs, 0) + " ms)");

        testCapture (engine, takesRoot);
        testMidiCapture (engine, takesRoot);
        testPreview (engine);
        testSound (engine, outDir);
        testRender (engine, outDir);

        if (pluginArg.isNotEmpty())
            testPlugin (engine, juce::File (pluginArg));
        else
            std::cout << "\nD. Plugin skipped (no --plugin)\n";
    }

    if (gFailed == 0)
    {
        if (! takesRoot.deleteRecursively())
            std::cout << "Could not delete " << takesRoot.getFullPathName() << "\n";
    }
    else
    {
        std::cout << "Left takes at " << takesRoot.getFullPathName() << "\n";
    }

    if (deleteOut && ! outDir.deleteRecursively())
        std::cout << "Could not delete " << outDir.getFullPathName() << "\n";

    std::cout << "\n" << gChecks << " checks, " << gFailed << " failed\n";
    return gFailed == 0 ? 0 : 1;
}
