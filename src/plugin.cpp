#include "midi.hpp"
#include "pattern_files.hpp"
#include "../vendor/mpc_vst2_abi.h"

#include <cstring>
#include <mutex>
#include <new>

namespace {

using namespace step32;

constexpr char name[] = "Vulquencer";
constexpr char vendor[] = "John Quintero";
constexpr int version = 1300;
constexpr int followDefault = 128;
constexpr int middleC = 60;
enum Param { Reserved, Length, Velocity, Gate, Playhead, FirstStep };
constexpr int steps = 64;
constexpr int dynamics = FirstStep + steps * 2;
enum Field { StepVelocity, Chance, Up, Down };
constexpr int field(int step, Field which) { return dynamics + step * 4 + which; }
constexpr int pick = dynamics + steps * 4;
constexpr int selected = pick + steps;  // One remembered cell per native tab.
constexpr int copyNext = selected + 4;
constexpr int defaultPitch = copyNext + 3;
constexpr int useDefault = defaultPitch + 1;
enum LibraryParam { PatternSlot = useDefault + 4, SavePattern, LoadPattern, PatternMessage, paramCount };
constexpr int v2Size = 8 + steps * 5 + 4;
constexpr int defaultMask = v2Size + 2;
constexpr int chunkSize = defaultMask + steps / 8;
constexpr uint32_t loadRequest = 64;
using Chunk = std::array<uint8_t, chunkSize>;
constexpr unsigned maxInstances = 16;
std::atomic<uint32_t> slots{0};

constexpr int stepIndex(int parameter) { return (parameter - FirstStep) / 2; }
constexpr bool isPitch(int parameter) { return (parameter - FirstStep) % 2 == 0; }
constexpr bool isStepPitch(int parameter)
{
    return parameter >= FirstStep && parameter < dynamics && isPitch(parameter);
}

struct Range { int low, high, initial; };
constexpr Range range(int parameter)
{
    if (parameter == defaultPitch) return {0, 127, middleC};
    if (parameter == PatternSlot) return {1, patternSlots, 1};
    if (parameter == PatternMessage) return {0, static_cast<int>(PatternStatus::Failed), 0};
    if (parameter >= copyNext) return {0, 1, 0};
    if (parameter >= selected) return {0, 15, 0};
    if (parameter >= pick) return {0, 1, 0};
    if (parameter >= dynamics) {
        switch ((parameter - dynamics) % 4) {
            case StepVelocity: return {1, 127, 100};
            case Chance: return {0, 100, 100};
            default: return {0, 100, 0};
        }
    }
    switch (parameter) {
        case Reserved: return {0, 1, 0};
        case Length: return {1, 64, 64};
        case Velocity: return {1, 127, 100};
        case Gate: return {1, 100, 65};
        case Playhead: return {0, 65, 0};
        default: return isPitch(parameter) ? Range{0, 127, middleC}
                                           : Range{0, 1, stepIndex(parameter) % 4 == 0};
    }
}

void copyText(void* target, const char* source, size_t capacity)
{
    if (target) std::snprintf(static_cast<char*>(target), capacity, "%s", source);
}

class Plugin {
public:
    explicit Plugin(audioMasterCallback callback) : host_(callback)
    {
        for (int i = 0; i < paramCount; ++i)
            param_[i].store(isStepPitch(i) ? followDefault : range(i).initial, std::memory_order_relaxed);
        effect.magic = kEffectMagic;
        effect.dispatcher = dispatch;
        effect.setParameter = setParam;
        effect.getParameter = getParam;
        effect.numPrograms = 1;
        effect.numParams = paramCount;
        effect.numOutputs = 2;
        effect.flags = effFlagsCanReplacing | effFlagsProgramChunks | effFlagsIsSynth;
        effect.ioRatio = 1.0f;
        effect.object = this;
        effect.uniqueID = MPC_FOURCC('J', 'q', '3', '2');
        effect.version = version;
        effect.processReplacing = process;
    }

    ~Plugin()
    {
        closing_.store(1, std::memory_order_release);
        if (midiStarted_) pthread_join(midiThread_, nullptr);
        if (displayStarted_) pthread_join(displayThread_, nullptr);
        if (slot_) slots.fetch_and(~(1u << (slot_ - 1)), std::memory_order_release);
    }

