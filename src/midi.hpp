#pragma once

#include "sequencer.hpp"

#include <atomic>
#include <cstdio>
#include <fcntl.h>
#include <pthread.h>
#include <sound/asequencer.h>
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
                port.addr.client = static_cast<uint8_t>(client);
                std::snprintf(port.name, sizeof(port.name), "%.40s MIDI Out", info.name);
                port.capability = SNDRV_SEQ_PORT_CAP_READ | SNDRV_SEQ_PORT_CAP_SUBS_READ;
                port.type = SNDRV_SEQ_PORT_TYPE_MIDI_GENERIC | SNDRV_SEQ_PORT_TYPE_APPLICATION;
                port.midi_channels = 16;
                if (ioctl(fd_, SNDRV_SEQ_IOCTL_SET_CLIENT_INFO, &info) == 0 &&
                    ioctl(fd_, SNDRV_SEQ_IOCTL_CREATE_PORT, &port) == 0) {
                    source_ = port.addr;
                    return;
                }
            }
        }
        close(fd_);
        fd_ = -1;
    }

    ~AlsaPort() { if (fd_ >= 0) close(fd_); }
    bool ready() const { return fd_ >= 0; }

    bool send(Note note) const
    {
        snd_seq_event event{};
        event.type = note.velocity ? SNDRV_SEQ_EVENT_NOTEON : SNDRV_SEQ_EVENT_NOTEOFF;
        event.queue = SNDRV_SEQ_QUEUE_DIRECT;
        event.source = source_;
        event.dest.client = SNDRV_SEQ_ADDRESS_SUBSCRIBERS;
        event.dest.port = SNDRV_SEQ_ADDRESS_UNKNOWN;
        event.data.note.channel = 0; // Channel 1 on the MPC.
        event.data.note.note = note.pitch;
        event.data.note.velocity = note.velocity;
        return write(fd_, &event, sizeof(event)) == sizeof(event);
    }

private:
    int fd_ = -1;
    snd_seq_addr source_{};
};

// Bounded single-producer/single-consumer queue. The producer is the audio callback.
class MidiOutput {
public:
    uint32_t epoch() const { return epoch_.load(std::memory_order_acquire); }
    void cancel() { epoch_.fetch_add(1, std::memory_order_acq_rel); }
    void pulse() { heartbeat_.store(++pulse_, std::memory_order_relaxed); }
    bool ready() const { return ready_.load(std::memory_order_relaxed); }

    bool push(Note note, uint32_t epoch)
    {
        if (!ready()) return false;
        const auto head = head_.load(std::memory_order_relaxed);
        if (head - tail_.load(std::memory_order_acquire) == queue_.size()) {
            cancel(); // Worker releases the actual sounding note and discards the old queue.
            return false;
        }
        queue_[head % queue_.size()] = {note, epoch};
        head_.store(head + 1, std::memory_order_release);
        return true;
    }

    void run(unsigned slot, const std::atomic<uint32_t>& closing)
    {
        AlsaPort port(slot);
        if (!port.ready()) return;
        ready_.store(1, std::memory_order_release);
        uint32_t currentEpoch = epoch(), lastPulse = 0;
        int sounding = -1, idleMs = 120;
        const auto release = [&] {
            if (sounding < 0) return true;
            if (!port.send({static_cast<uint8_t>(sounding), 0})) return false;
            sounding = -1;
            return true;
        };

        while (!closing.load(std::memory_order_acquire)) {
            const auto heartbeat = heartbeat_.load(std::memory_order_relaxed);
            if (heartbeat != lastPulse) idleMs = 0;
            lastPulse = heartbeat;
            const uint32_t nextEpoch = epoch();
            if (nextEpoch != currentEpoch || idleMs >= 120) {
                if (!release()) { pauseMs(1); continue; }
                currentEpoch = nextEpoch;
            }
            for (unsigned budget = 0; budget < queue_.size(); ++budget) {
                const auto tail = tail_.load(std::memory_order_relaxed);
                if (tail == head_.load(std::memory_order_acquire) || currentEpoch != epoch()) break;
                const Message message = queue_[tail % queue_.size()];
                if (message.epoch == currentEpoch && idleMs < 120) {
                    // Retry a failed off before any following on. A failed on can be skipped.
                    if (!release()) break;
                    if (message.note.velocity && port.send(message.note)) sounding = message.note.pitch;
                }
                tail_.store(tail + 1, std::memory_order_release);
            }
            const int delay = idleMs < 120 ? 1 : 4;
            pauseMs(delay);
            idleMs = std::min(idleMs + delay, 120);
        }

        ready_.store(0, std::memory_order_release);
        for (int retry = 0; retry < 20 && !release(); ++retry) pauseMs(1);
    }

private:
    struct Message { Note note; uint32_t epoch; };
    std::array<Message, 64> queue_{};
    std::atomic<uint32_t> head_{0}, tail_{0}, epoch_{0}, heartbeat_{0}, ready_{0};
    uint32_t pulse_ = 0;
};

}
