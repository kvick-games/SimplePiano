#include "Capture.h"

namespace sp
{

//==============================================================================
namespace takeFiles
{
    juce::File rootFolder()
    {
        return juce::File::getSpecialLocation (juce::File::userMusicDirectory).getChildFile ("SimplePiano");
    }

    juce::File clipsFolder()
    {
        return rootFolder().getChildFile ("clips");
    }

    /** One file per take: its WAV if it has one, otherwise its MIDI file. */
    static juce::Array<juce::File> allTakes (const juce::File& root)
    {
        juce::Array<juce::File> found;

        for (const auto& day : root.findChildFiles (juce::File::findDirectories, false, "????-??-??"))
        {
            found.addArray (day.findChildFiles (juce::File::findFiles, false, "take-*.wav"));

            for (const auto& mid : day.findChildFiles (juce::File::findFiles, false, "take-*.mid"))
                if (! mid.getFileName().contains ("_temp") && ! mid.withFileExtension ("wav").existsAsFile())
                    found.add (mid);
        }

        struct NewestFirst
        {
            static int compareElements (const juce::File& a, const juce::File& b)
            {
                const auto ta = a.getLastModificationTime();
                const auto tb = b.getLastModificationTime();
                return ta > tb ? -1 : (ta < tb ? 1 : 0);
            }
        };

        NewestFirst sorter;
        found.sort (sorter);
        return found;
    }

    /** A note-on and note-off on one tick get swapped when the file is read, which leaves the
        note hanging. So each note-off goes at least a tick after its note-on. Times are in ticks. */
    static void separateNoteEdges (juce::MidiMessageSequence& sequence)
    {
        std::array<double, 16 * 128> lastNoteOn;
        lastNoteOn.fill (-1.0);
        auto moved = false;

        for (int i = 0; i < sequence.getNumEvents(); ++i)
        {
            auto& message = sequence.getEventPointer (i)->message;

            if (! message.isNoteOnOrOff())
                continue;

            const auto key = (size_t) ((message.getChannel() - 1) * 128 + message.getNoteNumber());
            const auto tick = std::round (message.getTimeStamp());

            if (message.isNoteOn())
            {
                lastNoteOn[key] = tick;
            }
            else if (lastNoteOn[key] >= 0.0 && tick <= lastNoteOn[key])
            {
                message.setTimeStamp (lastNoteOn[key] + 1.0);
                moved = true;
            }
        }

        if (moved)
            sequence.sort();
    }

    /** A whole MIDI file as one sequence, in seconds, with note-ons matched to their note-offs. */
    static bool readSequence (const juce::File& mid, juce::MidiMessageSequence& sequence)
    {
        juce::FileInputStream stream (mid);
        juce::MidiFile file;

        if (! stream.openedOk() || ! file.readFrom (stream))
            return false;

        file.convertTimestampTicksToSeconds();

        for (int t = 0; t < file.getNumTracks(); ++t)
            sequence.addSequence (*file.getTrack (t), 0.0);

        sequence.updateMatchedPairs();
        return true;
    }

    std::vector<TakePtr> loadRecent (const juce::File& root, int maxTakes)
    {
        std::vector<TakePtr> takes;
        juce::WavAudioFormat format;

        for (const auto& found : allTakes (root))
        {
            if ((int) takes.size() >= maxTakes)
                break;

            auto take = std::make_shared<Take>();
            take->mid = found.withFileExtension ("mid");
            take->started = found.getCreationTime();

            juce::MidiMessageSequence sequence;
            const auto readMidi = readSequence (take->mid, sequence);

            if (readMidi)
            {
                int notes = 0;

                for (const auto* event : sequence)
                    if (event->message.isNoteOn())
                        ++notes;

                take->notes = notes;
                take->seconds = sequence.getEndTime();
            }

            if (found.hasFileExtension ("wav"))
            {
                std::unique_ptr<juce::AudioFormatReader> reader (format.createReaderFor (found.createInputStream().release(), true));

                if (reader == nullptr || reader->sampleRate <= 0.0)
                    continue;

                take->wav = found;
                take->seconds = (double) reader->lengthInSamples / reader->sampleRate;
                take->peaks->sampleRate = reader->sampleRate;
            }
            else if (! readMidi)
            {
                continue;
            }

            takes.push_back (std::move (take));
        }

        return takes;
    }

