#include "mpc_vst2_abi.h"
#include "sequencer.hpp"

#include <atomic>
#include <cassert>
#include <cerrno>
#include <chrono>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <dlfcn.h>
#include <filesystem>
#include <fstream>
#include <fcntl.h>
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
std::atomic<int> openCount{0}, closeCount{0}, offFailures{0}, display{-1};
std::atomic<bool> missingDevice{false};
thread_local VstTimeInfo hostTime{};
const char* testModule = nullptr;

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
        assert(effect && effect->magic == kEffectMagic && effect->numParams == 469);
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

void expectMessage(size_t i, int type, int pitch, int velocity)
{
    const auto midi = midiBytes();
    assert(i < midi.size());
    const auto& note = midi[i];
    assert(note.type == type && note.data.note.channel == 0 && note.data.note.note == pitch &&
           note.data.note.velocity == velocity && note.queue == SNDRV_SEQ_QUEUE_DIRECT &&
           note.dest.client == SNDRV_SEQ_ADDRESS_SUBSCRIBERS &&
           note.dest.port == SNDRV_SEQ_ADDRESS_UNKNOWN && note.source.port == 2);
}

using SavedPattern = std::array<uint8_t, 342>;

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
    std::fill(expected.begin() + 334, expected.end(), 0);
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

void testDefaultPitch()
{
    Instance plugin;
    plugin.waitUntilReady();
    plugin.set(460, 70.0f / 127);
    plugin.expectText(460, "A#3");
    plugin.expectText(5, "A#3");
    plugin.expectText(131, "A#3");
    plugin.set(7, 60.0f / 127);
    plugin.tap(457);  // Both the follow flag and pinned pitch must copy.
    plugin.set(460, 72.0f / 127);
    plugin.expectText(37, "C4");
    plugin.expectText(39, "C3");
    auto saved = savePattern(plugin);
    plugin.set(460, 0);
    assert(plugin.call(effSetChunk, 0, saved.size(), saved.data()));
    assert(savePattern(plugin) == saved);
    plugin.set(390, 1);  // Select step 2.
    plugin.tap(461);    // Explicitly return it to the default.
    plugin.set(460, 127.0f / 127);
    plugin.expectText(5, "G8");
    plugin.expectText(7, "G8");
    plugin.expectText(39, "C3");

    auto older = saved;
    older[4] = 2;
    older[8] = (older[8] & 128) | 60;
    assert(plugin.call(effSetChunk, 0, 332, older.data()));
    plugin.expectText(460, "C3");
    plugin.set(460, 61.0f / 127);
    plugin.expectText(5, "C#3");
    plugin.expectText(37, "C4");

    plugin.set(135, 1);
    const auto start = midiBytes().size();
    plugin.block(0);
    waitForEvents(start + 1);
    expectMessage(start, SNDRV_SEQ_EVENT_NOTEON, 73, 100);
    plugin.set(460, 65.0f / 127);
    plugin.block(0.20);
    waitForEvents(start + 2);
    expectMessage(start + 1, SNDRV_SEQ_EVENT_NOTEOFF, 73, 0);
    puts("PASS  default pitch, pinned notes, copied defaults, v2 migration and held note-off");
}

void waitForStatus(Instance& plugin, int state)
{
    const auto deadline = std::chrono::steady_clock::now() + 2s;
    while (std::lround(plugin.effect->getParameter(plugin.effect, 468) * 6) != state &&
           std::chrono::steady_clock::now() < deadline) std::this_thread::sleep_for(1ms);
    assert(std::lround(plugin.effect->getParameter(plugin.effect, 468) * 6) == state);
}

void testPatternFiles()
{
    namespace fs = std::filesystem;
    char tmp[] = "/tmp/vulquencer-test-XXXXXX";
    const char* created = mkdtemp(tmp);
    assert(created);
    const fs::path drive(created);
    const auto module = drive / "VST2 Plugins" / "Vulquencer" / "VST" / "plugin.so";
    const auto folder = drive / "Vulquencer Patterns";
    fs::create_directories(module.parent_path());
    std::ofstream(module).put(0);
    const auto moduleString = module.string();
    testModule = moduleString.c_str();
    {
        Instance plugin;
        plugin.tap(467);
        waitForStatus(plugin, 3);
        plugin.set(460, 66.0f / 127);
        plugin.set(5, 80.0f / 127);
        plugin.set(465, 4.0f / 31);
        const auto saved = savePattern(plugin);
        plugin.tap(466);
        waitForStatus(plugin, 1);
        assert(fs::file_size(folder / "Pattern-05.vqp") == saved.size());
        fs::copy_file(folder / "Pattern-05.vqp", drive / "PC-Backup.vqp");
        plugin.set(460, 64.0f / 127);
        plugin.tap(466);
        const auto deadline = std::chrono::steady_clock::now() + 2s;
        for (;;) {
            std::ifstream pattern(folder / "Pattern-05.vqp", std::ios::binary);
            pattern.seekg(332);
            if (pattern.get() == 64) break;
            assert(std::chrono::steady_clock::now() < deadline);
            std::this_thread::sleep_for(1ms);
        }
        fs::copy_file(drive / "PC-Backup.vqp", folder / "Pattern-10.vqp");
    }
    {
        Instance reopened;
        reopened.set(465, 9.0f / 31);
        reopened.tap(467);
        waitForStatus(reopened, 2);
        reopened.expectText(465, "10");
        reopened.expectText(460, "F#3");
        reopened.expectText(5, "G#4");
        auto recalled = savePattern(reopened);
        std::ofstream(folder / "Pattern-10.vqp", std::ios::binary | std::ios::trunc) << "broken";
        reopened.tap(467);
        waitForStatus(reopened, 5);
        assert(savePattern(reopened) == recalled);
        assert(std::distance(fs::directory_iterator(folder), fs::directory_iterator{}) == 2);
    }
    testModule = nullptr;
    fs::remove_all(drive);
    puts("PASS  slot save, replacement, portable backup, recall after reopen, and invalid file protection");
}

void testPlugin()
{
    std::array<uint8_t, 342> saved{};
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
}

extern "C" int __real_dladdr(const void*, Dl_info*);
extern "C" int __wrap_dladdr(const void* address, Dl_info* info)
{
    if (!testModule) return __real_dladdr(address, info);
    *info = {};
    info->dli_fname = testModule;
    return 1;
}

extern "C" ssize_t __real_write(int, const void*, size_t);
extern "C" int __real_close(int);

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
    } else if (request == SNDRV_SEQ_IOCTL_CREATE_PORT) {
        auto* port = va_arg(args, snd_seq_port_info*);
        assert(port->capability == (SNDRV_SEQ_PORT_CAP_READ | SNDRV_SEQ_PORT_CAP_SUBS_READ));
        assert(std::strcmp(port->name, "Step 32 MIDI Out") == 0);
        port->addr.port = 2;
    } else assert(false);
    va_end(args);
    return 0;
}

extern "C" ssize_t __wrap_write(int fd, const void* data, size_t size)
{
    if (fd != 400) return __real_write(fd, data, size);
    assert(size == sizeof(snd_seq_event));
    const auto& note = *static_cast<const snd_seq_event*>(data);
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
    if (fd != 400) return __real_close(fd);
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
    testCopyRecall(testPageCopy());
    testDefaultPitch();
    testPatternFiles();
}
