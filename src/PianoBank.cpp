#include "PianoBank.h"

#include <thread>

#if JUCE_WINDOWS
 #define WIN32_LEAN_AND_MEAN
 #define NOMINMAX
 #include <windows.h>
#endif

namespace sp
{

namespace
{
    // Per-root corrections in cents, from the "retuned" table that ships with the
    // Salamander instrument. Lowest root (A0) first.
    constexpr int retuneCents[PianoBank::numRoots] =
    {
         10,  13,  11,  -3,  -9,  -9, -11,  -7,  -4,   0,
         -6,  -3,  -3,  -6,  -3,   0,  -4,  -8,  -8,  -5,
         -7,  -8, -12, -13, -12, -17, -17, -27, -38, -38
    };

    struct PackEntry
    {
        int root = 0, layer = 0;
        uint32_t offset = 0, size = 0;
    };

    uint32_t readU32 (const uint8_t* p) noexcept
    {
        return (uint32_t) p[0] | ((uint32_t) p[1] << 8) | ((uint32_t) p[2] << 16) | ((uint32_t) p[3] << 24);
    }

    bool parsePack (const uint8_t* data, size_t size, std::vector<PackEntry>& entries)
    {
        constexpr size_t headerSize = 12, entrySize = 16;

        if (size < headerSize || std::memcmp (data, "DTPP", 4) != 0 || readU32 (data + 4) != 1)
            return false;

        const auto count = readU32 (data + 8);

        if (headerSize + count * entrySize > size)
            return false;

        entries.reserve (count);

        for (uint32_t i = 0; i < count; ++i)
        {
            const auto* p = data + headerSize + i * entrySize;
            PackEntry entry;
            entry.root = p[0];
            entry.layer = p[1];
            entry.offset = readU32 (p + 4);
            entry.size = readU32 (p + 8);

            if ((size_t) entry.offset + entry.size > size)
                return false;

            entries.push_back (entry);
        }

        return true;
    }

    void decodeInto (PianoSample& sample, const uint8_t* data, size_t size)
    {
        juce::OggVorbisAudioFormat format;
        std::unique_ptr<juce::AudioFormatReader> reader (
            format.createReaderFor (new juce::MemoryInputStream (data, size, false), true));

        if (reader == nullptr || reader->lengthInSamples <= 0)
            return;

        const auto total = (int) reader->lengthInSamples;
        sample.frames.resize ((size_t) total * 2);
        sample.numFrames = total;
        sample.sampleRate = reader->sampleRate;

        juce::AudioBuffer<float> buffer (2, 16384);

        for (int position = 0; position < total;)
        {
            const auto count = juce::jmin (buffer.getNumSamples(), total - position);
            reader->read (&buffer, 0, count, position, true, true);

            const auto* left = buffer.getReadPointer (0);
            const auto* right = buffer.getReadPointer (1);
            auto* out = sample.frames.data() + (size_t) position * 2;

            for (int i = 0; i < count; ++i)
            {
                out[i * 2]     = (int16_t) juce::jlimit (-32767.0f, 32767.0f, left[i] * 32767.0f);
                out[i * 2 + 1] = (int16_t) juce::jlimit (-32767.0f, 32767.0f, right[i] * 32767.0f);
            }

            position += count;
        }
    }
}

PianoBank::~PianoBank()
{
    stopping = true;

    for (auto& worker : workers)
        if (worker.joinable())
            worker.join();
}

void PianoBank::startLoading (const void* packData, size_t packSize)
{
    const auto* data = static_cast<const uint8_t*> (packData);
    auto entries = std::make_shared<std::vector<PackEntry>>();

    if (data == nullptr || ! parsePack (data, packSize, *entries))
        return;

    // The middle layers come first, so a note played during loading sounds natural.
    static constexpr int layerPriority[numLayers] = { 2, 3, 1, 0 };
    std::stable_sort (entries->begin(), entries->end(), [] (const PackEntry& a, const PackEntry& b)
    {
        return layerPriority[a.layer & 3] < layerPriority[b.layer & 3];
    });

    auto next = std::make_shared<std::atomic<size_t>> (0);
    const auto threads = juce::jlimit (1, 8, (int) std::thread::hardware_concurrency() - 1);

    for (int t = 0; t < threads; ++t)
    {
        workers.emplace_back ([this, entries, next, data]
        {
            for (;;)
            {
                if (stopping.load())
                    return;

                const auto index = next->fetch_add (1);

                if (index >= entries->size())
                    return;

                const auto& entry = (*entries)[index];
                const auto rootIndex = (entry.root - lowestRoot) / rootStep;

                if (rootIndex >= 0 && rootIndex < numRoots && entry.layer >= 0 && entry.layer < numLayers)
                {
                    auto& sample = samples[(size_t) rootIndex][(size_t) entry.layer];
                    sample.rootNote = entry.root;
                    sample.tuningRatio = (float) std::pow (2.0, retuneCents[rootIndex] / 1200.0);
                    decodeInto (sample, data + entry.offset, entry.size);

                    if (sample.numFrames > 0)
                        sample.ready = true;
                }

                loaded.fetch_add (1);
            }
        });
    }
}

const PianoSample* PianoBank::find (int rootIndex, int layer) const noexcept
{
    rootIndex = juce::jlimit (0, numRoots - 1, rootIndex);

    for (int distance = 0; distance < numLayers; ++distance)
    {
        for (const auto candidate : { layer - distance, layer + distance })
        {
            if (candidate >= 0 && candidate < numLayers)
            {
                const auto& sample = samples[(size_t) rootIndex][(size_t) candidate];

                if (sample.ready.load (std::memory_order_acquire))
                    return &sample;
            }
        }
    }

    return nullptr;
}

int PianoBank::rootIndexForNote (int note) noexcept
{
    const auto index = (int) std::lround ((double) (note - lowestRoot) / (double) rootStep);
    return juce::jlimit (0, numRoots - 1, index);
}

const void* getEmbeddedPianoPack (size_t& sizeInBytes)
{
    sizeInBytes = 0;

   #if JUCE_WINDOWS
    if (auto* resource = FindResourceW (nullptr, L"PIANOPACK", MAKEINTRESOURCEW (10)))   // 10 is RT_RCDATA
    {
        if (auto* loaded = LoadResource (nullptr, resource))
        {
            sizeInBytes = (size_t) SizeofResource (nullptr, resource);
            return LockResource (loaded);
        }
    }
   #endif

    return nullptr;
}

} // namespace sp
