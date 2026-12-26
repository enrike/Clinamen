// Clinamen — what goes wrong now and then: a sound card that changes its rate, damaged files, states of other versions (stage 7, docs/DECISIONS.md).
// SPDX-License-Identifier: GPL-3.0-or-later
#include "field_tests.h"
#include "../Source/PluginEditor.h"

#include <thread>

using namespace clinamen;
using namespace juce;

namespace
{
struct Desk : Model::Listener
{
    Desk() { proc.prepareToPlay (48000, 512); model.addListener (this); }
    ~Desk() override { model.removeListener (this); }
    void toast (const String& s, bool isError) override { last = s; error = isError; }
    /** The loudest sample, or -1 when one of them is not a number. */
    float run (int blocks)
    {
        AudioBuffer<float> buf (2, 512);
        MidiBuffer midi;
        float peak = 0;
        for (int i = 0; i < blocks; ++i)
        {
            proc.processBlock (buf, midi);
            for (int c = 0; c < 2; ++c) for (int k = 0; k < 512; ++k) if (! std::isfinite (buf.getSample (c, k))) return -1;
            peak = std::max (peak, buf.getMagnitude (0, 512));
        }
        model.control.update();
        model.readEngine();
        return peak;
    }
    std::unique_ptr<ClinamenProcessor> made = std::make_unique<ClinamenProcessor>();      // not on the stack: Windows gives 1 MB
    ClinamenProcessor& proc = *made;
    Model& model = proc.model;
    String last;
    bool error = false;
};

/** A host that asks for the state, from its own thread, just while another one is being applied: it has to get the new one, never half of each. */
struct Asker : AudioProcessorValueTreeState::Listener
{
    explicit Asker (Desk& d) : desk (d) { desk.proc.apvts.addParameterListener ("speed", this); }
    ~Asker() override { desk.proc.apvts.removeParameterListener ("speed", this); }
    void parameterChanged (const String&, float) override
    {
        if (++times > 1) return;
        std::thread host ([this] { desk.proc.getStateInformation (got); });
        host.join();
    }
    Desk& desk;
    MemoryBlock got;
    int times = 0;
};

struct Robustness
{
    File folder;
    std::unique_ptr<Desk> given;
    std::unique_ptr<Asker> asker;
    MemoryBlock state;
    std::unique_ptr<Desk> desk, recording;
    int step = 0, waited = 0;
    File taken;
};
std::unique_ptr<Robustness> all;

void write (const File& f, float value, int length = 4800)
{
    f.getParentDirectory().createDirectory();
    f.deleteFile();
    WavFile w;
    String error;
    w.open (f, 48000, 1, 32, error);
    const std::vector<float> data ((size_t) length, value);
    const float* channels[] = { data.data() };
    w.write (channels, length);
    w.close();
}

/** A header that claims 4 thousand million samples, and as many per second: under the 30 minutes, and more than an int can count. */
void writeHuge (const File& f)
{
    MemoryOutputStream o;
    o.write ("RIFF", 4); o.writeInt (-1); o.write ("WAVEfmt ", 8); o.writeInt (16);
    o.writeShort (1); o.writeShort (1); o.writeInt (-1); o.writeInt (-1); o.writeShort (1); o.writeShort (8);
    o.write ("data", 4); o.writeInt (-256);
    for (int i = 0; i < 1000; ++i) o.writeByte ((char) i);
    f.replaceWithData (o.getData(), o.getDataSize());
}

void states (const Check& check)
{
    Desk a;
    auto& m = a.model;
    const auto stateWith = [&] (const std::function<void (ValueTree&)>& change)
    {
        MemoryBlock mb, out;
        a.proc.getStateInformation (mb);
        auto root = ValueTree::fromXml (*AudioProcessor::getXmlFromBinary (mb.getData(), (int) mb.getSize()));
        auto params = root.getChildWithName ("PARAMS");
        change (params);
        AudioProcessor::copyXmlToBinary (*root.createXml(), out);
        return out;
    };
    const auto of = [] (ValueTree& params, const char* id) { return params.getChildWithProperty ("id", id); };
    const auto old = stateWith ([&] (ValueTree& p) { for (auto* id : { "play", "plateDamp", "speed" }) p.removeChild (of (p, id), nullptr); });
    const auto broken = stateWith ([&] (ValueTree& p) { for (auto* id : { "speed", "masterVolume", "reach", "plateRing" }) of (p, id).setProperty ("value", "nan", nullptr); });
    const auto turn = [&] { m.setParam ("speed", 3); m.setParam ("plateDamp", 0.9f); m.setParam ("plateRing", 0.1f); m.setParam (PLAY, 0); };
    turn();
    a.proc.setStateInformation (old.getData(), (int) old.getSize());
    check (std::abs (m.param ("speed") - 1) < 1e-5f && std::abs (m.param ("plateDamp") - 0.5f) < 1e-5f && m.isPlaying(), "a parameter that an older state does not have goes to its default, not to what it had");
    turn();
    a.proc.setStateInformation (broken.getData(), (int) broken.getSize());
    check (std::abs (m.param ("speed") - 1) < 1e-5f && std::abs (m.param ("plateRing") - 0.5f) < 1e-5f && std::isfinite (m.param ("masterVolume")), "nor does one that is not a number get in");
    m.scrambleVectors();
    check (a.run (100) > 0.01f && std::isfinite (m.pads[0].x), "and it sounds");
}

/** The ruler has a tick every 10 cents, or every 50 when they would be too close: by the height of the field and by the Pitch Range. */
void cents (const Check& check)
{
    Desk a;
    auto& m = a.model;
    ClinamenEditor editor (a.proc);
    editor.setSize (1280, 990);
    check (std::abs (m.engineParams().centsStep - 10) < 1e-9, "Cents: 10 with the range of the start");
    m.setParam ("pitchMin", -36);
    m.setParam ("pitchMax", 36);
    check (std::abs (m.engineParams().centsStep - 50) < 1e-9, "with a wide Pitch Range it goes to 50 at once, as in the web");
    m.setParam ("pitchMin", -12);
    m.setParam ("pitchMax", 12);
    editor.setSize (1280, 560);
    check (std::abs (m.engineParams().centsStep - 10) < 1e-9, "and back to 10, also in a lower window");
}

void rates (const Check& check)
{
    Desk a;
    a.model.scrambleVectors();
    a.run (20);
    a.proc.prepareToPlay (0, 512);
    a.run (4);
    a.proc.prepareToPlay (48000, 512);
    check (a.run (100) > 0.01f && std::isfinite (a.model.pads[0].x) && a.proc.getLatencySamples() == Engine::latency (48000), "a host that says 0 Hz first does no harm");
    for (const double rate : { 8000.0, 22050.0, 192000.0, 384000.0 })
    {
        a.proc.prepareToPlay (rate, 512);
        a.model.setSource (Source::Breath);
        const float breath = a.run (100);
        a.model.setSource (Source::Pluck);
        const float pluck = a.run ((int) (rate / 512));
        check (breath > 0.001f && breath <= 1 && pluck > 0.001f && pluck <= 1, "at " + String (rate) + " Hz it sounds, " + String (breath, 3) + " and " + String (pluck, 3));
    }
}
} // namespace

