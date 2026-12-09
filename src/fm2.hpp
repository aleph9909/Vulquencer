#pragma once

#include "envelopes.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>

namespace fm2 {

using Voice = std::array<uint8_t, 140>;
constexpr size_t dxSize = 128;
constexpr int pitchOffset = 102;
using Dump = std::array<uint8_t, 168>;
inline std::array<uint8_t, 6> header(uint8_t channel)
{
    return {0xf0, 0x42, uint8_t(0x30 | (channel - 1)), 0, 1, 0x2f};
}

inline Dump encode(const Voice& voice, uint8_t channel)
{
    const auto prefix = header(channel);
    Dump result{};
    std::copy(prefix.begin(), prefix.end(), result.begin());
    result[6] = 0x42;
    for (unsigned i = 0; i < voice.size(); ++i) {
        const unsigned group = 7 + (i / 7) * 8;
        result[group] |= (voice[i] >> 7) << (i % 7);
        result[group + 1 + i % 7] = voice[i] & 127;
    }
    result.back() = 0xf7;
    return result;
}

inline bool validHeader(const uint8_t* data, unsigned size, uint8_t channel)
{
    const auto prefix = header(channel);
    return size >= 8 && data[size - 1] == 0xf7 && std::equal(prefix.begin(), prefix.end(), data);
}

inline bool decode(const uint8_t* data, unsigned size, uint8_t channel, Voice& voice)
{
    if (size != Dump{}.size() || !validHeader(data, size, channel) || data[6] != 0x42) return false;
    for (unsigned i = 7; i < size - 1; ++i) if (data[i] & 128) return false;
    for (unsigned i = 0; i < voice.size(); ++i) {
        const unsigned group = 7 + (i / 7) * 8;
        voice[i] = data[group + 1 + i % 7] | (((data[group] >> (i % 7)) & 1) << 7);
    }
    return true;
}

inline bool validDx(const uint8_t* dx)
{
    if (std::any_of(dx, dx + dxSize, [](uint8_t v) { return v > 127; })) return false;
    for (int op = 0; op < 6; ++op) {
        const uint8_t* p = dx + 17 * op;
        if (*std::max_element(p, p + 11) > 99 || p[11] > 15 || p[12] > 119 ||
            p[13] > 31 || p[14] > 99 || p[15] > 63 || p[16] > 99) return false;
    }
    return *std::max_element(dx + 102, dx + 110) <= 99 && dx[110] <= 31 && dx[111] <= 15 &&
           *std::max_element(dx + 112, dx + 116) <= 99 && ((dx[116] >> 1) & 7) <= 5 && dx[117] <= 48;
}

enum Control { Output, Coarse, Fine, Detune, Rate1, Rate2, Rate3, Rate4,
               Level1, Level2, Level3, Level4, Mode, Enabled, Algorithm, Feedback };
constexpr int operatorControls = Enabled + 1;
constexpr int voiceFields = operatorControls * 6 + 2;

struct Field { unsigned offset, shift, mask, max; };

inline constexpr Field fields[] = {
    {14, 0, 127, 99}, {15, 1, 31, 31}, {16, 0, 127, 99}, {12, 3, 15, 14},
    {0, 0, 127, 99}, {1, 0, 127, 99}, {2, 0, 127, 99}, {3, 0, 127, 99},
    {4, 0, 127, 99}, {5, 0, 127, 99}, {6, 0, 127, 99}, {7, 0, 127, 99},
    {15, 0, 1, 1}, {133, 0, 1, 1}, {110, 0, 31, 31}, {111, 0, 7, 7}
};

constexpr Field field(int index)
{
    if (index >= operatorControls * 6) return fields[Algorithm + index - operatorControls * 6];
    auto spec = fields[index % operatorControls];
    const int fromLast = 5 - index / operatorControls;
    spec.offset += index % operatorControls == Enabled ? fromLast : 17 * fromLast;
    return spec;
}

constexpr std::array<int, 8> ccNumbers{42, 43, 44, 45, 46, 47, 93, 91};
constexpr int macroCount = ccNumbers.size();
constexpr int algorithmField = 6 * operatorControls;
constexpr unsigned algorithmBit = 1u << macroCount;
constexpr int fieldCount = voiceFields + macroCount;
constexpr unsigned lfoValue(unsigned raw) { return raw * 100 / 128; }

inline void putField(Voice& voice, int index, unsigned value)
{
    const auto spec = field(index);
    voice[spec.offset] = (voice[spec.offset] & ~(spec.mask << spec.shift)) | (value << spec.shift);
}

constexpr int initial(int index)
{
    if (index >= voiceFields) return index < voiceFields + 4 ? 64 : 0;
    if (index == 6 * operatorControls) return 31; // Parallel carriers.
    if (index == 6 * operatorControls + 1) return 0;
    const int op = index / operatorControls;
    const int control = index % operatorControls;
    constexpr int values[] = {0, 1, 0, 7, 99, 55, 50, 65, 99, 83, 75, 0, 0, 1};
    if (control == Coarse) return op + 1;
    if (control == Output && op == 0) return 85;
    return values[control];
}

enum State { Local, Queued, VoiceSent, CcSent, NoPort, SendFailed, NoJack };

class Editor {
public:
    Editor() {
        for (int i = 0; i < fieldCount; ++i) restore(i, initial(i));
    }

