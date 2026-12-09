#include "midi.hpp"
#include "transport_sync.hpp"
#include "fm2.hpp"
#include "pattern_files.hpp"
#include "../vendor/mpc_vst2_abi.h"

#include <cstring>
#include <mutex>
#include <new>

namespace {

using namespace step32;

constexpr char name[] = "Vulquencer";
constexpr char vendor[] = "John Quintero";
constexpr int version = 2100;
enum Param { Reserved, Length, Velocity, Gate, Playhead, FirstStep };
constexpr int steps = 64;
constexpr int dynamics = FirstStep + steps * 2;
enum Field { StepVelocity, Chance, Up, Down };
constexpr int field(int step, Field which) { return dynamics + step * 4 + which; }
constexpr int pick = dynamics + steps * 4;
constexpr int selected = pick + steps;  // One remembered cell per native tab.
constexpr int copyNext = selected + 4;
enum Extra { MidiA = copyNext + 3, MidiB, FmChannel, FmSend, FmStatus, FmFirst };
constexpr int SysExOut = FmFirst + fm2::fieldCount;
constexpr int defaultPitch = SysExOut + 1;
constexpr int useDefault = defaultPitch + 1;
enum PatternParam { PatternSlot = useDefault + 4, SavePattern, LoadPattern, PatternMessage, ResetEnvelope, BankVoice = ResetEnvelope + 6, LoadVoice, FmEditor, StepGate, SaveMidi = StepGate + steps, LoadMidi, SavePatch, LoadPatch, PatchSlot };
namespace eg = fm2::eg;
enum EnvelopeParam {
    EgMaster = PatchSlot + 1, EgOperator = EgMaster + eg::macroCount,
    EgPitch = EgOperator + 6 * eg::ampCount, EgExclude = EgPitch + eg::pitchCount,
    EgPreset = EgExclude + 6, EgApply = EgPreset + 6, EgKick = EgApply + 6, paramCount
};
constexpr int operatorView(int op) { return EgOperator + op * eg::ampCount; }
constexpr uint32_t displayToken(int index, int value) { return (unsigned(index) << 9) | unsigned(value); }
constexpr uint32_t loadRequest = 64, bankRequest = 128, kindShift = 8;
constexpr const char* slotActions[] = {"SavMIDI", "LodMIDI", "SavePat", "LoadPat"};
constexpr int middleC = 60;
constexpr int followDefault = 128;
constexpr int patternSize = 8 + steps * 5 + 4;
constexpr int routingSize = patternSize + 4;
constexpr int oldVulquencerSize = patternSize + 2 + steps / 8;
constexpr int voiceSize = routingSize + fm2::fieldCount;
constexpr int defaultMask = voiceSize + 2;
constexpr int v5Size = defaultMask + steps / 8;
constexpr int v6Size = v5Size + fm2::dxSize + 1;
constexpr int v7Settings = v6Size;
constexpr int v7Gates = v7Settings + 1;
constexpr int v7Size = v7Gates + steps;
constexpr int v8PatchSlot = v7Size;
constexpr int v8Size = v8PatchSlot + 1;
constexpr int v9Excluded = v8Size;
using Chunk = std::array<uint8_t, v9Excluded + 1>;
size_t chunkBytes(const Chunk& chunk)
{
    switch (chunk[4]) {
        case 9: return chunk.size();
        case 8: return v8Size;
        case 7: return v7Size;
        case 6: return v6Size;
        default: return v5Size;
    }
}
constexpr unsigned maxInstances = 16;
std::atomic<uint32_t> slots{0};

constexpr int stepIndex(int parameter) { return (parameter - FirstStep) / 2; }
constexpr bool isPitch(int parameter) { return (parameter - FirstStep) % 2 == 0; }
constexpr bool isStepPitch(int parameter) { return parameter >= FirstStep && parameter < dynamics && isPitch(parameter); }

struct Range { int low, high, initial; };
constexpr Range range(int parameter)
{
    if (parameter >= EgMaster) {
        if (parameter < EgOperator) return {0, 200, eg::neutralMacro};
        if (parameter < EgPitch) {
            const int control = (parameter - EgOperator) % eg::ampCount;
            return {0, control == eg::Knee || control == eg::Sustain ? 100 : eg::timeMaximum, 0};
        }
        if (parameter < EgExclude)
            return {0, parameter < EgPitch + eg::RiseTime ? 99 : eg::timeMaximum, 0};
        if (parameter >= EgPreset && parameter < EgApply) return {0, eg::Reverse, 0};
        return {0, 1, 0};
    }
    if (parameter == defaultPitch) return {0, 127, middleC};
    if (parameter == PatchSlot) return {1, patternSlots, 1};
    if (parameter >= SaveMidi) return {0, 1, 0};
    if (parameter >= StepGate) return {0, 100, 0};
    if (parameter == FmEditor) return {0, 1, 1};
    if (parameter == BankVoice) return {1, 64, 1};
    if (parameter == PatternSlot) return {1, patternSlots, 1};
    if (parameter == PatternMessage) return {0, int(PatternStatus::UserBankMissing), 0};
    if (parameter >= useDefault) return {0, 1, 0};
    if (parameter == SysExOut) return {0, 1, 0};
    if (parameter >= FmFirst) {
        const int index = parameter - FmFirst;
        const int maximum = index < fm2::voiceFields ? int(fm2::field(index).max) : 127;
        return {0, maximum, fm2::initial(index)};
    }
    switch (parameter) {
        case MidiA: case FmChannel: return {1, 16, 1};
        case MidiB: return {0, 16, 0};
        case FmStatus: return {0, fm2::NoJack, fm2::Local};
        default: break;
    }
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
        if (!files_.located()) {
            param_[PatternMessage].store(unsigned(PatternStatus::NoDrive), std::memory_order_relaxed);
            refresh(PatternMessage);
        }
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
                plugin.midi_.run(plugin.slot_, plugin.closing_, [&plugin](const AlsaPort& port) {
                    timespec clock{};
                    clock_gettime(CLOCK_MONOTONIC, &clock);
                    const auto now = uint32_t(uint64_t(clock.tv_sec) * 1000 + clock.tv_nsec / 1000000);
                    const auto epoch = plugin.stateEpoch_.load(std::memory_order_acquire);
                    if ((epoch & 1) || !plugin.plain(FmEditor)) return;
                    const auto jack = plugin.plain(SysExOut);
                    const auto channel = plugin.plain(FmChannel);
                    snd_seq_addr address{};
                    bool resolved = false;
                    const auto destination = [&] {
                        if (!resolved) {
                            address = port.findMpcJack(jack != 0);
                            resolved = true;
                        }
                        return address;
                    };
                    const auto routeCurrent = [&] {
                        return plugin.stateEpoch_.load(std::memory_order_acquire) == epoch &&
                               plugin.plain(FmEditor) && plugin.plain(SysExOut) == jack && plugin.plain(FmChannel) == channel;
                    };
                    plugin.fm_.service(channel, now, port.ready(),
                        [&](const uint8_t* bytes, unsigned size) {
                            if (!routeCurrent() || !plugin.fm_.armed()) return fm2::SendFailed;
                            switch (port.sendPatch(bytes, size, destination())) {
                                case PatchResult::Sent: return fm2::VoiceSent;
                                case PatchResult::NoJack: return fm2::NoJack;
                                default: return fm2::SendFailed;
                            }
                        },
                        [&](unsigned channel, unsigned cc, unsigned value) {
                            return routeCurrent() && port.sendCC(channel, cc, value, destination());
                        });
                });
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
        // The skin updates one value. Avoid screen rebuilds and avoid host calls on the MIDI worker.
        int last = 0, lastStatus = -1;
        while (!closing_.load(std::memory_order_acquire)) {
            const auto request = patternRequest_.exchange(0, std::memory_order_acquire);
            if (request) handlePatternRequest(request);
            const int value = plain(Playhead);
            if (value != last) {
                last = value;
                host_(&effect, audioMasterAutomate, Playhead, 0, nullptr, value / 65.0f);
            }
            const int status = plain(FmStatus);
            if (status != lastStatus) refresh(FmStatus);
            lastStatus = status;
            for (unsigned bank = 0; bank < correct_.size(); ++bank) {
                if (!correct_[bank].load(std::memory_order_relaxed)) continue;
                auto bits = correct_[bank].exchange(0, std::memory_order_acquire);
                while (bits) {
                    const int index = int(bank * 32 + __builtin_ctz(bits));
                    const auto limits = range(index);
                    const int value = plain(index);
                    // A display refresh can be echoed back by the host.
                    displayEcho_.store(displayToken(index, value), std::memory_order_release);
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
        if (index >= EgOperator && index < EgPitch) {
            const int field = index - EgOperator;
            return eg::ampValue(fm_.envelope(field / eg::ampCount), eg::AmpControl(field % eg::ampCount));
        }
        if (index >= EgPitch && index < EgExclude) return eg::pitchValue(fm_.pitchEnvelope(), index - EgPitch);
        if (index >= FmFirst && index < SysExOut) return fm_.value(index - FmFirst);
        if (index == FmStatus) return midi_.ready() ? fm_.status() : fm2::NoPort;
        if (index == FmSend) return fm_.armed();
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

    PatternStatus loadBankVoice(int slot)
    {
        std::array<uint8_t, 4104> bank{};
        size_t size = 0;
        const bool industrial = slot <= 32;
        const char* filename = industrial ? "FM-1_industrial.syx" : "User.syx";
        auto status = files_.readFile(filename, bank.data(), bank.size(), size);
        if (status == PatternStatus::Empty)
            return industrial ? PatternStatus::BankMissing : PatternStatus::UserBankMissing;
        if (status != PatternStatus::Loaded) return status;
        if (size != bank.size() || bank[0] != 0xf0 || bank[1] != 0x43 || bank[2] > 15 ||
            bank[3] != 9 || bank[4] != 0x20 || bank[5] != 0 || bank.back() != 0xf7)
            return PatternStatus::Invalid;
        unsigned sum = 0;
        uint32_t crc = 0xffffffffu;
        for (size_t i = 0; i < size; ++i) {
            if (i >= 6 && i < size - 1) {
                if (bank[i] > 127) return PatternStatus::Invalid;
                sum += bank[i];
            }
            if (industrial) {
                crc ^= bank[i];
                for (int bit = 0; bit < 8; ++bit)
                    crc = (crc >> 1) ^ ((0u - (crc & 1)) & 0xedb88320u);
            }
        }
        // Only the named catalog needs to match a specific edition.
        if ((sum & 127) || (industrial && ~crc != 0x2d7f1676u)) return PatternStatus::Invalid;
        const auto* dx = bank.data() + 6 + ((slot - 1) % 32) * fm2::dxSize;
        if (!fm2::validDx(dx)) return PatternStatus::Invalid;
        const std::lock_guard<std::mutex> lock(stateMutex_);
        stateEpoch_.fetch_add(1, std::memory_order_seq_cst);
        const bool send = fm_.armed() && plain(FmEditor);
        fm_.disarm();
        fm_.importDx(dx);
        restoreEnvelopeViews(0);
        for (int i = 0; i < fm2::fieldCount; ++i) refresh(FmFirst + i);
        fm_.arm(send);
        stateEpoch_.fetch_add(1, std::memory_order_seq_cst);
        return PatternStatus::VoiceLoaded;
    }

    // Isolated slot payloads reuse the validated project fields. The header
    // identifies the file type so a renamed patch cannot load as a sequence.
    struct Section { int offset, bytes; };
    static constexpr Section midiSections[] = {
        {5, patternSize - 5}, {voiceSize, 1}, {defaultMask, steps / 8}, {v7Gates, steps}
    };
    static constexpr Section patchSections[] = {
        {routingSize, fm2::fieldCount}, {v5Size, fm2::dxSize + 1}
    };

    PatternStatus processSlot(Recall kind, int slot, bool loading)
    {
        Chunk state{};
        const bool patch = kind == Recall::Patch;
        if (patch && !plain(FmEditor)) return PatternStatus::Ready;
        const char* magic = patch ? "FQV1" : "FQS1";
        bool extended = false;
        const auto* sections = patch ? patchSections : midiSections;
        const auto count = patch ? std::size(patchSections) : std::size(midiSections);
        std::array<uint8_t, patternSize + steps + 16> payload{};
        size_t length = 4 + patch; // Patch files carry one imported-DX flag.
        for (size_t i = 0; i < count; ++i) length += sections[i].bytes;
        if (loading) {
            size_t size = 0;
            const auto status = files_.load(kind, slot, payload.data(), payload.size(), size);
            if (status == PatternStatus::Empty) {
                // Read the matching half of an older combined slot when an
                // independent file has never been saved at this number.
                if (!patch) {
                    const auto old = files_.loadLegacyMidi(slot, state.data(), state.size(), size);
                    if (old == PatternStatus::Loaded)
                        return (size == 40 || size == patternSize || size == oldVulquencerSize) &&
                               load(state.data(), size, kind) ? PatternStatus::Loaded : PatternStatus::Invalid;
                    if (old != PatternStatus::Empty) return old;
                }
                const auto legacy = files_.load(Recall::LegacyCombined, slot, state.data(), state.size(), size);
                if (legacy != PatternStatus::Loaded) return legacy;
                return (size == v5Size || size == v6Size || size == v7Size) &&
                       load(state.data(), size, kind) ? PatternStatus::Loaded : PatternStatus::Invalid;
            }
            if (status != PatternStatus::Loaded) return status;
            extended = patch && size == length + 1 && !std::memcmp(payload.data(), "FQV2", 4);
            if ((extended && payload[length] > 63) ||
                (!extended && (size != length || std::memcmp(payload.data(), magic, 4))) ||
                (patch && payload[4] > 1))
                return PatternStatus::Invalid;
        }
        {
            const std::lock_guard<std::mutex> lock(stateMutex_);
            snapshotStable(state);
        }
        size_t cursor = 4 + patch;
        for (size_t i = 0; i < count; ++i) {
            const auto [offset, bytes] = sections[i];
            if (loading) std::copy_n(payload.data() + cursor, bytes, state.data() + offset);
            else std::copy_n(state.data() + offset, bytes, payload.data() + cursor);
            cursor += bytes;
        }
        if (!loading) {
            extended = patch && state[v9Excluded];
            std::memcpy(payload.data(), extended ? "FQV2" : magic, 4);
            if (patch) payload[4] = state[v7Settings] & 1;
            if (extended) payload[length++] = state[v9Excluded];
            return files_.save(kind, slot, payload.data(), length);
        }
        state[4] = extended ? 9 : 7;
        if (patch) {
            state[v7Settings] = (state[v7Settings] & 2) | payload[4];
            state[v9Excluded] = extended ? payload[length] : 0;
        }
        return load(state.data(), chunkBytes(state), kind) ? PatternStatus::Loaded : PatternStatus::Invalid;
    }

    void handlePatternRequest(uint32_t request)
    {
        const int slot = request & (loadRequest - 1);
        const auto status = request & bankRequest ? (plain(FmEditor) ? loadBankVoice(slot + 1) : PatternStatus::Ready) :
                            processSlot(Recall(request >> kindShift), slot, request & loadRequest);
        param_[PatternMessage].store(unsigned(status), std::memory_order_relaxed);
        refresh(PatternMessage);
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
                copyParameter(StepGate + source, StepGate + dest);
                octave_[dest].store(octave_[source].load(std::memory_order_relaxed), std::memory_order_relaxed);
                refresh(field(dest, Up));
                refresh(field(dest, Down));
            }
            revision_.fetch_add(1, std::memory_order_release);
        }
        copying_.fetch_sub(1, std::memory_order_seq_cst);
    }

    void resetMaster()
    {
        if (!masterActive_) return;
        masterActive_ = false;
        for (int i = EgMaster; i < EgOperator; ++i)
            if (param_[i].exchange(eg::neutralMacro, std::memory_order_relaxed) != eg::neutralMacro) refresh(i);
    }

    unsigned excludedOperators() const
    {
        unsigned mask = 0;
        for (int op = 0; op < 6; ++op) mask |= unsigned(plain(EgExclude + op)) << op;
        return mask;
    }

    void restoreEnvelopeViews(unsigned excluded)
    {
        lastEnvelopeEdit_ = 0;
        resetMaster();
        for (int op = 0; op < 6; ++op) {
            param_[EgExclude + op].store((excluded >> op) & 1, std::memory_order_relaxed);
            param_[EgPreset + op].store(0, std::memory_order_relaxed);
            param_[EgApply + op].store(0, std::memory_order_relaxed);
            param_[ResetEnvelope + op].store(0, std::memory_order_relaxed);
            refresh(EgExclude + op);
            refresh(EgPreset + op);
        }
        param_[EgKick].store(0, std::memory_order_relaxed);
        for (int i = EgOperator; i < EgExclude; ++i) refresh(i);
    }

    bool applyEnvelopes(const eg::Operators& next, unsigned mask)
    {
        eg::Operators before{};
        for (int op = 0; op < 6; ++op)
            if (mask & (1u << op)) before[op] = fm_.envelope(op);
        const auto changed = fm_.setEnvelopes(next, mask);
        for (int op = 0; op < 6; ++op) {
            if (!(changed & (1u << op))) continue;
            const int raw = FmFirst + op * fm2::operatorControls + fm2::Rate1;
            for (int i = 0; i < 4; ++i) {
                if (before[op].rates[i] != next[op].rates[i]) refresh(raw + i);
                if (before[op].levels[i] != next[op].levels[i]) refresh(raw + 4 + i);
            }
            for (int i = 0; i < eg::ampCount; ++i) {
                const auto control = eg::AmpControl(i);
                if (eg::ampValue(before[op], control) != eg::ampValue(next[op], control))
                    refresh(operatorView(op) + i);
            }
        }
        return changed != 0;
    }

    void applyOperator(int op, const eg::Envelope& env)
    {
        lastEnvelopeEdit_ = 0;
        eg::Operators next{};
        next[op] = env;
        if (applyEnvelopes(next, 1u << op)) resetMaster();
    }

    void editEnvelope(int index, int value)
    {
        // Ignore duplicate touch/host updates after snapping to a native
        // rate. The next distinct value or edit starts from the real bytes.
        const uint32_t gesture = displayToken(index, value);
        if (lastEnvelopeEdit_ == gesture) return;
        lastEnvelopeEdit_ = 0;
        if (index < EgOperator) {
            if (plain(index) == value) return;
            if (!masterActive_) {
                for (int op = 0; op < 6; ++op) masterBase_[op] = fm_.envelope(op);
                masterActive_ = true;
            }
            param_[index].store(value, std::memory_order_relaxed);
            eg::MacroValues macros{};
            for (int i = 0; i < eg::macroCount; ++i) macros[i] = plain(EgMaster + i);
            const unsigned carrierMask = eg::carrierMasks[fm_.value(fm2::algorithmField)];
            const unsigned editable = 63u & ~excludedOperators();
            auto next = masterBase_;
            for (int op = 0; op < 6; ++op)
                if (editable & (1u << op)) next[op] = eg::applyMacros(masterBase_[op], macros, carrierMask & (1u << op));
            applyEnvelopes(next, editable);
            if (std::all_of(macros.begin(), macros.end(), [](int v) { return v == eg::neutralMacro; }))
                masterActive_ = false;
            return;
        }
        if (index < EgPitch) {
            if (plain(index) == value) return;
            const int field = index - EgOperator, op = field / eg::ampCount;
            auto env = fm_.envelope(op);
            eg::editAmp(env, eg::AmpControl(field % eg::ampCount), value);
            applyOperator(op, env);
            lastEnvelopeEdit_ = gesture;
            refresh(index);
            return;
        }
        if (index < EgExclude || index == EgKick) {
            auto env = fm_.pitchEnvelope();
            if (index == EgKick) {
                if (param_[index].exchange(value, std::memory_order_relaxed) || !value) return;
                env = eg::kickDrop();
            } else {
                if (plain(index) == value) return;
                eg::editPitch(env, index - EgPitch, value);
                lastEnvelopeEdit_ = gesture;
                refresh(index);
            }
            if (fm_.setPitchEnvelope(env))
                for (int i = EgPitch; i < EgExclude; ++i) refresh(i);
            return;
        }
        const auto old = param_[index].exchange(value, std::memory_order_relaxed);
        if (index < EgPreset && old != unsigned(value)) resetMaster();
        if (index >= EgApply && !old && value) {
            const int op = index - EgApply, selection = plain(EgPreset + op);
            if (selection) applyOperator(op, eg::preset(eg::Preset(selection)));
        }
    }

    static float getParam(AEffect* effect, int index)
    {
        if (index < 0 || index >= paramCount) return 0;
        const auto limits = range(index);
        return static_cast<float>(self(effect).plain(index) - limits.low) / (limits.high - limits.low);
    }

    static void setParam(AEffect* effect, int index, float input)
    {
        if (index <= Reserved || index >= paramCount || index == Playhead ||
            index == PatternMessage || !std::isfinite(input)) return;
        const auto limits = range(index);
        const int value = limits.low + static_cast<int>(std::clamp(input, 0.0f, 1.0f) *
                                                        (limits.high - limits.low) + 0.5f);
        auto& plugin = self(effect);
        if (plugin.displayEcho_.load(std::memory_order_acquire) == displayToken(index, value)) return;
        const auto epoch = plugin.stateEpoch_.load(std::memory_order_acquire);
        if (epoch & 1) return;
        if (index >= EgMaster) {
            const std::lock_guard<std::mutex> lock(plugin.stateMutex_);
            if (plugin.stateEpoch_.load(std::memory_order_acquire) == epoch) plugin.editEnvelope(index, value);
            return;
        }
        if (index == PatternSlot || index == PatchSlot) {
            if (plugin.param_[index].exchange(value, std::memory_order_relaxed) != unsigned(value) &&
                plugin.plain(PatternMessage) != int(PatternStatus::NoDrive)) {
                plugin.param_[PatternMessage].store(unsigned(PatternStatus::Ready), std::memory_order_relaxed);
                plugin.refresh(PatternMessage);
            }
            return;
        }
        if (index == SavePattern || index == LoadPattern || (index >= SaveMidi && index < PatchSlot)) {
            if (plugin.param_[index].exchange(value, std::memory_order_relaxed) == 0 && value) {
                const bool patch = index == SavePatch || index == LoadPatch;
                if (patch && !plugin.plain(FmEditor)) return;
                const auto kind = patch ? Recall::Patch : Recall::Midi;
                const bool loading = index == LoadPattern || index == LoadMidi || index == LoadPatch;
                const uint32_t request = unsigned(plugin.plain(patch ? PatchSlot : PatternSlot)) |
                    (unsigned(kind) << kindShift) | (loading ? loadRequest : 0);
                uint32_t empty = 0;
                plugin.patternRequest_.compare_exchange_strong(empty, request, std::memory_order_release);
            }
            return;
        }
        if (index >= StepGate) {
            plugin.param_[index].store(value, std::memory_order_relaxed);
            plugin.revision_.fetch_add(1, std::memory_order_release);
            return;
        }
        if (index == FmEditor) {
            if (plugin.param_[index].exchange(value, std::memory_order_acq_rel) == unsigned(value)) return;
            plugin.fm_.disarm();
            plugin.refresh(FmSend);
            return;
        }
        if (index == BankVoice) {
            plugin.param_[index].store(value, std::memory_order_relaxed);
            return;
        }
        if (index == LoadVoice) {
            if (!plugin.param_[index].exchange(value, std::memory_order_relaxed) && value && plugin.plain(FmEditor)) {
                uint32_t empty = 0;
                plugin.patternRequest_.compare_exchange_strong(empty, bankRequest | (plugin.plain(BankVoice) - 1));
            }
            return;
        }
        if (index >= ResetEnvelope) {
            const std::lock_guard<std::mutex> lock(plugin.stateMutex_);
            if (plugin.stateEpoch_.load(std::memory_order_acquire) != epoch ||
                plugin.param_[index].exchange(value, std::memory_order_relaxed) || !value) return;
            plugin.applyOperator(index - ResetEnvelope, {});
            return;
        }
        if (index >= useDefault) {
            if (plugin.param_[index].exchange(value, std::memory_order_relaxed) == 0 && value) {
                const int page = index - useDefault;
                const int pitch = FirstStep + 2 * (page * 16 + plugin.plain(selected + page));
                plugin.param_[pitch].store(followDefault, std::memory_order_relaxed);
                plugin.revision_.fetch_add(1, std::memory_order_release);
                plugin.refresh(pitch);
            }
            return;
        }
        if (index == defaultPitch) {
            if (plugin.param_[index].exchange(value, std::memory_order_relaxed) != unsigned(value)) {
                plugin.revision_.fetch_add(1, std::memory_order_release);
                for (int i = FirstStep; i < dynamics; i += 2)
                    if (plugin.param_[i].load(std::memory_order_relaxed) == followDefault) plugin.refresh(i);
            }
            return;
        }
        if (index == SysExOut) {
            if (value != plugin.plain(index)) {
                plugin.fm_.disarm();
                plugin.param_[index].store(value, std::memory_order_release);
                plugin.refresh(FmSend);
            }
            return;
        }
        if (index >= FmFirst) {
            const int field = index - FmFirst;
            const int control = field % fm2::operatorControls;
            if (field < fm2::algorithmField && control >= fm2::Rate1 && control <= fm2::Level4) {
                const std::lock_guard<std::mutex> lock(plugin.stateMutex_);
                if (plugin.stateEpoch_.load(std::memory_order_acquire) != epoch ||
                    plugin.plain(index) == value) return;
                const int op = field / fm2::operatorControls;
                auto env = plugin.fm_.envelope(op);
                if (control < fm2::Level1) env.rates[control - fm2::Rate1] = uint8_t(value);
                else env.levels[control - fm2::Level1] = uint8_t(value);
                plugin.applyOperator(op, env);
            } else if (field == fm2::algorithmField) {
                const std::lock_guard<std::mutex> lock(plugin.stateMutex_);
                if (plugin.stateEpoch_.load(std::memory_order_acquire) == epoch && plugin.fm_.set(field, value)) {
                    plugin.resetMaster();
                    plugin.refresh(index);
                }
            } else if (plugin.fm_.set(field, value)) plugin.refresh(index);
            return;
        }
        if (index == FmStatus) return;
        if (index == FmSend) {
            plugin.fm_.arm(value != 0 && plugin.plain(FmEditor));
            return;
        }
        if (index >= MidiA) {
            plugin.param_[index].store(value, std::memory_order_relaxed);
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
            clock_.reset();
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
                                    uint8_t(plain(field(step, Up))), uint8_t(plain(field(step, Down))),
                                    uint8_t(plain(StepGate + step))};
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
        const auto rate = sampleRate_.load(std::memory_order_relaxed);
        const auto transport = clock_.read(time, rate, frames);

        if (transport.playing) midi_.pulse(plain(SysExOut) != 0, plain(FmEditor) ? plain(FmChannel) : 0);
        else midi_.stopTransport();
        const Channels channels{uint8_t(plain(MidiA)), uint8_t(plain(MidiB))};
        const auto send = [this, epoch, channels](Note note) {
            return epoch == midi_.epoch() && active_.load(std::memory_order_acquire) && midi_.push(note, epoch, channels);
        };
        const int step = sequencer_.block(transport, rate, frames, pattern_, send);
        param_[Playhead].store(midi_.ready() ? step + 1 : 65, std::memory_order_relaxed);
    }

    VstIntPtr save(void* target)
    {
        if (!target) return 0;
        const std::lock_guard<std::mutex> lock(stateMutex_);
        snapshotStable(chunk_);
        *static_cast<void**>(target) = chunk_.data();
        return chunkBytes(chunk_);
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
        std::memcpy(target.data(), "JQ32", 4);
        const bool imported = fm_.copyBase(target.data() + v5Size);
        target[4] = imported ? 6 : 5;
        target[v6Size-1] = uint8_t(plain(BankVoice));
        target[v7Settings] = (imported ? 1 : 0) | (plain(FmEditor) ? 2 : 0);
        if (!plain(FmEditor) || (!imported && plain(BankVoice) != 1)) target[4] = 7;
        target[5] = uint8_t(plain(Length));
        target[6] = uint8_t(plain(Velocity));
        target[7] = uint8_t(plain(Gate));
        const int center = plain(defaultPitch);
        target[voiceSize] = uint8_t(center);
        target[voiceSize + 1] = uint8_t(plain(PatternSlot));
        for (int step = 0; step < steps; ++step) {
            const int pitch = FirstStep + step * 2;
            const int offset = 8 + step * 5;
            target[v7Gates + step] = uint8_t(plain(StepGate + step));
            if (target[v7Gates + step]) target[4] = 7;
            for (int i = 0; i < 4; ++i) target[offset + 1 + i] = uint8_t(plain(field(step, StepVelocity) + i));
            target[offset + 4] = std::min<int>(target[offset + 4], 100 - target[offset + 3]);
            const int stored = param_[pitch].load(std::memory_order_relaxed);
            if (stored == followDefault) target[defaultMask + step / 8] |= 1u << (step % 8);
            target[offset] = uint8_t((stored == followDefault ? center : stored) | (plain(pitch + 1) ? 128 : 0));
        }
        for (int page = 0; page < 4; ++page) target[patternSize - 4 + page] = uint8_t(plain(selected + page));
        for (int i = MidiA; i <= FmChannel; ++i) target[patternSize + i - MidiA] = uint8_t(plain(i));
        // This byte was reserved in v4. Older v4 projects already store zero.
        target[routingSize - 1] = uint8_t(plain(SysExOut));
        for (int i = 0; i < fm2::fieldCount; ++i) target[routingSize + i] = uint8_t(fm_.value(i));
        target[v8PatchSlot] = uint8_t(plain(PatchSlot));
        if (target[v8PatchSlot] != 1) target[4] = 8;
        target[v9Excluded] = uint8_t(excludedOperators());
        if (target[v9Excluded]) target[4] = 9;
    }

    bool load(const void* input, VstIntPtr size, Recall kind = Recall::Project)
    {
        const auto* data = static_cast<const uint8_t*>(input);
        constexpr auto currentSize = std::tuple_size<Chunk>::value;
        if (!data || (size != 40 && size != patternSize && size != oldVulquencerSize && size != routingSize && size != voiceSize &&
                      size != v5Size && size != v6Size && size != v7Size && size != v8Size && size != currentSize) || std::memcmp(data, "JQ32", 4)) return false;
        const bool legacy = size == 40;
        const int format = legacy ? 1 : size == patternSize ? 2 : (size == routingSize || size == oldVulquencerSize) ? 3 : size == voiceSize ? 4 : size == v5Size ? 5 : size == v6Size ? 6 : size == v7Size ? 7 : size == v8Size ? 8 : 9;
        if (data[4] != format || data[5] < 1 || data[5] > (legacy ? 32 : 64) ||
            !data[6] || data[6] > 127 || !data[7] || data[7] > 100) return false;
        if (!legacy) for (int page = 0; page < 4; ++page)
            if (data[patternSize - 4 + page] >= 16) return false;
        const bool oldVulquencer = size == oldVulquencerSize;
        const bool current = format >= 5 || oldVulquencer;
        const int pitchOffset = oldVulquencer ? patternSize : voiceSize;
        const int maskOffset = pitchOffset + 2;
        if (format >= 7 && (data[v7Settings] > 3 ||
            std::any_of(data + v7Gates, data + v7Size, [](uint8_t gate) { return gate > 100; }))) return false;
        if (format >= 8 && (data[v8PatchSlot] < 1 || data[v8PatchSlot] > patternSlots)) return false;
        if (format == 9 && data[v9Excluded] > 63) return false;
        const bool imported = format == 6 || (format >= 7 && (data[v7Settings] & 1));
        if (imported && !fm2::validDx(data + v5Size)) return false;
        if (format >= 6 && (data[v6Size-1] < 1 || data[v6Size-1] > 64)) return false;
        const int center = current ? data[pitchOffset] : middleC;
        if (center > 127 || (current && (data[pitchOffset + 1] < 1 || data[pitchOffset + 1] > patternSlots))) return false;
        if (!legacy) for (int step = 0; step < steps; ++step) {
            const uint8_t* row = data + 8 + step * 5;
            if (!row[1] || row[1] > 127 || row[2] > 100 || row[3] + row[4] > 100) return false;
            if (current && (data[maskOffset + step / 8] & (1u << (step % 8))) && (row[0] & 127) != center) return false;
        }
        const bool hasRouting = format >= 3 && !oldVulquencer;
        if (hasRouting) for (int i = MidiA; i <= FmChannel; ++i) {
            const auto v = data[patternSize + i - MidiA];
            const auto spec = range(i);
            if (v < spec.low || v > spec.high) return false;
        }
        if (format >= 4) {
            if (data[routingSize - 1] > 1) return false;
            for (int i = 0; i < fm2::fieldCount; ++i)
                if (data[routingSize + i] > range(FmFirst + i).high) return false;
        }
        const std::lock_guard<std::mutex> lock(stateMutex_);
        stateEpoch_.fetch_add(1, std::memory_order_seq_cst); // Odd while the chunk is being written.
        const auto restore = [&](int index, unsigned value) {
            if (param_[index].exchange(value, std::memory_order_relaxed) != value) refresh(index);
        };
        if (kind == Recall::Project) {
            for (int i = MidiA; i <= FmChannel; ++i)
                restore(i, hasRouting ? data[patternSize + i - MidiA] : range(i).initial);
            restore(SysExOut, format >= 4 ? data[routingSize - 1] : 0);
            restore(PatternSlot, current ? data[pitchOffset + 1] : 1);
            restore(PatchSlot, format >= 8 ? data[v8PatchSlot] : 1);
            for (int index = SaveMidi; index < PatchSlot; ++index)
                param_[index].store(0, std::memory_order_relaxed);
        }
        if (kind != Recall::Patch)
            while (copying_.load(std::memory_order_seq_cst)) pauseMs(1);
        if (kind != Recall::Midi) {
            const bool send = kind != Recall::Project && fm_.armed() && plain(FmEditor);
            fm_.disarm();
            fm_.setBase(imported ? data + v5Size : nullptr);
            if (kind == Recall::Project) restore(FmEditor, hasRouting && (format < 7 || (data[v7Settings] & 2)));
            restore(BankVoice, format >= 6 ? data[v6Size-1] : 1);
            restore(LoadVoice, 0);
            for (int i = 0; i < fm2::fieldCount; ++i) {
                const unsigned value = format >= 4 ? data[routingSize + i] : fm2::initial(i);
                if (fm_.value(i) != value) {
                    fm_.restore(i, value);
                    refresh(FmFirst + i);
                }
            }
            restoreEnvelopeViews(format == 9 ? data[v9Excluded] : 0);
            fm_.arm(send);
            if (send) fm_.expediteRecall();
            refresh(FmSend);
        }
        if (kind == Recall::Patch) {
            stateEpoch_.fetch_add(1, std::memory_order_seq_cst);
            return true;
        }
        for (int index = copyNext; index < MidiA; ++index) param_[index].store(0, std::memory_order_relaxed);
        for (int i = useDefault; i <= LoadPattern; ++i)
            if (i != PatternSlot) param_[i].store(0, std::memory_order_relaxed);
        midi_.cancel();
        restore(Length, data[5]);
        param_[Velocity].store(data[6], std::memory_order_relaxed);
        restore(Gate, data[7]);
        const bool centerChanged = plain(defaultPitch) != center;
        restore(defaultPitch, center);
        for (int step = 0; step < steps; ++step) {
            restore(StepGate + step, format >= 7 ? data[v7Gates + step] : 0);
            const int offset = 8 + step * (legacy ? 1 : 5);
            const uint8_t cell = legacy && step >= 32 ? middleC : data[offset];
            const bool follows = current ? (data[maskOffset + step / 8] & (1u << (step % 8))) != 0
                                         : (cell & 127) == middleC;
            const int pitch = FirstStep + step * 2;
            restore(pitch, follows ? followDefault : cell & 127);
            if (follows && centerChanged) refresh(pitch);
            restore(pitch + 1, cell >> 7);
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
        for (int page = 0; page < 4; ++page)
            restore(selected + page, legacy ? 0 : data[patternSize - 4 + page]);
        revision_.fetch_add(1, std::memory_order_release);
        stateEpoch_.fetch_add(1, std::memory_order_seq_cst);
        return true;
    }

    void setActive(bool active)
    {
        active_.store(0, std::memory_order_release);
        if (!active) midi_.stopTransport();
        midi_.cancel();
        param_[Playhead].store(0, std::memory_order_relaxed);
        active_.store(active ? 1 : 0, std::memory_order_release);
    }

    static const char* envelopeLabel(int index)
    {
        static constexpr const char* master[] = {"Attack", "Length", "Punch", "Snap", "Body", "Texture", "Tail"};
        static constexpr const char* op[] = {"Attack", "Hold", "TranDec", "Knee", "BodyDec", "Sustain", "Release"};
        static constexpr const char* pitch[] = {"Peak", "Bend", "Held", "Home", "Rise", "Fall", "Settle", "Return"};
        if (index < EgOperator) return master[index - EgMaster];
        if (index < EgPitch) return op[(index - EgOperator) % eg::ampCount];
        if (index < EgExclude) return pitch[index - EgPitch];
        if (index < EgPreset) return "Exclude";
        if (index < EgApply) return "Preset";
        return index < EgKick ? "Apply" : "Kick";
    }

    static void envelopeText(int index, unsigned value, char* text)
    {
        if (index < EgOperator) {
            std::snprintf(text, 8, "%+d%%", int(value % 201) - eg::neutralMacro);
        } else if (index < EgExclude) {
            const int control = (index - EgOperator) % eg::ampCount;
            if (index < EgPitch && (control == eg::Knee || control == eg::Sustain))
                std::snprintf(text, 8, "%u%%", value % 101);
            else if (index >= EgPitch && index < EgPitch + eg::RiseTime)
                std::snprintf(text, 8, "%+.2f", eg::pitchLevels[value % 100] * 0.375);
            else if (value) std::snprintf(text, 8, "%u", unsigned(eg::milliseconds(value)) % 1000000);
            else copyText(text, "--", 8);
        } else if (index < EgPreset) {
            copyText(text, value ? "Exclude" : "Include", 8);
        } else if (index < EgApply) {
            static constexpr const char* labels[] = {"Choose", "Impulse", "Decay", "Dual", "ADSR", "Swell", "Reverse"};
            copyText(text, labels[value], 8);
        } else {
            copyText(text, envelopeLabel(index), 8);
        }
    }

    void valueText(int index, char* text) const
    {
        const auto limits = range(index);
        const unsigned value = static_cast<unsigned>(std::clamp(plain(index), limits.low, limits.high));
        if (index >= EgMaster) {
            envelopeText(index, value, text);
        } else if (index == PatchSlot) {
            std::snprintf(text, 8, "%02u", value % 100);
        } else if (index >= SaveMidi) {
            copyText(text, slotActions[index - SaveMidi], 8);
        } else if (index >= StepGate) {
            if (value) std::snprintf(text, 8, "%u%%", value % 128);
            else copyText(text, "Global", 8);
        } else if (index == FmEditor) {
            copyText(text, value ? "On" : "Off", 8);
        } else if (index == PatternMessage) {
            static constexpr const char* labels[] = {"Ready", "Saved", "Loaded", "Empty", "NoDrive", "Invalid", "Failed", "NoBank", "VoiceOK", "NoUser"};
            copyText(text, labels[value], 8);
        } else if (index == PatternSlot || index == BankVoice) {
            std::snprintf(text, 8, "%02u", value % 100);
        } else if (index >= useDefault) {
            // Momentary actions have no persistent on/off value.
            const char* action = index == LoadVoice ? "Load DX" : index >= ResetEnvelope ? "Zero EG" : index == SavePattern ? "Save" :
                                 index == LoadPattern ? "Load" : "UseDef";
            copyText(text, action, 8);
        } else if (index == defaultPitch || isStepPitch(index)) {
            static constexpr const char* notes[] = {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};
            const int octave = static_cast<int>(value % 128) / 12 - 2;
            std::snprintf(text, 8, "%s%d", notes[value % 12], octave);
        } else if (index == SysExOut) {
            copyText(text, value ? "MPC B" : "MPC A", 8);
        } else if (index >= FmFirst) {
            const int field = index - FmFirst;
            if (field >= fm2::voiceFields && field < fm2::voiceFields + 4)
                std::snprintf(text, 8, "%d", std::max(-63, int(value % 128) - 64));
            else if (field == fm2::voiceFields + 4 || field == fm2::voiceFields + 5)
                std::snprintf(text, 8, "%u", fm2::lfoValue(value % 128));
            else if (field == fm2::voiceFields - 2) std::snprintf(text, 8, "%u", 1 + value % 32);
            else if (field < fm2::voiceFields - 2 && field % fm2::operatorControls == fm2::Mode)
                copyText(text, value ? "Fixed" : "Ratio", 8);
            else if (field < fm2::voiceFields - 2 && field % fm2::operatorControls == fm2::Enabled)
                copyText(text, value ? "On" : "Off", 8);
            else if (field < fm2::voiceFields - 2 && field % fm2::operatorControls == fm2::Detune)
                std::snprintf(text, 8, "%d", int(value % 15) - 7);
            else std::snprintf(text, 8, "%u", value % 128);
        } else if (index >= MidiA) {
            static constexpr const char* labels[] = {"Local", "Sending", "Sent", "CC sent", "No MIDI", "Failed", "No jack"};
            if (index == FmStatus) copyText(text, labels[value], 8);
            else if (index == FmSend) copyText(text, "Voice", 8);
            else if (index == MidiB && !value) copyText(text, "Off", 8);
            else std::snprintf(text, 8, "%u", value % 128);
        } else if (index >= copyNext) {
            // This command has one meaning. The gesture state is transient.
            copyText(text, "Copy", 8);
        } else if (index == Playhead && (value == 0 || value == 65)) {
            copyText(text, value == 0 ? "--" : "No MIDI", 8);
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
                if (index >= EgMaster) {
                    copyText(text, envelopeLabel(index), 8);
                } else if (index < FirstStep) {
                    static constexpr const char* names[] = {"Reserve", "Length", "Legacy", "Gate", "Playing"};
                    copyText(text, names[index], 8);
                } else if (index == PatchSlot) {
                    copyText(text, "PatSlot", 8);
                } else if (index >= SaveMidi) {
                    copyText(text, slotActions[index - SaveMidi], 8);
                } else if (index >= StepGate) {
                    std::snprintf(text, 8, "Gate %02u", unsigned(index - StepGate + 1) % 100);
                } else if (index == FmEditor) {
                    copyText(text, "FM Edit", 8);
                } else if (index == BankVoice || index == LoadVoice) {
                    copyText(text, index == BankVoice ? "DXVoice" : "Load DX", 8);
                } else if (index >= ResetEnvelope) {
                    copyText(text, "Zero EG", 8);
                } else if (index >= PatternSlot) {
                    static constexpr const char* names[] = {"Slot", "Save", "Load", "PStatus"};
                    copyText(text, names[index - PatternSlot], 8);
                } else if (index >= defaultPitch) {
                    copyText(text, index == defaultPitch ? "Default" : "UseDef", 8);
                } else if (index == SysExOut) {
                    copyText(text, "FM Out", 8);
                } else if (index >= FmFirst) {
                    const int field = index - FmFirst;
                    static constexpr const char* macros[] = {"Mod Atk", "Mod Dec", "Car Atk", "Car Dec", "LFO Hz", "LFO Pit", "Chorus", "Reverb"};
                    static constexpr const char* labels[] = {"Lev", "Crs", "Fin", "Det", "R1", "R2", "R3", "R4",
                                                              "L1", "L2", "L3", "L4", "Mod", "On"};
                    if (field >= fm2::voiceFields) copyText(text, macros[field - fm2::voiceFields], 8);
                    else if (field >= 6 * fm2::operatorControls)
                        copyText(text, field == 6 * fm2::operatorControls ? "Algthm" : "Feedbck", 8);
                    else std::snprintf(text, 8, "%u %s", 1u + unsigned(field / fm2::operatorControls) % 6,
                                       labels[field % fm2::operatorControls]);
                } else if (index >= MidiA) {
                    static constexpr const char* names[] = {"Note A", "Note B", "FM Chan", "Send", "Status"};
                    copyText(text, names[index - MidiA], 8);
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
            case effGetParamLabel: {
                const char* unit = index == Gate ? "%" : "";
                if (index >= EgOperator && index < EgPitch) {
                    const int control = (index - EgOperator) % eg::ampCount;
                    unit = control == eg::Knee || control == eg::Sustain ? "%" : "ms";
                } else if (index >= EgPitch && index < EgExclude) {
                    unit = index < EgPitch + eg::RiseTime ? "st" : "ms";
                }
                copyText(text, unit, 8);
                return 1;
            }
            case effGetProgramName: copyText(text, "Init", 24); return 1;
            case effGetProgramNameIndexed:
                if (index != 0) return 0;
                copyText(text, "Init", 24);
                return 1;
            case effCanBeAutomated: return 0;
            case effProcessEvents: return 1;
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

    std::atomic<uint32_t> displayEcho_{0};
    audioMasterCallback host_;
    std::array<std::atomic<uint32_t>, paramCount> param_{};
    std::atomic<uint32_t> active_{0}, closing_{0}, sampleRate_{44100}, revision_{1}, stateEpoch_{0};
    std::atomic<uint32_t> copying_{0};
    std::atomic<uint32_t> patternRequest_{0};
    uint32_t audioEpoch_ = 0, audioRevision_ = 0;
    std::array<std::atomic<uint32_t>, (paramCount + 31) / 32> correct_{};
    std::array<std::atomic<uint32_t>, steps> octave_{};
    Pattern pattern_;
    Sequencer sequencer_;
    HostTransport clock_;
    MidiOutput midi_;
    fm2::Editor fm_;
    eg::Operators masterBase_{};
    bool masterActive_ = false;
    uint32_t lastEnvelopeEdit_ = 0;
    pthread_t midiThread_{}, displayThread_{};
    bool opened_ = false, midiStarted_ = false, displayStarted_ = false;
    unsigned slot_ = 0;
    std::mutex stateMutex_;
    PatternFiles files_;
    Chunk chunk_{};
};

}

extern "C" __attribute__((visibility("default"))) AEffect* VSTPluginMain(audioMasterCallback host)
{
    if (!host || !host(nullptr, audioMasterVersion, 0, 0, nullptr, 0)) return nullptr;
    auto* plugin = new (std::nothrow) Plugin(host);
    return plugin ? &plugin->effect : nullptr;
}