    static void loadRoll (Take& take)
    {
        juce::MidiMessageSequence sequence;

        if (! readSequence (take.mid, sequence))
            return;

        std::vector<NoteRoll::Note> notes;

        for (const auto* event : sequence)
        {
            if (event->message.isNoteOn())
            {
                const auto end = event->noteOffObject != nullptr ? event->noteOffObject->message.getTimeStamp() : sequence.getEndTime();
                notes.push_back ({ event->message.getTimeStamp(), end, (uint8_t) event->message.getNoteNumber(), event->message.getFloatVelocity() });
            }
        }

        const juce::ScopedLock lock (take.roll.lock);
        take.roll.notes = std::move (notes);
    }

    void loadDisplayData (Take& take)
    {
        loadRoll (take);

        if (! take.hasAudio())
            return;

        juce::WavAudioFormat format;
        std::unique_ptr<juce::AudioFormatReader> reader (format.createReaderFor (take.wav.createInputStream().release(), true));

        if (reader == nullptr)
            return;

        juce::AudioBuffer<float> buffer ((int) juce::jmax (1u, reader->numChannels), Peaks::framesPerPeak * 64);
        std::vector<float> values;
        values.reserve ((size_t) (reader->lengthInSamples / Peaks::framesPerPeak) + 1);

        for (juce::int64 position = 0; position < reader->lengthInSamples;)
        {
            const auto count = (int) juce::jmin ((juce::int64) buffer.getNumSamples(), reader->lengthInSamples - position);
            reader->read (&buffer, 0, count, position, true, true);

            for (int start = 0; start < count; start += Peaks::framesPerPeak)
            {
                const auto frames = juce::jmin (Peaks::framesPerPeak, count - start);
                values.push_back (buffer.getMagnitude (start, frames));
            }

            position += count;
        }

        const juce::ScopedLock lock (take.peaks->lock);
        take.peaks->sampleRate = reader->sampleRate;
        take.peaks->values = std::move (values);
    }

    void pruneOldest (const juce::File& root, juce::int64 maxBytes)
    {
        const auto takes = allTakes (root);
        const auto sizeOf = [] (const juce::File& take)
        {
            return take.hasFileExtension ("wav") ? take.getSize() + take.withFileExtension ("mid").getSize() : take.getSize();
        };

        juce::int64 total = 0;

        for (const auto& take : takes)
            total += sizeOf (take);

        // allTakes is newest first, so walk from the back.
        for (int i = takes.size(); --i >= 0 && total > maxBytes;)
        {
            total -= sizeOf (takes[i]);
            takes[i].deleteFile();
            takes[i].withFileExtension ("mid").deleteFile();
        }

        for (const auto& day : root.findChildFiles (juce::File::findDirectories, false, "????-??-??"))
            if (day.getNumberOfChildFiles (juce::File::findFilesAndDirectories) == 0)
                day.deleteRecursively();
    }

