#pragma once

#include "sequencer.hpp"

#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <pthread.h>
#include <sound/asequencer.h>
#include <string_view>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>

namespace step32 {

static_assert(std::atomic<uint32_t>::is_always_lock_free);
static_assert(sizeof(snd_seq_event) == 28, "ALSA legacy sequencer packet size");

inline void pauseMs(int ms)
{
    const timespec wait{0, ms * 1000000L};
    nanosleep(&wait, nullptr);
}

inline bool startWorker(pthread_t& thread, void* (*entry)(void*), void* self)
{
    pthread_attr_t attr;
    if (pthread_attr_init(&attr) != 0) return false;
    const sched_param priority{};
    const bool started = pthread_attr_setstacksize(&attr, 128 * 1024) == 0 &&
                         pthread_attr_setinheritsched(&attr, PTHREAD_EXPLICIT_SCHED) == 0 &&
                         pthread_attr_setschedpolicy(&attr, SCHED_OTHER) == 0 &&
                         pthread_attr_setschedparam(&attr, &priority) == 0 &&
                         pthread_create(&thread, &attr, entry, self) == 0;
    pthread_attr_destroy(&attr);
    return started;
}

enum Output { VolcaOutput, SecondOutput, OutputCount };
enum class PatchResult { Sent, NoJack, Failed };
using Channels = std::array<uint8_t, OutputCount>; // MIDI channel 1–16. Zero disables an output.

// Use the kernel's public ALSA sequencer ABI. Only the MIDI worker touches it.
class AlsaPort {
public:
    explicit AlsaPort(unsigned slot)
    {
        fd_ = open("/dev/snd/seq", O_RDWR | O_NONBLOCK | O_CLOEXEC);
        if (fd_ < 0) return;
        int client = -1;
        snd_seq_port_info port{};
        snd_seq_client_info info{};
        if (ioctl(fd_, SNDRV_SEQ_IOCTL_CLIENT_ID, &client) == 0 && client >= 0 &&
            client < SNDRV_SEQ_ADDRESS_UNKNOWN) {
            info.client = client;
            if (ioctl(fd_, SNDRV_SEQ_IOCTL_GET_CLIENT_INFO, &info) == 0) {
                if (slot == 1) std::snprintf(info.name, sizeof(info.name), "Step 32");
                else std::snprintf(info.name, sizeof(info.name), "Step 32 %u", slot);
                if (ioctl(fd_, SNDRV_SEQ_IOCTL_SET_CLIENT_INFO, &info) == 0 &&
                    createOutput(port, client, info.name, "MIDI Out", VolcaOutput)) {
                    createOutput(port, client, info.name, "Note B", SecondOutput);
                    return;
                }
            }
        }
        close(fd_);
        fd_ = -1;
    }

    ~AlsaPort() { if (fd_ >= 0) close(fd_); }
    bool ready() const { return fd_ >= 0; }

    PatchResult sendPatch(const uint8_t* data, unsigned size, snd_seq_addr jack) const
    {
        if (!ready() || size > 168) return PatchResult::Failed;
        if (jack.client == SNDRV_SEQ_ADDRESS_UNKNOWN) return PatchResult::NoJack;
        snd_seq_event event{};
        event.type = SNDRV_SEQ_EVENT_SYSEX;
        event.flags = SNDRV_SEQ_EVENT_LENGTH_VARIABLE;
        event.queue = SNDRV_SEQ_QUEUE_DIRECT;
        event.source = sources_[VolcaOutput];
        event.dest = jack;
        event.data.ext.len = size;
        std::array<uint8_t, sizeof(event) + 168> packet{};
        std::memcpy(packet.data(), &event, sizeof(event));
        std::memcpy(packet.data() + sizeof(event), data, size);
        const auto bytes = write(fd_, packet.data(), sizeof(event) + size);
        return bytes == static_cast<ssize_t>(sizeof(event) + size) ? PatchResult::Sent : PatchResult::Failed;
    }

    bool stopNeedsRetry(bool outB) const
    {
        if (!ready()) return false;
        const auto jack = findMpcJack(outB);
        if (jack.client == SNDRV_SEQ_ADDRESS_UNKNOWN) return false;
        snd_seq_event event{};
        event.type = SNDRV_SEQ_EVENT_STOP;
        event.queue = SNDRV_SEQ_QUEUE_DIRECT;
        event.source = sources_[VolcaOutput];
        event.dest = jack;
        const auto sent = write(fd_, &event, sizeof(event));
        return sent < 0 && (errno == EAGAIN || errno == EINTR);
    }

    bool sendCC(uint8_t channel, uint8_t controller, uint8_t value, snd_seq_addr jack) const
    {
        if (!ready() || jack.client == SNDRV_SEQ_ADDRESS_UNKNOWN) return false;
        snd_seq_event event{};
        event.type = SNDRV_SEQ_EVENT_CONTROLLER;
        event.queue = SNDRV_SEQ_QUEUE_DIRECT;
        event.source = sources_[VolcaOutput];
        event.dest = jack;
        event.data.control.channel = channel - 1;
        event.data.control.param = controller;
        event.data.control.value = value;
        return write(fd_, &event, sizeof(event)) == sizeof(event);
    }

