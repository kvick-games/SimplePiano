#include "TakeRecorder.h"

#include <algorithm>
#include <cmath>

namespace sp
{

namespace
{
    bool isNoteOn (const MidiStamp& e) noexcept  { return e.length == 3 && (e.bytes[0] & 0xf0) == 0x90 && e.bytes[2] > 0; }
    bool isNoteOff (const MidiStamp& e) noexcept
    {
        if (e.length != 3)
            return false;

        const auto status = e.bytes[0] & 0xf0;
        return status == 0x80 || (status == 0x90 && e.bytes[2] == 0);
    }

    bool isAllNotesOff (const MidiStamp& e) noexcept
    {
        return e.length == 3 && (e.bytes[0] & 0xf0) == 0xb0 && (e.bytes[1] == 123 || e.bytes[1] == 120);
    }

    float peakOf (const float* left, const float* right, int numFrames) noexcept
    {
        float peak = 0.0f;

        for (int i = 0; i < numFrames; ++i)
            peak = std::max ({ peak, std::abs (left[i]), std::abs (right[i]) });

        return peak;
    }
}

void TakeRecorder::configure (const TakeConfig& newConfig)
{
    finish();
    config = newConfig;
}

void TakeRecorder::setGapSeconds (double seconds)
{
    config.gapSeconds = seconds;
}

void TakeRecorder::setRecordAudio (bool shouldRecordAudio)
{
    config.recordAudio = shouldRecordAudio;
}

float TakeRecorder::silenceThreshold() const noexcept
{
    // Hiss from a plugin or amp sim must not hold a take open, so the threshold rises
    // above a measured noise floor. It stays capped so quiet playing is never mistaken for it.
    const auto base = (float) std::pow (10.0, config.silenceDb / 20.0);
    const auto cap = (float) std::pow (10.0, -35.0 / 20.0);
    return std::min (cap, std::max (base, noiseFloor * 2.0f));
}

void TakeRecorder::updateNoiseFloor (const float* left, const float* right, int numFrames)
{
    const auto peak = peakOf (left, right, numFrames);
    const auto seconds = (double) numFrames / config.sampleRate;
    const auto coefficient = (float) std::exp (-seconds / 0.5);
    noiseFloor = coefficient * noiseFloor + (1.0f - coefficient) * peak;
}

void TakeRecorder::trackIdleEvent (const MidiStamp& e)
{
    // Always the controllers' current values, so a take can start with the pedal already down.
    if (e.length == 3 && (e.bytes[0] & 0xf0) == 0xb0)
    {
        const auto channel = (uint8_t) (e.bytes[0] & 0x0f);

        if (e.bytes[1] == 64)
        {
            idleController64 = e.bytes[2];
            idlePedalChannel = channel;
        }
        else if (e.bytes[1] == 1)
        {
            idleController1 = e.bytes[2];
            idleModWheelChannel = channel;
        }
    }
}

void TakeRecorder::beginTake (int64_t atSample)
{
    recording = true;
    takeHasAudio = config.recordAudio;
    pendingFrames = 0;
    takeStartSample = atSample;
    lastNoteEventSample = atSample;
    framesWritten = 0;
    noteCount = 0;
    heldChannels.fill (0);
    heldKeys = 0;
    midi.clear();
    pendingLeft.clear();
    pendingRight.clear();

    const auto addController = [this] (int controller, int value, uint8_t channel)
    {
        if (value > 0)
        {
            TakeMidi m;
            m.length = 3;
            m.bytes[0] = (uint8_t) (0xb0 | channel);
            m.bytes[1] = (uint8_t) controller;
            m.bytes[2] = (uint8_t) value;
            midi.push_back (m);
        }
    };

    addController (64, idleController64, idlePedalChannel);
    addController (1, idleController1, idleModWheelChannel);

    sink.takeStarted (config.sampleRate, takeHasAudio);
}

void TakeRecorder::applyEvent (const MidiStamp& e)
{
    TakeMidi m;

    // Plugin latency can change while events are queued, so one can arrive stamped before the last.
    m.frame = std::max<int64_t> ({ 0, e.sample - takeStartSample, midi.empty() ? 0 : midi.back().frame });
    m.length = e.length;
    std::copy (e.bytes, e.bytes + 3, m.bytes);
    midi.push_back (m);

    if (isNoteOn (e))
    {
        const auto channelBit = (uint16_t) (1u << (e.bytes[0] & 0x0f));
        auto& held = heldChannels[e.bytes[1] & 0x7f];

        if ((held & channelBit) == 0)
            ++heldKeys;

        held |= channelBit;
        ++noteCount;
        noteOnInChunk = true;
        lastNoteEventSample = e.sample;
    }
    else if (isNoteOff (e))
    {
        const auto channelBit = (uint16_t) (1u << (e.bytes[0] & 0x0f));
        auto& held = heldChannels[e.bytes[1] & 0x7f];

        if ((held & channelBit) != 0)
            --heldKeys;

        held &= (uint16_t) ~channelBit;
        lastNoteEventSample = e.sample;
    }
    else if (isAllNotesOff (e))
    {
        // Some controllers send this instead of note-offs, and not every player of the file obeys it.
        const auto channel = e.bytes[0] & 0x0f;
        const auto channelBit = (uint16_t) (1u << channel);

        for (int note = 0; note < 128; ++note)
        {
            if ((heldChannels[(size_t) note] & channelBit) != 0)
            {
                TakeMidi off;
                off.frame = m.frame;
                off.length = 3;
                off.bytes[0] = (uint8_t) (0x80 | channel);
                off.bytes[1] = (uint8_t) note;
                midi.push_back (off);
                heldChannels[(size_t) note] &= (uint16_t) ~channelBit;
                --heldKeys;
            }
        }

        lastNoteEventSample = e.sample;
    }
    else if (e.length == 3 && (e.bytes[0] & 0xf0) == 0xb0)
    {
        trackIdleEvent (e);
    }
}

void TakeRecorder::flushPending()
{
    if (pendingFrames == 0)
        return;

    if (takeHasAudio)
        sink.takeAudio (pendingLeft.data(), pendingRight.data(), (int) pendingLeft.size());

    framesWritten += pendingFrames;
    pendingFrames = 0;
    pendingLeft.clear();
    pendingRight.clear();
}

void TakeRecorder::endTake (bool keepTail)
{
    if (keepTail && pendingFrames > 0)
    {
        const auto wanted = (int64_t) (config.tailSeconds * config.sampleRate);
        const auto keep = (int) std::min (wanted, pendingFrames);

        if (takeHasAudio)
        {
            for (int i = 0; i < keep; ++i)
            {
                const auto gain = 1.0f - (float) i / (float) std::max (1, keep);
                pendingLeft[(size_t) i] *= gain;
                pendingRight[(size_t) i] *= gain;
            }

            sink.takeAudio (pendingLeft.data(), pendingRight.data(), keep);
        }

        framesWritten += keep;
    }

    pendingFrames = 0;
    pendingLeft.clear();
    pendingRight.clear();

    for (auto& m : midi)
        m.frame = std::min (m.frame, framesWritten);

    // Close anything left hanging so the MIDI file doesn't leave notes stuck on.
    for (int note = 0; note < 128; ++note)
    {
        for (int channel = 0; channel < 16; ++channel)
        {
            if ((heldChannels[(size_t) note] & (1u << channel)) != 0)
            {
                TakeMidi m;
                m.frame = framesWritten;
                m.length = 3;
                m.bytes[0] = (uint8_t) (0x80 | channel);
                m.bytes[1] = (uint8_t) note;
                midi.push_back (m);
            }
        }
    }

    // The pedal may still be down. It carries over to the next take, but this file has to let go of it.
    if (idleController64 >= 64)
    {
        TakeMidi m;
        m.frame = framesWritten;
        m.length = 3;
        m.bytes[0] = (uint8_t) (0xb0 | idlePedalChannel);
        m.bytes[1] = 64;
        midi.push_back (m);
    }

    sink.takeFinished (midi, framesWritten, noteCount);

    midi.clear();
    heldChannels.fill (0);
    heldKeys = 0;
    recording = false;
    noiseFloor = 0.0f;
}

void TakeRecorder::finish()
{
    if (recording)
        endTake (true);
}

void TakeRecorder::resync (int64_t absolutePosition)
{
    finish();
    streamPosition = absolutePosition;
}

void TakeRecorder::feed (const float* left, const float* right, int numFrames, const MidiStamp* events, int numEvents)
{
    const auto chunkFrames = std::max (32, (int) (config.sampleRate * 0.01));
    const auto gapFrames = (int64_t) (config.gapSeconds * config.sampleRate);
    const auto droneFrames = (int64_t) (config.droneLimitSeconds * config.sampleRate);
    const auto maxFrames = (int64_t) (config.maxTakeSeconds * config.sampleRate);

    const auto blockStart = streamPosition;
    int offset = 0;
    int eventIndex = 0;

    // An event stamped before this block still counts, at the start of the block. Dropping
    // a note-off here would leave its key held, and the take would never end.
    while (offset < numFrames)
    {
        if (! recording)
        {
            // Look for the first note-on, keeping controller state from what comes before it.
            int firstNote = eventIndex;

            while (firstNote < numEvents && ! isNoteOn (events[firstNote]))
                trackIdleEvent (events[firstNote++]);

            const auto idleEnd = firstNote < numEvents
                               ? (int) std::min<int64_t> (numFrames, events[firstNote].sample - blockStart)
                               : numFrames;

            for (int i = offset; i < idleEnd; i += chunkFrames)
            {
                const auto count = std::min (chunkFrames, idleEnd - i);
                updateNoiseFloor (left + i, right + i, count);
            }

            eventIndex = firstNote;
            offset = std::max (offset, idleEnd);

            if (firstNote >= numEvents || offset >= numFrames)
                break;

            beginTake (blockStart + offset);
        }

        const auto count = std::min (chunkFrames, numFrames - offset);
        const auto chunkEnd = blockStart + offset + count;
        noteOnInChunk = false;

        while (eventIndex < numEvents && events[eventIndex].sample < chunkEnd)
            applyEvent (events[eventIndex++]);

        const auto loud = takeHasAudio && peakOf (left + offset, right + offset, count) > silenceThreshold();
        const auto active = heldKeys > 0 || noteOnInChunk || loud;
        const auto takeFrames = chunkEnd - takeStartSample;

        if (active)
        {
            flushPending();

            const auto sinceNoteEvent = chunkEnd - lastNoteEventSample;
            const auto droneTooLong = heldKeys == 0 && ! noteOnInChunk && sinceNoteEvent >= droneFrames;
            const auto takeTooLong = takeFrames >= maxFrames;

            if (droneTooLong || takeTooLong)
            {
                if (takeHasAudio)
                {
                    // A fade over this chunk avoids a click where the take is cut.
                    fadeLeft.assign (left + offset, left + offset + count);
                    fadeRight.assign (right + offset, right + offset + count);

                    for (int i = 0; i < count; ++i)
                    {
                        const auto gain = 1.0f - (float) i / (float) count;
                        fadeLeft[(size_t) i] *= gain;
                        fadeRight[(size_t) i] *= gain;
                    }

                    sink.takeAudio (fadeLeft.data(), fadeRight.data(), count);
                }

                framesWritten += count;
                endTake (false);
            }
            else
            {
                if (takeHasAudio)
                    sink.takeAudio (left + offset, right + offset, count);

                framesWritten += count;
            }
        }
        else
        {
            if (takeHasAudio)
            {
                pendingLeft.insert (pendingLeft.end(), left + offset, left + offset + count);
                pendingRight.insert (pendingRight.end(), right + offset, right + offset + count);
            }

            pendingFrames += count;

            if (pendingFrames >= gapFrames)
                endTake (true);
        }

        if (recording)
            sink.takeProgress (midi, framesWritten + pendingFrames, noteCount);

        offset += count;
    }

    streamPosition = blockStart + numFrames;
}

} // namespace sp
