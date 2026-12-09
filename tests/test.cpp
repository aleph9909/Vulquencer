#include "mpc_vst2_abi.h"
#include "sequencer.hpp"
#include "fm2.hpp"

#include <atomic>
#include <cassert>
#include <cerrno>
#include <chrono>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <dlfcn.h>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <sound/asequencer.h>
#include <sys/ioctl.h>
#include <thread>
#include <vector>

extern "C" AEffect* VSTPluginMain(audioMasterCallback);

namespace {
using namespace step32;
using namespace std::chrono_literals;

std::mutex captureMutex;
std::vector<snd_seq_event> captured;
std::vector<std::vector<uint8_t>> patches;
std::vector<snd_seq_event> controls;
std::atomic<int> openCount{0}, closeCount{0}, offFailures{0}, display{-1};
std::atomic<bool> missingDevice{false}, blockSecondOff{false};
thread_local VstTimeInfo hostTime{};
std::atomic<int> hardwareClient{16}, expectedJack{2};
std::atomic<bool> hardwareOutA{true};
std::array<std::atomic<int>, 8> publishedOp6Envelope{};
std::atomic<int> allOffB{0}, lastOffChannelB{-1}, allOffFailures{0};
std::atomic<int> stopA{0}, stopB{0}, stopFailures{0};
const char* testModule = nullptr;
constexpr int defaultPitch = 466 + fm2::fieldCount;
constexpr int slotParam = defaultPitch + 5;
constexpr int statusParam = slotParam + 3;
constexpr int saveMidi = 642, loadMidi = 643, savePatch = 644, loadPatch = 645, patchSlot = 646;
namespace eg = fm2::eg;
constexpr int egMaster = patchSlot + 1, egOperator = egMaster + eg::macroCount;
constexpr int egPitch = egOperator + 6 * eg::ampCount, egExclude = egPitch + eg::pitchCount;
constexpr int egPreset = egExclude + 6, egApply = egPreset + 6, egKick = egApply + 6;
constexpr int oldChunkSize = 336 + fm2::fieldCount;

const auto midiBytes = [] {
    const std::lock_guard<std::mutex> guard(captureMutex);
    return captured;
};

void waitForEvents(size_t count)
{
    const auto deadline = std::chrono::steady_clock::now() + 2s;
    while (midiBytes().size() < count && std::chrono::steady_clock::now() < deadline)
        std::this_thread::sleep_for(1ms);
    assert(midiBytes().size() == count);
}

struct Core {
    Pattern pattern;
    Sequencer sequencer;
    Transport time;
    std::vector<Note> notes;

    int block(double position, int frames = 100)
    {
        time.position = position;
        return sequencer.block(time, 10000, frames, pattern, [this](Note note) {
            notes.push_back(note);
            return true;
        });
    }

    void expect(size_t index, int note, int velocity) const
    {
        assert(index < notes.size() && notes[index].pitch == note && notes[index].velocity == velocity);
    }
};

void testCore()
{
    Core core;
    core.pattern.steps[0] = {60, true};
    core.pattern.steps[1] = {61, true};
    core.pattern.steps[2] = {97, false};
    core.pattern.steps[16] = {83, true};
    core.pattern.steps[31] = {127, true};
    for (auto& step : core.pattern.steps) step.velocity = 114;
    core.pattern.gate = 50;
    assert(core.block(0) == -1 && core.notes.empty());
    core.time.playing = true;
    assert(core.block(0) == 0);
    core.expect(0, 60, 114);
    for (int i = 1; i <= 25; ++i) core.block(i * 0.02);
    core.expect(1, 60, 0);
    core.expect(2, 61, 114);
    core.expect(3, 61, 0);
    assert(core.notes.size() == 4);
    assert(core.block(3.99) == 15);
    core.expect(4, 83, 114);
    assert(core.block(7.75, 32) == 31);
    core.expect(5, 83, 0);
    core.expect(6, 127, 114);
    core.time.playing = false;
    assert(core.block(7.755) == -1);
    core.expect(7, 127, 0);
    assert(core.block(7.755) == -1 && core.notes.size() == 8);
    puts("PASS  gate, rests, velocity, boundaries, start/stop, seek, steps 17 and 32");

    Core lengths;
    lengths.pattern.length = 1;
    lengths.pattern.steps[0] = {59, true};
    lengths.pattern.gate = 100;
    lengths.time.playing = true;
    for (int i = 0; i < 100; ++i) assert(lengths.block(i * 0.01, 50) == 0);
    assert(lengths.notes.size() == 7);
    for (int i = 0; i < 7; ++i) lengths.expect(i, 59, i % 2 ? 0 : 100);
    lengths.pattern.length = 3;
    lengths.pattern.steps[2] = {110, true};
    lengths.block(1.25);
    lengths.expect(8, 110, 100);
    puts("PASS  one-step retrigger and odd-length pattern alignment");
}

void testTransport()
{
    Core core;
    core.time.playing = true;
    core.time.loopStart = 4;
    core.time.loopEnd = 8;
    for (int i = 0; i < 32; ++i) core.pattern.steps[i] = {static_cast<uint8_t>(32 + i), true};
    constexpr double span = 137.0 * 2 / 10000;
    int expected = 0;
    double ppq = 4;
    for (int i = 0; i < 7400; ++i) {
        const double jitter = i % 3 == 0 ? -0.0009 : 0.0002;
        core.block(ppq + (i == 0 ? 0 : jitter), 137);
        ppq += span;
        if (ppq >= 8.0) ppq -= 4;
    }
    for (const auto& note : core.notes) {
        if (!note.velocity) continue;
        const int want = 48 + expected % 16;
        if (note.pitch != want) std::fprintf(stderr, "loop event %d wanted %d got %d\n", expected, want, note.pitch);
        assert(note.pitch == want);
        ++expected;
    }
    assert(expected >= 811 && expected <= 812);
    puts("PASS  50+ jittery non-aligned transport loops with exact step order");

    Core tempo;
    tempo.time.playing = true;
    tempo.pattern.steps[0] = {60, true};
    tempo.pattern.steps[1] = {61, true};
    tempo.pattern.steps[2] = {62, true};
    for (int i = 0; i < 15; ++i) tempo.block(i * 0.02);
    tempo.time.bpm = 150;
    for (int i = 0; i < 15; ++i) tempo.block(0.19 + i * 0.025);
    int count = 0;
    for (auto note : tempo.notes) if (note.velocity) assert(note.pitch == 60 + count++);
    assert(count == 3);
    tempo.time.locate = true;
    tempo.block(0.25);
    tempo.expect(tempo.notes.size() - 1, 61, 100);
    tempo.time.locate = false;
    tempo.time.bpm = 0;
    tempo.block(0.26);
    tempo.expect(tempo.notes.size() - 1, 61, 0);
    puts("PASS  tempo backtrack without repeats, locate, and invalid transport note-off");
}

VstIntPtr host(AEffect* effect, VstInt32 opcode, VstInt32 index, VstIntPtr, void*, float value)
{
    if (opcode == audioMasterVersion) return 2400;
    if (opcode == audioMasterGetTime) return reinterpret_cast<VstIntPtr>(&hostTime);
    if (opcode == audioMasterAutomate) {
        assert(effect);
        constexpr int envelope = 465 + 5 * fm2::operatorControls + fm2::Rate1;
        if (index >= envelope && index < envelope + 8)
            publishedOp6Envelope[index-envelope].store(std::lround(value * 99));
        if ((index >= 465 && index < 465 + fm2::fieldCount) || index >= egMaster)
            effect->setParameter(effect, index, value); // Synchronous MPC display echo.
        if (index != 4) return 0;
        const int position = static_cast<int>(std::lround(value * 65.0f));
        display.store(position);
        // Mimic a host echo. The playback position remains read-only.
        effect->setParameter(effect, index, value);
    }
    assert(opcode != audioMasterUpdateDisplay && opcode != audioMasterProcessEvents);
    return 0;
}

struct Instance {
    AEffect* effect = VSTPluginMain(host);
    Instance()
    {
        assert(effect && effect->magic == kEffectMagic && effect->numParams == egKick + 1);
        call(effOpen);
        call(effOpen);
        call(effSetSampleRate, 0, 0, nullptr, 44100);
        call(effMainsChanged, 0, 1);
        call(effStartProcess);
    }