    juce::MidiMessageSequence readMidiRange (const juce::File& mid, double startSeconds, double endSeconds)
    {
        juce::MidiMessageSequence out, all;

        if (! readSequence (mid, all))
            return out;

        const auto length = endSeconds - startSeconds;

        // The pedal and mod wheel may already be down where the clip starts, so their
        // last values are restored at time zero. They go in first so they sort before notes.
        int heldPedal[16], heldModWheel[16];
        std::fill (std::begin (heldPedal), std::end (heldPedal), 0);
        std::fill (std::begin (heldModWheel), std::end (heldModWheel), 0);

        for (const auto* holder : all)
        {
            const auto& message = holder->message;

            if (message.getTimeStamp() >= startSeconds)
                break;

            if (message.isController() && message.getControllerNumber() == 64)
                heldPedal[message.getChannel() - 1] = message.getControllerValue();
            else if (message.isController() && message.getControllerNumber() == 1)
                heldModWheel[message.getChannel() - 1] = message.getControllerValue();
        }

        for (int channel = 0; channel < 16; ++channel)
        {
            if (heldPedal[channel] > 0)
                out.addEvent (juce::MidiMessage::controllerEvent (channel + 1, 64, heldPedal[channel]), 0.0);

            if (heldModWheel[channel] > 0)
                out.addEvent (juce::MidiMessage::controllerEvent (channel + 1, 1, heldModWheel[channel]), 0.0);
        }

        for (const auto* holder : all)
        {
            const auto& message = holder->message;

            if (message.isNoteOn())
            {
                const auto on = message.getTimeStamp();
                const auto off = holder->noteOffObject != nullptr
                               ? holder->noteOffObject->message.getTimeStamp()
                               : endSeconds;

                // A note that is still sounding where the clip starts begins at time zero.
                if (on >= endSeconds || off <= startSeconds)
                    continue;

                out.addEvent (message.withTimeStamp (juce::jmax (0.0, on - startSeconds)));
                out.addEvent (juce::MidiMessage::noteOff (message.getChannel(), message.getNoteNumber()),
                              juce::jmin (off - startSeconds, length));
            }
            else if (! message.isNoteOff() && ! message.isMetaEvent())
            {
                const auto time = message.getTimeStamp();

                if (time >= startSeconds && time < endSeconds)
                {
                    out.addEvent (message.withTimeStamp (time - startSeconds));

                    if (message.isController() && message.getControllerNumber() == 64)
                        heldPedal[message.getChannel() - 1] = message.getControllerValue();
                    else if (message.isController() && message.getControllerNumber() == 1)
                        heldModWheel[message.getChannel() - 1] = message.getControllerValue();
                }
            }
        }

        // Left up at the end of the range, these would stay up in whatever plays it next.
        for (int channel = 0; channel < 16; ++channel)
        {
            if (heldPedal[channel] > 0)
                out.addEvent (juce::MidiMessage::controllerEvent (channel + 1, 64, 0), length);

            if (heldModWheel[channel] > 0)
                out.addEvent (juce::MidiMessage::controllerEvent (channel + 1, 1, 0), length);
        }

        out.sort();
        out.updateMatchedPairs();
        return out;
    }

    static void writeClipMidi (const juce::File& source, const juce::File& target, double startSeconds, double endSeconds)
    {
        constexpr int ticksPerQuarter = 960;
        constexpr double ticksPerSecond = ticksPerQuarter * 2.0;   // 120 bpm

        juce::MidiMessageSequence out;
        out.addEvent (juce::MidiMessage::tempoMetaEvent (500000), 0.0);

        for (const auto* event : readMidiRange (source, startSeconds, endSeconds))
            out.addEvent (event->message.withTimeStamp (event->message.getTimeStamp() * ticksPerSecond));

        separateNoteEdges (out);

        // The file ends where the selection ends, so it lines up with the WAV.
        out.addEvent (juce::MidiMessage::endOfTrack(), juce::jmax ((endSeconds - startSeconds) * ticksPerSecond, out.getEndTime()));

        juce::MidiFile result;
        result.setTicksPerQuarterNote (ticksPerQuarter);
        result.addTrack (out);

        if (juce::FileOutputStream stream (target); stream.openedOk())
        {
            stream.setPosition (0);
            stream.truncate();
            result.writeTo (stream);
        }
    }