    AEffect effect{};

private:
    static Plugin& self(AEffect* effect) { return *static_cast<Plugin*>(effect->object); }

    // The host opens twice. A single MIDI client and display worker belong to this instance.
    void open()
    {
        if (opened_) return;
        opened_ = true;
        files_.locate(&slots);
        if (!files_.located()) param_[PatternMessage].store(unsigned(PatternStatus::NoDrive));
        uint32_t used = slots.load(std::memory_order_relaxed);
        for (unsigned i = 0; i < maxInstances;) {
            const uint32_t bit = 1u << i;
            if (used & bit) { ++i; continue; }
            if (slots.compare_exchange_weak(used, used | bit, std::memory_order_acq_rel)) {
                slot_ = i + 1;
                break;
            }
        }
        if (slot_) {
            midiStarted_ = startWorker(midiThread_, [](void* object) -> void* {
                auto& plugin = *static_cast<Plugin*>(object);
                plugin.midi_.run(plugin.slot_, plugin.closing_);
                return nullptr;
            }, this);
        }
        displayStarted_ = startWorker(displayThread_, [](void* object) -> void* {
            static_cast<Plugin*>(object)->publishDisplay();
            return nullptr;
        }, this);
    }

    void publishDisplay()
    {
        // File operations and screen refreshes stay off the two real-time paths.
        int last = 0, lastDefault = middleC;
        while (!closing_.load(std::memory_order_acquire)) {
            const auto request = patternRequest_.exchange(0, std::memory_order_acquire);
            if (request) handlePatternRequest(request);
            const int center = plain(defaultPitch);
            if (center != lastDefault) {
                lastDefault = center;
                for (int p = FirstStep; p < dynamics; p += 2)
                    if (param_[p].load(std::memory_order_relaxed) == followDefault) refresh(p);
            }
            const int value = plain(Playhead);
            if (value != last) {
                last = value;
                host_(&effect, audioMasterAutomate, Playhead, 0, nullptr, value / 65.0f);
            }
            for (unsigned bank = 0; bank < correct_.size(); ++bank) {
                if (!correct_[bank].load(std::memory_order_relaxed)) continue;
                auto bits = correct_[bank].exchange(0, std::memory_order_acquire);
                while (bits) {
                    const int index = int(bank * 32 + __builtin_ctz(bits));
                    const auto limits = range(index);
                    const int value = plain(index);
                    displayEcho_.store((index << 8) | value, std::memory_order_release);
                    host_(&effect, audioMasterAutomate, index, 0, nullptr,
                          float(value - limits.low) / (limits.high - limits.low));
                    displayEcho_.store(0, std::memory_order_release);
                    bits &= bits - 1;
                }
            }
            pauseMs(16);
        }
    }

    static bool octaveField(int index)
    {
        return index >= dynamics && index < pick && (index - dynamics) % 4 >= Up;
    }

    int plain(int index) const
    {
        if (octaveField(index)) {
            const auto pair = octave_[(index - dynamics) / 4].load(std::memory_order_relaxed);
            return (index - dynamics) % 4 == Up ? int(pair & 255) : int(pair >> 8);
        }
        const int stored = param_[index].load(std::memory_order_relaxed);
        return isStepPitch(index) && stored == followDefault
            ? int(param_[defaultPitch].load(std::memory_order_relaxed)) : stored;
    }

    void setOctave(int index, int value)
    {
        auto& pair = octave_[(index - dynamics) / 4];
        const bool up = (index - dynamics) % 4 == Up;
        auto old = pair.load(std::memory_order_relaxed);
        // Publish both chances together, even if two host threads edit the pair.
        // A contested control refreshes from its current value after a bounded retry.
        for (int attempt = 0; attempt < 4; ++attempt) {
            const int other = up ? int(old >> 8) : int(old & 255);
            const auto accepted = unsigned(std::min(value, 100 - other));
            const auto next = up ? (old & 0xff00u) | accepted : (old & 255u) | (accepted << 8);
            if (pair.compare_exchange_strong(old, next, std::memory_order_relaxed)) {
                if (accepted == unsigned(value)) return;
                break;
            }
        }
        correct_[index / 32].fetch_or(1u << (index % 32), std::memory_order_release);
    }