    ~Instance() { call(effClose); }

    VstIntPtr call(int opcode, int index = 0, VstIntPtr value = 0, void* data = nullptr, float opt = 0)
    {
        return effect->dispatcher(effect, opcode, index, value, data, opt);
    }

    void set(int param, float value) { effect->setParameter(effect, param, value); }
    void tap(int param) { set(param, 1); set(param, 0); }

    void expectText(int param, const char* expect)
    {
        char text[8]{};
        call(effGetParamDisplay, param, 0, text);
        assert(std::strcmp(text, expect) == 0);
    }

    void block(double ppq, bool playing = true, bool timeValid = true)
    {
        hostTime = {};
        hostTime.tempo = 120;
        hostTime.ppqPos = ppq;
        hostTime.flags = (timeValid ? kVstTempoValid | kVstPpqPosValid : 0) |
                         (playing ? kVstTransportPlaying : 0);
        float left[128], right[128];
        std::fill_n(left, 128, 1.0f);
        std::fill_n(right, 128, 2.0f);
        float* outputs[]{left, right};
        effect->processReplacing(effect, nullptr, outputs, 128);
        for (int i = 0; i < 128; ++i) assert(left[i] == 0 && right[i] == 0);
    }

    void waitUntilReady()
    {
        const auto deadline = std::chrono::steady_clock::now() + 2s;
        do {
            block(0, false);
            if (effect->getParameter(effect, 4) < 0.99f) return;
            std::this_thread::sleep_for(1ms);
        } while (std::chrono::steady_clock::now() < deadline);
        assert(false);
    }
};

void expectMessage(size_t i, int type, int pitch, int velocity, int channel = 0, int port = 2)
{
    const auto midi = midiBytes();
    assert(i < midi.size());
    const auto& note = midi[i];
    assert(note.type == type && note.data.note.channel == channel && note.data.note.note == pitch &&
           note.data.note.velocity == velocity && note.queue == SNDRV_SEQ_QUEUE_DIRECT &&
           note.dest.client == SNDRV_SEQ_ADDRESS_SUBSCRIBERS &&
           note.dest.port == SNDRV_SEQ_ADDRESS_UNKNOWN && note.source.port == port);
}

using SavedPattern = std::array<uint8_t, oldChunkSize + 10>;

SavedPattern savePattern(Instance& plugin)
{
    void* data = nullptr;
    SavedPattern saved;
    assert(plugin.call(effGetChunk, 0, 0, &data) == static_cast<VstIntPtr>(saved.size()));
    std::memcpy(saved.data(), data, saved.size());
    return saved;
}

SavedPattern testPageCopy()
{
    missingDevice.store(false);
    Instance plugin;
    plugin.waitUntilReady();
    auto expected = savePattern(plugin);
    expected[5] = 9; // Pages outside the active length are editable and copyable.
    expected[7] = 86;
    std::fill(expected.begin() + oldChunkSize + 2, expected.end(), 0);
    for (int i = 0; i < 64; ++i) {
        auto* row = expected.data() + 8 + i * 5;
        row[0] = uint8_t((i * 13) % 128 + ((i % 3) ? 128 : 0));
        row[1] = 1 + (i * 17) % 127;
        row[2] = (i * 7) % 101;
        row[3] = (i * 11) % 101;
        row[4] = 100 - row[3];
    }
    for (int page = 0; page < 4; ++page) expected[328 + page] = page * 3;
    assert(plugin.call(effSetChunk, 0, expected.size(), expected.data()));
    for (int page = 0; page < 3; ++page) {
        plugin.set(457 + page, 1);
        auto* source = expected.data() + 8 + 80 * page;
        std::copy_n(source, 80, source + 80);
        assert(savePattern(plugin) == expected);
        plugin.set(5 + 32 * (page + 1), 1);
        source[80] |= 127;
        plugin.set(457 + page, 1); // A duplicate press update or finger release cannot copy twice.
        plugin.set(457 + page, 0);
        assert(savePattern(plugin) == expected);
        plugin.set(457 + page, 1);
        plugin.set(457 + page, 0);
        std::copy_n(source, 80, source + 80);
        assert(savePattern(plugin) == expected);
    }

    // Play the old page-2 note, overwrite it while held, and play the next copied step.
    plugin.set(1, 1);
    plugin.set(37, 60.0f / 127); plugin.set(38, 1);
    plugin.set(133 + 64, 1); plugin.set(134 + 64, 1);
    plugin.set(136 + 64, 0); plugin.set(135 + 64, 1);
    plugin.set(7, 54.0f / 127); plugin.set(8, 1);
    plugin.set(137, 0); plugin.set(138, 1); plugin.set(139, 0); plugin.set(140, 1);
    const auto start = midiBytes().size();
    plugin.block(4);
    waitForEvents(start + 1);
    expectMessage(start, SNDRV_SEQ_EVENT_NOTEON, 72, 127);
    plugin.set(457, 1); plugin.set(457, 0);
    plugin.block(4.25);
    waitForEvents(start + 3);
    expectMessage(start + 1, SNDRV_SEQ_EVENT_NOTEOFF, 72, 0);
    expectMessage(start + 2, SNDRV_SEQ_EVENT_NOTEON, 42, 1);
    plugin.block(4.26, false);
    waitForEvents(start + 4);
    expectMessage(start + 3, SNDRV_SEQ_EVENT_NOTEOFF, 42, 0);
    return expected;
}

void testCopyRecall(SavedPattern expected)
{
    Instance reopened;
    assert(reopened.call(effSetChunk, 0, expected.size(), expected.data()));
    assert(savePattern(reopened) == expected);
    puts("PASS  all page copies, repeat taps, bounds, rests, chance pairs, save/recall, held and copied MIDI notes");
}

void testLayering()
{
    Instance plugin;
    plugin.waitUntilReady();
    size_t start = midiBytes().size();
    plugin.set(461, 3.0f / 16);
    plugin.block(0);
    waitForEvents(start + 2);
    expectMessage(start, SNDRV_SEQ_EVENT_NOTEON, 60, 100);
    expectMessage(start + 1, SNDRV_SEQ_EVENT_NOTEON, 60, 100, 2, 3);
    plugin.set(461, 1.0f / 16); // New channel matches A, on its own port.
    blockSecondOff.store(true);
    plugin.block(1);
    waitForEvents(start + 4);
    expectMessage(start + 2, SNDRV_SEQ_EVENT_NOTEOFF, 60, 0);
    expectMessage(start + 3, SNDRV_SEQ_EVENT_NOTEON, 60, 100);
    blockSecondOff.store(false);
    waitForEvents(start + 6);
    expectMessage(start + 4, SNDRV_SEQ_EVENT_NOTEOFF, 60, 0, 2, 3);
    expectMessage(start + 5, SNDRV_SEQ_EVENT_NOTEON, 60, 100, 0, 3);
    plugin.call(effStopProcess);
    waitForEvents(start + 8);
    expectMessage(start + 6, SNDRV_SEQ_EVENT_NOTEOFF, 60, 0);
    expectMessage(start + 7, SNDRV_SEQ_EVENT_NOTEOFF, 60, 0, 0, 3);
    auto saved = savePattern(plugin);
    assert(saved[332] == 1 && saved[333] == 1 && saved[334] == 1);
    plugin.set(460, 1);
    plugin.set(461, 0);
    assert(plugin.call(effSetChunk, 0, saved.size(), saved.data()));
    assert(savePattern(plugin) == saved);
    puts("PASS  isolated note ports, same channels, independent note-off retry, routing changes and project recall");
}

template <typename Predicate>
void waitUntil(Predicate condition)
{
    const auto deadline = std::chrono::steady_clock::now() + 2s;
    while (!condition() && std::chrono::steady_clock::now() < deadline)
        std::this_thread::sleep_for(1ms);
    assert(condition());
}

std::vector<uint8_t> getPatch(unsigned index)
{
    waitUntil([index] {
        const std::lock_guard<std::mutex> guard(captureMutex);
        return patches.size() > index;
    });
    const std::lock_guard<std::mutex> guard(captureMutex);
    return patches[index];
}

void testFmEditor()
{
    Instance plugin;
    plugin.waitUntilReady();
    constexpr int first = 465;
    constexpr int algo = first + fm2::voiceFields - 2;
    constexpr int attack = first + fm2::voiceFields;
    const auto start = midiBytes().size();
    plugin.set(461, 2.0f / 16);
    plugin.block(0);
    waitForEvents(start + 2);
    expectMessage(start, SNDRV_SEQ_EVENT_NOTEON, 60, 100);
    expectMessage(start + 1, SNDRV_SEQ_EVENT_NOTEON, 60, 100, 1, 3);

    plugin.set(462, 2.0f / 15);
    plugin.set(attack, 83.0f / 127);
    waitUntil([] {
        const std::lock_guard<std::mutex> guard(captureMutex);
        return !controls.empty();
    });
    {
        const std::lock_guard<std::mutex> guard(captureMutex);
        const auto& cc = controls.front();
        assert(cc.source.port == 2 && cc.data.control.channel == 2 &&
               cc.data.control.param == 42 && cc.data.control.value == 83);
        assert(patches.empty());
    }

    // Each native page edits independent fields. The packed voice reverses
    // operator order, so OP1, OP2 and OP6 occupy different 17-byte regions.
    const int second = first + fm2::operatorControls;
    const int sixth = first + 5 * fm2::operatorControls;
    plugin.set(first, 57.0f / 99);
    plugin.set(second, 62.0f / 99);
    plugin.set(sixth, 79.0f / 99);
    plugin.set(second + fm2::Enabled, 0);
    plugin.set(algo, 24.0f / 31);
    plugin.expectText(first, "57");
    plugin.expectText(second, "62");
    plugin.expectText(sixth, "79");
    plugin.set(463, 1);
    const auto initial = getPatch(0);
    fm2::Voice voice{};
    assert(fm2::decode(initial.data(), initial.size(), 3, voice));
    assert(voice[99] == 57 && voice[82] == 62 && voice[14] == 79);
    assert(voice[110] == 24 && voice[137] == 0 && voice[138] == 1 && voice[128] == 83);

    for (int v = 0; v <= 81; ++v) plugin.set(second, v / 99.0f);
    plugin.set(second + fm2::Coarse, 12.0f / 31);
    const auto updated = getPatch(1);
    fm2::Voice edited{};
    assert(fm2::decode(updated.data(), updated.size(), 3, edited));
    voice[82] = 81;
    voice[83] = 24;
    assert(edited == voice);
    waitUntil([&] { return plugin.effect->getParameter(plugin.effect, 464) == float(fm2::VoiceSent) / fm2::NoJack; });
    plugin.expectText(464, "Sent");
    plugin.call(effStopProcess);
    waitForEvents(start + 4);
    expectMessage(start + 2, SNDRV_SEQ_EVENT_NOTEOFF, 60, 0);
    expectMessage(start + 3, SNDRV_SEQ_EVENT_NOTEOFF, 60, 0, 1, 3);
    auto saved = savePattern(plugin);
    plugin.set(463, 0);
    plugin.set(second, 0);
    assert(plugin.call(effSetChunk, 0, saved.size(), saved.data()));
    assert(savePattern(plugin) == saved);
    assert(plugin.effect->getParameter(plugin.effect, 463) == 0);
    std::this_thread::sleep_for(150ms);
    {
        const std::lock_guard<std::mutex> guard(captureMutex);
        assert(patches.size() == 2 && controls.size() >= 3);
    }

    hardwareOutA.store(false);
    plugin.set(463, 1);
    waitUntil([&] { return plugin.effect->getParameter(plugin.effect, 464) == 1; });
    plugin.expectText(464, "No jack");
    {
        const std::lock_guard<std::mutex> guard(captureMutex);
        assert(patches.size() == 2); // Port B and the host relay are both still present.
    }
    hardwareClient.store(23);
    hardwareOutA.store(true);
    plugin.set(463, 0);
    plugin.set(463, 1);
    const auto movedJack = getPatch(2);
    assert(movedJack == updated);
    constexpr int jack = first + fm2::fieldCount;
    plugin.set(jack, 1);
    plugin.expectText(jack, "MPC B");
    assert(plugin.effect->getParameter(plugin.effect, 463) == 0);
    hardwareOutA.store(false);
    expectedJack.store(3);
    plugin.set(463, 1);
    assert(getPatch(3) == updated);
    plugin.set(first + fm2::Coarse, 2.0f / 31);
    const auto editedOnB = getPatch(4);
    voice[100] = 4;
    assert(fm2::decode(editedOnB.data(), editedOnB.size(), 3, edited) && edited == voice);
    auto savedB = savePattern(plugin);
    assert(savedB[335] == 1);
    plugin.set(jack, 0);
    assert(plugin.call(effSetChunk, 0, savedB.size(), savedB.data()));
    plugin.expectText(jack, "MPC B");
    assert(plugin.effect->getParameter(plugin.effect, 463) == 0);

    // Earlier Vulquencer projects remember the MIDI routing, but had no local voice.
    std::array<uint8_t, 336> legacy{};
    std::copy_n(saved.begin(), legacy.size(), legacy.begin());
    legacy[4] = 3;
    assert(plugin.call(effSetChunk, 0, legacy.size(), legacy.data()));
    plugin.expectText(462, "3");
    plugin.expectText(jack, "MPC A");
    plugin.expectText(first, "85");
    plugin.expectText(second, "0");
    puts("PASS  immediate Volca-only CC, six independent operators, direct A/B SysEx, safe jack switching, missing-jack isolation and project recall");
}

void testStepGateAndEditorSwitch()
{
    constexpr int editorToggle = statusParam + 9;
    constexpr int gate = editorToggle + 1;
    Instance editor;
    editor.waitUntilReady();
    editor.expectText(gate, "Global");
    editor.set(gate, 0.15f);
    editor.set(gate + 1, 1);
    editor.set(8, 1); // Enable step 2.
    editor.set(editorToggle, 0);
    editor.set(463, 1);
    editor.expectText(editorToggle, "Off");
    assert(editor.effect->getParameter(editor.effect, 463) == 0);
    editor.tap(457);
    editor.expectText(gate + 16, "15%");
    editor.expectText(gate + 17, "100%");
    const auto count = midiBytes().size();
    editor.block(0);
    waitForEvents(count + 1);
    for (int i = 1; i <= 8; ++i) editor.block(i * 0.0058);
    waitForEvents(count + 2);
    expectMessage(count + 1, SNDRV_SEQ_EVENT_NOTEOFF, 60, 0);
    editor.block(0.25);
    waitForEvents(count + 3);
    for (int i = 1; i <= 5; ++i) editor.block(0.25 + i * 0.0058);
    assert(midiBytes().size() == count + 3);
    editor.block(0.28, false);
    waitForEvents(count + 4);
    expectMessage(count + 3, SNDRV_SEQ_EVENT_NOTEOFF, 60, 0);
    void* ptr = nullptr;
    const auto size = editor.call(effGetChunk, 0, 0, &ptr);
    const auto* data = static_cast<uint8_t*>(ptr);
    assert(size > 440 && data[4] == 7);
    const std::vector<uint8_t> saved(data, data + size);
    editor.set(gate, 0);
    editor.set(editorToggle, 1);
    assert(editor.call(effSetChunk, 0, saved.size(), const_cast<uint8_t*>(saved.data())));
    editor.expectText(editorToggle, "Off");
    editor.expectText(gate, "15%");
    editor.expectText(gate + 17, "100%");
    puts("PASS  per-note gate, page copy, project recall and FM-disabled sequencing");
}

void testHostTimingGap()
{
    missingDevice.store(false);
    Instance plugin;
    plugin.waitUntilReady();
    auto start = midiBytes().size();
    plugin.set(1, 1); // 64 steps
    plugin.set(7, 63.0f / 127);
    plugin.set(8, 1);
    plugin.set(3, 1); // A full step keeps the note held during the timing gap.
    plugin.block(0.22);
    for (int i = 0; i < 10; ++i) plugin.block(0, true, false);
    waitForEvents(start + 1);
    expectMessage(start, SNDRV_SEQ_EVENT_NOTEON, 63, 100);
    plugin.block(0.29);
    plugin.block(0.29, false);
    waitForEvents(start + 2);
    expectMessage(start + 1, SNDRV_SEQ_EVENT_NOTEOFF, 63, 0);

    start = midiBytes().size();
    plugin.block(0);
    waitForEvents(start + 1);
    for (int i = 0; i < 40; ++i) plugin.block(0, true, false);
    waitForEvents(start + 2);
    expectMessage(start + 1, SNDRV_SEQ_EVENT_NOTEOFF, 60, 0);
    puts("PASS  host timing gaps bridge one step, valid Stop and prolonged loss release the held note");
}

void testPlugin()
{
    SavedPattern saved{};
    {
        Instance plugin;
        plugin.waitUntilReady();
        plugin.set(0, 1);
        plugin.expectText(0, "0");
        plugin.set(1, 1);
        plugin.set(133, 72.0f / 126);
        plugin.set(133 + 31*4, 72.0f / 126);
        plugin.set(135, 1);  // First note transposes up, stored pitch stays put.
        plugin.set(136, 1);
        plugin.expectText(136, "0%");
        plugin.set(3, 99.0f / 99);
        plugin.set(5, 61.0f / 127);
        plugin.set(6, 1);
        plugin.set(69, 1);
        plugin.set(67, 126.0f / 127);
        plugin.set(68, 1);
        plugin.set(10, 0); // Step 3 remains disabled.
        plugin.expectText(5, "C#3");
        plugin.expectText(67, "F#8");
        plugin.expectText(133, "73");
        plugin.expectText(3, "100%");
        plugin.set(67, 127.0f / 127);
        plugin.expectText(67, "G8");
        plugin.set(5, std::nanf(""));
        plugin.expectText(5, "C#3");

        void* bytes = nullptr;
        assert(plugin.call(effGetChunk, 0, 0, &bytes) == static_cast<VstIntPtr>(saved.size()));
        std::memcpy(saved.data(), bytes, saved.size());
        assert(plugin.call(effSetChunk, 0, saved.size() - 1, saved.data()) == 0);
        auto invalid = saved;
        invalid[5] = 0;
        assert(plugin.call(effSetChunk, 0, invalid.size(), invalid.data()) == 0);
        plugin.expectText(5, "C#3");

        plugin.set(389 + 63, 1);
        assert(plugin.effect->getParameter(plugin.effect, 456) == 1);
        plugin.block(0);
        waitForEvents(1);
        expectMessage(0, SNDRV_SEQ_EVENT_NOTEON, 73, 73);
        const auto deadline = std::chrono::steady_clock::now() + 2s;
        while (display.load() != 1 && std::chrono::steady_clock::now() < deadline) std::this_thread::sleep_for(1ms);
        assert(display.load() == 1);

        offFailures.store(3);
        plugin.set(389 + 47, 1); // User changes selected step / editor during transport.
        plugin.set(133 + 47 * 4, 0.1f);
        plugin.block(7.75);
        waitForEvents(3);
        expectMessage(1, SNDRV_SEQ_EVENT_NOTEOFF, 73, 0);
        expectMessage(2, SNDRV_SEQ_EVENT_NOTEON, 127, 73);
        assert(offFailures.load() == 0);
        plugin.call(effStopProcess);
        waitForEvents(4);
        expectMessage(3, SNDRV_SEQ_EVENT_NOTEOFF, 127, 0);
        plugin.call(effStartProcess);
        plugin.block(0);
        waitForEvents(5);
        // No stop callback, as on a host that stops calling a silent track.
        waitForEvents(6);
        expectMessage(5, SNDRV_SEQ_EVENT_NOTEOFF, 73, 0);
    }
    assert(openCount == 1 && closeCount == 1);
    {
        Instance reopen;
        reopen.waitUntilReady();
        assert(reopen.call(effSetChunk, 0, saved.size(), saved.data()) == 1);
        std::array<uint8_t, 40> legacy{};
        std::memcpy(legacy.data(), "JQ32", 4);
        legacy[4] = 1; legacy[5] = 19; legacy[6] = 87; legacy[7] = 43;
        for (int n = 0; n < 32; ++n) legacy[n+8] = (n+40) | ((n%2)*128);
        assert(reopen.call(effSetChunk, 0, legacy.size(), legacy.data()) == 1);
        reopen.expectText(1, "19"); reopen.expectText(3, "43%");
        for (int n = 0; n < 64; ++n) {
            reopen.expectText(133+n*4, n < 32 ? "87" : "100");
            reopen.expectText(134+n*4, "100%");
            reopen.expectText(135+n*4, "0%");
            reopen.expectText(136+n*4, "0%");
            reopen.expectText(6+n*2, n < 32 && n%2 ? "On" : "Off");
            assert(std::lround(reopen.effect->getParameter(reopen.effect, 5+2*n)*127) == (n<32?n+40:60));
        }
        assert(reopen.call(effSetChunk, 0, saved.size(), saved.data()) == 1);
        reopen.expectText(5, "C#3");
        reopen.expectText(67, "G8");
        reopen.expectText(68, "On");
        reopen.expectText(3, "100%");
        reopen.block(7.75);
        waitForEvents(7);
        expectMessage(6, SNDRV_SEQ_EVENT_NOTEON, 127, 73);
    }
    waitForEvents(8);
    expectMessage(7, SNDRV_SEQ_EVENT_NOTEOFF, 127, 0);
    for (int repeat = 0; repeat < 100; ++repeat) {
        Instance plugin;
        plugin.waitUntilReady();
        plugin.block(0, true, false);
    }
    assert(openCount == 102 && closeCount == 102);
    missingDevice.store(true);
    {
        Instance plugin;
        plugin.block(0);
        plugin.expectText(4, "No MIDI");
    }
    assert(midiBytes().size() == 8);
    puts("PASS  103 lifecycle cycles, repeat open, MIDI wire packets, off retries, suspend/close/idle flush");
    puts("PASS  note names, parameter guards, live playhead, chunk save/reopen and malformed state");
}

void testDefaultPitch()
{
    SavedPattern saved;
    {
        Instance plugin;
        plugin.waitUntilReady();
        plugin.expectText(defaultPitch, "C3");
        plugin.set(7, 72.0f / 127);
        plugin.set(defaultPitch, 61.0f / 127);
        plugin.expectText(5, "C#3");
        plugin.expectText(7, "C4");
        plugin.tap(457);
        plugin.set(defaultPitch, 62.0f / 127);
        plugin.expectText(37, "D3");
        plugin.expectText(39, "C4");
        plugin.set(390, 1);
        plugin.tap(defaultPitch + 1);
        plugin.expectText(7, "D3");
        plugin.expectText(39, "C4");
        saved = savePattern(plugin);
        auto corrupt = saved;
        corrupt[8] ^= 1;
        assert(!plugin.call(effSetChunk, 0, corrupt.size(), corrupt.data()));

        plugin.set(135, 1);
        const auto start = midiBytes().size();
        plugin.block(0);
        waitForEvents(start + 1);
        expectMessage(start, SNDRV_SEQ_EVENT_NOTEON, 74, 100);
        plugin.set(defaultPitch, 65.0f / 127);
        plugin.block(0.20);
        waitForEvents(start + 2);
        expectMessage(start + 1, SNDRV_SEQ_EVENT_NOTEOFF, 74, 0);
    }

    Instance reopened;
    assert(reopened.call(effSetChunk, 0, saved.size(), saved.data()));
    assert(savePattern(reopened) == saved);
    std::array<uint8_t, oldChunkSize> v4{};
    std::copy_n(saved.begin(), v4.size(), v4.begin());
    v4[4] = 4;
    v4[8] = 128 | 60;
    v4[335] = 1;
    v4[336 + fm2::Coarse] = 3;
    assert(reopened.call(effSetChunk, 0, v4.size(), v4.data()));
    reopened.expectText(defaultPitch, "C3");
    reopened.expectText(defaultPitch - 1, "MPC B");
    reopened.expectText(465 + fm2::Coarse, "3");
    reopened.set(defaultPitch, 61.0f / 127);
    reopened.expectText(5, "C#3");
    reopened.expectText(7, "D3");
    puts("PASS  default pitch, copied followers and explicit pitches, project migration, and held note-off");
}

void waitForStatus(Instance& plugin, const char* expected)
{
    const auto deadline = std::chrono::steady_clock::now() + 2s;
    char text[8]{};
    do {
        plugin.call(effGetParamDisplay, statusParam, 0, text);
        if (!std::strcmp(text, expected)) return;
        std::this_thread::sleep_for(1ms);
    } while (std::chrono::steady_clock::now() < deadline);
    assert(false);
}

void testEnvelopeAndStop()
{
    Instance plugin;
    plugin.waitUntilReady();
    plugin.set(defaultPitch - 1, 1);
    const auto stops = stopB.load(), releases = allOffB.load();
    plugin.set(462, 5.0f / 15);
    allOffFailures.store(1);
    stopFailures.store(2);
    const auto notes = midiBytes().size();
    plugin.block(0);
    waitForEvents(notes + 1);
    plugin.set(462, 0); // Stopping uses the physical receive channel captured during playback.
    plugin.block(0.01, false);
    waitForEvents(notes + 2);
    waitUntil([&] { return stopB.load() == stops + 1; });
    plugin.block(0.02, false);
    size_t nextPatch;
    {
        const std::lock_guard<std::mutex> lock(captureMutex);
        nextPatch = patches.size();
    }
    expectedJack.store(3);
    plugin.set(463, 1);
    const auto initial = getPatch(nextPatch);
    fm2::Voice expectedVoice{}, resetVoice{};
    assert(fm2::decode(initial.data(), initial.size(), 1, expectedVoice));
    plugin.tap(statusParam + 1);
    const auto reset = getPatch(nextPatch + 1);
    assert(fm2::decode(reset.data(), reset.size(), 1, resetVoice));
    std::fill_n(expectedVoice.begin() + 85, 8, 0);
    assert(resetVoice == expectedVoice);
    plugin.set(463, 0);
    for (int op = 0; op < 6; ++op) {
        const auto before = savePattern(plugin);
        plugin.tap(statusParam + 1 + op);
        auto expected = before;
        std::fill_n(expected.begin() + 336 + op * fm2::operatorControls + fm2::Rate1, 8, 0);
        assert(savePattern(plugin) == expected);
    }
    assert(stopB.load() == stops + 1 && allOffB.load() == releases + 1 && lastOffChannelB.load() == 5);
    fm2::Editor editor;
    editor.arm(true);
    std::vector<unsigned> times;
    unsigned lastRate = 0;
    for (unsigned ms = 0; ms <= 430; ++ms) {
        if (ms < 300) editor.set(fm2::Rate1, ms % 100);
        editor.service(1, ms, true, [&](const uint8_t* data, unsigned len) {
            fm2::Voice voice{};
            assert(fm2::decode(data, len, 1, voice));
            lastRate = voice[85];
            times.push_back(ms);
            return fm2::VoiceSent;
        }, [](unsigned, unsigned, unsigned) { return true; });
    }
    assert(times.size() == 1 && times.front() == 374 && lastRate == 99);
    puts("PASS  once-only physical B stop, all six isolated envelope resets, one final voice send after continuous edits");
}

void testModernEnvelopes()
{
    // Nonlinear, directional timing with distinct distance and rate effects.
    const auto fall = eg::ampDistance(99, 40);
    assert(fall > eg::ampDistance(99, 80) && fall > eg::ampDistance(40, 99));
    assert(eg::ampTime(fall, 40, false) > 10 * eg::ampTime(fall, 80, false));
    assert(eg::pitchTime(66, 50, 80) == 2 * eg::pitchTime(58, 50, 80));
    for (int level = 0; level < 100; ++level)
        assert(eg::nativeLevel(eg::levelPercent(level)) == level);
    for (int pos = 1; pos <= eg::timeMaximum; ++pos)
        assert(eg::timePosition(eg::milliseconds(pos)) == pos);
    for (int shape = eg::Impulse; shape <= eg::Reverse; ++shape) {
        const auto env = eg::preset(eg::Preset(shape));
        assert(eg::ampValue(env, eg::Release)); // Early key-up also matters at sustain zero.
        for (int i = 0; i < eg::ampCount; ++i) {
            auto copy = env;
            const auto control = eg::AmpControl(i);
            eg::editAmp(copy, control, eg::ampValue(env, control));
            assert(copy.rates == env.rates && copy.levels == env.levels);
        }
    }

    Instance plugin;
    plugin.waitUntilReady();
    constexpr int raw = 465 + fm2::Rate1, firstOp = 336 + fm2::Rate1;
    auto legacy = savePattern(plugin);
    legacy[firstOp] = 46;
    assert(plugin.call(effSetChunk, 0, legacy.size(), legacy.data()));
    const auto get = [&](int index) { return plugin.effect->getParameter(plugin.effect, index); };
    for (int i = egOperator; i < egExclude; ++i) plugin.set(i, get(i));
    assert(savePattern(plugin) == legacy);
    plugin.expectText(egOperator + eg::Hold, "--");
    plugin.set(egOperator + eg::Hold, 0.7f);
    assert(savePattern(plugin) == legacy);

    size_t packet;
    {
        const std::lock_guard<std::mutex> lock(captureMutex);
        packet = patches.size();
    }
    const auto wireVoice = [&] {
        const auto bytes = getPatch(packet++);
        fm2::Voice voice{};
        assert(fm2::decode(bytes.data(), bytes.size(), 1, voice));
        return voice;
    };
    expectedJack.store(3);
    plugin.set(defaultPitch - 1, 1);
    plugin.set(463, 1);
    auto expected = wireVoice();
    plugin.set(egOperator + eg::Knee, 1);
    expected[90] = 99; // OP1's L2, which enables the existing equal-level Hold.
    assert(wireVoice() == expected);
    plugin.expectText(egOperator + eg::Transient, "--");
    const float hold = float(eg::timePosition(60)) / eg::timeMaximum;
    plugin.set(egOperator + eg::Hold, hold);
    const auto projectedHold = get(egOperator + eg::Hold);
    plugin.set(egOperator + eg::Hold, hold);
    assert(get(egOperator + eg::Hold) == projectedHold);
    expected[86] = uint8_t(std::lround(get(raw + 1) * 99));
    assert(expected[86] != legacy[firstOp + 1] && wireVoice() == expected);

    // Preset initialization and pitch use one debounced dump each, with no
    // unrelated operator or voice byte changed.
    plugin.set(egPreset + 1, float(eg::Impulse) / eg::Reverse);
    plugin.tap(egApply + 1);
    const auto impulse = eg::preset(eg::Impulse);
    std::copy(impulse.rates.begin(), impulse.rates.end(), expected.begin() + 68);
    std::copy(impulse.levels.begin(), impulse.levels.end(), expected.begin() + 72);
    assert(wireVoice() == expected);
    plugin.tap(egKick);
    const auto kick = eg::kickDrop();
    std::copy(kick.rates.begin(), kick.rates.end(), expected.begin() + fm2::pitchOffset);
    std::copy(kick.levels.begin(), kick.levels.end(), expected.begin() + fm2::pitchOffset + 4);
    assert(wireVoice() == expected);
    plugin.expectText(egPitch + eg::Peak, "+6.00");
    plugin.expectText(egPitch + eg::RiseTime, "--");

    const auto projectBytes = [&] {
        void* ptr = nullptr;
        const auto size = plugin.call(effGetChunk, 0, 0, &ptr);
        const auto* data = static_cast<const uint8_t*>(ptr);
        return std::vector<uint8_t>(data, data + size);
    };
    // Algorithm 16 has only OP1 as a carrier. Test exclusions and exact
    // restoration when a macro is moved back to zero.
    plugin.set(463, 0);
    plugin.set(549, 15.0f / 31);
    plugin.set(egExclude + 1, 1);
    auto before = projectBytes();
    plugin.set(egMaster + eg::CarrierBody, 1);
    auto extended = projectBytes();
    assert(extended[4] == 9 && extended.back() == 2);
    assert(extended[firstOp + 2] < before[firstOp + 2]);
    extended[firstOp + 2] = before[firstOp + 2];
    assert(extended == before);
    plugin.set(egMaster + eg::CarrierBody, 0.5f);
    assert(projectBytes() == before);
    plugin.set(egMaster + eg::Texture, 1);
    const auto texture = projectBytes();
    assert(texture[firstOp + 2] == before[firstOp + 2]);
    assert(texture[firstOp + fm2::operatorControls + 2] == before[firstOp + fm2::operatorControls + 2]);
    assert(texture[firstOp + 2 * fm2::operatorControls + 2] < before[firstOp + 2 * fm2::operatorControls + 2]);
    plugin.set(egExclude + 1, 0);
    assert(plugin.call(effSetChunk, 0, before.size(), before.data()));
    assert(projectBytes() == before);
    plugin.expectText(egPitch + eg::Peak, "+6.00");
    plugin.expectText(egExclude + 1, "Exclude");
    plugin.expectText(egMaster + eg::Texture, "+0%");
    puts("PASS  nonlinear timing, native edit isolation, dwell sharing, preset and pitch SysEx, role-aware macros and project compatibility");
}

void testFullSoundSync()
{
    Instance plugin;
    plugin.waitUntilReady();
    auto state = savePattern(plugin);
    state[334] = 5; // FM channel, independent of the note channels
    state[335] = 1; // physical jack B
    for (int i = 0; i < fm2::fieldCount; ++i) {
        const int max = i < fm2::voiceFields ? fm2::field(i).max : 127;
        state[336 + i] = (17 * i + 13) % (max + 1);
    }
    size_t firstPatch, firstCC;
    {
        const std::lock_guard<std::mutex> guard(captureMutex);
        firstPatch = patches.size();
        firstCC = controls.size();
    }
    assert(plugin.call(effSetChunk, 0, state.size(), state.data()));
    plugin.set(463, 1);
    const auto packet = getPatch(firstPatch);
    fm2::Voice voice{};
    assert(fm2::decode(packet.data(), packet.size(), 5, voice));
    for (int op = 0; op < 6; ++op) {
        const auto* packed = voice.data() + (5 - op) * 17;
        const auto* v = state.data() + 336 + op * 14;
        assert(packed[14] == v[0] && (packed[15] >> 1) == v[1] && packed[16] == v[2]);
        assert((packed[12] >> 3) == v[3] && std::equal(v + 4, v + 12, packed));
        assert((packed[15] & 1) == v[12] && voice[138-op] == v[13]);
    }
    const auto* macros = state.data() + 336 + fm2::voiceFields;
    assert(voice[110] == macros[-2] && voice[111] == macros[-1]);
    assert(std::equal(macros, macros + 4, voice.data() + 128));
    assert(voice[112] == macros[4]*100/128 && voice[114] == macros[5]*100/128);
    waitUntil([&] {
        const std::lock_guard<std::mutex> guard(captureMutex);
        return controls.size() >= firstCC + 3;
    });
    {
        const std::lock_guard<std::mutex> guard(captureMutex);
        const unsigned numbers[] = {93, 91, 48};
        const int values[] = {macros[6], macros[7], macros[-2] * 4};
        for (int i = 0; i < 3; ++i) {
            const auto& cc = controls[firstCC + i];
            assert(cc.dest.port == 3 && cc.data.control.channel == 4);
            assert(cc.data.control.param == numbers[i] && cc.data.control.value == values[i]);
        }
    }
    // Automated and numeric changes share the same host parameter.
    for (int i = 0; i < 8; ++i) plugin.set(465 + 5*14 + 4 + i, (93-i) / 99.0f);
    const auto changed = getPatch(firstPatch + 1);
    assert(fm2::decode(changed.data(), changed.size(), 5, voice));
    for (int i = 0; i < 8; ++i) assert(voice[i] == 93-i);

    waitUntil([&] {
        for (int i = 0; i < 8; ++i) if (publishedOp6Envelope[i].load() != 93-i) return false;
        return true;
    });

    fm2::Editor editor;
    editor.arm(true);
    editor.set(fm2::voiceFields, 0);
    unsigned tries = 0, ccTries = 0;
    for (unsigned ms = 0; ms < 900; ++ms)
        editor.service(1, ms, true, [&](const uint8_t*, unsigned) {
            return ++tries == 1 ? fm2::SendFailed : fm2::VoiceSent;
        }, [&](unsigned, unsigned cc, unsigned raw) {
            if (cc != 42) return true;
            assert(raw == 1);
            return ++ccTries > 1;
        });
    assert(tries == 2 && ccTries == 2);
    // Alternate the main carrier decay and OP1 just as the hardware is
    // receiving a voice. The newest knob setting must be the last message.
    fm2::Editor alternating;
    alternating.arm(true);
    unsigned dumps = 0;
    std::vector<unsigned> decayUpdates;
    for (unsigned ms = 0; ms <= 480; ++ms) {
        if (ms == 160 || ms == 300) alternating.set(fm2::voiceFields + 3, ms == 160 ? 92 : 48);
        if (ms == 190 || ms == 320) alternating.set(fm2::Rate2, ms == 190 ? 56 : 57);
        alternating.service(3, ms, true, [&](const uint8_t* data, unsigned len) {
            fm2::Voice v{};
            assert(fm2::decode(data, len, 3, v));
            assert(v[131] == (dumps == 0 ? 64 : dumps == 1 ? 92 : 48));
            assert(v[86] == 55 + dumps);
            ++dumps;
            return fm2::VoiceSent;
        }, [&](unsigned channel, unsigned cc, unsigned raw) {
            assert(channel == 3);
            if (ms > 140) assert(cc == 45); // Operator edits must not select Reverb.
            if (cc == 45) {
                assert(ms != 300); // Still receiving the second dump.
                decayUpdates.push_back(raw);
            }
            return true;
        });
    }
    assert(dumps == 3 && (decayUpdates == std::vector<unsigned>{92, 48}));
    fm2::Editor algorithms;
    for (unsigned i = 0; i < 32; ++i) {
        assert(algorithms.set(fm2::algorithmField, i));
        unsigned sent = 0;
        algorithms.service(5, i, true, [](const uint8_t*, unsigned) {
            assert(false); return fm2::SendFailed;
        }, [&](unsigned channel, unsigned cc, unsigned raw) {
            assert(channel == 5 && cc == 48 && raw == i * 4);
            ++sent;
            return true;
        });
        assert(sent == 1);
    }
    puts("PASS  standalone algorithm 1-32, single CC edits and no Reverb replay on operator changes");
    puts("PASS  all 94 sound fields restored on MIDI B, shared envelope edits, effect recall and send retries");
}

void testPatternFiles()
{
    namespace fs = std::filesystem;
    char path[] = "/tmp/vulquencer-test-XXXXXX";
    assert(mkdtemp(path));
    const fs::path drive(path);
    const auto module = drive / "VST2 Plugins" / "Vulquencer" / "VST" / "step-32.so";
    const auto folder = drive / "Vulquencer Patterns";
    fs::create_directories(module.parent_path());
    std::ofstream(module).put(0);
    const auto moduleName = module.string();
    testModule = moduleName.c_str();
    const auto fmFolder = drive / "FMQuencer Patterns";
    const auto legacyFile = fmFolder / "Pattern-05.fqp";
    const auto patternFile = folder / "MIDI-03.fqs", patchFile = folder / "Patch-11.fqv";
    constexpr int coarse = 465 + fm2::Coarse, gate = 578, editorToggle = 577;
    fs::create_directories(folder);
    fs::create_directories(fmFolder);
    {
        Instance plugin;
        plugin.set(5, 80.0f / 127);
        plugin.set(coarse, 4.0f / 31);
        const auto old = savePattern(plugin);
        std::ofstream file(legacyFile, std::ios::binary);
        file.write(reinterpret_cast<const char*>(old.data()), old.size());
    }
    {
        Instance plugin;
        auto state = savePattern(plugin);
        std::array<uint8_t, 342> legacy{};
        std::copy_n(state.begin(), 332, legacy.begin());
        legacy[4] = 3;
        legacy[332] = 60;
        legacy[333] = 6;
        std::fill(legacy.begin()+334, legacy.end(), 255);
        legacy[8] = 128 | 71;
        legacy[334] &= ~1;
        assert(plugin.call(effSetChunk, 0, legacy.size(), legacy.data()));
        plugin.expectText(5, "B3");
        plugin.expectText(7, "C3");
        plugin.expectText(slotParam, "06");
        plugin.expectText(editorToggle, "Off");
        {
            std::ofstream old(folder / "Pattern-06.vqp", std::ios::binary);
            old.write(reinterpret_cast<const char*>(legacy.data()), legacy.size());
        }
        plugin.set(5, 76.0f / 127);
        plugin.tap(loadMidi);
        waitForStatus(plugin, "Loaded");
        plugin.expectText(5, "B3");
        puts("PASS  Vulquencer 1.x project state and portable pattern migration");
    }
    {
        Instance plugin;
        plugin.waitUntilReady();
        plugin.set(defaultPitch - 1, 1);
        plugin.set(462, 7.0f / 15);
        expectedJack.store(3);
        size_t cursor;
        {
            const std::lock_guard<std::mutex> guard(captureMutex);
            cursor = patches.size();
        }
        plugin.set(463, 1);
        getPatch(cursor++);
        plugin.set(slotParam, 4.0f / 31);
        plugin.tap(loadMidi);
        waitForStatus(plugin, "Loaded");
        plugin.expectText(5, "G#4");
        plugin.expectText(coarse, "1");
        plugin.expectText(patchSlot, "01");
        plugin.set(5, 71.0f / 127);
        plugin.set(patchSlot, 4.0f / 31);
        plugin.tap(loadPatch);
        auto packet = getPatch(cursor++);
        fm2::Voice voice{};
        assert(fm2::decode(packet.data(), packet.size(), 8, voice) && voice[100] == 8);
        plugin.expectText(5, "B3");
        assert(plugin.effect->getParameter(plugin.effect, 463) == 1);

        plugin.set(slotParam, 2.0f / 31);
        plugin.tap(loadMidi);
        waitForStatus(plugin, "Empty");
        plugin.set(gate, 0.42f);
        plugin.tap(saveMidi);
        waitForStatus(plugin, "Saved");
        assert(fs::exists(patternFile));
        plugin.set(patchSlot, 10.0f / 31);
        plugin.set(coarse, 11.0f / 31);
        getPatch(cursor++);
        plugin.tap(savePatch);
        waitForStatus(plugin, "Saved");
        assert(fs::exists(patchFile));

        plugin.set(coarse, 7.0f / 31);
        getPatch(cursor++);
        plugin.set(5, 76.0f / 127);
        plugin.set(gate, 0);
        plugin.tap(loadMidi);
        waitForStatus(plugin, "Loaded");
        plugin.expectText(5, "B3");
        plugin.expectText(gate, "42%");
        plugin.expectText(coarse, "7");
        plugin.tap(loadPatch);
        packet = getPatch(cursor++);
        assert(fm2::decode(packet.data(), packet.size(), 8, voice) && voice[100] == 22);
        plugin.expectText(5, "B3");
        plugin.expectText(slotParam, "03");
        plugin.expectText(patchSlot, "11");
        plugin.expectText(defaultPitch - 1, "MPC B");
        assert(plugin.effect->getParameter(plugin.effect, 463) == 1);

        void* ptr = nullptr;
        const auto size = plugin.call(effGetChunk, 0, 0, &ptr);
        const auto* data = static_cast<const uint8_t*>(ptr);
        assert(data[4] == 8);
        std::vector<uint8_t> project(data, data + size);
        plugin.set(patchSlot, 0);
        assert(plugin.call(effSetChunk, 0, project.size(), project.data()));
        plugin.expectText(slotParam, "03");
        plugin.expectText(patchSlot, "11");
        assert(plugin.effect->getParameter(plugin.effect, 463) == 0);

        plugin.tap(egKick);
        plugin.set(egExclude + 5, 1);
        plugin.tap(savePatch);
        waitForStatus(plugin, "Saved");
        plugin.set(egExclude + 5, 0);
        plugin.set(egPitch + eg::Peak, 0.5f);
        plugin.tap(loadPatch);
        waitForStatus(plugin, "Loaded");
        plugin.expectText(egExclude + 5, "Exclude");
        plugin.expectText(egPitch + eg::Peak, "+6.00");
        assert(plugin.effect->getParameter(plugin.effect, 463) == 0);

        plugin.set(editorToggle, 0);
        plugin.set(patchSlot, 15.0f / 31);
        plugin.tap(savePatch);
        plugin.tap(loadPatch);
        plugin.set(5, 76.0f / 127);
        plugin.tap(loadMidi);
        waitForStatus(plugin, "Loaded");
        assert(!fs::exists(folder / "Patch-16.fqv"));
        plugin.expectText(5, "B3");
        plugin.expectText(coarse, "11");

        fs::copy_file(patternFile, folder / "MIDI-05.fqs");
        plugin.set(slotParam, 4.0f / 31);
        plugin.tap(loadMidi);
        waitForStatus(plugin, "Loaded"); // New split file takes precedence over legacy data.
        plugin.expectText(5, "B3");
        std::ofstream(folder / "MIDI-05.fqs", std::ios::binary | std::ios::trunc) << "broken";
        plugin.tap(loadMidi);
        waitForStatus(plugin, "Invalid");
        plugin.expectText(5, "B3");
        assert(fs::exists(legacyFile));
    }
    {
        constexpr int selectVoice = statusParam + 7, importVoice = selectVoice + 1;
        Instance editor;
        editor.waitUntilReady();
        editor.set(defaultPitch - 1, 1); // physical B
        editor.set(defaultPitch, 65.0f / 127);
        auto before = savePattern(editor);
        editor.tap(importVoice);
        waitForStatus(editor, "NoBank");
        assert(savePattern(editor) == before);
        const auto bankPath = folder / "FM-1_industrial.syx";
        std::ofstream(bankPath) << "invalid";
        editor.tap(importVoice);
        waitForStatus(editor, "Invalid");
        assert(savePattern(editor) == before);
        if (const char* input = std::getenv("VULQUENCER_TEST_BANK")) {
            fs::copy_file(input, bankPath, fs::copy_options::overwrite_existing);
            std::ifstream stream(bankPath, std::ios::binary);
            std::vector<uint8_t> bank(std::istreambuf_iterator<char>(stream), {});
            assert(bank.size() == 4104);
            size_t cursor;
            {
                const std::lock_guard<std::mutex> guard(captureMutex);
                cursor = patches.size();
            }
            expectedJack.store(3);
            for (int i = 0; i < 32; ++i) {
                editor.set(selectVoice, i / 63.0f);
                editor.tap(importVoice);
                if (!i) {
                    waitForStatus(editor, "VoiceOK");
                    assert(editor.effect->getParameter(editor.effect, 463) == 0);
                    editor.set(463, 1);
                }
                const auto dump = getPatch(cursor++);
                fm2::Voice voice{};
                assert(fm2::decode(dump.data(), dump.size(), 1, voice));
                assert(std::equal(bank.begin() + 6 + i*128, bank.begin() + 6 + (i+1)*128, voice.begin()));
                assert(std::all_of(voice.begin()+133, voice.begin()+139, [](uint8_t v){ return v == 1; }));
            }
            // The last user-bank entry uses all six request bits.
            fs::copy_file(bankPath, folder / "User.syx");
            editor.set(selectVoice, 1);
            editor.tap(importVoice);
            auto userDump = getPatch(cursor++);
            fm2::Voice userVoice{};
            assert(fm2::decode(userDump.data(), userDump.size(), 1, userVoice));
            assert(std::equal(bank.begin()+6+31*128, bank.begin()+6+32*128, userVoice.begin()));
            fs::remove(folder / "User.syx");
            editor.expectText(defaultPitch, "F3");
            editor.expectText(defaultPitch - 1, "MPC B");
            editor.set(465, 37.0f / 99);
            const auto edited = getPatch(cursor++);
            editor.tap(savePatch);
            waitForStatus(editor, "Saved");
            void* ptr{};
            const auto bytes = editor.call(effGetChunk, 0, 0, &ptr);
            assert(bytes == int(before.size() + 129));
            auto data = static_cast<uint8_t*>(ptr);
            assert(data[4] == 6 && std::equal(data + 5, data + 336, before.begin() + 5));
            const std::vector<uint8_t> saved(data, data + bytes);
            fs::remove(bankPath);
            assert(editor.call(effSetChunk, 0, before.size(), before.data()));
            editor.tap(loadPatch);
            waitForStatus(editor, "Loaded");
            editor.set(463, 1);
            assert(getPatch(cursor++) == edited);
            assert(editor.call(effSetChunk, 0, saved.size(), const_cast<uint8_t*>(saved.data())));
            editor.set(463, 1);
            assert(getPatch(cursor++) == edited);
            puts("PASS  32 exact industrial DX7 voices on B, non-destructive browsing, standalone slot and project recall");
        }
    }
    testModule = nullptr;
    fs::remove_all(drive);
    puts("PASS  independent pattern and patch slots, live voice send, editor-off guard, and read-only legacy fallback");
}
}

