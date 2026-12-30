// Clinamen — tests of the MIDI: a note turns the Mute of its pad on or off, CC 120 and 123 are Stop. Part of clinamen_plugin_tests.
// SPDX-License-Identifier: GPL-3.0-or-later
#include "field_tests.h"
#include "PluginProcessor.h"

#include <atomic>
#include <thread>

using namespace juce;
using namespace clinamen;

namespace
{
struct Host : Model::Listener
{
    std::unique_ptr<ClinamenProcessor> made = std::make_unique<ClinamenProcessor>();      // not on the stack: 150 KB each, and Windows gives 1 MB
    ClinamenProcessor& proc = *made;
    Model& model = proc.model;
    int padNews = 0, settingNews = 0;

    Host() { proc.prepareToPlay (48000, 512); model.addListener (this); }
    ~Host() override { model.removeListener (this); }
    void padsChanged() override { ++padNews; }
    void settingsChanged() override { ++settingNews; }

    /** A block with those messages, and the peak of what comes out. */
    float block (const std::vector<MidiMessage>& messages = {}, int size = 512, int at = 0)
    {
        AudioBuffer<float> buf (2, std::max (1, size));
        buf.setSize (2, size, false, true, true);
        MidiBuffer midi;
        for (auto& m : messages) midi.addEvent (m, at);
        proc.processBlock (buf, midi);
        return size > 0 ? buf.getMagnitude (0, size) : 0.0f;
    }
    float run (int blocks) { float peak = 0; for (int i = 0; i < blocks; ++i) peak = std::max (peak, block()); return peak; }
    /** What the timers do. */
    void read() { model.control.update(); model.readEngine(); }
    void send (const std::vector<MidiMessage>& messages) { block (messages); read(); }
    /** The numbers of the muted pads, as the interface has them. */
    String muted() const
    {
        StringArray n;
        for (auto& p : model.pads) if (p.muted) n.add (String (model.padNumber (p.id)));
        return n.joinIntoString (" ");
    }
    /** Do the engine and the interface say the same? */
    bool agree() const
    {
        return std::all_of (model.pads.begin(), model.pads.end(), [this] (const PadItem& p)
        {
            const auto& e = proc.engine.pad (p.slot);
            if (e.next) return e.next->muted == p.muted && proc.engine.status.pads[(size_t) p.slot].muted == p.muted;     // its slot is not free yet
            return e.active && p.muted == e.muted && p.off() == e.silenced();
        });
    }
};

MidiMessage on (int note, int channel = 1, uint8 velocity = 100) { return MidiMessage::noteOn (channel, note, velocity); }
MidiMessage cc (int number, int value = 0, int channel = 1) { return MidiMessage::controllerEvent (channel, number, value); }

void notes (Host& h, const Check& check)
{
    check (h.run (100) > 0.05f && h.muted().isEmpty(), "the eight pads sound");
    h.read();
    h.padNews = 0;
    h.send ({ on (36) });
    check (h.muted() == "1" && h.agree() && h.padNews == 1, "note 36 mutes pad 1, and the interface hears of it once");
    h.send ({});
    check (h.padNews == 1, "with no more notes it hears nothing");
    h.send ({ on (43, 16, 1) });
    check (h.muted() == "1 8", "43 is pad 8; any channel and any velocity");
    h.send ({ on (35), on (44), on (67), on (0), on (127), MidiMessage::noteOff (1, 36), on (36, 1, 0), cc (1, 127), cc (121), cc (64, 127), MidiMessage::pitchWheel (1, 9000),
              MidiMessage::programChange (1, 3), MidiMessage::createSysExMessage ("\x01\x02\x03", 3), MidiMessage::midiClock() });
    check (h.muted() == "1 8" && h.model.isPlaying(), "notes with no pad, the end of a note and any other message: nothing");
    h.send ({ on (36), on (43), on (38), on (38) });
    check (h.muted().isEmpty() && h.agree(), "each one again, together: back, and twice the same changes nothing");
    std::vector<MidiMessage> all;
    for (int k = 0; k < 8; ++k) all.push_back (on (36 + k));
    h.send (all);
    h.run (200);                                               // the plate dies away
    check (h.run (10) < 1e-4f && h.muted() == "1 2 3 4 5 6 7 8", "all of them: silence");
    h.send (all);
    check (h.run (100) > 0.05f, "and all of them back");
    h.block ({ on (37) }, 0);
    h.block ({ on (38) }, 1);
    h.block ({ on (39) }, 4096, 4000);
    h.read();
    check (h.muted() == "2 3 4", "blocks of 0, 1 and 4096 samples");
    h.send ({ on (37), on (38), on (39) });
}

void withTheRest (Host& h, const Check& check)
{
    auto& m = h.model;
    const int first = m.pads[0].id, second = m.pads[1].id;

    // the hand and a note at the same time
    h.block ({ on (36) });
    m.editPads ({ first }, [] (PadItem& p) { p.muted = true; });      // it did not know of the note
    h.read();
    h.send ({});
    check (h.muted() == "1" && h.agree(), "a note and then the hand, that had not seen it: the hand's");
    m.editPads ({ first }, [] (PadItem& p) { p.muted = false; });
    h.send ({ on (36) });
    check (h.muted() == "1" && h.agree(), "the hand and then a note, in the same block: the note's");
    h.send ({ on (36) });

    // isolate
    m.setSolo (true);
    m.selectOnly (first);
    h.send ({ on (37) });
    check (h.muted() == "2" && h.agree() && m.getPad (second)->off(), "with Isolate, a note changes the Mute of a pad that is left out");
    h.send ({ on (37) });
    check (h.muted().isEmpty() && h.agree() && m.getPad (second)->off(), "and back: Isolate goes on leaving it out");
    h.send ({ on (37) });
    m.setSolo (false);
    h.send ({});
    check (h.muted() == "2" && h.agree() && ! m.getPad (first)->off(), "Isolate off: as the notes left them");
    h.send ({ on (37) });

    // the numbers move when a pad goes
    m.removePads ({ first });
    h.send ({ on (36) });
    check (m.getPad (second)->muted && h.muted() == "1" && h.agree(), "with pad 1 removed, note 36 is the one that was the second");
    PadItem like = *m.getPad (second);
    like.muted = false;
    like.x = 0.9;
    const int made = m.createPad (like);
    h.send ({ on (43) });
    check (h.proc.engine.pad (m.getPad (made)->slot).next.has_value() && m.getPad (made)->muted && h.muted() == "1 8" && h.agree(), "a new pad has the next note at once, also while its slot is not free");
    h.run (20);
    h.read();
    h.send ({ on (43), on (36) });
    check (h.muted().isEmpty() && h.agree(), "also once its slot is free");

    // a session
    m.newSession();
    h.send ({ on (36), on (43) });
    check (h.muted() == "1 8" && h.agree(), "a session that has just come: its pads");
    h.run (20);
    h.read();
    check (h.muted() == "1 8" && h.agree(), "and they stay so");
}

void state (Host& h, const Check& check)
{
    h.model.newSession();
    h.run (20);
    h.read();
    h.block ({ on (38) });                                     // and nobody reads the engine
    MemoryBlock mb;
    h.proc.getStateInformation (mb);
    Host other;
    other.proc.setStateInformation (mb.getData(), (int) mb.getSize());
    check (other.muted() == "3" && h.model.toSessionJson()["pads"][2]["muted"], "a state or a session asked for just after a note has it");
    other.run (20);
    other.send ({ on (38) });
    check (other.muted().isEmpty() && other.agree(), "and there the same note brings it back");
    h.read();
}

void stop (Host& h, const Check& check)
{
    for (const int number : { 120, 123 })
    {
        h.run (100);
        h.read();
        const auto before = h.muted();
        h.settingNews = 0;
        h.block ({ cc (number) });
        check (! h.model.isPlaying(), "CC " + String (number) + " stops");
        h.read();
        check (h.settingNews == 1 && h.muted() == before, "the interface hears of it once, and no Mute has changed");
        h.run (100);
        check (h.run (10) <= 0.0f, "silence");
        h.send ({ on (40) });
        check (! h.model.isPlaying() && h.muted() != before, "stopped, a note still turns its Mute, and does not start Play");
        h.send ({ on (40) });
        h.settingNews = 0;
        h.model.togglePlay();
        h.read();
        check (h.model.isPlaying() && h.settingNews == 1 && h.run (100) > 0.02f, "Play starts it again");
    }
}

/** Play is a parameter: what stops by MIDI, the host hears of it, and can start it again. */
void playParameter (Host& h, const Check& check)
{
    auto& m = h.model;
    auto* play = h.proc.apvts.getParameter (PLAY);
    struct Heard : AudioProcessorParameter::Listener
    {
        void parameterValueChanged (int, float v) override { values.add (v); }
        void parameterGestureChanged (int, bool on) override { gestures += on ? 1 : 100; }
        Array<float> values;
        int gestures = 0;
    } heard;
    play->addListener (&heard);
    const auto told = [&] { return (m.param (PLAY) >= 0.5f) == m.isPlaying(); };

    h.read();
    check (play->getName (20) == "Play" && play->getDefaultValue() > 0.5f && m.isPlaying(), "Play is a parameter, and starts on");
    h.block ({ cc (123) });
    check (heard.values.isEmpty() && ! m.isPlaying(), "CC 123 stops in the audio thread, which tells nobody");
    h.read();
    check (heard.values == Array<float> { 0.0f } && heard.gestures == 101 && told(), "the message thread tells the host, once and as a gesture");
    h.read();
    check (heard.values.size() == 1, "and no more");

    // the host starts it again, and the interface sees it
    h.settingNews = 0;
    const auto given = m.pads[0].given;
    play->setValueNotifyingHost (1.0f);
    check (h.run (100) > 0.02f, "the host starts it again");
    h.read();
    check (h.settingNews == 1 && m.pads[0].given == given + 1 && told(), "the interface hears of it once, and the pads flash");
    h.block ({ cc (123) });
    play->setValueNotifyingHost (1.0f);                        // before the message thread has said anything, as in an export
    h.read();
    check (m.isPlaying() && told() && h.run (100) > 0.02f, "also when it comes before the news of the stop");

    // the state
    MemoryBlock playing, stopped;
    h.proc.getStateInformation (playing);
    h.block ({ cc (123) });
    h.proc.getStateInformation (stopped);
    {
        Host other;
        other.proc.setStateInformation (stopped.getData(), (int) stopped.getSize());
        check (! other.model.isPlaying() && other.run (100) <= 0.0f, "a state asked for just after CC 123: the project opens stopped");
        other.proc.setStateInformation (playing.getData(), (int) playing.getSize());
        check (other.model.isPlaying() && other.run (100) > 0.02f, "and one that was playing opens playing");
    }
    h.proc.setStateInformation (playing.getData(), (int) playing.getSize());
    h.read();
    check (m.isPlaying() && told(), "a state that plays, just after CC 123, plays");

    // it is no setting
    m.togglePlay();
    m.newSession();
    m.resetToDefault();
    m.selectSession (0);
    h.read();
    check (! m.isPlaying(), "stopped, no session nor reset to default starts it");
    m.togglePlay();
    m.newSession();
    h.read();
    play->removeListener (&heard);
}

/** The same samples, whatever the blocks of the host are: a note counts from its own sample on. */
void timing (const Check& check)
{
    const auto render = [] (const std::vector<int>& sizes, int channels)
    {
        auto proc = std::make_unique<ClinamenProcessor>();
        if (channels == 1)
        {
            auto layout = proc->getBusesLayout();
            layout.outputBuses.getReference (0) = AudioChannelSet::mono();
            proc->setBusesLayout (layout);
        }
        proc->prepareToPlay (48000, 512);
        std::vector<float> out;
        const int total = 48000, every = 1777;
        for (size_t k = 0; (int) out.size() < total; ++k)
        {
            const int from = (int) out.size(), n = std::min (total - from, sizes[k % sizes.size()]);
            AudioBuffer<float> buf (channels, n);
            MidiBuffer midi;
            for (int at = (from / every) * every; at < from + n; at += every)
                if (at >= from) midi.addEvent (at == every * 20 ? cc (123) : on (36 + (at / every * 5) % 8), at - from);
            proc->processBlock (buf, midi);
            out.insert (out.end(), buf.getReadPointer (0), buf.getReadPointer (0) + n);
        }
        return out;
    };
    for (const int channels : { 2, 1 })
    {
        const auto a = render ({ 512 }, channels), b = render ({ 64 }, channels), c = render ({ 1, 4096, 333, 128 }, channels);
        const auto loud = [&a] (int from, int to) { float m = 0; for (int i = from; i < to; ++i) m = std::max (m, std::abs (a[(size_t) i])); return m; };
        check (a == b && a == c && loud (20000, 35000) > 0.02f && loud (45000, 48000) <= 0.0f, String (channels == 2 ? "stereo" : "mono") + ": notes and CC 123 give the same samples with any block size");
    }
}

/** The audio thread with notes, while the message thread turns the Mutes too and asks for the state (scripts/tsan-build.sh). */
void threads (Host& h, const Check& check)
{
    std::atomic<bool> done { false };
    std::thread audio ([&]
    {
        for (int i = 0; i < 1500; ++i)
        {
            h.block ({ on (36 + i % 8) }, 64, i % 64);
            if (i % 50 == 0) h.block ({ cc (123) }, 64);
            if (i % 70 == 0) h.proc.apvts.getParameter (PLAY)->setValueNotifyingHost (1.0f);      // the automation of a host comes here too
            if (i % 16 == 0) std::this_thread::sleep_for (std::chrono::microseconds (200));
        }
        done = true;
    });
    for (int n = 0; ! done; ++n)
    {
        h.model.editPads ({ h.model.pads[(size_t) n % h.model.pads.size()].id }, [] (PadItem& p) { p.muted = ! p.muted; });
        h.read();
        MemoryBlock mb;
        if (n % 10 == 0) h.proc.getStateInformation (mb);
        if (n % 7 == 0) h.model.togglePlay();
    }
    audio.join();
    h.send ({});
    h.send ({});
    check (h.agree() && (h.model.param (PLAY) >= 0.5f) == h.model.isPlaying(), "1500 notes and some CC 123 while the hand turns the same Mutes and Play: at the end the engine, the interface and the host say the same");
}
} // namespace

void midiTests (const Check& check)
{
    std::cout << "MIDI" << std::endl;
    auto h = std::make_unique<Host>();
    notes (*h, check);
    withTheRest (*h, check);
    state (*h, check);
    stop (*h, check);
    playParameter (*h, check);
    timing (check);
    threads (*h, check);
}