    void refresh(int index)
    {
        correct_[index / 32].fetch_or(1u << (index % 32), std::memory_order_release);
    }

    void copyParameter(int source, int dest)
    {
        param_[dest].store(param_[source].load(std::memory_order_relaxed), std::memory_order_relaxed);
        refresh(dest);
    }

    void copyPage(int page)
    {
        copying_.fetch_add(1, std::memory_order_seq_cst);
        // A project restore takes precedence over a simultaneous editor gesture.
        if (!(stateEpoch_.load(std::memory_order_seq_cst) & 1)) {
            for (int cell = 0; cell < 16; ++cell) {
                const int source = page * 16 + cell;
                const int dest = source + 16;
                const int pitch = FirstStep + 2 * source;
                const int destPitch = FirstStep + 2 * dest;
                copyParameter(pitch, destPitch);
                copyParameter(pitch + 1, destPitch + 1);
                copyParameter(field(source, StepVelocity), field(dest, StepVelocity));
                copyParameter(field(source, Chance), field(dest, Chance));
                octave_[dest].store(octave_[source].load(std::memory_order_relaxed), std::memory_order_relaxed);
                refresh(field(dest, Up));
                refresh(field(dest, Down));
            }
            revision_.fetch_add(1, std::memory_order_release);
        }
        copying_.fetch_sub(1, std::memory_order_seq_cst);
    }

    void handlePatternRequest(uint32_t request)
    {
        const int slot = request & (loadRequest - 1);
        std::array<uint8_t, chunkSize + 1> data{};
        PatternStatus status;
        if (request & loadRequest) {
            size_t size = 0;
            status = files_.load(slot, data.data(), data.size(), size);
            if (status == PatternStatus::Loaded && !load(data.data(), size, false))
                status = PatternStatus::Invalid;
        } else {
            Chunk snapshot{};
            {
                const std::lock_guard<std::mutex> lock(stateMutex_);
                snapshotStable(snapshot);
            }
            status = files_.save(slot, snapshot.data(), snapshot.size());
        }
        param_[PatternMessage].store(unsigned(status), std::memory_order_relaxed);
        refresh(PatternMessage);
    }

    static float getParam(AEffect* effect, int index)
    {
        if (index < 0 || index >= paramCount) return 0;
        const auto limits = range(index);
        return static_cast<float>(self(effect).plain(index) - limits.low) / (limits.high - limits.low);
    }

    static void setParam(AEffect* effect, int index, float input)
    {
        if (index <= Reserved || index >= paramCount || index == Playhead || index == PatternMessage || !std::isfinite(input)) return;
        const auto limits = range(index);
        const int value = limits.low + static_cast<int>(std::clamp(input, 0.0f, 1.0f) *
                                                        (limits.high - limits.low) + 0.5f);
        auto& plugin = self(effect);
        if (plugin.displayEcho_.load(std::memory_order_acquire) == uint32_t((index << 8) | value)) return;
        if (plugin.stateEpoch_.load(std::memory_order_acquire) & 1) return;
        if (index == PatternSlot) {
            plugin.param_[index].store(value, std::memory_order_relaxed);
            return;
        }
        if (index == SavePattern || index == LoadPattern) {
            if (plugin.param_[index].exchange(value, std::memory_order_relaxed) == 0 && value) {
                uint32_t free = 0;
                const uint32_t slot = plugin.plain(PatternSlot);
                const uint32_t request = slot | (index == LoadPattern ? loadRequest : 0);
                plugin.patternRequest_.compare_exchange_strong(free, request, std::memory_order_release);
            }
            return;
        }
        if (index >= useDefault) {
            if (plugin.param_[index].exchange(value, std::memory_order_relaxed) == 0 && value) {
                const int page = index - useDefault;
                const int p = FirstStep + 2 * (page * 16 + plugin.plain(selected + page));
                plugin.param_[p].store(followDefault, std::memory_order_relaxed);
                plugin.revision_.fetch_add(1, std::memory_order_release);
                plugin.refresh(p);
            }
            return;
        }
        if (index == defaultPitch) {
            plugin.param_[index].store(value, std::memory_order_relaxed);
            plugin.revision_.fetch_add(1, std::memory_order_release);
            return;
        }
        if (index >= copyNext) {
            // The native momentary button resets to zero on release.
            if (plugin.param_[index].exchange(value, std::memory_order_relaxed) == 0 && value)
                plugin.copyPage(index - copyNext);
            return;
        }
        if (index >= selected) return;  // Host display echoes cannot change selection.
        if (index >= pick) {
            const int step = index - pick;
            const int page = selected + step / 16;
            plugin.param_[page].store(step % 16, std::memory_order_relaxed);
            plugin.correct_[page / 32].fetch_or(1u << (page % 32), std::memory_order_release);
            return;
        }
        if (isStepPitch(index) && value == plugin.plain(index)) return;
        if (octaveField(index)) plugin.setOctave(index, value);
        else plugin.param_[index].store(value, std::memory_order_relaxed);
        plugin.revision_.fetch_add(1, std::memory_order_release);
    }