extern "C" int __wrap_dladdr(const void*, Dl_info* info)
{
    if (!testModule) return 0;
    *info = {};
    info->dli_fname = testModule;
    return 1;
}

extern "C" int __wrap_open(const char* path, int flags, ...)
{
    assert(std::strcmp(path, "/dev/snd/seq") == 0 && (flags & O_NONBLOCK));
    if (missingDevice.load()) { errno = ENOENT; return -1; }
    ++openCount;
    return 400;
}

extern "C" int __wrap_ioctl(int fd, unsigned long request, ...)
{
    assert(fd == 400);
    va_list args;
    va_start(args, request);
    if (request == SNDRV_SEQ_IOCTL_CLIENT_ID) *va_arg(args, int*) = 129;
    else if (request == SNDRV_SEQ_IOCTL_GET_CLIENT_INFO) {
        assert(va_arg(args, snd_seq_client_info*)->client == 129);
    } else if (request == SNDRV_SEQ_IOCTL_SET_CLIENT_INFO) {
        const auto* info = va_arg(args, snd_seq_client_info*);
        assert(info->client == 129 && std::strcmp(info->name, "Step 32") == 0);
    } else if (request == SNDRV_SEQ_IOCTL_QUERY_NEXT_CLIENT) {
        auto* info = va_arg(args, snd_seq_client_info*);
        const int physical = hardwareClient.load();
        if (info->client < physical) {
            info->client = physical;
            info->type = KERNEL_CLIENT;
        } else if (info->client < 140) {
            info->client = 140; // MPC host's virtual relay.
            info->type = USER_CLIENT;
        } else {
            va_end(args);
            errno = ENOENT;
            return -1;
        }
    } else if (request == SNDRV_SEQ_IOCTL_QUERY_NEXT_PORT) {
        auto* port = va_arg(args, snd_seq_port_info*);
        port->capability = SNDRV_SEQ_PORT_CAP_WRITE;
        if (port->addr.port == 255) {
            port->addr.port = 0;
            std::snprintf(port->name, sizeof(port->name), "%s", "MPC Private");
        } else if (port->addr.port < 2 && (port->addr.client == 140 || hardwareOutA.load())) {
            port->addr.port = 2;
            std::snprintf(port->name, sizeof(port->name), "%s", "MPC MIDI Port A  ");
        } else if (port->addr.port < 3) {
            port->addr.port = 3;
            std::snprintf(port->name, sizeof(port->name), "%s", "MPC MIDI Port B");
        } else {
            va_end(args);
            errno = ENOENT;
            return -1;
        }
    } else if (request == SNDRV_SEQ_IOCTL_CREATE_PORT) {
        auto* port = va_arg(args, snd_seq_port_info*);
        assert(port->capability == (SNDRV_SEQ_PORT_CAP_READ | SNDRV_SEQ_PORT_CAP_SUBS_READ));
        if (!std::strcmp(port->name, "Step 32 MIDI Out")) port->addr.port = 2;
        else {
            assert(std::strcmp(port->name, "Step 32 Note B") == 0);
            port->addr.port = 3;
        }
    } else assert(false);
    va_end(args);
    return 0;
}