void robustnessTests (const Check& check)
{
    states (check);
    cents (check);
    rates (check);
    all = std::make_unique<Robustness>();
    all->folder = File::createTempFile ("clinamen-robustness");
    all->folder.createDirectory();
    all->desk = std::make_unique<Desk>();

    Desk source;
    source.model.setParam ("speed", 2.5f);
    source.proc.getStateInformation (all->state);
    const auto give = [] (Desk& d) { d.proc.setStateInformation (all->state.getData(), (int) all->state.getSize()); };
    {
        Desk d;
        Asker asker (d);
        give (d);
        check (asker.times > 0 && asker.got == all->state, "a host that asks for the state while one is being applied gets the new one");
    }
    all->given = std::make_unique<Desk>();
    all->asker = std::make_unique<Asker> (*all->given);
    std::thread ([&give] { give (*all->given); }).join();       // the message loop applies it later
}

bool robustnessTestsDone (const Check& check)
{
    auto& t = *all;
    auto& a = *t.desk;
    auto& m = a.model;
    if (m.isLoading()) return false;
    const auto file = [&t] (const char* name) { return t.folder.getChildFile (name); };
    const auto value = [&m] (int k) { const auto* s = m.control.findSample (m.pads[(size_t) k].sampleId); return s != nullptr && s->data.size() > 100 ? s->data[100] : 0.0f; };
    switch (t.step++)
    {
        case 0:
            if (t.asker->times == 0 && ++t.waited < 60) { --t.step; return false; }
            check (t.asker->times > 0 && t.asker->got == t.state, "also when it came from the host's thread");
            t.waited = 0;
            t.asker.reset();
            t.given.reset();
            write (file ("one/kick.wav"), 0.125f);
            write (file ("two/kick.wav"), 0.25f);
            m.importAudioFiles ({ file ("one/kick.wav"), file ("two/kick.wav") }, std::vector<int> { m.pads[2].id });
            return false;
        case 1:
            check (m.library.size() == 7 && std::abs (value (2) - 0.25f) < 1e-4f && m.pads[2].src == Source::Sample && ! a.error, "two files with the same name dropped on a pad: the last one, and it plays it (" + a.last + ")");
            m.deleteAllSamples();
            m.setSource (Source::Sample);
            write (file ("snare.wav"), 0.5f);
            m.importAudioFiles ({ file ("one/kick.wav"), file ("two/kick.wav"), file ("snare.wav") });
            return false;
        case 2:
            check (m.library.size() == 2 && std::abs (value (0) - 0.25f) < 1e-4f && std::abs (value (1) - 0.5f) < 1e-4f && m.pads[2].sampleId == 0, "and on the field: each empty pad gets one that is there");
            writeHuge (file ("huge.wav"));
            write (file ("wild.wav"), 1e30f);
            m.importAudioFiles ({ file ("huge.wav"), file ("wild.wav") }, std::vector<int> { m.pads[0].id });
            return false;
        case 3:
        {
            check (m.library.size() == 3 && a.error && a.last.contains ("huge.wav"), "a header that claims more than there can be is refused: " + a.last);
            m.setPadSample ({ m.pads[0].id, m.pads[1].id }, m.library.back()->id);
            m.setParam ("plate", 0.5f);
            check (a.run (200) >= 0, "a file with numbers beyond any sound gives no NaN");
            m.setSource (Source::Lines);
            const float after = a.run (300);
            check (after > 0.01f && after < 1.0001f, "and what comes after it sounds as always: " + String (after, 3));
            // the ids of the samples never come back: after thousands of them, the menu of a pad still tells a sound from a pad
            for (int i = 0; i < 25000; ++i)
            {
                m.control.removeSample (m.control.addSample ({ { 0.0f, 0.0f }, 48000 }));
                if (i % 100 == 0) a.run (1);
            }
            m.importAudioFiles ({ file ("one/kick.wav") }, std::vector<int> { m.pads[3].id });
            return false;
        }
        case 4:
        {
            ClinamenEditor editor (a.proc);
            m.setSource (Source::Sample);
            const int id = m.pads[4].id, wanted = m.pads[3].sampleId;
            m.selectOnly (id);
            m.setPadSample ({ id }, m.library.back()->id == wanted ? m.library.front()->id : m.library.back()->id);
            const auto menu = editor.getField().makeMenu (id);
            for (PopupMenu::MenuItemIterator i (menu, true); i.next();)
                if (i.getItem().text == "kick.wav") { editor.getField().menuChosen (id, i.getItem().itemID); break; }
            check (wanted > 20000 && m.pads[4].sampleId == wanted, "after thousands of samples the menu still gives the sound that is chosen");

            // the sound card changes its rate while SAMPLING and Rec WAV record: what is recorded ends there, at its own rate
            m.recordingsDir = file ("recordings");
            a.proc.recordDir = file ("wav");
            m.setRecSource (RecSource::Output);
            a.run (4);
            String error;
            check (a.proc.startRecording (error), "Rec WAV starts " + error);
            t.taken = a.proc.recordingFile();
            m.toggleSampling();
            a.run (20);
            a.proc.prepareToPlay (96000, 512);
            a.run (20);
            return false;
        }
        case 5:
        {
            if ((a.proc.isRecording() || m.recorder.isActive()) && ++t.waited < 60) { --t.step; return false; }       // the processor's timer ends them
            check (! a.proc.isRecording() && ! m.recorder.isActive(), "another sample rate ends what is being recorded");
            a.proc.stopRecording();
            AudioFormatManager formats;
            formats.registerBasicFormats();
            const std::unique_ptr<AudioFormatReader> wav (formats.createReaderFor (t.taken)), sample (formats.createReaderFor (file ("recordings").getChildFile ("rec-001.wav")));
            const auto whole = [] (const auto& r) { return r != nullptr && r->lengthInSamples == 20 * 512 && std::abs (r->sampleRate - 48000) < 1; };
            check (whole (wav) && whole (sample), "with all that came before it, and nothing at another rate: " + String (wav != nullptr ? wav->lengthInSamples : -1) + ", " + String (sample != nullptr ? sample->lengthInSamples : -1));
            return false;
        }
        default:
            t.desk.reset();
            t.folder.deleteRecursively();
            all.reset();
            return true;
    }
}