    static void process(AEffect* effect, float**, float** outputs, int frames)
    {
        if (frames <= 0) return;
        for (int channel = 0; outputs && channel < 2; ++channel) {
            if (outputs[channel]) std::memset(outputs[channel], 0, sizeof(float) * static_cast<size_t>(frames));
        }
        self(effect).render(frames);
    }

    void render(int frames)
    {
        const auto epoch = midi_.epoch();
        if (epoch != audioEpoch_) {
            sequencer_.stop([](Note) { return true; }); // MIDI worker releases the old generation.
            audioEpoch_ = epoch;
        }
        if (!active_.load(std::memory_order_acquire)) return;

        const auto state = stateEpoch_.load(std::memory_order_seq_cst);
        if (state & 1) return;
        const auto revision = revision_.load(std::memory_order_acquire);
        if (revision != audioRevision_ && !copying_.load(std::memory_order_seq_cst)) {
            Pattern next;
            next.length = plain(Length);
            next.gate = plain(Gate);
            for (int step = 0; step < steps; ++step) {
                next.steps[step] = {static_cast<uint8_t>(plain(FirstStep + step * 2)),
                                    plain(FirstStep + step * 2 + 1) != 0,
                                    uint8_t(plain(field(step, StepVelocity))), uint8_t(plain(field(step, Chance))),
                                    uint8_t(plain(field(step, Up))), uint8_t(plain(field(step, Down)))};
                next.steps[step].down = std::min<int>(next.steps[step].down, 100 - next.steps[step].up);
            }
            std::atomic_thread_fence(std::memory_order_acq_rel);
            if (stateEpoch_.load(std::memory_order_seq_cst) != state) return;
            // If a copy overlapped this snapshot, play the previous complete
            // pattern for this block so clock and held-note deadlines continue.
            if (!copying_.load(std::memory_order_seq_cst) && revision_.load(std::memory_order_acquire) == revision) {
                pattern_ = next;
                audioRevision_ = revision;
            }
        }

        const auto* time = reinterpret_cast<const VstTimeInfo*>(
            host_(&effect, audioMasterGetTime, 0, kVstTempoValid | kVstPpqPosValid | kVstCyclePosValid,
                  nullptr, 0));
        Transport transport;
        if (time && (time->flags & (kVstTempoValid | kVstPpqPosValid)) == (kVstTempoValid | kVstPpqPosValid)) {
            transport.position = time->ppqPos;
            transport.bpm = time->tempo;
            transport.playing = (time->flags & kVstTransportPlaying) != 0;
            transport.locate = (time->flags & kVstTransportChanged) != 0;
            if ((time->flags & (kVstTransportCycleActive | kVstCyclePosValid)) ==
                               (kVstTransportCycleActive | kVstCyclePosValid)) {
                transport.loopStart = time->cycleStartPos;
                transport.loopEnd = time->cycleEndPos;
            }
        }

        if (transport.playing) midi_.pulse();
        const auto send = [this, epoch](Note note) {
            return epoch == midi_.epoch() && active_.load(std::memory_order_acquire) && midi_.push(note, epoch);
        };
        const int step = sequencer_.block(transport, sampleRate_.load(std::memory_order_relaxed), frames, pattern_, send);
        param_[Playhead].store(midi_.ready() ? step + 1 : 65, std::memory_order_relaxed);
    }

