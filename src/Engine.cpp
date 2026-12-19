#include "Engine.h"

namespace sp
{

namespace
{
    constexpr int preferredBufferSize = 64;

    /** Transparent below 0.85, then eases into full scale so overs don't crackle. */
    inline float softClip (float x) noexcept
    {
        constexpr float knee = 0.85f, range = 0.15f;
        const auto magnitude = std::abs (x);

        if (magnitude <= knee)
            return x;

        const auto limited = knee + range * std::tanh ((magnitude - knee) / range);
        return x < 0.0f ? -limited : limited;
    }

    juce::StringArray wordsIn (const juce::String& text)
    {
        juce::StringArray words;
        words.addTokens (text.toLowerCase().replaceCharacters ("()-_", "    "), " ", "");
        words.removeEmptyStrings();
        return words;
    }
}

juce::File Engine::settingsFolder()
{
    return juce::File::getSpecialLocation (juce::File::userApplicationDataDirectory).getChildFile ("DT_SimplePiano");
}

Engine::Engine (juce::File takesFolder)
    : capture (std::move (takesFolder))
{
    size_t packSize = 0;
    const auto* pack = getEmbeddedPianoPack (packSize);
    pianoBank.startLoading (pack, packSize);

    juce::addDefaultFormatsToManager (pluginFormats);
    previewFormats.registerBasicFormats();
    previewThread.startThread (juce::Thread::Priority::normal);

    deviceMidi.ensureSize (4096);
    sliceMidi.ensureSize (4096);
    deferredMidi.ensureSize (4096);
    mergedMidi.ensureSize (8192);
    midiCollector.reset (currentSampleRate);
}

Engine::~Engine()
{
    closeDevices();

    previewTransport.setSource (nullptr);
    previewSource.reset();
    previewThread.stopThread (2000);

    capture.shutdown();

    instrument.instance.reset();
    effect.instance.reset();
}

//==============================================================================
juce::String Engine::openDevices (const juce::XmlElement* savedAudioState, const juce::StringArray& disabledMidi)
{
    disabledMidiNames = disabledMidi;

    auto error = deviceManager.initialise (0, 2, savedAudioState, true);

    // A saved device may be unplugged. Then it's the same choice as a first launch.
    if (savedAudioState == nullptr || deviceManager.getCurrentAudioDevice() == nullptr)
        selectBestAudioDevice();

    deviceManager.addAudioCallback (this);
    deviceManager.addMidiInputDeviceCallback ({}, &midiCollector);

    refreshMidiDevices();
    midiListConnection = juce::MidiDeviceListConnection::make ([this] { refreshMidiDevices(); });

    devicesOpen = true;
    return deviceManager.getCurrentAudioDevice() != nullptr ? juce::String() : error;
}

void Engine::closeDevices()
{
    if (! devicesOpen)
        return;

    devicesOpen = false;
    midiListConnection = {};
    deviceManager.removeMidiInputDeviceCallback ({}, &midiCollector);
    deviceManager.removeAudioCallback (this);
    deviceManager.closeAudioDevice();
}

void Engine::selectBestAudioDevice()
{
    // The goal is the lowest latency on whatever the user is already listening to.
    // That means the ASIO driver for the default Windows output if it has one, then
    // WASAPI's low-latency mode, and JUCE's own default as the last resort.
    juce::String defaultOutput;

    for (auto* type : deviceManager.getAvailableDeviceTypes())
    {
        if (type->getTypeName() == "Windows Audio")
        {
            type->scanForDevices();
            const auto names = type->getDeviceNames (false);
            const auto index = type->getDefaultDeviceIndex (false);

            if (juce::isPositiveAndBelow (index, names.size()))
                defaultOutput = names[index];
        }
    }

    const auto tryDevice = [this] (const juce::String& typeName, const juce::String& deviceName)
    {
        const auto previousType = deviceManager.getCurrentAudioDeviceType();
        deviceManager.setCurrentAudioDeviceType (typeName, true);

        auto setup = deviceManager.getAudioDeviceSetup();

        if (deviceName.isNotEmpty())
            setup.outputDeviceName = deviceName;

        setup.inputDeviceName = {};
        setup.useDefaultOutputChannels = true;
        setup.useDefaultInputChannels = true;
        setup.inputChannels.clear();

        auto error = deviceManager.setAudioDeviceSetup (setup, true);

        if (error.isEmpty() && deviceManager.getCurrentAudioDevice() != nullptr)
        {
            // Ask for the smallest size that's kind to plugins. Drivers may refuse it.
            if (auto* device = deviceManager.getCurrentAudioDevice())
            {
                auto sizes = device->getAvailableBufferSizes();
                auto chosen = device->getCurrentBufferSizeSamples();

                for (const auto size : sizes)
                {
                    if (size >= preferredBufferSize)
                    {
                        chosen = size;
                        break;
                    }
                }

                setup = deviceManager.getAudioDeviceSetup();
                setup.bufferSize = chosen;
                deviceManager.setAudioDeviceSetup (setup, true);
            }

            return deviceManager.getCurrentAudioDevice() != nullptr;
        }

        deviceManager.setCurrentAudioDeviceType (previousType, true);
        return false;
    };

    for (auto* type : deviceManager.getAvailableDeviceTypes())
    {
        if (type->getTypeName() != "ASIO" || defaultOutput.isEmpty())
            continue;

        type->scanForDevices();

        const auto defaultWords = wordsIn (defaultOutput);
        juce::String bestName;
        int bestScore = 0;

        for (const auto& name : type->getDeviceNames (false))
        {
            int score = 0;

            for (const auto& word : wordsIn (name))
                if (word != "asio" && defaultWords.contains (word))
                    ++score;

            if (score > bestScore)
            {
                bestScore = score;
                bestName = name;
            }
        }

        if (bestName.isNotEmpty() && tryDevice ("ASIO", bestName))
            return;
    }

    if (defaultOutput.isNotEmpty())
        tryDevice ("Windows Audio (Low Latency Mode)", defaultOutput);
}

void Engine::refreshMidiDevices()
{
    const auto devices = juce::MidiInput::getAvailableDevices();
    juce::StringArray identifiers;

    for (const auto& device : devices)
    {
        identifiers.add (device.identifier);

        // Anything plugged in starts working by itself, unless the user turned it off.
        if (! disabledMidiNames.contains (device.name) && ! deviceManager.isMidiInputDeviceEnabled (device.identifier))
            deviceManager.setMidiInputDeviceEnabled (device.identifier, true);
    }

    const auto someoneLeft = [&]
    {
        for (const auto& identifier : knownMidiIdentifiers)
            if (! identifiers.contains (identifier))
                return true;

        return false;
    }();

    knownMidiIdentifiers = identifiers;

    // If a keyboard vanishes with keys down, those notes would otherwise hang forever.
    if (someoneLeft)
    {
        auto message = juce::MidiMessage::allNotesOff (1);
        message.setTimeStamp (juce::Time::getMillisecondCounterHiRes() * 0.001);
        midiCollector.addMessageToQueue (message);
    }
}

juce::StringArray Engine::getOpenMidiNames() const
{
    juce::StringArray names;

    for (const auto& device : juce::MidiInput::getAvailableDevices())
        if (deviceManager.isMidiInputDeviceEnabled (device.identifier))
            names.add (device.name);

    return names;
}

juce::StringArray Engine::getFailedMidiNames() const
{
    juce::StringArray names;

    for (const auto& device : juce::MidiInput::getAvailableDevices())
        if (! deviceManager.isMidiInputDeviceEnabled (device.identifier) && ! disabledMidiNames.contains (device.name))
            names.add (device.name);

    return names;
}

juce::StringArray Engine::getDisabledMidiNames() const
{
    return disabledMidiNames;
}

void Engine::rememberMidiChoices (const juce::StringArray& openBefore)
{
    const auto openNow = getOpenMidiNames();

    for (const auto& name : openBefore)
        if (! openNow.contains (name))
            disabledMidiNames.addIfNotAlreadyThere (name);

    for (const auto& name : openNow)
        disabledMidiNames.removeString (name);
}

void Engine::retryMidiDevices()
{
    if (! getFailedMidiNames().isEmpty())
        refreshMidiDevices();
}

juce::String Engine::describeOutput() const
{
    if (auto* device = deviceManager.getCurrentAudioDevice())
    {
        const auto rate = device->getCurrentSampleRate();
        const auto size = device->getCurrentBufferSizeSamples();
        const auto latency = device->getOutputLatencyInSamples() + size;
        juce::String type = device->getTypeName();

        if (type == "Windows Audio (Low Latency Mode)")
            type = "WASAPI low latency";
        else if (type == "Windows Audio (Exclusive Mode)")
            type = "WASAPI exclusive";
        else if (type == "Windows Audio")
            type = "WASAPI";

        return type + juce::String::fromUTF8 (" \xc2\xb7 ")
             + juce::String (rate > 0 ? 1000.0 * latency / rate : 0.0, 1) + " ms";
    }

    return "No audio device";
}

//==============================================================================
void Engine::setPreset (Preset preset) noexcept
{
    synth.setPreset (preset);
}

void Engine::setChorus (const ChorusParams& params) noexcept
{
    chorusMix.store (juce::jlimit (0.0f, 1.0f, params.mix), std::memory_order_relaxed);
    chorusRateHz.store (juce::jlimit (0.1f, 4.0f, params.rateHz), std::memory_order_relaxed);
    chorusDepth.store (juce::jlimit (0.0f, 1.0f, params.depth), std::memory_order_relaxed);
    chorusEnabled.store (params.enabled, std::memory_order_relaxed);
}

void Engine::setDelay (const DelayParams& params) noexcept
{
    delayMix.store (juce::jlimit (0.0f, 1.0f, params.mix), std::memory_order_relaxed);
    delayTimeMs.store (juce::jlimit (50.0f, 800.0f, params.timeMs), std::memory_order_relaxed);
    delayFeedback.store (juce::jlimit (0.0f, 0.78f, params.feedback), std::memory_order_relaxed);
    delayEnabled.store (params.enabled, std::memory_order_relaxed);
}

void Engine::setReverb (const ReverbParams& params) noexcept
{
    reverbMix.store (juce::jlimit (0.0f, 1.0f, params.mix), std::memory_order_relaxed);
    reverbSize.store (juce::jlimit (0.0f, 1.0f, params.size), std::memory_order_relaxed);
    reverbDamping.store (juce::jlimit (0.0f, 1.0f, params.damping), std::memory_order_relaxed);
    reverbEnabled.store (params.enabled, std::memory_order_relaxed);
}

void Engine::setReverb (float amount) noexcept
{
    const auto clamped = juce::jlimit (0.0f, 1.0f, amount);
    reverbMix.store (clamped, std::memory_order_relaxed);
    reverbEnabled.store (clamped > 0.0f, std::memory_order_relaxed);
}

float Engine::getPianoLoadProgress() const noexcept
{
    return (float) pianoBank.numLoaded() / (float) (PianoBank::numRoots * PianoBank::numLayers);
}

void Engine::prepare (double sampleRate, int maximumBlockSize, bool runCaptureThread)
{
    // A MIDI preview's timing is in frames at the old rate, and its sounding notes are about to be reset.
    if (midiPreviewActive.exchange (false))
        midiPreviewNeedsNotesOff = true;

    currentSampleRate = sampleRate;
    currentBlockSize = juce::jmax (maximumBlockSize, 32);

    const juce::SpinLock::ScopedLockType lock (pluginLock);

    synth.prepare (sampleRate);
    reverb.setSampleRate (sampleRate);
    reverb.reset();

    mixBuffer.setSize (2, currentBlockSize);
    previewBuffer.setSize (2, currentBlockSize);

    const auto maxChorusSamples = juce::jmax (64, (int) std::ceil (sampleRate * 0.05) + 8);
    chorusBuffer.setSize (2, maxChorusSamples);
    chorusBuffer.clear();
    chorusWritePos = 0;
    chorusPhase = 0.0;

    const auto maxDelaySamples = juce::jmax (64, (int) std::ceil (sampleRate * 1.0) + 8);
    delayBuffer.setSize (2, maxDelaySamples);
    delayBuffer.clear();
    delayWritePos = 0;
    smoothedDelaySamples = (float) (delayTimeMs.load (std::memory_order_relaxed) * 0.001 * sampleRate);
    delayDampL = 0.0f;
    delayDampR = 0.0f;

    capture.prepare (sampleRate, runCaptureThread);

    for (auto* slot : { &instrument, &effect })
        if (slot->instance != nullptr)
            preparePlugin (*slot);

    previewTransport.prepareToPlay (currentBlockSize, sampleRate);
    midiCollector.reset (sampleRate);
}

void Engine::audioDeviceAboutToStart (juce::AudioIODevice* device)
{
    prepare (device->getCurrentSampleRate(), device->getCurrentBufferSizeSamples());
}

void Engine::audioDeviceStopped()
{
    previewTransport.releaseResources();
}

void Engine::audioDeviceIOCallbackWithContext (const float* const*, int,
                                               float* const* outputs, int numOutputs, int numSamples,
                                               const juce::AudioIODeviceCallbackContext&)
{
    deviceMidi.clear();
    midiCollector.removeNextBlockOfMessages (deviceMidi, numSamples);

    if (! deviceMidi.isEmpty())
        midiActivity.fetch_add ((uint32_t) deviceMidi.getNumEvents(), std::memory_order_relaxed);

    keyboardState.processNextMidiBuffer (deviceMidi, 0, numSamples, true);
    renderBlock (outputs, numOutputs, numSamples, deviceMidi);
}

void Engine::renderBlock (float* const* outputs, int numOutputs, int numSamples, const juce::MidiBuffer& midi) noexcept
{
    // Some drivers can deliver more than they promised, so split oversized blocks.
    if (numSamples <= currentBlockSize)
    {
        renderChunk (outputs, numOutputs, 0, numSamples, midi);
        return;
    }

    for (int offset = 0; offset < numSamples; offset += currentBlockSize)
    {
        const auto count = juce::jmin (currentBlockSize, numSamples - offset);
        sliceMidi.clear();
        sliceMidi.addEvents (midi, offset, count, -offset);
        renderChunk (outputs, numOutputs, offset, count, sliceMidi);
    }
}

void Engine::renderChunk (float* const* outputs, int numOutputs, int offset, int numSamples, const juce::MidiBuffer& midi) noexcept
{
    mixBuffer.clear (0, numSamples);

    auto* left = mixBuffer.getWritePointer (0);
    auto* right = mixBuffer.getWritePointer (1);

    {
        const juce::SpinLock::ScopedTryLockType lock (pluginLock);

        if (lock.isLocked())
        {
            const auto* events = &midi;

            if (! deferredMidi.isEmpty())
            {
                deferredMidi.addEvents (midi, 0, numSamples, 0);
                events = &deferredMidi;
            }

            if (midiPreviewActive.load (std::memory_order_relaxed) || midiPreviewNeedsNotesOff.load (std::memory_order_relaxed))
            {
                mergeMidiPreview (*events, numSamples);
                events = &mergedMidi;
            }

            if (releaseBuiltinVoices.exchange (false))
                synth.allNotesOff();

            if (instrument.instance != nullptr)
            {
                // Notes from before the plugin loaded keep ringing out underneath it.
                synth.render (left, right, numSamples, emptyMidi);

                auto& slot = instrument;
                juce::AudioBuffer<float> view (slot.buffer.getArrayOfWritePointers(), slot.buffer.getNumChannels(), numSamples);
                view.clear();

                slot.midi.clear();
                slot.midi.addEvents (*events, 0, numSamples, 0);
                slot.instance->processBlock (view, slot.midi);

                if (view.getNumChannels() > 0)
                {
                    juce::FloatVectorOperations::add (left, view.getReadPointer (0), numSamples);
                    juce::FloatVectorOperations::add (right, view.getReadPointer (slot.mainOutputs > 1 ? 1 : 0), numSamples);
                }
            }
            else
            {
                synth.render (left, right, numSamples, *events);
            }

            if (effect.instance != nullptr)
            {
                auto& slot = effect;
                juce::AudioBuffer<float> view (slot.buffer.getArrayOfWritePointers(), slot.buffer.getNumChannels(), numSamples);
                view.clear();

                if (view.getNumChannels() > 0)
                {
                    view.copyFrom (0, 0, left, numSamples);

                    if (slot.mainInputs == 1)
                    {
                        view.addFrom (0, 0, right, numSamples);
                        view.applyGain (0, 0, numSamples, 0.5f);
                    }
                    else if (view.getNumChannels() > 1)
                    {
                        view.copyFrom (1, 0, right, numSamples);
                    }

                    slot.midi.clear();
                    slot.instance->processBlock (view, slot.midi);

                    juce::FloatVectorOperations::copy (left, view.getReadPointer (0), numSamples);
                    juce::FloatVectorOperations::copy (right, view.getReadPointer (slot.mainOutputs > 1 ? 1 : 0), numSamples);
                }
            }

            pluginLatency = (instrument.instance != nullptr ? instrument.instance->getLatencySamples() : 0)
                          + (effect.instance != nullptr ? effect.instance->getLatencySamples() : 0);

            deferredMidi.clear();
        }
        else
        {
            // A plugin swap holds the lock for an instant. What arrives meanwhile plays in the
            // next chunk, in order, so a note-off can't go missing and leave a note stuck.
            for (const auto metadata : midi)
                deferredMidi.addEvent (metadata.data, metadata.numBytes, 0);
        }
    }

    processChorus (left, right, numSamples);
    processDelay (left, right, numSamples);

    const auto wantReverb = reverbEnabled.load (std::memory_order_relaxed);
    const auto wantedReverbMix = reverbMix.load (std::memory_order_relaxed);
    const auto wantedReverbSize = reverbSize.load (std::memory_order_relaxed);
    const auto wantedReverbDamping = reverbDamping.load (std::memory_order_relaxed);

    if (wantReverb && wantedReverbMix > 0.0f)
    {
        if (wantedReverbMix != appliedReverbMix
            || wantedReverbSize != appliedReverbSize
            || wantedReverbDamping != appliedReverbDamping)
        {
            juce::Reverb::Parameters parameters;
            parameters.roomSize = wantedReverbSize;
            parameters.damping = wantedReverbDamping;
            parameters.width = 1.0f;
            parameters.dryLevel = 0.5f;   // Reverb scales this by 2, so the dry level stays at unity.
            parameters.wetLevel = wantedReverbMix * 0.16f;
            reverb.setParameters (parameters);
            appliedReverbMix = wantedReverbMix;
            appliedReverbSize = wantedReverbSize;
            appliedReverbDamping = wantedReverbDamping;
        }

        reverb.processStereo (left, right, numSamples);
        wasReverbEnabled = true;
    }
    else if (wasReverbEnabled)
    {
        reverb.reset();
        wasReverbEnabled = false;
    }

    // Takes are recorded ahead of the volume and limiter, so the sample's level doesn't
    // depend on how loud the monitors happened to be.
    // Plugin latency makes the audio late, so the MIDI is delayed to stay lined up with it.
    capture.push (left, right, numSamples, midi, pluginLatency);

    // MIDI CC 7 (Channel Volume) from hardware controllers updates the monitor volume.
    for (const auto metadata : midi)
    {
        const auto message = metadata.getMessage();

        if (message.isControllerOfType (7))
        {
            const auto norm = juce::jlimit (0.0f, 1.0f, (float) message.getControllerValue() / 127.0f);
            volume.store (monitorGainForPosition (norm * maxVolumePosition), std::memory_order_relaxed);
            midiVolumeValue.store (norm, std::memory_order_relaxed);
            midiVolumeRevision.fetch_add (1, std::memory_order_relaxed);
        }
    }

    const auto targetVolume = volume.load (std::memory_order_relaxed);
    mixBuffer.applyGainRamp (0, numSamples, appliedVolume, targetVolume);
    appliedVolume = targetVolume;

    if (previewActive.load (std::memory_order_relaxed))
    {
        juce::AudioSourceChannelInfo info (&previewBuffer, 0, numSamples);
        previewTransport.getNextAudioBlock (info);

        // The end of a selection fades out on time. The transport keeps being pulled in silence
        // until the UI stops it, because stop() waits for this callback to notice.
        const auto framesLeft = previewFramesLeft.fetch_sub (numSamples, std::memory_order_relaxed);
        const auto fadeFrames = (int64_t) juce::jmax (1.0, 0.005 * currentSampleRate);

        if (framesLeft < numSamples + fadeFrames)
        {
            for (int channel = 0; channel < 2; ++channel)
            {
                auto* samples = previewBuffer.getWritePointer (channel);

                for (int i = 0; i < numSamples; ++i)
                    samples[i] *= juce::jlimit (0.0f, 1.0f, (float) (framesLeft - i) / (float) fadeFrames);
            }
        }

        mixBuffer.addFrom (0, 0, previewBuffer, 0, 0, numSamples, targetVolume);
        mixBuffer.addFrom (1, 0, previewBuffer, 1, 0, numSamples, targetVolume);
    }

    for (int i = 0; i < numSamples; ++i)
    {
        left[i] = softClip (left[i]);
        right[i] = softClip (right[i]);
    }

    for (int channel = 0; channel < numOutputs; ++channel)
    {
        if (outputs[channel] == nullptr)
            continue;

        if (channel < 2)
        {
            const auto* source = numOutputs == 1 ? nullptr : (channel == 0 ? left : right);

            if (source != nullptr)
            {
                juce::FloatVectorOperations::copy (outputs[channel] + offset, source, numSamples);
            }
            else
            {
                juce::FloatVectorOperations::copy (outputs[channel] + offset, left, numSamples);
                juce::FloatVectorOperations::add (outputs[channel] + offset, right, numSamples);
                juce::FloatVectorOperations::multiply (outputs[channel] + offset, 0.5f, numSamples);
            }
        }
        else
        {
            juce::FloatVectorOperations::clear (outputs[channel] + offset, numSamples);
        }
    }
}

void Engine::processChorus (float* left, float* right, int numSamples) noexcept
{
    const auto enabled = chorusEnabled.load (std::memory_order_relaxed);
    const auto mix = chorusMix.load (std::memory_order_relaxed);
    const auto bufSize = chorusBuffer.getNumSamples();

    if (! enabled || mix <= 0.0f || bufSize <= 4 || currentSampleRate <= 0.0)
    {
        if (wasChorusEnabled)
        {
            chorusBuffer.clear();
            wasChorusEnabled = false;
        }

        return;
    }

    wasChorusEnabled = true;

    const auto rateHz = chorusRateHz.load (std::memory_order_relaxed);
    const auto depth = chorusDepth.load (std::memory_order_relaxed);
    const auto baseDelay = 0.012f * (float) currentSampleRate;
    const auto modDepth = depth * 0.008f * (float) currentSampleRate;
    const auto phaseInc = (double) rateHz / currentSampleRate;
    constexpr double twoPi = 6.2831853071795864769;

    auto* bufL = chorusBuffer.getWritePointer (0);
    auto* bufR = chorusBuffer.getWritePointer (1);

    const auto readInterp = [bufSize] (const float* buf, int writePos, float delaySamples) noexcept -> float
    {
        auto readPos = (float) writePos - delaySamples;

        while (readPos < 0.0f)
            readPos += (float) bufSize;

        const int i0 = (int) readPos % bufSize;
        const int i1 = (i0 + 1) % bufSize;
        const float frac = readPos - std::floor (readPos);
        return buf[i0] + frac * (buf[i1] - buf[i0]);
    };

    const float dryGain = 1.0f - mix * 0.35f;

    for (int i = 0; i < numSamples; ++i)
    {
        const float inL = left[i];
        const float inR = right[i];

        const float lfoL = (float) std::sin (twoPi * chorusPhase);
        const float lfoR = (float) std::cos (twoPi * chorusPhase);
        chorusPhase += phaseInc;

        if (chorusPhase >= 1.0)
            chorusPhase -= 1.0;

        const float dL = juce::jlimit (1.0f, (float) (bufSize - 2), baseDelay + lfoL * modDepth);
        const float dR = juce::jlimit (1.0f, (float) (bufSize - 2), baseDelay + lfoR * modDepth);

        const float wetL = readInterp (bufL, chorusWritePos, dL);
        const float wetR = readInterp (bufR, chorusWritePos, dR);

        bufL[chorusWritePos] = inL;
        bufR[chorusWritePos] = inR;
        chorusWritePos = (chorusWritePos + 1) % bufSize;

        left[i] = inL * dryGain + wetL * mix;
        right[i] = inR * dryGain + wetR * mix;
    }
}

void Engine::processDelay (float* left, float* right, int numSamples) noexcept
{
    const auto enabled = delayEnabled.load (std::memory_order_relaxed);
    const auto mix = delayMix.load (std::memory_order_relaxed);
    const auto bufSize = delayBuffer.getNumSamples();

    if (! enabled || mix <= 0.0f || bufSize <= 4 || currentSampleRate <= 0.0)
    {
        if (wasDelayEnabled)
        {
            delayBuffer.clear();
            delayDampL = 0.0f;
            delayDampR = 0.0f;
            wasDelayEnabled = false;
        }

        return;
    }

    wasDelayEnabled = true;

    const auto targetMs = delayTimeMs.load (std::memory_order_relaxed);
    const auto feedback = delayFeedback.load (std::memory_order_relaxed);
    const auto targetSamples = juce::jlimit (1.0f, (float) (bufSize - 4), targetMs * 0.001f * (float) currentSampleRate);

    auto* bufL = delayBuffer.getWritePointer (0);
    auto* bufR = delayBuffer.getWritePointer (1);

    const auto readInterp = [bufSize] (const float* buf, int writePos, float delaySamples) noexcept -> float
    {
        auto readPos = (float) writePos - delaySamples;

        while (readPos < 0.0f)
            readPos += (float) bufSize;

        const int i0 = (int) readPos % bufSize;
        const int i1 = (i0 + 1) % bufSize;
        const float frac = readPos - std::floor (readPos);
        return buf[i0] + frac * (buf[i1] - buf[i0]);
    };

    for (int i = 0; i < numSamples; ++i)
    {
        smoothedDelaySamples += (targetSamples - smoothedDelaySamples) * 0.001f;

        const float dL = juce::jlimit (1.0f, (float) (bufSize - 2), smoothedDelaySamples);
        const float dR = juce::jlimit (1.0f, (float) (bufSize - 2), smoothedDelaySamples * 1.015f);

        const float tapL = readInterp (bufL, delayWritePos, dL);
        const float tapR = readInterp (bufR, delayWritePos, dR);

        // Gentle low-pass damping in the feedback path so repeats sit warmly behind the piano.
        delayDampL += 0.45f * (tapL - delayDampL);
        delayDampR += 0.45f * (tapR - delayDampR);

        const float inL = left[i];
        const float inR = right[i];

        bufL[delayWritePos] = inL + delayDampL * feedback;
        bufR[delayWritePos] = inR + delayDampR * feedback;
        delayWritePos = (delayWritePos + 1) % bufSize;

        left[i] = inL + tapL * mix;
        right[i] = inR + tapR * mix;
    }
}

void Engine::trackPreviewEvent (const TakeMidi& event) noexcept
{
    if (event.length != 3)
        return;

    const auto status = event.bytes[0] & 0xf0;
    const auto channelBit = (uint16_t) (1u << (event.bytes[0] & 0x0f));

    if (status == 0x90 && event.bytes[2] > 0)
        previewHeldNotes[event.bytes[1] & 0x7f] |= channelBit;
    else if (status == 0x80 || status == 0x90)
        previewHeldNotes[event.bytes[1] & 0x7f] &= (uint16_t) ~channelBit;
    else if (status == 0xb0 && event.bytes[1] == 64)
        previewPedalChannels = (uint16_t) (event.bytes[2] >= 64 ? previewPedalChannels | channelBit : previewPedalChannels & ~channelBit);
    else if (status == 0xb0 && event.bytes[1] == 1)
        previewModWheelChannels = (uint16_t) (event.bytes[2] > 0 ? previewModWheelChannels | channelBit : previewModWheelChannels & ~channelBit);
}

void Engine::releasePreviewNotes (int samplePosition) noexcept
{
    // Real note-offs, because a VST3 instrument may not respond to all-notes-off.
    for (int note = 0; note < 128; ++note)
    {
        for (int channel = 0; previewHeldNotes[(size_t) note] != 0 && channel < 16; ++channel)
        {
            if ((previewHeldNotes[(size_t) note] & (1u << channel)) != 0)
            {
                const uint8_t off[] = { (uint8_t) (0x80 | channel), (uint8_t) note, 0 };
                mergedMidi.addEvent (off, 3, samplePosition);
                previewHeldNotes[(size_t) note] &= (uint16_t) ~(1u << channel);
            }
        }
    }

    const auto resetController = [&] (uint16_t& channels, uint8_t controller)
    {
        for (int channel = 0; channels != 0 && channel < 16; ++channel)
        {
            if ((channels & (1u << channel)) != 0)
            {
                const uint8_t reset[] = { (uint8_t) (0xb0 | channel), controller, 0 };
                mergedMidi.addEvent (reset, 3, samplePosition);
                channels &= (uint16_t) ~(1u << channel);
            }
        }
    };

    resetController (previewPedalChannels, 64);
    resetController (previewModWheelChannels, 1);
}

void Engine::mergeMidiPreview (const juce::MidiBuffer& live, int numSamples) noexcept
{
    mergedMidi.clear();

    // Playing a key takes over from the preview, so it never ends up in a recording.
    if (midiPreviewActive.load (std::memory_order_relaxed))
    {
        for (const auto metadata : live)
        {
            if ((metadata.data[0] & 0xf0) == 0x90 && metadata.numBytes == 3 && metadata.data[2] > 0)
            {
                midiPreviewActive = false;
                midiPreviewNeedsNotesOff = true;
                break;
            }
        }
    }

    if (midiPreviewNeedsNotesOff.exchange (false))
        releasePreviewNotes (0);

    if (midiPreviewActive.load (std::memory_order_relaxed))
    {
        const auto position = midiPreviewPosition.load (std::memory_order_relaxed);

        for (; midiPreviewIndex < midiPreviewEvents.size() && midiPreviewEvents[midiPreviewIndex].frame < position + numSamples; ++midiPreviewIndex)
        {
            const auto& event = midiPreviewEvents[midiPreviewIndex];
            trackPreviewEvent (event);
            mergedMidi.addEvent (event.bytes, (int) event.length, (int) juce::jmax ((int64_t) 0, event.frame - position));
        }

        midiPreviewPosition.store (position + numSamples, std::memory_order_relaxed);

        if (position + numSamples >= midiPreviewLength)
        {
            midiPreviewActive = false;
            releasePreviewNotes (numSamples - 1);
        }
    }

    mergedMidi.addEvents (live, 0, numSamples, 0);
}

//==============================================================================
std::vector<Engine::PluginEntry> Engine::listInstalledPlugins()
{
    std::vector<PluginEntry> entries;
    juce::VST3PluginFormat format;

    for (const auto& path : format.searchPathsForPlugins (format.getDefaultLocationsToSearch(), true, false))
    {
        const juce::File file (path);
        entries.push_back ({ file.getFileNameWithoutExtension(), file });
    }

    std::sort (entries.begin(), entries.end(), [] (const PluginEntry& a, const PluginEntry& b)
    {
        return a.name.compareIgnoreCase (b.name) < 0;
    });

    return entries;
}

PluginSlot& Engine::slotFor (SlotKind kind) noexcept
{
    return kind == SlotKind::instrument ? instrument : effect;
}

const PluginSlot& Engine::slotFor (SlotKind kind) const noexcept
{
    return kind == SlotKind::instrument ? instrument : effect;
}

juce::AudioPluginInstance* Engine::getPlugin (SlotKind kind) const noexcept
{
    return slotFor (kind).instance.get();
}

juce::File Engine::getPluginFile (SlotKind kind) const
{
    return slotFor (kind).file;
}

juce::File Engine::stateFileFor (const juce::File& pluginFile) const
{
    return settingsFolder().getChildFile ("plugins")
                           .getChildFile (juce::File::createLegalFileName (pluginFile.getFileNameWithoutExtension()) + ".state");
}

void Engine::preparePlugin (PluginSlot& slot)
{
    auto& plugin = *slot.instance;

    plugin.disableNonMainBuses();
    plugin.setRateAndBufferSizeDetails (currentSampleRate, currentBlockSize);
    plugin.prepareToPlay (currentSampleRate, currentBlockSize);

    slot.mainInputs = plugin.getMainBusNumInputChannels();
    slot.mainOutputs = plugin.getMainBusNumOutputChannels();

    const auto channels = juce::jmax (2, plugin.getTotalNumInputChannels(), plugin.getTotalNumOutputChannels());
    slot.buffer.setSize (channels, currentBlockSize);
    slot.midi.ensureSize (4096);
}

juce::String Engine::loadPlugin (const juce::File& file, SlotKind& kind)
{
    // A new instrument wouldn't get the note-ons of a preview's sounding notes.
    stopPreview();

    juce::VST3PluginFormat format;
    juce::OwnedArray<juce::PluginDescription> descriptions;
    format.findAllTypesForFile (descriptions, file.getFullPathName());

    if (descriptions.isEmpty())
        return file.getFileNameWithoutExtension() + " could not be read as a VST3 plugin.";

    // A file can hold several plugins. Instruments win, since that's what this app is for.
    const juce::PluginDescription* chosen = descriptions[0];

    for (const auto* description : descriptions)
    {
        if (description->isInstrument)
        {
            chosen = description;
            break;
        }
    }

    juce::String error;
    auto loaded = pluginFormats.createPluginInstance (*chosen, currentSampleRate, currentBlockSize, error);

    if (loaded == nullptr)
        return error.isNotEmpty() ? error : file.getFileNameWithoutExtension() + " failed to load.";

    kind = chosen->isInstrument ? SlotKind::instrument : SlotKind::effect;

    PluginSlot incoming;
    incoming.instance = std::move (loaded);
    incoming.file = file;

    if (const auto state = stateFileFor (file); state.existsAsFile())
    {
        juce::MemoryBlock block;

        if (state.loadFileAsData (block) && block.getSize() > 0)
            incoming.instance->setStateInformation (block.getData(), (int) block.getSize());
    }

    preparePlugin (incoming);

    savePluginState (kind);

    {
        const juce::SpinLock::ScopedLockType lock (pluginLock);
        std::swap (slotFor (kind), incoming);

        if (kind == SlotKind::instrument)
            releaseBuiltinVoices = true;
    }

    if (incoming.instance != nullptr)
        incoming.instance->releaseResources();

    return {};
}

void Engine::savePluginState (SlotKind kind)
{
    auto& slot = slotFor (kind);

    if (slot.instance == nullptr)
        return;

    juce::MemoryBlock block;
    slot.instance->getStateInformation (block);

    if (block.getSize() > 0)
    {
        const auto file = stateFileFor (slot.file);
        file.getParentDirectory().createDirectory();
        file.replaceWithData (block.getData(), block.getSize());
    }
}

void Engine::removePlugin (SlotKind kind)
{
    stopPreview();
    savePluginState (kind);

    PluginSlot outgoing;

    {
        const juce::SpinLock::ScopedLockType lock (pluginLock);
        std::swap (slotFor (kind), outgoing);
    }

    if (outgoing.instance != nullptr)
        outgoing.instance->releaseResources();
}

//==============================================================================
void Engine::playPreview (const juce::File& file, double startSeconds, double endSeconds)
{
    stopPreview();

    if (file.hasFileExtension ("mid"))
    {
        startMidiPreview (file, startSeconds, endSeconds);
        return;
    }

    auto* reader = previewFormats.createReaderFor (file);

    if (reader == nullptr)
        return;

    const auto sourceRate = reader->sampleRate;
    previewSource = std::make_unique<juce::AudioFormatReaderSource> (reader, true);
    previewTransport.setSource (previewSource.get(), 32768, &previewThread, sourceRate);
    previewTransport.setPosition (startSeconds);
    previewFramesLeft = (int64_t) ((endSeconds - startSeconds) * currentSampleRate);
    previewFile = file;

    // The read-ahead thread needs a moment, or a short sample would lose its attack to silence.
    juce::Thread::sleep (25);

    previewTransport.start();
    previewActive = true;
}

void Engine::stopPreview()
{
    if (midiPreviewActive.exchange (false))
        midiPreviewNeedsNotesOff = true;

    // stop() waits for the audio callback to notice, so it has to come before the callback
    // stops pulling. Dropping the source closes the file, so the take can be moved or deleted.
    previewTransport.stop();
    previewActive = false;
    previewTransport.setSource (nullptr);
    previewSource.reset();
    previewFile = {};
}

void Engine::startMidiPreview (const juce::File& file, double startSeconds, double endSeconds)
{
    std::vector<TakeMidi> events;

    for (const auto* holder : takeFiles::readMidiRange (file, startSeconds, endSeconds))
    {
        const auto& message = holder->message;

        if (message.getRawDataSize() <= 3 && ! message.isMetaEvent())
        {
            TakeMidi event;
            event.frame = (int64_t) (message.getTimeStamp() * currentSampleRate);
            event.length = (uint8_t) message.getRawDataSize();
            std::copy_n (message.getRawData(), event.length, event.bytes);
            events.push_back (event);
        }
    }

    {
        const juce::SpinLock::ScopedLockType lock (pluginLock);
        std::swap (midiPreviewEvents, events);
        midiPreviewIndex = 0;
        midiPreviewPosition = 0;
        midiPreviewLength = (int64_t) ((endSeconds - startSeconds) * currentSampleRate);
        midiPreviewStart = startSeconds;
        midiPreviewActive = true;
    }

    previewFile = file;
}

bool Engine::isPreviewing() const noexcept
{
    if (midiPreviewActive.load())
        return true;

    return previewActive.load() && previewTransport.isPlaying() && previewFramesLeft.load() > 0;
}

double Engine::getPreviewPosition() const noexcept
{
    if (midiPreviewActive.load())
        return midiPreviewStart + (double) midiPreviewPosition.load() / currentSampleRate;

    return previewTransport.getCurrentPosition();
}

} // namespace sp
