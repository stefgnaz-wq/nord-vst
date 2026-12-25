// What a plugin actually publishes, measured by loading it.
//
//     nordvst_plugin_scan <plugin.vst3> [<plugin.vst3> ...]
//     nordvst_plugin_scan --dir <folder>
//     nordvst_plugin_scan --render <plugin.vst3>    (also holds C4 1 s, prints the peak)
//
// **This is the measurement three tickets are waiting on.** Ticket 08 found
// that a Nord panel driving hosted UAD *effects* is reachable — 44, 12 and 8
// published parameters — and that the one *instrument* it could reach published
// `Device On` and nothing else. It closed on that, calling the instrument half
// unmeasured, and the whole Piano section rests on it. Ticket 10 asks the same
// question of every candidate that could fill that section.
//
// It was measured through Ableton's bridge last time, which needed Live open
// and a project with no undo. This does not: JUCE's own VST3 host loads the
// plugin, asks it for its parameters, and shuts it down. Nothing is written,
// no editor is opened, and no state is saved.
//
// **The second gap ticket 08 named is what `--move` is for.** The Live manual
// says some plugins surface a parameter only once its value has been moved. So
// the count is taken twice — once as loaded, once after every parameter has
// been nudged and put back — and a plugin whose list grows between them is one
// that needs warming up rather than one that publishes nothing.

#include <juce_audio_processors/juce_audio_processors.h>

#include <iostream>

namespace {

juce::String describe(const juce::PluginDescription& d) {
    return d.name + "  [" + d.pluginFormatName + ", "
           + (d.isInstrument ? "instrument" : "effect") + ", "
           + d.manufacturerName + "]";
}

int countParameters(juce::AudioPluginInstance& plugin) {
    return plugin.getParameters().size();
}

void nudge(juce::AudioPluginInstance& plugin) {
    // Move each parameter and put it back. The Live manual's claim is that a
    // plugin may only surface a parameter once its value has been touched, so
    // touching them all is the test — and restoring each one means nothing is
    // left in a state the plugin did not start in.
    for (auto* param : plugin.getParameters()) {
        const float was = param->getValue();
        param->beginChangeGesture();
        param->setValueNotifyingHost(was > 0.5f ? was - 0.01f : was + 0.01f);
        param->setValueNotifyingHost(was);
        param->endChangeGesture();
    }
}

// `--render`: whether the plugin, as installed, makes a sound at all. An
// installed copy finds its content by walking up from its binary, so a copy
// that sounds from the build tree can be silent where the host loads it.
float renderPeak(juce::AudioPluginInstance& plugin) {
    constexpr double rate = 48000.0;
    constexpr int block = 512;
    plugin.enableAllBuses();
    plugin.prepareToPlay(rate, block);
    juce::AudioBuffer<float> buffer(
        std::max(plugin.getTotalNumInputChannels(), plugin.getTotalNumOutputChannels()), block);
    float peak = 0.0f;
    for (int b = 0; b < int(rate) / block; ++b) {
        juce::MidiBuffer midi;
        if (b == 0) midi.addEvent(juce::MidiMessage::noteOn(1, 60, juce::uint8(100)), 0);
        buffer.clear();
        plugin.processBlock(buffer, midi);
        for (int c = 0; c < plugin.getTotalNumOutputChannels(); ++c)
            peak = std::max(peak, buffer.getMagnitude(c, 0, block));
    }
    return peak;
}

void scanOne(juce::AudioPluginFormatManager& formats, const juce::File& file,
             bool move, bool render, int listLimit) {
    juce::OwnedArray<juce::PluginDescription> found;
    juce::KnownPluginList list;
    for (int i = 0; i < formats.getNumFormats(); ++i)
        list.scanAndAddFile(file.getFullPathName(), true, found,
                            *formats.getFormat(i));

    if (found.isEmpty()) {
        std::cout << "  " << file.getFileName()
                  << "  — no plugin found in it\n";
        return;
    }

    for (auto* description : found) {
        juce::String error;
        auto plugin = formats.createPluginInstance(*description, 48000.0, 512,
                                                   error);
        if (plugin == nullptr) {
            std::cout << "  " << describe(*description)
                      << "  — will not instantiate: " << error << '\n';
            continue;
        }

        const int asLoaded = countParameters(*plugin);
        int afterMoving = asLoaded;
        if (move) {
            nudge(*plugin);
            afterMoving = countParameters(*plugin);
        }

        std::cout << "  " << describe(*description) << '\n';
        std::cout << "      published " << asLoaded;
        if (move && afterMoving != asLoaded)
            std::cout << "  -> " << afterMoving << " after moving them";
        else if (move)
            std::cout << "  (unchanged after moving them)";
        std::cout << '\n';

        if (render) std::cout << "      peak " << renderPeak(*plugin) << " (C4 held 1 s)\n";

        int shown = 0;
        for (auto* param : plugin->getParameters()) {
            if (shown++ >= listLimit) {
                std::cout << "      … " << (asLoaded - listLimit) << " more\n";
                break;
            }
            std::cout << "      " << param->getName(40) << '\n';
        }
        plugin->releaseResources();
    }
}

// A file of a bundle found under `root`, at any depth: Windows puts a .vst3 file inside the .vst3 folder.
bool insideBundle(const juce::File& file, const juce::File& root) {
    for (auto up = file.getParentDirectory(); up.isAChildOf(root); up = up.getParentDirectory())
        if (up.hasFileExtension("vst3")) return true;
    return false;
}

}  // namespace

int main(int argc, char** argv) {
    juce::ScopedJuceInitialiser_GUI juce;

    juce::StringArray args;
    for (int i = 1; i < argc; ++i) args.add(argv[i]);
    const bool move = args.contains("--move");
    const bool asDir = args.contains("--dir");
    const bool render = args.contains("--render");
    args.removeString("--move");
    args.removeString("--dir");
    args.removeString("--render");
    int listLimit = 12;
    for (int i = args.size(); --i >= 0;)
        if (args[i].startsWith("--list=")) {
            listLimit = args[i].substring(7).getIntValue();
            args.remove(i);
        }

    if (args.isEmpty()) {
        std::cerr << "usage: nordvst_plugin_scan [--move] [--render] [--dir] <path> ...\n";
        return 2;
    }

    juce::AudioPluginFormatManager formats;
    juce::addDefaultFormatsToManager(formats);

    juce::Array<juce::File> targets;
    for (const auto& arg : args) {
        const juce::File path(arg);
        // a folder of plugins; on macOS a .vst3 is itself a folder (a bundle), and the plugin
        if (asDir || (path.isDirectory() && !path.hasFileExtension("vst3"))) {
            for (const auto& entry :
                 juce::RangedDirectoryIterator(path, true, "*.vst3", juce::File::findFilesAndDirectories))
                if (!insideBundle(entry.getFile(), path)) targets.add(entry.getFile());
        } else {
            targets.add(path);
        }
    }

    std::cout << "  " << targets.size() << " to scan"
              << (move ? ", moving every parameter" : "") << "\n\n";
    for (const auto& file : targets) scanOne(formats, file, move, render, listLimit);
    return 0;
}