    unsigned value(int index) const { return values_[index].load(std::memory_order_relaxed); }
    void setBase(const uint8_t* dx)
    {
        for (size_t i = 0; i < dxSize; ++i)
            base_[i].store(dx ? dx[i] : 0, std::memory_order_relaxed);
        imported_.store(dx != nullptr, std::memory_order_release);
    }

    bool copyBase(uint8_t* out) const
    {
        if (!imported_.load(std::memory_order_acquire)) return false;
        for (size_t i = 0; i < dxSize; ++i) out[i] = base_[i].load(std::memory_order_relaxed);
        return true;
    }

    void importDx(const uint8_t* dx)
    {
        setBase(dx);
        for (int i = 0; i < voiceFields; ++i) {
            const auto f = field(i);
            const unsigned v = f.offset >= dxSize ? 1 : (dx[f.offset] >> f.shift) & f.mask;
            restore(i, std::min(v, f.max));
        }
        for (int i = 0; i < macroCount; ++i) restore(voiceFields + i, initial(voiceFields + i));
        // Invert the 7-bit CC scale so re-encoding reproduces either LFO field exactly.
        restore(voiceFields + 4, (dx[112] * 128 + 99) / 100);
        restore(voiceFields + 5, (dx[114] * 128 + 99) / 100);
    }

    eg::Envelope envelope(int op) const
    {
        eg::Envelope result;
        const int offset = op * operatorControls + Rate1;
        for (int i = 0; i < 4; ++i) {
            result.rates[i] = value(offset + i);
            result.levels[i] = value(offset + 4 + i);
        }
        return result;
    }

    eg::Envelope pitchEnvelope() const
    {
        if (!imported_.load(std::memory_order_acquire)) return {};
        eg::Envelope result;
        for (int i = 0; i < 4; ++i) {
            result.rates[i] = base_[pitchOffset + i].load(std::memory_order_relaxed);
            result.levels[i] = base_[pitchOffset + 4 + i].load(std::memory_order_relaxed);
        }
        return result;
    }

    // Publish one revision for a preset or multi-operator gesture. A MIDI
    // worker already packing a voice will discard a partially edited packet.
    unsigned setEnvelopes(const eg::Operators& envelopes, unsigned mask)
    {
        envelopeEpoch_.fetch_add(1, std::memory_order_acq_rel);
        unsigned changed = 0;
        for (int op = 0; op < 6; ++op) {
            if (!(mask & (1u << op))) continue;
            const auto& next = envelopes[op];
            const int offset = op * operatorControls + Rate1;
            for (int i = 0; i < 8; ++i) {
                const unsigned v = i < 4 ? next.rates[i] : next.levels[i - 4];
                if (values_[offset + i].exchange(v, std::memory_order_relaxed) != v)
                    changed |= 1u << op;
            }
        }
        if (changed) revision_.fetch_add(1, std::memory_order_release);
        envelopeEpoch_.fetch_add(1, std::memory_order_release);
        return changed;
    }