    Clip exportClip (const Take& take, double startSeconds, double endSeconds, const juce::File& clipsFolder)
    {
        Clip clip;
        clipsFolder.createDirectory();

        // Every clip has a MIDI file, so that's the name that has to be free.
        const auto mid = clipsFolder.getNonexistentChildFile (take.file().getFileNameWithoutExtension() + "-clip", ".mid", true);

        if (! take.hasAudio())
        {
            const auto start = juce::jmax (0.0, startSeconds);
            const auto end = juce::jmin (endSeconds, take.seconds.load());

            if (end > start)
                writeClipMidi (take.mid, mid, start, end);

            if (mid.existsAsFile())
                clip.mid = mid;

            return clip;
        }

        const auto base = mid.withFileExtension ("wav");
        juce::WavAudioFormat format;
        std::unique_ptr<juce::AudioFormatReader> reader (format.createReaderFor (take.wav.createInputStream().release(), true));

        if (reader == nullptr)
            return clip;

        const auto startFrame = juce::jlimit<juce::int64> (0, reader->lengthInSamples, (juce::int64) (startSeconds * reader->sampleRate));
        const auto endFrame = juce::jlimit<juce::int64> (startFrame, reader->lengthInSamples, (juce::int64) (endSeconds * reader->sampleRate));
        const auto frames = (int) (endFrame - startFrame);

        if (frames <= 0)
            return clip;

        juce::AudioBuffer<float> audio (2, frames);
        reader->read (&audio, 0, frames, startFrame, true, true);

        // A short fade at each edge stops the cut from clicking.
        const auto fade = juce::jmin (frames / 2, (int) (0.002 * reader->sampleRate));
        audio.applyGainRamp (0, fade, 0.0f, 1.0f);
        audio.applyGainRamp (frames - fade, fade, 1.0f, 0.0f);

        std::unique_ptr<juce::OutputStream> stream = base.createOutputStream();

        if (stream == nullptr)
            return clip;

        const auto options = juce::AudioFormatWriterOptions{}.withSampleRate (reader->sampleRate)
                                                             .withNumChannels (2)
                                                             .withBitsPerSample (24);

        if (auto writer = format.createWriterFor (stream, options))
        {
            writer->writeFromAudioSampleBuffer (audio, 0, frames);
            writer->flush();
            clip.wav = base;
        }

        writeClipMidi (take.mid, mid, (double) startFrame / reader->sampleRate, (double) endFrame / reader->sampleRate);

        if (mid.existsAsFile())
            clip.mid = mid;

        return clip;
    }
}

//==============================================================================
/** Waits for as long as a slow disk needs. stopThread would kill a thread that is mid-write. */
static void stopWithoutKilling (juce::Thread& thread)
{
    thread.signalThreadShouldExit();
    thread.notify();
    thread.waitForThreadToExit (-1);
}

Capture::Capture (juce::File rootFolder)
    : juce::Thread ("SimplePiano capture"),
      root (std::move (rootFolder))
{
    midiRing.resize (midiRingSize);
    readEvents.reserve (midiRingSize);
}

Capture::~Capture()
{
    shutdown();
}

void Capture::shutdown()
{
    stopWithoutKilling (*this);
    drainOnce();
    recorder.finish();
    recordingFlag = false;
}

void Capture::prepare (double sampleRate, bool runBackgroundThread)
{
    const auto changed = audioFifo == nullptr || config.sampleRate != sampleRate;

    if (changed)
    {
        stopWithoutKilling (*this);
        drainOnce();

        // An open take has to finish at the rate it was recorded at.
        recorder.finish();

        config.sampleRate = sampleRate;
        config.gapSeconds = gapSeconds.load();
        appliedGap = config.gapSeconds;
        config.recordAudio = recordAudio.load();
        appliedRecordAudio = config.recordAudio;
        recorder.configure (config);
        recordingFlag = false;

        const auto ringFrames = (int) (sampleRate * ringSeconds);
        audioRing.setSize (2, ringFrames);
        audioFifo = std::make_unique<juce::AbstractFifo> (ringFrames);
        readBuffer.setSize (2, 4096);

        pushPosition = 0;
        readPosition = 0;
        droppedFrames = 0;
        haveHeldEvent = false;
        midiFifo.reset();
        recorder.resync (0);
    }

    if (runBackgroundThread && ! isThreadRunning())
        startThread (juce::Thread::Priority::low);
}

void Capture::push (const float* left, const float* right, int numFrames, const juce::MidiBuffer& midi, int midiDelayFrames) noexcept
{
    if (audioFifo == nullptr)
        return;

    for (const auto metadata : midi)
    {
        if (metadata.numBytes < 1 || metadata.numBytes > 3 || (metadata.data[0] & 0x80) == 0 || metadata.data[0] >= 0xf0)
            continue;

        const auto scope = midiFifo.write (1);

        if (scope.blockSize1 > 0)
        {
            auto& stamp = midiRing[(size_t) scope.startIndex1];
            stamp.sample = pushPosition + metadata.samplePosition + midiDelayFrames;
            stamp.length = (uint8_t) metadata.numBytes;

            for (int i = 0; i < 3; ++i)
                stamp.bytes[i] = i < metadata.numBytes ? metadata.data[i] : (uint8_t) 0;
        }
    }

    const auto scope = audioFifo->write (numFrames);

    const auto copy = [&] (int start, int count, int sourceOffset)
    {
        if (count > 0)
        {
            juce::FloatVectorOperations::copy (audioRing.getWritePointer (0, start), left + sourceOffset, count);
            juce::FloatVectorOperations::copy (audioRing.getWritePointer (1, start), right + sourceOffset, count);
        }
    };

    copy (scope.startIndex1, scope.blockSize1, 0);
    copy (scope.startIndex2, scope.blockSize2, scope.blockSize1);

    const auto stored = scope.blockSize1 + scope.blockSize2;

    if (stored < numFrames)
        droppedFrames.fetch_add (numFrames - stored);

    pushPosition += numFrames;
}

void Capture::setGapSeconds (double seconds)
{
    gapSeconds = seconds;
}

std::vector<TakePtr> Capture::takeNewTakes()
{
    const juce::ScopedLock lock (newTakesLock);
    std::vector<TakePtr> result;
    result.swap (newTakes);
    return result;
}

void Capture::drainOnce()
{
    if (audioFifo == nullptr)
        return;

    if (const auto gap = gapSeconds.load(); gap != appliedGap)
    {
        appliedGap = gap;
        recorder.setGapSeconds (gap);
    }

    if (const auto wanted = recordAudio.load(); wanted != appliedRecordAudio)
    {
        appliedRecordAudio = wanted;
        recorder.setRecordAudio (wanted);
    }

    for (;;)
    {
        // What is already in the ring was played before anything that didn't fit, so it
        // goes to the take first. Only then does the position jump over the lost audio.
        const auto lost = droppedFrames.exchange (0);
        auto remaining = audioFifo->getNumReady();

        if (remaining <= 0 && lost <= 0)
            break;

        while (remaining > 0)
        {
            const auto wanted = juce::jmin (remaining, readBuffer.getNumSamples());
            remaining -= wanted;

            {
                const auto scope = audioFifo->read (wanted);
                int destination = 0;

                const auto copy = [&] (int start, int count)
                {
                    if (count > 0)
                    {
                        readBuffer.copyFrom (0, destination, audioRing, 0, start, count);
                        readBuffer.copyFrom (1, destination, audioRing, 1, start, count);
                        destination += count;
                    }
                };

                copy (scope.startIndex1, scope.blockSize1);
                copy (scope.startIndex2, scope.blockSize2);
            }

            const auto blockEnd = readPosition + wanted;
            readEvents.clear();

            if (haveHeldEvent && heldEvent.sample < blockEnd)
            {
                readEvents.push_back (heldEvent);
                haveHeldEvent = false;
            }

            while (! haveHeldEvent && midiFifo.getNumReady() > 0)
            {
                MidiStamp stamp;

                {
                    const auto scope = midiFifo.read (1);
                    stamp = midiRing[(size_t) scope.startIndex1];
                }

                if (stamp.sample < blockEnd)
                {
                    readEvents.push_back (stamp);
                }
                else
                {
                    heldEvent = stamp;
                    haveHeldEvent = true;
                }
            }

            recorder.feed (readBuffer.getReadPointer (0), readBuffer.getReadPointer (1), wanted,
                           readEvents.data(), (int) readEvents.size());

            readPosition = blockEnd;
        }

        if (lost > 0)
        {
            readPosition += lost;
            recorder.resync (readPosition);
        }
    }

    recordingFlag = recorder.isRecording();
}

void Capture::finishTake()
{
    drainOnce();
    recorder.finish();
    recordingFlag = false;
}

void Capture::run()
{
    while (! threadShouldExit())
    {
        drainOnce();
        wait (20);
    }
}

//==============================================================================
void Capture::takeStarted (double sampleRate, bool withAudio)
{
    writeError = false;

    const auto now = juce::Time::getCurrentTime();
    const auto day = root.getChildFile (now.formatted ("%Y-%m-%d"));
    day.createDirectory();

    auto take = std::make_shared<Take>();
    take->mid = day.getNonexistentChildFile ("take-" + now.formatted ("%H%M%S"), ".mid", false);

    // If the audio can't be written the notes are still worth keeping, so the take goes on as MIDI.
    if (withAudio)
    {
        constexpr juce::int64 minimumFreeBytes = 1024 * 1024 * 1024;
        const auto wav = take->mid.withFileExtension ("wav");

        if (day.getBytesFreeOnVolume() >= minimumFreeBytes)
        {
            juce::WavAudioFormat format;
            std::unique_ptr<juce::OutputStream> stream = wav.createOutputStream();

            if (stream != nullptr)
            {
                const auto options = juce::AudioFormatWriterOptions{}.withSampleRate (sampleRate)
                                                                     .withNumChannels (2)
                                                                     .withBitsPerSample (24);
                writer = format.createWriterFor (stream, options);
            }
        }

        if (writer != nullptr)
        {
            take->wav = wav;
        }
        else
        {
            writeError = true;
            wav.deleteFile();
        }
    }

    take->started = now;
    take->live = true;
    take->peaksLoaded = true;
    take->peaks->sampleRate = sampleRate;

    currentTake = take;
    writtenFrames = 0;
    framesSinceFlush = 0;
    peakAccumulator = 0.0f;
    peakCounter = 0;
    rollCursor = 0;
    savedAtFrame = 0;

    const juce::ScopedLock lock (newTakesLock);
    newTakes.push_back (std::move (take));
}

void Capture::takeAudio (const float* left, const float* right, int numFrames)
{
    if (writer == nullptr || currentTake == nullptr)
        return;

    const float* channels[] = { left, right };

    if (! writer->writeFromFloatArrays (channels, 2, numFrames))
    {
        // The MIDI is still complete, so the take carries on as MIDI and the partial WAV goes.
        writeError = true;
        writer.reset();
        currentTake->audioFailed = true;
        currentTake->wav.deleteFile();
        return;
    }

    {
        const juce::ScopedLock lock (currentTake->peaks->lock);

        for (int i = 0; i < numFrames; ++i)
        {
            peakAccumulator = juce::jmax (peakAccumulator, std::abs (left[i]), std::abs (right[i]));

            if (++peakCounter >= Peaks::framesPerPeak)
            {
                currentTake->peaks->values.push_back (peakAccumulator);
                peakAccumulator = 0.0f;
                peakCounter = 0;
            }
        }
    }

    writtenFrames += numFrames;
    framesSinceFlush += numFrames;
    currentTake->seconds = (double) writtenFrames / config.sampleRate;

    // Flushing keeps the WAV header valid, so a crash loses only the last few seconds.
    if (framesSinceFlush > (int64_t) (config.sampleRate * 5.0))
    {
        writer->flush();
        framesSinceFlush = 0;
    }
}

void Capture::addToRoll (const std::vector<TakeMidi>& midi)
{
    if (rollCursor >= midi.size())
        return;

    const auto secondsPerFrame = 1.0 / config.sampleRate;
    const juce::ScopedLock lock (currentTake->roll.lock);
    auto& notes = currentTake->roll.notes;

    for (; rollCursor < midi.size(); ++rollCursor)
    {
        const auto& event = midi[rollCursor];
        const auto status = event.bytes[0] & 0xf0;
        const auto seconds = (double) event.frame * secondsPerFrame;

        const auto isNoteOn = status == 0x90 && event.bytes[2] > 0;

        if (! isNoteOn && status != 0x80 && status != 0x90)
            continue;

        // A note-on can also retrigger a pitch that never got a note-off.
        for (auto note = notes.rbegin(); note != notes.rend(); ++note)
        {
            if (note->note == event.bytes[1] && note->endSeconds < 0.0)
            {
                note->endSeconds = seconds;
                break;
            }
        }

        if (isNoteOn)
            notes.push_back ({ seconds, -1.0, event.bytes[1], (float) event.bytes[2] / 127.0f });
    }
}

void Capture::writeTakeMidi (const std::vector<TakeMidi>& midi, int64_t totalFrames)
{
    constexpr int ticksPerQuarter = 960;
    const auto ticksPerFrame = ticksPerQuarter * 2.0 / config.sampleRate;   // 120 bpm

    juce::MidiMessageSequence sequence;
    sequence.addEvent (juce::MidiMessage::tempoMetaEvent (500000), 0.0);

    for (const auto& event : midi)
        sequence.addEvent (juce::MidiMessage (event.bytes, (int) event.length, (double) event.frame * ticksPerFrame));

    takeFiles::separateNoteEdges (sequence);
    sequence.updateMatchedPairs();

    const auto endTick = juce::jmax ((double) juce::jmax (totalFrames, (int64_t) 0) * ticksPerFrame, sequence.getEndTime());

    // A checkpoint is written with keys still down, and has to be playable if it's all that survives.
    juce::Array<juce::MidiMessage> stillDown;

    for (const auto* holder : sequence)
        if (holder->message.isNoteOn() && holder->noteOffObject == nullptr)
            stillDown.add (juce::MidiMessage::noteOff (holder->message.getChannel(), holder->message.getNoteNumber()));

    for (const auto& off : stillDown)
        sequence.addEvent (off, endTick);

    // Marks the length of the take, including rests at the end of it.
    sequence.addEvent (juce::MidiMessage::endOfTrack(), endTick);
    sequence.updateMatchedPairs();

    juce::MidiFile file;
    file.setTicksPerQuarterNote (ticksPerQuarter);
    file.addTrack (sequence);

    // Written beside the target and swapped in, so a crash mid-write can't damage the last good copy.
    juce::TemporaryFile temp (currentTake->mid);
    auto written = false;

    if (juce::FileOutputStream stream (temp.getFile()); stream.openedOk())
    {
        written = file.writeTo (stream);
        stream.flush();
    }

    if (! written || ! temp.overwriteTargetFileWithTemporary())
        writeError = true;
}

void Capture::takeProgress (const std::vector<TakeMidi>& midi, int64_t framesSoFar, int noteCount)
{
    if (currentTake == nullptr)
        return;

    addToRoll (midi);
    currentTake->notes = noteCount;

    if (! currentTake->hasAudio())
        currentTake->seconds = (double) framesSoFar / config.sampleRate;

    if (framesSoFar - savedAtFrame > (int64_t) (config.sampleRate * 5.0))
    {
        writeTakeMidi (midi, framesSoFar);
        savedAtFrame = framesSoFar;
    }
}

void Capture::takeFinished (const std::vector<TakeMidi>& midi, int64_t totalFrames, int noteCount)
{
    writer.reset();

    if (currentTake == nullptr)
        return;

    addToRoll (midi);
    writeTakeMidi (midi, totalFrames);

    currentTake->seconds = (double) totalFrames / config.sampleRate;
    currentTake->notes = noteCount;
    currentTake->live = false;
    currentTake.reset();
}

} // namespace sp
