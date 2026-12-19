#include <juce_audio_utils/juce_audio_utils.h>

#include <iostream>

#include "Engine.h"
#include "Look.h"
#include "MainComponent.h"
#include "Render.h"

namespace sp
{

class MainWindow : public juce::DocumentWindow
{
public:
    MainWindow (Engine& engine, juce::PropertiesFile& settingsToUse)
        : juce::DocumentWindow ("SimplePiano", theme::background, juce::DocumentWindow::allButtons),
          settings (settingsToUse)
    {
        setUsingNativeTitleBar (true);
        component = new MainComponent (engine, settings, false);
        setContentOwned (component, true);
        setResizable (true, false);
        setResizeLimits (680, 460, 4000, 3000);

        const auto saved = settings.getValue ("windowState");

        if (saved.isEmpty() || ! restoreWindowStateFromString (saved))
            centreWithSize (getWidth(), getHeight());

        setVisible (true);
        styleTitleBar (*this);
    }

    void closeButtonPressed() override
    {
        juce::JUCEApplication::getInstance()->systemRequestedQuit();
    }

    MainComponent& getMain() noexcept { return *component; }

    void saveWindowState()
    {
        settings.setValue ("windowState", getWindowStateAsString());
    }

private:
    juce::PropertiesFile& settings;
    MainComponent* component = nullptr;
};

class SimplePianoApplication : public juce::JUCEApplication
{
public:
    const juce::String getApplicationName() override    { return "SimplePiano"; }
    const juce::String getApplicationVersion() override { return JUCE_APPLICATION_VERSION_STRING; }
    
    // A second launch just brings the first window forward. Offscreen checks can always run.
    bool moreThanOneInstanceAllowed() override          { return getCommandLineParameters().contains ("--"); }

    void anotherInstanceStarted (const juce::String&) override
    {
        if (window != nullptr)
        {
            window->setMinimised (false);
            window->toFront (true);
        }
    }

    void initialise (const juce::String& commandLine) override
    {
        juce::ArgumentList args ("SimplePiano", commandLine);

        juce::PropertiesFile::Options options;
        options.applicationName = "settings";
        options.filenameSuffix = ".xml";
        options.storageFormat = juce::PropertiesFile::storeAsXML;
        options.osxLibrarySubFolder = "Application Support";
        settings = std::make_unique<juce::PropertiesFile> (Engine::settingsFolder().getChildFile ("settings.xml"), options);

        if (args.containsOption ("--render"))
        {
            runRender (args);
            quit();
            return;
        }

        engine = std::make_unique<Engine> (takeFiles::rootFolder());

        if (args.containsOption ("--screenshot"))
        {
            runScreenshot (args);
            quit();
            return;
        }

        if (args.containsOption ("--probe-audio"))
        {
            runAudioProbe (args.getValueForOption ("--probe-audio"));
            quit();
            return;
        }

        window = std::make_unique<MainWindow> (*engine, *settings);

        // The window paints first, so the app feels instant even if the audio driver takes a moment.
        // Opening a driver can hold this thread for a second, so give that first frame time to show.
        if (auto* peer = window->getPeer())
            peer->performAnyPendingRepaintsNow();

        juce::Timer::callAfterDelay (60, [this]
        {
            if (window != nullptr)
                window->getMain().startAudio();
        });
    }

    void shutdown() override
    {
        if (window != nullptr)
        {
            window->saveWindowState();
            window->getMain().saveState();
        }

        window.reset();
        engine.reset();

        if (settings != nullptr)
            settings->saveIfNeeded();

        settings.reset();
    }

    void systemRequestedQuit() override
    {
        quit();
    }

private:
    /** Renders the UI to PNG files without ever showing a window. */
    void runScreenshot (const juce::ArgumentList& args)
    {
        const auto mainPath = args.getValueForOption ("--screenshot");
        const auto settingsPath = args.getValueForOption ("--settings-shot");
        const auto notesPath = args.getValueForOption ("--notes-shot");
        const auto arrivalPath = args.getValueForOption ("--arrival-shot");

        juce::PropertiesFile::Options options;
        options.applicationName = "screenshot";
        juce::PropertiesFile throwaway (juce::File::createTempFile (".xml"), options);

        throwaway.setValue ("fxOpen", args.containsOption ("--fx"));
        MainComponent main (*engine, throwaway, true);

        // `--size=680x460` checks a smaller or larger window.
        if (const auto size = args.getValueForOption ("--size"); size.containsChar ('x'))
            main.setSize (size.upToFirstOccurrenceOf ("x", false, false).getIntValue(),
                          size.fromFirstOccurrenceOf ("x", false, false).getIntValue());

        const auto write = [] (const juce::Image& image, const juce::String& path)
        {
            juce::File file (path);
            file.deleteFile();
            juce::FileOutputStream stream (file);
            juce::PNGImageFormat().writeImageToStream (image, stream);
        };

        write (main.createComponentSnapshot (main.getLocalBounds(), true, 1.0f), mainPath);

        if (settingsPath.isNotEmpty())
            write (main.snapshotSettings (540, 580), settingsPath);

        // The launch animation part way through. `--at` is in milliseconds.
        if (arrivalPath.isNotEmpty())
            write (main.snapshotArrival (args.containsOption ("--at") ? args.getValueForOption ("--at").getFloatValue() : 320.0f), arrivalPath);

        if (notesPath.isNotEmpty())
            write (main.snapshotNotes(), notesPath);

        throwaway.getFile().deleteFile();
    }