    bool setPitchEnvelope(const eg::Envelope& next)
    {
        const auto current = pitchEnvelope();
        if (current.rates == next.rates && current.levels == next.levels) return false;
        envelopeEpoch_.fetch_add(1, std::memory_order_acq_rel);
        if (imported_.load(std::memory_order_relaxed)) {
            for (int i = 0; i < 4; ++i) {
                base_[pitchOffset + i].store(next.rates[i], std::memory_order_relaxed);
                base_[pitchOffset + 4 + i].store(next.levels[i], std::memory_order_relaxed);
            }
        } else {
            // Use the existing packed DX payload so pitches also round-trip
            // through older versions of the patch and project formats.
            auto bytes = defaultVoice();
            std::copy(next.rates.begin(), next.rates.end(), bytes.begin() + pitchOffset);
            std::copy(next.levels.begin(), next.levels.end(), bytes.begin() + pitchOffset + 4);
            setBase(bytes.data());
        }
        revision_.fetch_add(1, std::memory_order_release);
        envelopeEpoch_.fetch_add(1, std::memory_order_release);
        return true;
    }

    bool armed() const { return armed_.load(std::memory_order_acquire); }
    int status() const { return status_.load(std::memory_order_acquire); }

    void arm(bool enabled)
    {
        if (armed_.exchange(enabled, std::memory_order_acq_rel) == unsigned(enabled)) return;
        if (enabled) {
            recall_.fetch_add(1, std::memory_order_release);
            revision_.fetch_add(1, std::memory_order_release);
        }
        else status_.store(Local, std::memory_order_release);
    }

    bool set(int index, unsigned v)
    {
        if (values_[index].exchange(v, std::memory_order_relaxed) == v) return false;
        if (index == algorithmField)
            macros_.fetch_or(algorithmBit, std::memory_order_release);
        else if (index >= voiceFields)
            macros_.fetch_or(1u << (index - voiceFields), std::memory_order_release);
        else
            revision_.fetch_add(1, std::memory_order_release);
        return true;
    }

    void restore(int index, unsigned v) { values_[index].store(v, std::memory_order_relaxed); }
    void expediteRecall() { expedited_.store(1, std::memory_order_release); }

    void disarm()
    {
        armed_.store(0, std::memory_order_release);
        expedited_.store(0, std::memory_order_release);
        macros_.store(0, std::memory_order_release);
        generation_.fetch_add(1, std::memory_order_release);
        status_.store(Local, std::memory_order_release);
    }