extern "C" ssize_t __wrap_write(int fd, const void* data, size_t size)
{
    extern ssize_t __real_write(int, const void*, size_t);
    if (fd != 400) return __real_write(fd, data, size);
    assert(fd == 400 && size >= sizeof(snd_seq_event));
    snd_seq_event note;
    std::memcpy(&note, data, sizeof(note));
    if (note.type == SNDRV_SEQ_EVENT_STOP) {
        assert(note.source.port == 2 && note.queue == SNDRV_SEQ_QUEUE_DIRECT &&
               note.dest.client == hardwareClient.load() && (note.dest.port == 2 || note.dest.port == 3));
        if (stopFailures.load() > 0) { --stopFailures; errno = EAGAIN; return -1; }
        ++(note.dest.port == 2 ? stopA : stopB);
        return size;
    }
    if (note.type == SNDRV_SEQ_EVENT_SYSEX) {
        assert(note.source.port == 2 && (note.flags & SNDRV_SEQ_EVENT_LENGTH_VARIABLE) &&
               note.queue == SNDRV_SEQ_QUEUE_DIRECT && note.dest.client == hardwareClient.load() &&
               note.dest.port == expectedJack.load() && size == sizeof(note) + note.data.ext.len);
        const auto* bytes = static_cast<const uint8_t*>(data) + sizeof(note);
        assert(note.data.ext.len == 168 && bytes[6] == 0x42);
        const std::lock_guard<std::mutex> guard(captureMutex);
        patches.emplace_back(bytes, bytes + note.data.ext.len);
        return static_cast<ssize_t>(size);
    }
    assert(size == sizeof(snd_seq_event));
    if (note.type == SNDRV_SEQ_EVENT_CONTROLLER && note.data.control.param == 123) {
        assert(note.dest.client == hardwareClient.load() && note.source.port == 2 &&
               note.queue == SNDRV_SEQ_QUEUE_DIRECT && note.data.control.value == 0);
        assert(note.dest.port == 2 || note.dest.port == 3);
        if (allOffFailures.load() > 0) { --allOffFailures; errno = EAGAIN; return -1; }
        if (note.dest.port == 3) { lastOffChannelB.store(note.data.control.channel); ++allOffB; }
        return size;
    }
    if (note.type == SNDRV_SEQ_EVENT_CONTROLLER) {
        assert(size == sizeof(note) && note.source.port == 2 &&
               note.dest.client == hardwareClient.load() && note.dest.port == expectedJack.load());
        const std::lock_guard<std::mutex> guard(captureMutex);
        controls.push_back(note);
        return static_cast<ssize_t>(size);
    }
    assert(note.type == SNDRV_SEQ_EVENT_NOTEON || note.type == SNDRV_SEQ_EVENT_NOTEOFF);
    assert(note.source.port == 2 || note.source.port == 3);
    if (note.type == SNDRV_SEQ_EVENT_NOTEOFF && note.source.port == 3 && blockSecondOff.load()) {
        errno = EAGAIN;
        return -1;
    }
    if (note.type == SNDRV_SEQ_EVENT_NOTEOFF && offFailures.load() > 0) {
        --offFailures;
        errno = EAGAIN;
        return -1;
    }
    const std::lock_guard<std::mutex> guard(captureMutex);
    captured.push_back(note);
    return static_cast<ssize_t>(size);
}