    /** Renders a MIDI file to a WAV through the built-in sounds, with no window or device. */
    void runRender (const juce::ArgumentList& args)
    {
        const auto pathFor = [&args] (const char* option)
        {
            return juce::File::getCurrentWorkingDirectory().getChildFile (args.getValueForOption (option).unquoted());
        };

        const auto number = [&args] (const char* option, float fallback)
        {
            const auto value = args.getValueForOption (option);
            return value.isEmpty() ? fallback : value.getFloatValue();
        };

        const auto mid = pathFor ("--render");
        const auto wav = args.containsOption ("--wav") ? pathFor ("--wav") : mid.withFileExtension ("wav");

        // Rendered notes are not a performance, so they must never turn up among the takes.
        const auto scratch = juce::File::createTempFile ("simplepiano-render");
        juce::String error;

        {
            Engine renderer (scratch);

            for (int i = 0; i < (int) Preset::count; ++i)
                if (args.getValueForOption ("--preset").equalsIgnoreCase (presetName ((Preset) i)))
                    renderer.setPreset ((Preset) i);

            Engine::ChorusParams chorus;
            chorus.enabled = args.containsOption ("--chorus");
            renderer.setChorus (chorus);

            Engine::DelayParams delay;
            delay.enabled = args.containsOption ("--delay");
            delay.mix = number ("--delay", delay.mix);
            renderer.setDelay (delay);

            Engine::ReverbParams reverb;
            reverb.mix = number ("--reverb", reverb.mix);
            reverb.enabled = reverb.mix > 0.0f;
            renderer.setReverb (reverb);
            renderer.setVolume (number ("--volume", 1.0f));

            RenderOptions options;
            options.sampleRate = juce::jlimit (22050.0f, 192000.0f, number ("--rate", 48000.0f));
            options.loop = args.containsOption ("--loop");

            error = renderMidiToWav (renderer, mid, wav, options);
        }

        scratch.deleteRecursively();

        if (error.isNotEmpty())
        {
            std::cerr << error << std::endl;
            setApplicationReturnValue (1);
        }
    }

    /** Opens the real devices, writes what it found, and exits without making a sound. */
    void runAudioProbe (const juce::String& path)
    {
        const auto started = juce::Time::getMillisecondCounterHiRes();
        const auto error = engine->openDevices (nullptr, {});
        const auto opened = juce::Time::getMillisecondCounterHiRes();

        juce::Thread::sleep (300);

        juce::String report;
        report << "error: " << (error.isEmpty() ? juce::String ("none") : error) << "\n"
               << "open_ms: " << juce::String (opened - started, 0) << "\n"
               << "output: " << engine->describeOutput() << "\n";

        if (auto* device = engine->getDeviceManager().getCurrentAudioDevice())
        {
            report << "type: " << device->getTypeName() << "\n"
                   << "device: " << device->getName() << "\n"
                   << "sample_rate: " << device->getCurrentSampleRate() << "\n"
                   << "buffer: " << device->getCurrentBufferSizeSamples() << "\n"
                   << "output_latency: " << device->getOutputLatencyInSamples() << "\n"
                   << "running: " << (device->isPlaying() ? "yes" : "no") << "\n";
        }

        report << "midi_open: " << engine->getOpenMidiNames().joinIntoString (", ") << "\n"
               << "midi_failed: " << engine->getFailedMidiNames().joinIntoString (", ") << "\n"
               << "piano_loaded: " << juce::String (engine->getPianoLoadProgress() * 100.0f, 0) << "%\n";

        // Reopen from saved state too, which is what every launch after the first does.
        const auto saved = engine->getDeviceManager().createStateXml();
        engine->closeDevices();

        const auto reopenStarted = juce::Time::getMillisecondCounterHiRes();
        engine->openDevices (saved.get(), {});
        report << "saved_state: " << (saved != nullptr ? "yes" : "no") << "\n"
               << "reopen_ms: " << juce::String (juce::Time::getMillisecondCounterHiRes() - reopenStarted, 0) << "\n"
               << "reopen_output: " << engine->describeOutput() << "\n";

        engine->closeDevices();
        juce::File (path).replaceWithText (report);
    }

    std::unique_ptr<juce::PropertiesFile> settings;
    std::unique_ptr<Engine> engine;
    std::unique_ptr<MainWindow> window;
};

} // namespace sp

START_JUCE_APPLICATION (sp::SimplePianoApplication)