    VstIntPtr save(void* target)
    {
        if (!target) return 0;
        const std::lock_guard<std::mutex> lock(stateMutex_);
        snapshotStable(chunk_);
        *static_cast<void**>(target) = chunk_.data();
        return chunkSize;
    }

    void snapshotStable(Chunk& target) const
    {
        for (;;) {
            const auto revision = revision_.load(std::memory_order_acquire);
            if (!copying_.load(std::memory_order_seq_cst)) {
                snapshotChunk(target);
                std::atomic_thread_fence(std::memory_order_acq_rel);
                if (!copying_.load(std::memory_order_seq_cst) && revision_.load(std::memory_order_acquire) == revision)
                    break;
            }
            pauseMs(1);
        }
    }

    void snapshotChunk(Chunk& target) const
    {
        target.fill(0);
        target[0] = 'J'; target[1] = 'Q'; target[2] = '3'; target[3] = '2'; target[4] = 3;
        target[5] = static_cast<uint8_t>(plain(Length));
        target[6] = static_cast<uint8_t>(plain(Velocity));
        target[7] = static_cast<uint8_t>(plain(Gate));
        const int center = plain(defaultPitch);
        target[v2Size] = center;
        target[v2Size + 1] = plain(PatternSlot);
        for (int step = 0; step < steps; ++step) {
            const int pitch = FirstStep + step * 2;
            const int offset = 8 + step * 5;
            for (int i = 0; i < 4; ++i) target[offset + 1 + i] = uint8_t(plain(field(step, StepVelocity) + i));
            target[offset + 4] = std::min<int>(target[offset + 4], 100 - target[offset + 3]);
            const int stored = param_[pitch].load(std::memory_order_relaxed);
            if (stored == followDefault) target[defaultMask + step / 8] |= 1u << (step % 8);
            target[offset] = static_cast<uint8_t>((stored == followDefault ? center : stored) |
                                                   (plain(pitch + 1) ? 128 : 0));
        }
        for (int page = 0; page < 4; ++page) target[v2Size - 4 + page] = uint8_t(plain(selected + page));
    }

    bool load(const void* input, VstIntPtr size, bool restoreSlot = true)
    {
        const auto* data = static_cast<const uint8_t*>(input);
        if (!data || (size != 40 && size != v2Size && size != chunkSize) || std::memcmp(data, "JQ32", 4)) return false;
        const bool legacy = size == 40;
        const bool current = size == chunkSize;
        if (data[4] != (legacy ? 1 : current ? 3 : 2) || data[5] < 1 || data[5] > (legacy ? 32 : 64) ||
            !data[6] || data[6] > 127 || !data[7] || data[7] > 100) return false;
        if (!legacy) for (int page = 0; page < 4; ++page)
            if (data[v2Size - 4 + page] >= 16) return false;
        const int center = current ? data[v2Size] : middleC;
        if (center > 127 || (current && (data[v2Size + 1] < 1 || data[v2Size + 1] > patternSlots))) return false;
        if (!legacy) for (int step = 0; step < steps; ++step) {
            const uint8_t* row = data + 8 + step * 5;
            if (!row[1] || row[1] > 127 || row[2] > 100 || row[3] + row[4] > 100) return false;
            if (current && (data[defaultMask + step / 8] & (1u << (step % 8))) && (row[0] & 127) != center) return false;
        }
        const std::lock_guard<std::mutex> lock(stateMutex_);
        stateEpoch_.fetch_add(1, std::memory_order_seq_cst); // Odd while the chunk is being written.
        while (copying_.load(std::memory_order_seq_cst)) pauseMs(1);
        for (int index = copyNext; index < defaultPitch; ++index) param_[index].store(0, std::memory_order_relaxed);
        for (int index = useDefault; index < PatternSlot; ++index) param_[index].store(0, std::memory_order_relaxed);
        param_[SavePattern].store(0, std::memory_order_relaxed);
        param_[LoadPattern].store(0, std::memory_order_relaxed);
        midi_.cancel();
        const auto restore = [&](int index, unsigned value) {
            if (param_[index].exchange(value, std::memory_order_relaxed) != value) refresh(index);
        };
        restore(Length, data[5]);
        param_[Velocity].store(data[6], std::memory_order_relaxed);
        restore(Gate, data[7]);
        restore(defaultPitch, center);
        if (restoreSlot) restore(PatternSlot, current ? data[v2Size + 1] : 1);
        for (int step = 0; step < steps; ++step) {
            const int offset = 8 + step * (legacy ? 1 : 5);
            const uint8_t cell = legacy && step >= 32 ? middleC : data[offset];
            const bool follows = current ? (data[defaultMask + step / 8] & (1u << (step % 8))) != 0
                                         : (cell & 127) == middleC;
            restore(FirstStep + step * 2, follows ? followDefault : cell & 127);
            restore(FirstStep + step * 2 + 1, cell >> 7);
            const auto pair = legacy ? 0u : unsigned(data[offset + 3]) | (unsigned(data[offset + 4]) << 8);
            if (octave_[step].exchange(pair, std::memory_order_relaxed) != pair) {
                refresh(field(step, Up));
                refresh(field(step, Down));
            }
            for (int i = 0; i < Up; ++i) {
                int index = field(step, StepVelocity) + i;
                int initial = i == StepVelocity && step < 32 ? data[6] : range(index).initial;
                restore(index, legacy ? initial : data[offset + 1 + i]);
            }
        }
        for (int page = 0; page < 4; ++page) {
            const auto idx = selected + page;
            restore(idx, legacy ? 0 : data[v2Size - 4 + page]);
        }
        revision_.fetch_add(1, std::memory_order_release);
        stateEpoch_.fetch_add(1, std::memory_order_seq_cst);
        return true;
    }