    bool send(Note note, uint8_t channel, Output output) const
    {
        if (!ready() || !enabled_[output]) return false;
        snd_seq_event event{};
        event.type = note.velocity ? SNDRV_SEQ_EVENT_NOTEON : SNDRV_SEQ_EVENT_NOTEOFF;
        event.queue = SNDRV_SEQ_QUEUE_DIRECT;
        event.source = sources_[output];
        event.dest.client = SNDRV_SEQ_ADDRESS_SUBSCRIBERS;
        event.dest.port = SNDRV_SEQ_ADDRESS_UNKNOWN;
        event.data.note.channel = channel - 1;
        event.data.note.note = note.pitch;
        event.data.note.velocity = note.velocity;
        return write(fd_, &event, sizeof(event)) == sizeof(event);
    }

    snd_seq_addr findMpcJack(bool outB) const
    {
        constexpr snd_seq_addr missing{SNDRV_SEQ_ADDRESS_UNKNOWN, SNDRV_SEQ_ADDRESS_UNKNOWN};
        if (!ready()) return missing;
        snd_seq_addr found = missing;
        const auto* shortName = outB ? "MPC MIDI Port B" : "MPC MIDI Port A";
        const auto* fullName = outB ? "MPC Live Controller MPC MIDI Port B" : "MPC Live Controller MPC MIDI Port A";
        snd_seq_client_info client{};
        client.client = -1;
        while (ioctl(fd_, SNDRV_SEQ_IOCTL_QUERY_NEXT_CLIENT, &client) == 0) {
            // The hardware jack and the MPC application's relay may share a
            // name. Only kernel hardware clients are eligible.
            if (client.client <= 0 || client.client >= SNDRV_SEQ_ADDRESS_UNKNOWN ||
                client.type != KERNEL_CLIENT) continue;
            snd_seq_port_info port{};
            port.addr.client = static_cast<uint8_t>(client.client);
            port.addr.port = 255; // ALSA's initial cursor, before port 0.
            while (ioctl(fd_, SNDRV_SEQ_IOCTL_QUERY_NEXT_PORT, &port) == 0) {
                if (!(port.capability & SNDRV_SEQ_PORT_CAP_WRITE)) continue;
                std::string_view name(port.name, strnlen(port.name, sizeof(port.name)));
                while (!name.empty() && name.back() == ' ') name.remove_suffix(1);
                if (name != shortName && name != fullName) continue;
                if (found.client != SNDRV_SEQ_ADDRESS_UNKNOWN) return missing;
                found = port.addr;
            }
        }
        return found;
    }

private:
    bool createOutput(snd_seq_port_info& port, int client, const char* name, const char* suffix, Output output)
    {
        port = {};
        port.addr.client = static_cast<uint8_t>(client);
        std::snprintf(port.name, sizeof(port.name), "%.40s %s", name, suffix);
        port.capability = SNDRV_SEQ_PORT_CAP_READ | SNDRV_SEQ_PORT_CAP_SUBS_READ;
        port.type = SNDRV_SEQ_PORT_TYPE_MIDI_GENERIC | SNDRV_SEQ_PORT_TYPE_APPLICATION;
        port.midi_channels = 16;
        if (ioctl(fd_, SNDRV_SEQ_IOCTL_CREATE_PORT, &port) != 0) return false;
        sources_[output] = port.addr;
        enabled_[output] = true;
        return true;
    }

    int fd_ = -1;
    std::array<snd_seq_addr, OutputCount> sources_{};
    std::array<bool, OutputCount> enabled_{};
};

// Bounded single-producer/single-consumer queue. The producer is the audio callback.
class MidiOutput {
public:
    uint32_t epoch() const { return epoch_.load(std::memory_order_acquire); }
    void cancel() { epoch_.fetch_add(1, std::memory_order_acq_rel); }
    void pulse(bool outB, unsigned fmChannel)
    {
        playingRoute_.store(fmChannel ? (outB ? 16 : 0) + fmChannel : 33, std::memory_order_release);
        heartbeat_.store(++pulse_, std::memory_order_release);
    }
    void stopTransport()
    {
        const auto route = playingRoute_.exchange(0, std::memory_order_acq_rel);
        if (route) {
            cancel();
            if (route <= 32) stops_.fetch_or(1u << (route - 1), std::memory_order_release);
        }
    }
    bool ready() const { return ready_.load(std::memory_order_relaxed); }

    bool push(Note note, uint32_t epoch, Channels channels)
    {
        if (!ready()) return false;
        const auto head = head_.load(std::memory_order_relaxed);
        if (head - tail_.load(std::memory_order_acquire) == queue_.size()) {
            cancel(); // Worker releases the actual sounding note and discards the old queue.
            return false;
        }
        queue_[head % queue_.size()] = {note, epoch, channels};
        head_.store(head + 1, std::memory_order_release);
        return true;
    }

