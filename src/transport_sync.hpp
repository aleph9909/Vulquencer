#pragma once

#include "sequencer.hpp"
#include "../vendor/mpc_vst2_abi.h"

namespace step32 {

class HostTransport {
public:
    Transport read(const VstTimeInfo* time, double rate, int frames)
    {
        const int flags = time ? time->flags : 0;
        const bool playing = flags & kVstTransportPlaying;
        const bool changed = flags & kVstTransportChanged;
        const int timing = kVstTempoValid | kVstPpqPosValid;
        if (time && (flags & timing) == timing && std::isfinite(time->ppqPos) &&
            std::abs(time->ppqPos) <= 1e9 && time->tempo >= 10 && time->tempo <= 999) {
            if (!playing) return reset();
            last_ = {time->ppqPos, time->tempo, 0, 0, true, changed};
            const int cycling = kVstTransportCycleActive | kVstCyclePosValid;
            if ((flags & cycling) == cycling) {
                last_.loopStart = time->cycleStartPos;
                last_.loopEnd = time->cycleEndPos;
            }
            gap_ = 0;
            next_ = advance(last_, frames / rate);
            return last_;
        }
        // Bridge brief missing time info without releasing notes or resetting
        // the pattern. Honor a reported stop and bound any free-running audio.
        if (!last_.playing || (changed && !playing) || gap_ + frames / rate > 0.1)
            return reset();
        gap_ += frames / rate;
        last_.position = next_;
        last_.locate = false;
        next_ = advance(last_, frames / rate);
        return last_;
    }

    Transport reset()
    {
        last_ = {};
        gap_ = 0;
        return last_;
    }

private:
    static double advance(const Transport& time, double seconds)
    {
        const auto next = time.position + seconds * time.bpm / 60;
        const auto cycle = time.loopEnd - time.loopStart;
        if (std::isfinite(cycle) && cycle >= 0.25 && time.position >= time.loopStart &&
            time.position < time.loopEnd && next >= time.loopEnd)
            return time.loopStart + std::fmod(next - time.loopStart, cycle);
        return next;
    }

    Transport last_{};
    double next_ = 0, gap_ = 0;
};

}