    void setActive(bool active)
    {
        active_.store(0, std::memory_order_release);
        midi_.cancel();
        param_[Playhead].store(0, std::memory_order_relaxed);
        active_.store(active ? 1 : 0, std::memory_order_release);
    }

    void valueText(int index, char* text) const
    {
        const auto limits = range(index);
        const unsigned value = static_cast<unsigned>(std::clamp(plain(index), limits.low, limits.high));
        if (index == PatternMessage) {
            static constexpr const char* messages[] = {"Ready", "Saved", "Loaded", "Empty", "NoDrive", "Invalid", "Failed"};
            copyText(text, messages[value], 8);
        } else if (index == PatternSlot) {
            std::snprintf(text, 8, "%02u", value % 100);
        } else if (index > defaultPitch) {
            copyText(text, "Press", 8);
        } else if (index >= copyNext && index != defaultPitch) {
            copyText(text, "Copy", 8);
        } else if (index == Playhead && (value == 0 || value == 65)) {
            copyText(text, value == 0 ? "--" : "No MIDI", 8);
        } else if (isStepPitch(index) || index == defaultPitch) {
            static constexpr const char* notes[] = {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};
            const int octave = static_cast<int>(value % 128) / 12 - 2;
            std::snprintf(text, 8, "%s%d", notes[value % 12], octave);
        } else if (index >= FirstStep && index < dynamics) {
            copyText(text, value ? "On" : "Off", 8);
        } else {
            std::snprintf(text, 8, index == Gate || (index >= dynamics && (index - dynamics) % 4 != StepVelocity) ? "%u%%" : "%u", value % 128);
        }
    }

