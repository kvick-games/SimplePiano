#include "Synth.h"

namespace sp
{

namespace
{
    constexpr float twoPi = juce::MathConstants<float>::twoPi;

    // Salamander layers v4, v8, v12 and v16 sit at about these points on the velocity scale.
    constexpr float layerVelocities[PianoBank::numLayers] = { 0.22f, 0.48f, 0.74f, 1.0f };

    constexpr int soundingRangeLow = 21, soundingRangeHigh = 108;

    float noteFrequency (int note) noexcept
    {
        return 440.0f * std::pow (2.0f, ((float) note - 69.0f) / 12.0f);
    }

    /** Catmull-Rom interpolation over four 16-bit samples, returning -1..1. */
    inline float hermite (float a, float b, float c, float d, float t) noexcept
    {
        const auto c1 = 0.5f * (c - a);
        const auto c2 = a - 2.5f * b + 2.0f * c - 0.5f * d;
        const auto c3 = 0.5f * (d - a) + 1.5f * (b - c);
        return (((c3 * t + c2) * t + c1) * t + b) / 32768.0f;
    }

    inline float sine (float phase) noexcept { return std::sin (phase * twoPi); }

    inline float wrap (float phase) noexcept { return phase >= 1.0f ? phase - std::floor (phase) : phase; }

    /** A band-limited correction for a sawtooth's jump. */
    inline float polyBlep (float t, float dt) noexcept
    {
        if (t < dt)
        {
            t /= dt;
            return t + t - t * t - 1.0f;
        }

        if (t > 1.0f - dt)
        {
            t = (t - 1.0f) / dt;
            return t * t + t + t + 1.0f;
        }

        return 0.0f;
    }