    // Operator changes replace the edit buffer. Wait for a pause in the
    // gesture so a continuous drag does not repeatedly reload the sound.
    template <typename SendVoice, typename SendCC>
    void service(unsigned channel, uint32_t now, bool online, SendVoice sendVoice, SendCC sendCC)
    {
        if (!online) {
            status_.store(NoPort, std::memory_order_release);
            return;
        }
        const auto generation = generation_.load(std::memory_order_acquire);
        if (workerGeneration_ != generation || ccChannel_ != channel) {
            retryCC_ = 0;
            controlsDue_ = false;
            restoreKnobs_ = true;
            workerGeneration_ = generation;
            ccChannel_ = channel;
        }
        if (!armed()) controlsDue_ = false;
        // A 168-byte DIN dump takes about 54 ms on the wire. Retain dirty
        // controls until the receiver has had time to load the voice.
        // Read the current values at replay time, including mid-dump edits.
        if (controlsDue_ && now - lastSend_ < 65) return;
        const bool finishingVoice = controlsDue_;
        auto pending = macros_.exchange(0, std::memory_order_acquire);
        if (finishingVoice) {
            // The voice contains the envelope, algorithm and LFO values.
            // Only an explicit recall needs the two CC-only effects. Finish
            // a recall with the shared Algorithm selector on the FM2 panel.
            if (restoreKnobs_) pending |= (3u << 6) | algorithmBit;
            restoreKnobs_ = false;
            controlsDue_ = false;
        }
        if (retryCC_ && now - lastCcFailure_ >= 250) pending |= retryCC_;
        if (pending) {
            while (pending) {
                const unsigned control = __builtin_ctz(pending);
                const unsigned bit = 1u << control;
                retryCC_ &= ~bit;
                const bool algorithm = bit == algorithmBit;
                const unsigned raw = algorithm ? 4 * value(algorithmField) : value(voiceFields + control);
                const unsigned number = algorithm ? 48 : ccNumbers[control];
                if (!sendCC(channel, number, control < 4 ? std::max(1u, raw) : raw)) {
                    retryCC_ |= bit;
                    lastCcFailure_ = now;
                }
                pending &= ~bit;
            }
            status_.store(retryCC_ ? SendFailed : finishingVoice ? VoiceSent : CcSent,
                          std::memory_order_release);
        }

        const auto revision = revision_.load(std::memory_order_acquire);
        if (!armed()) {
            pendingVoice_ = false;
            return;
        }
        if (seen_ != revision || channel_ != channel) {
            seen_ = revision;
            channel_ = channel;
            since_ = now;
            pendingVoice_ = true;
            status_.store(Queued, std::memory_order_release);
        }
        if (!pendingVoice_ || (now - since_ < 75 && !expedited_.load(std::memory_order_acquire)) || (attempted_ && now - lastSend_ < interval_)) return;
        const auto recall = recall_.load(std::memory_order_acquire);
        const auto envelopeEpoch = envelopeEpoch_.load(std::memory_order_acquire);
        if (envelopeEpoch & 1) return;
        const auto packet = encode(voice(), channel);
        std::atomic_thread_fence(std::memory_order_acq_rel);
        if (!armed() || envelopeEpoch_.load(std::memory_order_acquire) != envelopeEpoch ||
            revision_.load(std::memory_order_acquire) != revision) return;
        expedited_.exchange(0, std::memory_order_acq_rel);
        const auto result = sendVoice(packet.data(), packet.size());
        status_.store(result, std::memory_order_release);
        sentBefore_ = result == VoiceSent;
        controlsDue_ = sentBefore_;
        if (sentBefore_ && recall != lastRecall_) {
            restoreKnobs_ = true;
            lastRecall_ = recall;
        }
        interval_ = sentBefore_ ? 120 : 500;
        attempted_ = true;
        lastSend_ = now;
        pendingVoice_ = !sentBefore_;
    }

private:
    static Voice defaultVoice()
    {
        Voice bytes{};
        bytes[117] = 24;
        constexpr char name[] = "VULQUENCER";
        std::copy_n(name, 10, bytes.begin() + 118);
        return bytes;
    }

    Voice voice() const
    {
        auto bytes = defaultVoice();
        copyBase(bytes.data());
        for (int i = 0; i < voiceFields; ++i) putField(bytes, i, value(i));
        for (int i = 0; i < 4; ++i) bytes[128 + i] = value(voiceFields + i);
        // The two LFO CCs cover the patch's 0–99 parameter range.
        bytes[112] = lfoValue(value(voiceFields + 4));
        bytes[114] = lfoValue(value(voiceFields + 5));
        bytes[132] = 4; // Center octave.
        return bytes;
    }

    std::array<std::atomic<uint8_t>, dxSize> base_{};
    std::atomic<uint32_t> imported_{0};
    std::array<std::atomic<uint32_t>, fieldCount> values_{};
    std::atomic<uint32_t> armed_{0}, macros_{0}, revision_{0}, status_{Local}, envelopeEpoch_{0};
    std::atomic<uint32_t> recall_{0}, expedited_{0};
    uint32_t lastRecall_ = 0;
    bool restoreKnobs_ = true;
    uint32_t seen_ = 0, since_ = 0, lastSend_ = 0;
    std::atomic<uint32_t> generation_{0};
    uint32_t workerGeneration_ = 0, retryCC_ = 0, lastCcFailure_ = 0, interval_ = 120;
    unsigned channel_ = 0, ccChannel_ = 0;
    bool attempted_ = false, controlsDue_ = false;
    bool pendingVoice_ = false, sentBefore_ = false;
};

}
