#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

namespace step32 {

struct Step {
    uint8_t note = 60;
    bool enabled = false;
    uint8_t velocity = 100, chance = 100, up = 0, down = 0, gate = 0;
};
struct Pattern {
    std::array<Step, 64> steps{};
    int length = 32;
    int gate = 65;
};

struct Transport {
    double position = 0, bpm = 120;
    double loopStart = 0, loopEnd = 0;
    bool playing = false, locate = false;
};

struct Note {
    uint8_t pitch;
    uint8_t velocity; // Zero means note-off.
};

class Sequencer {
public:
    // The host owns the clock. A step is a sixteenth note, indexed from song zero.
    // The high-water mark absorbs sub-block PPQ jitter and small tempo backtracks.
    template<class Send>
    int block(const Transport& time, double rate, int frames, const Pattern& pattern, Send send)
    {
        if (!time.playing || !std::isfinite(time.position) || std::abs(time.position) > 1e9 ||
            !(time.bpm >= 10 && time.bpm <= 999) || !(rate >= 8000 && rate <= 384000) || frames <= 0) {
            stop(send);
            return -1;
        }

        const double span = frames * time.bpm / (60 * rate);
        if (span > 1.0) {
            stop(send);
            return -1;
        }

        const auto position = time.position;
        const bool loop = std::isfinite(time.loopStart) && std::isfinite(time.loopEnd) &&
                          std::abs(time.loopStart) <= 1e9 && std::abs(time.loopEnd) <= 1e9 &&
                          time.loopEnd - time.loopStart >= 0.25 &&
                          position >= time.loopStart - jitter && position < time.loopEnd + jitter;
        const bool sameLoop = loop && loopStart_ == time.loopStart && loopEnd_ == time.loopEnd;
        const bool wrapped = running_ && anticipatedWrap_ && sameLoop &&
                             std::abs(position - covered_) <= jitter * 2;
        if (running_ && anticipatedWrap_ && sameLoop && !wrapped &&
            position >= time.loopEnd - jitter && !time.locate) {
            // Host still reports the end of a block whose wrap was already covered.
            return playhead_;
        }

        const bool tempoChanged = running_ && std::abs(time.bpm - bpm_) > 0.0001;
        const bool seek = !running_ || (!wrapped &&
            (std::abs(position - covered_) > 1.0 ||
             (time.locate && std::abs(position - covered_) > jitter) ||
             (!tempoChanged && position < previous_ - jitter)));
        if (seek) {
            stop(send);
            covered_ = position - jitter;
            if (loop) covered_ = std::max(covered_, time.loopStart);
        } else if (position > covered_ + 0.02) {
            // Skip stale steps after a forward host jump.
            release(send);
            covered_ = position - jitter;
        }

        running_ = true;
        anticipatedWrap_ = false;
        previous_ = position;
        bpm_ = time.bpm;
        loopStart_ = loop ? time.loopStart : 0;
        loopEnd_ = loop ? time.loopEnd : 0;

        double end = position + span;
        if (loop && end >= time.loopEnd - epsilon && covered_ < time.loopEnd) {
            playSpan(covered_, time.loopEnd, pattern, send);
            release(send);
            const double afterWrap = std::max(0.0, end - time.loopEnd);
            covered_ = time.loopStart;
            end = covered_ + afterWrap;
            // A maximum-size accepted span can cross a short loop a few times.
            while (end >= time.loopEnd - epsilon) {
                playSpan(covered_, time.loopEnd, pattern, send);
                release(send);
                end = time.loopStart + std::max(0.0, end - time.loopEnd);
            }
            anticipatedWrap_ = true;
        }
        if (end > covered_) {
            playSpan(covered_, end, pattern, send);
            covered_ = end;
        }
        const double displayPosition = anticipatedWrap_ ? end : position;
        playhead_ = index(static_cast<int64_t>(std::floor(displayPosition * 4 + epsilon)), pattern.length);
        return playhead_;
    }

    template<class Send> void stop(Send send)
    {
        release(send);
        running_ = false;
        anticipatedWrap_ = false;
        playhead_ = -1;
    }

private:
    static constexpr double jitter = 0.002;
    static constexpr double epsilon = 1e-9;

    static int index(int64_t step, int length)
    {
        const int remainder = static_cast<int>(step % length);
        return remainder < 0 ? remainder + length : remainder;
    }

    template<class Send> void release(Send send)
    {
        if (sounding_ >= 0) send(Note{static_cast<uint8_t>(sounding_), 0});
        sounding_ = -1;
    }

    template<class Send>
    void playSpan(double from, double to, const Pattern& pattern, Send send)
    {
        if (to <= from + epsilon) return;
        auto step = static_cast<int64_t>(std::ceil((from - epsilon) * 4));
        for (double beat = step * 0.25; beat < to - epsilon; beat += 0.25, ++step) {
            release(send);
            const Step cell = pattern.steps[index(step, pattern.length)];
            if (!cell.enabled || !cell.chance || (cell.chance < 100 && percent() >= cell.chance)) continue;
            int pitch = cell.note;
            if (cell.up || cell.down) {
                const unsigned roll = percent();
                if (roll < cell.up && pitch <= 115) pitch += 12;
                else if (roll >= cell.up && roll < unsigned(cell.up + cell.down) && pitch >= 12) pitch -= 12;
            }
            if (send(Note{static_cast<uint8_t>(pitch), cell.velocity})) {
                sounding_ = pitch;
                offAt_ = beat + (cell.gate ? cell.gate : pattern.gate) * 0.0025;
            }
        }
        if (sounding_ >= 0 && offAt_ < to - epsilon) release(send);
    }

    // Xorshift32 with multiply-high mapping. Only the audio thread owns this state.
    unsigned percent()
    {
        random_ ^= random_ << 13;
        random_ ^= random_ >> 17;
        random_ ^= random_ << 5;
        return static_cast<unsigned>((uint64_t(random_) * 100) >> 32);
    }
    uint32_t random_ = 0x816527cd;
    double covered_ = 0, previous_ = 0, bpm_ = 120, offAt_ = 0;
    double loopStart_ = 0, loopEnd_ = 0;
    int sounding_ = -1, playhead_ = -1;
    bool running_ = false, anticipatedWrap_ = false;
};

}
