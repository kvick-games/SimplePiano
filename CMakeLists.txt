cmake_minimum_required(VERSION 3.22)

project(SimplePiano VERSION 0.1.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# A static runtime means the exe runs on its own, with nothing to install.
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

add_subdirectory(third_party/JUCE EXCLUDE_FROM_ALL)

set(SP_CORE_SOURCES
    src/TakeRecorder.cpp
    src/Capture.cpp
    src/PianoBank.cpp
    src/Synth.cpp
    src/Engine.cpp
    src/Render.cpp
    src/resources.rc)

set(SP_MODULES
    juce::juce_audio_utils
    juce::juce_audio_processors
    juce::juce_audio_devices
    juce::juce_audio_formats)

set(SP_DEFINITIONS
    JUCE_WEB_BROWSER=0
    JUCE_USE_CURL=0
    JUCE_ASIO=1
    JUCE_WASAPI=1
    JUCE_DIRECTSOUND=0
    JUCE_PLUGINHOST_VST3=1
    JUCE_PLUGINHOST_LADSPA=0
    JUCE_USE_OGGVORBIS=1
    JUCE_USE_FLAC=0
    JUCE_USE_MP3AUDIOFORMAT=0
    JUCE_USE_WINDOWS_MEDIA_FORMAT=0
    JUCE_MODAL_LOOPS_PERMITTED=0
    JUCE_DISPLAY_SPLASH_SCREEN=0)

juce_add_gui_app(SimplePiano
    PRODUCT_NAME "SimplePiano"
    COMPANY_NAME "Dreamatron"
    VERSION ${PROJECT_VERSION}
    ICON_BIG "${CMAKE_CURRENT_SOURCE_DIR}/assets/icon.png")

target_sources(SimplePiano PRIVATE
    ${SP_CORE_SOURCES}
    src/Look.cpp
    src/Arrival.cpp
    src/MainComponent.cpp
    src/Main.cpp)

target_compile_definitions(SimplePiano PRIVATE
    ${SP_DEFINITIONS}
    JUCE_APPLICATION_NAME_STRING="$<TARGET_PROPERTY:SimplePiano,JUCE_PRODUCT_NAME>"
    JUCE_APPLICATION_VERSION_STRING="$<TARGET_PROPERTY:SimplePiano,JUCE_VERSION>")

target_link_libraries(SimplePiano PRIVATE
    ${SP_MODULES}
    juce::juce_recommended_config_flags
    juce::juce_recommended_warning_flags
    juce::juce_recommended_lto_flags)

# The tests compile the same engine sources, and run with no window or audio device.
juce_add_console_app(SimplePianoTests PRODUCT_NAME "SimplePianoTests")

target_sources(SimplePianoTests PRIVATE
    ${SP_CORE_SOURCES}
    tests/Tests.cpp)

target_include_directories(SimplePianoTests PRIVATE src)
target_compile_definitions(SimplePianoTests PRIVATE ${SP_DEFINITIONS})
target_link_libraries(SimplePianoTests PRIVATE
    ${SP_MODULES}
    juce::juce_recommended_config_flags
    juce::juce_recommended_warning_flags)