    template <typename Service>
    void run(unsigned slot, const std::atomic<uint32_t>& closing, Service service)
    {
        AlsaPort port(slot);
        ready_.store(port.ready(), std::memory_order_release);
        uint32_t currentEpoch = epoch(), lastPulse = 0;
        struct Held { uint8_t pitch = 0, channel = 0; bool releasePending = false; };
        std::array<Held, OutputCount> held{};
        std::array<uint32_t, OutputCount> consumed{};
        int idleMs = 120;
        bool idleFlushed = true;
        const auto release = [&] (Output output) {
            auto& note = held[output];
            if (!note.channel) return true;
            if (!port.send({note.pitch, 0}, note.channel, output)) {
                note.releasePending = true;
                return false;
            }
            note = {};
            return true;
        };

        std::array<unsigned, 2> stopAttempts{};
        std::array<unsigned, 32> releaseAttempts{};
        uint32_t pendingReleases = 0;
        const auto sendStops = [&] {
            const auto requests = stops_.exchange(0, std::memory_order_acquire);
            const bool restarted = playingRoute_.load(std::memory_order_acquire) != 0;
            if (restarted) pendingReleases = 0;
            pendingReleases |= requests;
            for (auto bits = pendingReleases; bits; bits &= bits - 1) {
                const unsigned index = __builtin_ctz(bits);
                const unsigned bit = 1u << index;
                if (requests & bit) releaseAttempts[index] = 4;
                const auto jack = port.findMpcJack(index >= 16);
                if (port.sendCC(1 + index % 16, 123, 0, jack) || --releaseAttempts[index] == 0)
                    pendingReleases &= ~bit;
            }
            for (unsigned jack = 0; jack < stopAttempts.size(); ++jack) {
                auto& attempts = stopAttempts[jack];
                if (requests & (0xffffu << (16 * jack))) attempts = 4;
                else if (restarted) attempts = 0;
                if (attempts) attempts = port.stopNeedsRetry(jack == 1) ? attempts - 1 : 0;
            }
        };

        while (!closing.load(std::memory_order_acquire)) {
            const auto heartbeat = heartbeat_.load(std::memory_order_relaxed);
            if (heartbeat != lastPulse) { idleMs = 0; idleFlushed = false; }
            lastPulse = heartbeat;
            if (idleMs == 120 && !idleFlushed) {
                stopTransport();
                idleFlushed = true;
            }
            const uint32_t nextEpoch = epoch();
            const bool flush = nextEpoch != currentEpoch || idleMs >= 120;
            currentEpoch = nextEpoch;
            const auto head = head_.load(std::memory_order_acquire);
            std::array<bool, OutputCount> blocked{};
            for (int i = 0; i < OutputCount; ++i) {
                if (flush || held[i].releasePending) blocked[i] = !release(static_cast<Output>(i));
            }
            sendStops();
            for (size_t budget = 0; budget < queue_.size() && currentEpoch == epoch(); ++budget) {
                bool advanced = false;
                for (int i = 0; i < OutputCount; ++i) {
                    auto& cursor = consumed[i];
                    if (cursor == head) continue;
                    const auto& message = queue_[cursor % queue_.size()];
                    if (message.epoch == currentEpoch && idleMs < 120) {
                        const auto output = static_cast<Output>(i);
                        if (blocked[i]) continue;
                        if (!release(output)) {
                            blocked[i] = true;
                            continue;
                        }
                        const auto channel = message.channels[i];
                        if (channel && message.note.velocity && port.send(message.note, channel, output))
                            held[i] = {message.note.pitch, channel, false};
                    }
                    ++cursor;
                    advanced = true;
                }
                if (!advanced) break;
            }
            // Only free slots processed by both outputs. Unsigned differences
            // work even when the queue positions wrap around.
            tail_.store(head - std::max(head - consumed[0], head - consumed[1]), std::memory_order_release);
            service(port);
            const int delay = idleMs < 120 ? 1 : 4;
            pauseMs(delay);
            idleMs = std::min(idleMs + delay, 120);
        }

        stopTransport();
        ready_.store(0, std::memory_order_release);
        for (int retry = 0; retry < 20; ++retry) {
            const bool first = release(VolcaOutput);
            const bool second = release(SecondOutput);
            sendStops();
            if (first && second && !pendingReleases && !stopAttempts[0] && !stopAttempts[1]) break;
            pauseMs(1);
        }
    }

private:
    struct Message { Note note; uint32_t epoch; Channels channels; };
    std::array<Message, 64> queue_{};
    std::atomic<uint32_t> head_{0}, tail_{0}, epoch_{0}, heartbeat_{0}, ready_{0};
    std::atomic<uint32_t> playingRoute_{0}, stops_{0};
    uint32_t pulse_ = 0;
};

}
