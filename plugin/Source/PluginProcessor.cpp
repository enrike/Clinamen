// Clinamen — AudioProcessor. SPDX-License-Identifier: GPL-3.0-or-later
#include "PluginProcessor.h"
#include "PluginEditor.h"

using namespace juce;

// Audio input only for the SAMPLING card (never sent to the output). The Standalone opens the sound card's
// inputs; in a plugin the input bus starts disabled and the host enables it when it can feed an instrument.
// The AU (an instrument, aumu) gets no input: auval and most AU hosts expect none. Same as Lauki.
AudioProcessor::BusesProperties ClinamenProcessor::makeBuses()
{
    auto buses = BusesProperties().withOutput ("Output", AudioChannelSet::stereo(), true);
    const auto wrapper = PluginHostType::getPluginLoadedAs();
    if (wrapper == AudioProcessor::wrapperType_AudioUnit) return buses;
    return buses.withInput ("Input", AudioChannelSet::stereo(), wrapper == AudioProcessor::wrapperType_Standalone);
}

ClinamenProcessor::ClinamenProcessor()
    : AudioProcessor (makeBuses()),
      apvts (*this, nullptr, "PARAMS", clinamen::createParameterLayout())
{
    pMaster = apvts.getRawParameterValue ("masterVolume");
    if (auto* mm = MessageManager::getInstanceWithoutCreating(); mm != nullptr && mm->isThisTheMessageThread())
        refreshStateCache();
    else
        triggerAsyncUpdate();
    startTimer (100);
}

ClinamenProcessor::~ClinamenProcessor()
{
    destructionLock = ixi::TimedMessageLock::ifNeeded();
    stopTimer();
    cancelPendingUpdate();
}

void ClinamenProcessor::timerCallback()
{
    model.control.update();
    model.checkSampling();
    if (recording.isStale())
    {
        const auto file = stopRecording();
        model.notifyToast ("The sample rate changed: " + (file != File() ? "recording saved to " + file.getFullPathName() : String ("nothing was recorded")), true);
    }
    if (getActiveEditor() == nullptr) model.readEngine();     // with the editor open, its field does it
    if (++ticks % 10 == 0) refreshStateCache();       // once a second
}

void ClinamenProcessor::prepareToPlay (double sampleRate, int maxBlock)
{
    if (! (sampleRate > 0)) sampleRate = 44100;               // some hosts say 0 before they know it
    model.recorder.prepare (sampleRate, maxBlock);
    preparedRate = sampleRate;
    recording.prepare (sampleRate);
    engine.prepare (sampleRate);
    setLatencySamples (clinamen::Engine::latency (sampleRate));
}

bool ClinamenProcessor::isBusesLayoutSupported (const BusesLayout& layouts) const
{
    const auto out = layouts.getMainOutputChannelSet();
    const auto in = layouts.getMainInputChannelSet();
    return (out == AudioChannelSet::stereo() || out == AudioChannelSet::mono())
        && (in.isDisabled() || in == AudioChannelSet::stereo() || in == AudioChannelSet::mono());
}

