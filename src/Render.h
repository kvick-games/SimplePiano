#pragma once

#include <juce_audio_utils/juce_audio_utils.h>

namespace sp
{

class Engine;

struct RenderOptions
{
    double sampleRate = 48000.0;

    /** The file is one cycle of a loop. It is played round and round and the last cycle is
        written, so reverb, delay and ringing strings carry across the join. */
    bool loop = false;

    /** Added after the end so the sound can die away. Loops don't use it. */
    double tailSeconds = 4.0;
};

/**
    Plays a MIDI file through the engine's current sound into a 24-bit stereo WAV, as fast as
    the machine allows. The file's end-of-track mark sets its length, so a loop can end on a rest.

    The engine must have no device open and no capture thread: this prepares it itself.
    Returns an error, or an empty string.
*/
juce::String renderMidiToWav (Engine&, const juce::File& mid, const juce::File& wav, const RenderOptions&);

} // namespace sp
