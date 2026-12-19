#include "Render.h"

#include "Engine.h"

#include <algorithm>
#include <cmath>
#include <vector>

namespace sp
{

juce::String renderMidiToWav (Engine& engine, const juce::File& mid, const juce::File& wav, const RenderOptions& options)
{
    juce::MidiFile file;

    {
        juce::FileInputStream stream (mid);

        if (! stream.openedOk() || ! file.readFrom (stream))
            return "Couldn't read " + mid.getFullPathName();
    }

    file.convertTimestampTicksToSeconds();

    juce::MidiMessageSequence sequence;

    for (int track = 0; track < file.getNumTracks(); ++track)
        sequence.addSequence (*file.getTrack (track), 0.0);

    const auto rate = options.sampleRate;
    const auto cycleFrames = (int64_t) std::llround (file.getLastTimestamp() * rate);

    if (cycleFrames <= 0)
        return mid.getFileName() + " is empty";

    struct Event { int64_t frame; juce::MidiMessage message; };

    // Three times round is enough for every tail to reach the length it will always have.
    const auto cycles = options.loop ? 3 : 1;
    std::vector<Event> events;

    for (int cycle = 0; cycle < cycles; ++cycle)
        for (const auto* holder : sequence)
            if (! holder->message.isMetaEvent())
                events.push_back ({ cycle * cycleFrames + (int64_t) std::llround (holder->message.getTimeStamp() * rate),
                                    holder->message });

    // Stable, so a note-off on the join stays ahead of the next cycle's note-on.
    std::stable_sort (events.begin(), events.end(), [] (const Event& a, const Event& b) { return a.frame < b.frame; });

    const auto tailFrames = options.loop ? (int64_t) 0 : (int64_t) std::llround (juce::jmax (0.0, options.tailSeconds) * rate);
    const auto firstKept = (cycles - 1) * cycleFrames;
    const auto totalFrames = cycles * cycleFrames + tailFrames;

    constexpr int block = 256;
    engine.prepare (rate, block, false);

    const auto loadStarted = juce::Time::getMillisecondCounter();

    while (engine.getPianoLoadProgress() < 1.0f)
    {
        if (juce::Time::getMillisecondCounter() - loadStarted > 30000)
            return "The piano didn't finish loading";

        juce::Thread::sleep (10);
    }

    // Written beside the target and moved into place, so a failed render can't leave half a file.
    juce::TemporaryFile temporary (wav);
    juce::WavAudioFormat format;
    std::unique_ptr<juce::OutputStream> stream = temporary.getFile().createOutputStream();

    if (stream == nullptr)
        return "Couldn't write " + wav.getFullPathName();

    auto writer = format.createWriterFor (stream, juce::AudioFormatWriterOptions{}.withSampleRate (rate)
                                                                                .withNumChannels (2)
                                                                                .withBitsPerSample (24));

    if (writer == nullptr)
        return "Couldn't write " + wav.getFullPathName();

    juce::AudioBuffer<float> buffer (2, block);
    juce::MidiBuffer midi;
    size_t next = 0;

    for (int64_t cursor = 0; cursor < totalFrames;)
    {
        const auto count = (int) std::min<int64_t> (block, totalFrames - cursor);
        midi.clear();

        for (; next < events.size() && events[next].frame < cursor + count; ++next)
            midi.addEvent (events[next].message, (int) (events[next].frame - cursor));

        float* outputs[] = { buffer.getWritePointer (0), buffer.getWritePointer (1) };
        engine.renderBlock (outputs, 2, count, midi);

        const auto skip = (int) juce::jlimit<int64_t> (0, count, firstKept - cursor);

        if (skip < count && ! writer->writeFromAudioSampleBuffer (buffer, skip, count - skip))
            return "Couldn't write " + wav.getFullPathName();

        cursor += count;
    }

    writer.reset();

    if (! temporary.overwriteTargetFileWithTemporary())
        return "Couldn't write " + wav.getFullPathName();

    return {};
}

} // namespace sp