void ClinamenProcessor::processBlock (AudioBuffer<float>& buffer, MidiBuffer& midi)
{
    ScopedNoDenormals noDenormals;
    const int n = buffer.getNumSamples();
    model.recorder.captureInput (buffer, getTotalNumInputChannels(), n);       // the input is never sent to the output
    for (int ch = 0; ch < buffer.getNumChannels(); ++ch) buffer.clear (ch, 0, n);

    auto p = model.engineParams();
    p.vol = juce::Decibels::decibelsToGain ((double) pMaster->load (std::memory_order_relaxed), (double) clinamen::MASTER_MIN_DB);

    // the output bus says how many channels the host hears: the buffer has max (inputs, outputs) channels, so a
    // mono output with a stereo input still has two (channel 0 is the one heard: it gets the mono downmix)
    const int numOut = jlimit (1, 2, std::min (buffer.getNumChannels(), getTotalNumOutputChannels()));
    float* L = buffer.getWritePointer (0);
    float* R = numOut > 1 ? buffer.getWritePointer (1) : nullptr;
    int done = 0;
    const auto renderUntil = [&] (int end)
    {
        if (R != nullptr) { engine.process (L + done, R + done, end - done, p); done = end; }
        while (done < end)              // mono: in pieces, any block size, also a bigger one than announced
        {
            const int m = std::min (end - done, clinamen::Engine::QUANTUM);
            engine.process (monoL.data(), monoR.data(), m, p);
            for (int i = 0; i < m; ++i) L[done + i] = 0.5f * (monoL[(size_t) i] + monoR[(size_t) i]);
            done += m;
        }
    };
    // MIDI, on any channel (guide §3; docs/DECISIONS.md): note 36 is pad 1, and upward, and each note turns the Mute of its pad on or off; CC 120 and
    // 123 are Stop. Here and not in the message thread: in time, also with the editor closed or when the host renders faster than real time.
    for (const auto message : midi)
    {
        const auto* d = message.data;
        const int kind = message.numBytes == 3 ? d[0] & 0xf0 : 0;
        const bool note = kind == 0x90 && d[2] > 0, stop = kind == 0xb0 && (d[1] == 120 || d[1] == 123);
        if (! note && ! stop) continue;
        if (const int at = jlimit (0, n, message.samplePosition); at > done) renderUntil (at);
        if (note) engine.toggleMute (d[1] - MIDI_BASE_NOTE + 1);
        else { model.stop(); p.playing = false; }
    }
    midi.clear();
    renderUntil (n);

    model.recorder.process (L, R, n);
    const float* heard[] = { L, R != nullptr ? R : L };
    recording.write (heard, n);

    const auto keepPeak = [] (std::atomic<float>& peak, float now)
    {
        float was = peak.load (std::memory_order_relaxed);
        while (now > was && ! peak.compare_exchange_weak (was, now, std::memory_order_relaxed)) {}
    };
    keepPeak (peakL, buffer.getMagnitude (0, 0, n));
    keepPeak (peakR, buffer.getMagnitude (numOut > 1 ? 1 : 0, 0, n));
}

void ClinamenProcessor::processBlockBypassed (AudioBuffer<float>& buffer, MidiBuffer& midi)
{
    // JUCE's default leaves the input channels in the buffer: with an input bus, a bypass would pass the input
    // to the output. Clinamen is an instrument: bypassed, it is silent.
    buffer.clear();
    midi.clear();
}

bool ClinamenProcessor::startRecording (String& error)
{
    const auto folder = recordDir != File() ? recordDir : File::getSpecialLocation (File::userMusicDirectory).getChildFile ("Clinamen");
    recordingRate = preparedRate;
    return recording.open (folder.getChildFile ("clinamen_" + Time::getCurrentTime().formatted ("%Y_%m_%d_%H_%M_%S") + ".wav").getNonexistentSibling(), recordingRate, 2, 24, error);
}

// ---------------------------------------------------------------- state (ixi-juce-guide §6, TimedMessageLock.h)
void ClinamenProcessor::writeState (MemoryBlock& destData)
{
    ValueTree root ("CLINAMENSTATE");
    root.setProperty ("version", 1, nullptr);
    root.setProperty ("aspect", model.aspect.load(), nullptr);
    root.setProperty ("fieldHeight", model.fieldHeight.load(), nullptr);
    if (! editorSize.isOrigin())
    {
        root.setProperty ("width", editorSize.x, nullptr);
        root.setProperty ("height", editorSize.y, nullptr);
    }
    auto params = apvts.copyState();
    params.getChildWithProperty ("id", clinamen::PLAY).setProperty ("value", model.isPlaying() ? 1.0f : 0.0f, nullptr);      // stopped by MIDI: not told yet
    root.appendChild (params, nullptr);
    root.appendChild (model.toValueTree(), nullptr);
    auto xml = root.createXml();
    if (xml == nullptr) return;
    copyXmlToBinary (*xml, destData);
    // the list of sessions goes in as text that is already made: with images in it, to write it every second would stop the field each time
    const std::string end = "</CLINAMENSTATE>", list = model.getListXml().toStdString() + end;
    const auto text = static_cast<const char*> (destData.getData());
    const size_t at = std::string_view (text + 8, destData.getSize() - 8).rfind (end);
    if (at == std::string_view::npos) return;
    destData.setSize (8 + at);
    destData.append (list.c_str(), list.size() + 1);
    static_cast<uint32*> (destData.getData())[1] = ByteOrder::swapIfBigEndian ((uint32) destData.getSize() - 9);       // as copyXmlToBinary
}