    inline float saw (float phase, float increment) noexcept
    {
        return 2.0f * phase - 1.0f - polyBlep (phase, increment);
    }
}

void BuiltinSynth::prepare (double newSampleRate)
{
    sampleRate = newSampleRate;
    sustainDown = false;
    targetExpression = 1.0f;
    currentExpression = 1.0f;
    expressionSmoothing = 1.0f - std::exp (-1.0f / (0.008f * (float) juce::jmax (1.0, sampleRate)));

    for (auto& voice : voices)
        voice.stage = Stage::off;

    sustainDown = false;
}

float BuiltinSynth::timeToCoefficient (float seconds) const noexcept
{
    // Falls to -60 dB in the given time.
    return std::pow (0.001f, 1.0f / juce::jmax (1.0f, seconds * (float) sampleRate));
}

int BuiltinSynth::activeVoices() const noexcept
{
    int count = 0;

    for (const auto& voice : voices)
        if (voice.stage != Stage::off)
            ++count;

    return count;
}

BuiltinSynth::Voice& BuiltinSynth::allocateVoice() noexcept
{
    for (auto& voice : voices)
        if (voice.stage == Stage::off)
            return voice;

    // All in use: take the oldest released note, or failing that the oldest note.
    Voice* oldest = nullptr;

    for (auto& voice : voices)
        if (! voice.keyDown && (oldest == nullptr || voice.startOrder < oldest->startOrder))
            oldest = &voice;

    if (oldest == nullptr)
        for (auto& voice : voices)
            if (oldest == nullptr || voice.startOrder < oldest->startOrder)
                oldest = &voice;

    return *oldest;
}

void BuiltinSynth::setupPiano (Voice& voice, int note, float velocity) noexcept
{
    const auto preset = voice.preset;
    const auto clamped = juce::jlimit (soundingRangeLow, soundingRangeHigh, note);
    const auto rootIndex = PianoBank::rootIndexForNote (clamped);

    // Felt reaches for the softer recordings, so even a hard hit stays gentle.
    const auto layerVelocity = preset == Preset::felt ? velocity * 0.72f : velocity;

    auto lowerLayer = 0;

    while (lowerLayer < PianoBank::numLayers - 2 && layerVelocity > layerVelocities[lowerLayer + 1])
        ++lowerLayer;

    const auto span = layerVelocities[lowerLayer + 1] - layerVelocities[lowerLayer];
    const auto blend = juce::jlimit (0.0f, 1.0f, (layerVelocity - layerVelocities[lowerLayer]) / span);

    voice.sampleA = bank.find (rootIndex, lowerLayer);
    voice.sampleB = bank.find (rootIndex, lowerLayer + 1);

    if (voice.sampleA == nullptr && voice.sampleB == nullptr)
    {
        voice.stage = Stage::off;
        return;
    }

    const auto gainUp = std::sin (blend * juce::MathConstants<float>::halfPi);
    const auto gainDown = std::cos (blend * juce::MathConstants<float>::halfPi);
    voice.gainA = gainDown;
    voice.gainB = gainUp;

    if (voice.sampleA == voice.sampleB)
    {
        voice.gainA = 1.0f;
        voice.sampleB = nullptr;
    }

    // Below the softest layer the note gets quieter, extending the range of touch.
    const auto softest = layerVelocities[0];
    const auto softScale = layerVelocity < softest ? std::pow (juce::jmax (0.02f, layerVelocity / softest), 1.2f) : 1.0f;

    const auto* reference = voice.sampleA != nullptr ? voice.sampleA : voice.sampleB;
    const auto semitones = (float) (note - reference->rootNote);
    voice.increment = reference->sampleRate / sampleRate * std::pow (2.0f, semitones / 12.0f) * reference->tuningRatio;
    voice.position = 0.0;
    voice.lowLeft = voice.lowRight = 0.0f;

    // The layers span only about 10 dB, so velocity also sets the level. This is the
    // amp_veltrack of 73 that the Salamander SFZ uses, which doubles the range of touch.
    voice.gain = softScale * 0.5f * (0.27f + 0.73f * velocity * velocity);
    voice.attackStep = 1.0f;
    voice.envelope = 1.0f;
    voice.filterCoefficient = 0.0f;
    voice.brightAmount = 0.0f;

    if (preset == Preset::felt)
    {
        const auto cutoff = 500.0f + 1500.0f * velocity + 18.0f * (float) (note - 21);
        voice.filterCoefficient = 1.0f - std::exp (-twoPi * cutoff / (float) sampleRate);
        voice.attackStep = 1.0f / (0.006f * (float) sampleRate);
        voice.envelope = 0.0f;
        voice.gain *= 1.5f;
    }
    else if (preset == Preset::bright)
    {
        voice.filterCoefficient = 1.0f - std::exp (-twoPi * 2600.0f / (float) sampleRate);
        voice.brightAmount = 0.9f;
        voice.gain *= 0.85f;
    }

    voice.stage = voice.attackStep < 1.0f ? Stage::attack : Stage::sustain;

    // Real pianos have no dampers on the top strings, so high notes ring after release.
    const auto releaseSeconds = note >= 90 ? 1.2f : juce::jmap ((float) note, 21.0f, 90.0f, 0.55f, 0.22f);
    voice.releaseCoefficient = timeToCoefficient (preset == Preset::felt ? releaseSeconds * 1.4f : releaseSeconds);
    voice.decayCoefficient = 1.0f;
}

void BuiltinSynth::setupSynth (Voice& voice, int note, float velocity) noexcept
{
    const auto frequency = noteFrequency (note);
    voice.baseIncrement = frequency / (float) sampleRate;
    std::fill (std::begin (voice.phases), std::end (voice.phases), 0.0f);

    switch (voice.preset)
    {
        case Preset::electric:
        {
            const auto decaySeconds = juce::jmap ((float) note, 21.0f, 108.0f, 7.0f, 1.6f);
            voice.decayCoefficient = timeToCoefficient (decaySeconds);
            voice.modulationEnvelope = 0.5f + 2.4f * velocity * velocity;
            voice.modulationDecay = timeToCoefficient (juce::jmap ((float) note, 21.0f, 108.0f, 2.2f, 0.5f));
            voice.tineEnvelope = 0.35f * velocity;
            voice.tineDecay = timeToCoefficient (0.16f);
            voice.gain = 0.34f * (0.35f + 0.65f * velocity);
            voice.releaseCoefficient = timeToCoefficient (0.28f);
            voice.attackStep = 1.0f / (0.0015f * (float) sampleRate);
            voice.envelope = 0.0f;
            voice.stage = Stage::attack;
            break;
        }

        case Preset::organ:
        {
            voice.decayCoefficient = 1.0f;
            voice.clickEnvelope = 0.10f;
            voice.tineDecay = timeToCoefficient (0.012f);
            voice.gain = 0.095f;
            voice.releaseCoefficient = timeToCoefficient (0.06f);
            voice.attackStep = 1.0f / (0.003f * (float) sampleRate);
            voice.envelope = 0.0f;
            voice.stage = Stage::attack;
            break;
        }

        case Preset::pad:
        {
            voice.decayCoefficient = 1.0f;
            voice.gain = 0.13f * (0.5f + 0.5f * velocity);
            voice.filterCoefficient = 1.0f - std::exp (-twoPi * juce::jmin (9000.0f, frequency * 2.5f + 400.0f + 1400.0f * velocity) / (float) sampleRate);
            voice.lowLeft = voice.lowRight = 0.0f;
            voice.releaseCoefficient = timeToCoefficient (1.6f);
            voice.attackStep = 1.0f / (0.45f * (float) sampleRate);
            voice.envelope = 0.0f;
            voice.stage = Stage::attack;
            break;
        }

        case Preset::grand:
        case Preset::felt:
        case Preset::bright:
        case Preset::count:
            break;
    }
}

void BuiltinSynth::startNote (int note, float velocity) noexcept
{
    const auto preset = nextPreset.load (std::memory_order_relaxed);

    // Quickly fade a note that's still ringing, so repeated notes don't pile up.
    for (auto& voice : voices)
    {
        if (voice.stage != Stage::off && voice.note == note)
        {
            voice.keyDown = false;
            voice.sustained = false;
            voice.releaseCoefficient = timeToCoefficient (sustainDown ? 0.35f : 0.12f);
            voice.stage = Stage::release;
        }
    }

    auto& voice = allocateVoice();
    voice = Voice{};
    voice.preset = preset;
    voice.note = note;
    voice.velocity = velocity;
    voice.keyDown = true;
    voice.startOrder = ++noteCounter;
    voice.stage = Stage::sustain;

    if (preset == Preset::grand || preset == Preset::felt || preset == Preset::bright)
        setupPiano (voice, note, velocity);
    else
        setupSynth (voice, note, velocity);
}

void BuiltinSynth::beginRelease (Voice& voice) noexcept
{
    voice.stage = Stage::release;
    voice.sustained = false;
}

void BuiltinSynth::releaseKey (int note) noexcept
{
    for (auto& voice : voices)
    {
        if (voice.stage != Stage::off && voice.note == note && voice.keyDown)
        {
            voice.keyDown = false;

            if (sustainDown)
                voice.sustained = true;
            else if (voice.stage != Stage::release)
                beginRelease (voice);
        }
    }
}

void BuiltinSynth::setSustain (bool down) noexcept
{
    sustainDown = down;

    if (down)
    {
        // Pressing the pedal catches any notes currently in their release tail,
        // just like lifting the dampers on a real piano.
        for (auto& voice : voices)
        {
            if (voice.stage == Stage::release)
            {
                voice.stage = Stage::sustain;
                voice.sustained = true;
            }
        }
    }
    else
    {
        for (auto& voice : voices)
            if (voice.stage != Stage::off && voice.sustained)
                beginRelease (voice);
    }
}

void BuiltinSynth::allNotesOff() noexcept
{
    sustainDown = false;

    for (auto& voice : voices)
    {
        if (voice.stage != Stage::off)
        {
            voice.keyDown = false;
            voice.releaseCoefficient = timeToCoefficient (0.2f);
            beginRelease (voice);
        }
    }
}

void BuiltinSynth::render (float* left, float* right, int numSamples, const juce::MidiBuffer& midi) noexcept
{
    int position = 0;

    for (const auto metadata : midi)
    {
        const auto eventPosition = juce::jlimit (0, numSamples, metadata.samplePosition);

        if (eventPosition > position)
        {
            renderRange (left + position, right + position, eventPosition - position);
            position = eventPosition;
        }

        const auto message = metadata.getMessage();

        if (message.isNoteOn())
            startNote (message.getNoteNumber(), message.getFloatVelocity());
        else if (message.isNoteOff())
            releaseKey (message.getNoteNumber());
        else if (message.isSustainPedalOn())
            setSustain (! invertSustain.load (std::memory_order_relaxed));
        else if (message.isSustainPedalOff())
            setSustain (invertSustain.load (std::memory_order_relaxed));
        else if (message.isControllerOfType (11))
        {
            const auto norm = juce::jlimit (0.0f, 1.0f, (float) message.getControllerValue() / 127.0f);
            targetExpression = norm * norm;
        }
        else if (message.isAllNotesOff() || message.isAllSoundOff())
            allNotesOff();
    }

    if (position < numSamples)
        renderRange (left + position, right + position, numSamples - position);
}

void BuiltinSynth::renderRange (float* left, float* right, int numSamples) noexcept
{
    for (auto& voice : voices)
    {
        switch (voice.stage == Stage::off ? Preset::count : voice.preset)
        {
            case Preset::grand:
            case Preset::felt:
            case Preset::bright:   renderPiano (voice, left, right, numSamples); break;
            case Preset::electric: renderElectric (voice, left, right, numSamples); break;
            case Preset::organ:    renderOrgan (voice, left, right, numSamples); break;
            case Preset::pad:      renderPad (voice, left, right, numSamples); break;
            case Preset::count:    break;
        }
    }

    slowPhase += twoPi * (float) numSamples / (float) sampleRate;

    if (slowPhase > twoPi * 64.0f)
        slowPhase -= twoPi * 64.0f;

    if (currentExpression != 1.0f || targetExpression != 1.0f)
    {
        for (int i = 0; i < numSamples; ++i)
        {
            currentExpression += (targetExpression - currentExpression) * expressionSmoothing;
            left[i] *= currentExpression;
            right[i] *= currentExpression;
        }

        if (std::abs (targetExpression - currentExpression) < 1.0e-5f)
            currentExpression = targetExpression;
    }
}

void BuiltinSynth::renderPiano (Voice& voice, float* left, float* right, int numSamples) noexcept
{
    const auto* a = voice.sampleA;
    const auto* b = voice.sampleB;

    for (int i = 0; i < numSamples; ++i)
    {
        const auto index = (int) voice.position;
        const auto t = (float) (voice.position - (double) index);

        float outLeft = 0.0f, outRight = 0.0f;
        auto anySample = false;

        const auto read = [&] (const PianoSample* sample, float gain)
        {
            if (sample == nullptr || index + 2 >= sample->numFrames)
                return;

            anySample = true;
            const auto* frames = sample->frames.data();
            const auto before = index > 0 ? index - 1 : 0;

            outLeft += gain * hermite ((float) frames[before * 2], (float) frames[index * 2],
                                       (float) frames[(index + 1) * 2], (float) frames[(index + 2) * 2], t);
            outRight += gain * hermite ((float) frames[before * 2 + 1], (float) frames[index * 2 + 1],
                                        (float) frames[(index + 1) * 2 + 1], (float) frames[(index + 2) * 2 + 1], t);
        };

        read (a, voice.gainA);
        read (b, voice.gainB);

        if (! anySample)
        {
            voice.stage = Stage::off;
            return;
        }

        voice.position += voice.increment;

        if (voice.filterCoefficient > 0.0f)
        {
            voice.lowLeft += voice.filterCoefficient * (outLeft - voice.lowLeft);
            voice.lowRight += voice.filterCoefficient * (outRight - voice.lowRight);

            if (voice.brightAmount > 0.0f)
            {
                outLeft += voice.brightAmount * (outLeft - voice.lowLeft);
                outRight += voice.brightAmount * (outRight - voice.lowRight);
            }
            else
            {
                outLeft = voice.lowLeft;
                outRight = voice.lowRight;
            }
        }

        if (voice.stage == Stage::attack)
        {
            voice.envelope += voice.attackStep;

            if (voice.envelope >= 1.0f)
            {
                voice.envelope = 1.0f;
                voice.stage = Stage::sustain;
            }
        }
        else if (voice.stage == Stage::release)
        {
            voice.envelope *= voice.releaseCoefficient;

            if (voice.envelope < 0.0003f)
            {
                voice.stage = Stage::off;
                return;
            }
        }

        const auto level = voice.envelope * voice.gain;
        left[i] += outLeft * level;
        right[i] += outRight * level;
    }
}

void BuiltinSynth::renderElectric (Voice& voice, float* left, float* right, int numSamples) noexcept
{
    constexpr float tremoloHz = 4.6f;
    const auto tremoloStep = twoPi * tremoloHz / (float) sampleRate;
    auto tremolo = slowPhase * tremoloHz;

    for (int i = 0; i < numSamples; ++i)
    {
        auto& carrier = voice.phases[0];
        auto& modulator = voice.phases[1];
        auto& tine = voice.phases[2];

        const auto phaseMod = voice.modulationEnvelope * sine (modulator) + voice.tineEnvelope * sine (tine);
        const auto sample = std::sin (twoPi * carrier + phaseMod) * voice.envelope * voice.gain;

        carrier = wrap (carrier + voice.baseIncrement);
        modulator = wrap (modulator + voice.baseIncrement);
        tine = wrap (tine + voice.baseIncrement * 14.0f);

        voice.modulationEnvelope *= voice.modulationDecay;
        voice.tineEnvelope *= voice.tineDecay;

        if (voice.stage == Stage::attack)
        {
            voice.envelope += voice.attackStep;

            if (voice.envelope >= 1.0f)
            {
                voice.envelope = 1.0f;
                voice.stage = Stage::sustain;
            }
        }
        else if (voice.stage == Stage::sustain)
        {
            voice.envelope *= voice.decayCoefficient;
        }
        else
        {
            voice.envelope *= voice.releaseCoefficient;
        }

        if (voice.stage != Stage::attack && voice.envelope < 0.0002f)
        {
            voice.stage = Stage::off;
            return;
        }

        // A soft stereo tremolo, like the panning on a suitcase electric piano.
        const auto pan = 0.5f + 0.16f * std::sin (tremolo);
        tremolo += tremoloStep;

        left[i] += sample * (1.0f - pan) * 1.41f;
        right[i] += sample * pan * 1.41f;
    }
}

void BuiltinSynth::renderOrgan (Voice& voice, float* left, float* right, int numSamples) noexcept
{
    // Drawbars: 16', 8', 5 1/3', 4', 2 2/3', 2', 1 1/3'.
    static constexpr float ratios[7] = { 0.5f, 1.0f, 1.5f, 2.0f, 3.0f, 4.0f, 6.0f };
    static constexpr float levels[7] = { 0.6f, 0.9f, 0.32f, 0.5f, 0.2f, 0.26f, 0.12f };

    constexpr float vibratoHz = 6.1f;
    const auto vibratoStep = twoPi * vibratoHz / (float) sampleRate;
    auto vibrato = slowPhase * vibratoHz;

    for (int i = 0; i < numSamples; ++i)
    {
        const auto wobble = 1.0f + 0.0016f * std::sin (vibrato);
        vibrato += vibratoStep;

        float sample = 0.0f;

        for (int h = 0; h < 7; ++h)
        {
            const auto step = voice.baseIncrement * ratios[h] * wobble;

            if (step < 0.45f)
            {
                sample += levels[h] * sine (voice.phases[h]);
                voice.phases[h] = wrap (voice.phases[h] + step);
            }
        }

        if (voice.clickEnvelope > 0.0005f)
        {
            noiseState = noiseState * 1664525u + 1013904223u;
            sample += voice.clickEnvelope * ((float) (noiseState >> 16) / 32768.0f - 1.0f);
            voice.clickEnvelope *= voice.tineDecay;
        }

        if (voice.stage == Stage::attack)
        {
            voice.envelope += voice.attackStep;

            if (voice.envelope >= 1.0f)
            {
                voice.envelope = 1.0f;
                voice.stage = Stage::sustain;
            }
        }
        else if (voice.stage == Stage::release)
        {
            voice.envelope *= voice.releaseCoefficient;

            if (voice.envelope < 0.0003f)
            {
                voice.stage = Stage::off;
                return;
            }
        }

        const auto out = sample * voice.envelope * voice.gain;
        left[i] += out;
        right[i] += out;
    }
}

void BuiltinSynth::renderPad (Voice& voice, float* left, float* right, int numSamples) noexcept
{
    constexpr float detuneUp = 1.0043f;     // about 7.5 cents
    constexpr float detuneDown = 0.9957f;

    const auto incrementMid = voice.baseIncrement;
    const auto incrementUp = voice.baseIncrement * detuneUp;
    const auto incrementDown = voice.baseIncrement * detuneDown;

    for (int i = 0; i < numSamples; ++i)
    {
        const auto mid = saw (voice.phases[0], incrementMid);
        const auto up = saw (voice.phases[1], incrementUp);
        const auto down = saw (voice.phases[2], incrementDown);

        voice.phases[0] = wrap (voice.phases[0] + incrementMid);
        voice.phases[1] = wrap (voice.phases[1] + incrementUp);
        voice.phases[2] = wrap (voice.phases[2] + incrementDown);

        voice.lowLeft += voice.filterCoefficient * ((mid + up) - voice.lowLeft);
        voice.lowRight += voice.filterCoefficient * ((mid + down) - voice.lowRight);

        if (voice.stage == Stage::attack)
        {
            voice.envelope += voice.attackStep;

            if (voice.envelope >= 1.0f)
            {
                voice.envelope = 1.0f;
                voice.stage = Stage::sustain;
            }
        }
        else if (voice.stage == Stage::release)
        {
            voice.envelope *= voice.releaseCoefficient;

            if (voice.envelope < 0.0003f)
            {
                voice.stage = Stage::off;
                return;
            }
        }

        const auto level = voice.envelope * voice.gain;
        left[i] += voice.lowLeft * level;
        right[i] += voice.lowRight * level;
    }
}

} // namespace sp