    static VstIntPtr dispatch(AEffect* effect, VstInt32 opcode, VstInt32 index,
                              VstIntPtr value, void* data, float opt)
    {
        auto& plugin = self(effect);
        auto* text = static_cast<char*>(data);
        switch (opcode) {
            case effOpen: plugin.open(); return 0;
            case effClose: delete &plugin; return 0;
            case effSetSampleRate:
                if (opt >= 8000 && opt <= 384000) {
                    plugin.sampleRate_.store(static_cast<uint32_t>(opt + 0.5f), std::memory_order_relaxed);
                    plugin.midi_.cancel();
                }
                return 0;
            case effMainsChanged: plugin.setActive(value != 0); return 0;
            case effStartProcess: plugin.setActive(true); return 1;
            case effStopProcess: plugin.setActive(false); return 1;
            case effGetChunk: return plugin.save(data);
            case effSetChunk: return plugin.load(data, value);
            case effGetParamName:
                if (!text || index < 0 || index >= paramCount) return 0;
                if (index < FirstStep) {
                    static constexpr const char* names[] = {"Reserve", "Length", "Legacy", "Gate", "Playing"};
                    copyText(text, names[index], 8);
                } else if (index >= defaultPitch) {
                    if (index >= PatternSlot) {
                        static constexpr const char* names[] = {"Slot", "Save", "Load", "Status"};
                        copyText(text, names[index - PatternSlot], 8);
                    } else copyText(text, index == defaultPitch ? "Default" : "Follow", 8);
                } else if (index >= copyNext) {
                    std::snprintf(text, 8, "Copy>%d", index - copyNext + 2);
                } else if (index >= selected) {
                    copyText(text, "Select", 8);
                } else if (index >= pick) {
                    std::snprintf(text, 8, "Pick %02d", index - pick + 1);
                } else if (index >= dynamics) {
                    static constexpr const char* names[] = {"Vel", "Trig", "Up", "Down"};
                    std::snprintf(text, 8, "%s %02d", names[(index - dynamics) % 4], (index - dynamics) / 4 + 1);
                } else std::snprintf(text, 8, "%s %02d", isPitch(index) ? "Note" : "On", stepIndex(index) + 1);
                return 1;
            case effGetParamDisplay:
                if (text && index >= 0 && index < paramCount) plugin.valueText(index, text);
                return 1;
            case effGetParamLabel: copyText(text, index == Gate ? "%" : "", 8); return 1;
            case effGetProgramName: copyText(text, "Init", 24); return 1;
            case effGetProgramNameIndexed:
                if (index != 0) return 0;
                copyText(text, "Init", 24);
                return 1;
            case effCanBeAutomated: return 0;
            case effProcessEvents: return 1; // Incoming events are intentionally ignored.
            case effGetNumMidiInputChannels: return 16;
            case effGetOutputProperties: {
                if (!data || index < 0 || index >= 2) return 0;
                auto& pin = *static_cast<VstPinProperties*>(data);
                pin = {};
                copyText(pin.label, index == 0 ? "Left" : "Right", sizeof(pin.label));
                pin.flags = kVstPinIsActive | (index == 0 ? kVstPinIsStereo : 0);
                return 1;
            }
            case effGetPlugCategory: return kPlugCategSynth;
            case effGetEffectName: copyText(text, name, kVstMaxEffectNameLen + 1); return 1;
            case effGetProductString: copyText(text, name, kVstMaxProductStrLen + 1); return 1;
            case effGetVendorString: copyText(text, vendor, kVstMaxVendorStrLen + 1); return 1;
            case effGetVendorVersion: return version;
            case effGetTailSize: return 1;
            case effGetVstVersion: return kVstVersion;
            case effSetProcessPrecision: return value == kVstProcessPrecision32 ? 1 : 0;
            case effCanDo:
                if (!text) return 0;
                if (!std::strcmp(text, "receiveVstTimeInfo") || !std::strcmp(text, "receiveVstEvents") ||
                    !std::strcmp(text, "receiveVstMidiEvent")) return 1;
                if (!std::strcmp(text, "sendVstEvents") || !std::strcmp(text, "sendVstMidiEvent")) return -1;
                return 0;
            default: return 0;
        }
    }

    audioMasterCallback host_;
    std::array<std::atomic<uint32_t>, paramCount> param_{};
    std::atomic<uint32_t> active_{0}, closing_{0}, sampleRate_{44100}, revision_{1}, stateEpoch_{0};
    std::atomic<uint32_t> copying_{0}, displayEcho_{0}, patternRequest_{0};
    uint32_t audioEpoch_ = 0, audioRevision_ = 0;
    std::array<std::atomic<uint32_t>, (paramCount + 31) / 32> correct_{};
    std::array<std::atomic<uint32_t>, steps> octave_{};
    Pattern pattern_;
    Sequencer sequencer_;
    MidiOutput midi_;
    pthread_t midiThread_{}, displayThread_{};
    bool opened_ = false, midiStarted_ = false, displayStarted_ = false;
    unsigned slot_ = 0;
    std::mutex stateMutex_;
    Chunk chunk_{};
    PatternFiles files_;
};

}

extern "C" __attribute__((visibility("default"))) AEffect* VSTPluginMain(audioMasterCallback host)
{
    if (!host || !host(nullptr, audioMasterVersion, 0, 0, nullptr, 0)) return nullptr;
    auto* plugin = new (std::nothrow) Plugin(host);
    return plugin ? &plugin->effect : nullptr;
}