void ClinamenProcessor::readState (const void* data, int sizeInBytes)
{
    auto xml = getXmlFromBinary (data, sizeInBytes);
    if (xml == nullptr) return;
    auto root = ValueTree::fromXml (*xml);
    if (! root.hasType ("CLINAMENSTATE")) return;
    auto params = root.getChildWithName (apvts.state.getType());
    model.tellStop();                                         // or a state that plays would seem to be the same as the one before
    if (params.isValid())
    {
        // what an older state does not have, or a damaged one has without a number, goes to its default (guide §6)
        for (const auto& d : clinamen::PARAMS)
        {
            auto child = params.getChildWithProperty ("id", d.id);
            if (! child.isValid())
            {
                child = ValueTree ("PARAM");
                child.setProperty ("id", d.id, nullptr);
                params.appendChild (child, nullptr);
            }
            if (! child.hasProperty ("value") || ! std::isfinite ((float) child["value"])) child.setProperty ("value", d.def, nullptr);
        }
        apvts.replaceState (params);
    }
    if (getActiveEditor() == nullptr)                         // an open window keeps its size, and so the shape of its field
    {
        editorSize = { (int) root.getProperty ("width", 0), (int) root.getProperty ("height", 0) };
        const double aspect = root.getProperty ("aspect", 0.0);
        if (aspect > 0.1 && aspect < 10) model.aspect = aspect;
        const double tall = root.getProperty ("fieldHeight", 0.0);
        if (tall > 10 && tall < 1e5) model.fieldHeight = tall;
    }
    auto m = root.getChildWithName ("MODEL");
    if (m.isValid()) model.fromValueTree (m, root.getChildWithName ("LIST"));
}

void ClinamenProcessor::refreshStateCache()
{
    MemoryBlock mb;
    writeState (mb);
    const ScopedLock sl (stateCacheLock);
    stateCache = std::move (mb);
}

void ClinamenProcessor::getStateInformation (MemoryBlock& destData)
{
    const auto mm = ixi::TimedMessageLock::ifNeeded();
    if (mm == nullptr || mm->isLocked())
    {
        {
            const ScopedLock sl (stateCacheLock);
            if (hasPendingState) { destData = pendingState; return; }
        }
        writeState (destData);
        return;
    }
    const ScopedLock sl (stateCacheLock);
    destData = hasPendingState ? pendingState : stateCache;
}

void ClinamenProcessor::setStateInformation (const void* data, int sizeInBytes)
{
    const auto mm = ixi::TimedMessageLock::ifNeeded();
    if (mm == nullptr || mm->isLocked())
    {
        uint32 mine;
        {
            const ScopedLock sl (stateCacheLock);
            mine = ++stateCounter;
            pendingState.replaceAll (data, (size_t) sizeInBytes);      // for a host's thread that asks before it is all applied
            hasPendingState = true;
        }
        readState (data, sizeInBytes);
        refreshStateCache();
        forgetPendingState (mine);
        return;
    }
    { const ScopedLock sl (stateCacheLock); ++stateCounter; pendingState.replaceAll (data, (size_t) sizeInBytes); hasPendingState = true; }
    triggerAsyncUpdate();
}

void ClinamenProcessor::handleAsyncUpdate()
{
    MemoryBlock mb;
    uint32 mine;
    {
        const ScopedLock sl (stateCacheLock);
        if (hasPendingState) mb = pendingState;               // a copy: until the cache is new, a host that asks needs it. None: only the cache, from the constructor
        mine = stateCounter;
    }
    if (mb.getSize() > 0) readState (mb.getData(), (int) mb.getSize());
    refreshStateCache();
    forgetPendingState (mine);
}

void ClinamenProcessor::forgetPendingState (uint32 applied)
{
    const ScopedLock sl (stateCacheLock);
    if (applied != stateCounter) return;                      // another state came meanwhile, with its own async update
    hasPendingState = false;
    pendingState.reset();
}

AudioProcessorEditor* ClinamenProcessor::createEditor() { return new ClinamenEditor (*this); }

AudioProcessor* JUCE_CALLTYPE createPluginFilter() { return new ClinamenProcessor(); }