extern "C" int __wrap_close(int fd)
{
    extern int __real_close(int);
    if (fd != 400) return __real_close(fd);
    assert(fd == 400);
    ++closeCount;
    return 0;
}

int main()
{
    Core probability;
    probability.pattern.length = 64;
    for (auto& cell : probability.pattern.steps) cell = {60, true, 81, 50, 20, 30};
    probability.time.playing = true;
    for (int i = 0; i < 20000; ++i) probability.block(i * 0.25, 1250);
    probability.time.playing = false;
    probability.block(5000);
    int buckets[3]{};
    int held = -1;
    for (auto msg : probability.notes) {
        if (msg.velocity) {
            assert(held == -1 && msg.velocity == 81);
            held = msg.pitch;
            assert(held == 48 || held == 60 || held == 72);
            ++buckets[(held - 48)/12];
        } else {
            assert(msg.pitch == held);
            held = -1;
        }
    }
    assert(held == -1 && buckets[0] > 2700 && buckets[0] < 3300 &&
           buckets[1] > 4600 && buckets[1] < 5400 && buckets[2] > 1750 && buckets[2] < 2250);
    Core edges;
    edges.time.playing = true;
    edges.pattern.length = 64;
    edges.pattern.steps[0] = {60,true,100,0,100,0};
    edges.pattern.steps[63] = {2,true,1,100,0,100};
    edges.block(0);
    assert(edges.notes.empty());
    assert(edges.block(15.75) == 63);
    edges.expect(0,2,1);
    edges.pattern.steps[63] = {120,true,127,100,100,0};
    edges.block(31.75);
    edges.expect(2,120,127);
    puts("PASS  20,000 probabilistic triggers, octave exclusivity, actual note-offs, MIDI limits, step 64");
    testCore();
    testTransport();
    testPlugin();
    testHostTimingGap();
    testStepGateAndEditorSwitch();
    testCopyRecall(testPageCopy());
    testLayering();
    testFmEditor();
    testDefaultPitch();
    testPatternFiles();
    testEnvelopeAndStop();
    testModernEnvelopes();
    testFullSoundSync();
}
