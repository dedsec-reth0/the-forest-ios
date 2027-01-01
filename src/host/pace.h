// Which steady rate the game is held to: the player's limit, or 60, 40 or 30, which divide a 120 Hz screen evenly.
// Decided by the frames that came late in play. A load or a single hitch says nothing about the rate and is left out.
// GPU time is no help here: the phone lowers the clocks until the work just fits, so at 30 it looks fully busy as well.
#pragma once
#include <algorithm>
#include <cmath>

namespace native {
// How many refreshes of a 120 Hz screen the picture in between stays (upscale.h). refreshes: a frame's length now.
// Each of the two pictures is held that long, so both together stay a refresh below the frame's length, unless the limit
// is that slow by itself: else one slow second (2 + 2 refreshes) would keep a game at 30 that could do 45.
inline double FirstPart(double refreshes, int limit) {
    const double free = std::max(refreshes - 1, limit > 0 ? 120.0 / limit : 1.0);
    return std::max(1.0, std::floor(std::min(refreshes, free) / 2 + 0.25));
}
// Could the next rate up be held? Asked of every frame. slept: it was done before its time. That alone is not enough: with
// pictures in between the screen does the waiting, the pacing never sleeps, and the test phone stayed at 30 for seven minutes
// with half of the GPU idle (2026-12-29). work: seconds the frame took without the waits; gpu: seconds of GPU a frame.
// 30 to 40 is tried whatever the GPU says, its clock follows the work; a try that fails is repeated ever more rarely.
inline bool Spare(bool slept, int limit, double work, double gpu) {
    return slept || limit <= 30 && work < 0.9 / 40 || limit > 30 && limit <= 40 && work < 0.9 / 60 && gpu < 0.7 / 40;
}
struct Pace {
    int step = 0;  // 0: the limit itself, else 60, 40 or 30
    bool two = true;  // at 40: two pictures in between, else one. The second costs 3 to 6 ms of a hot GPU, so it goes before the rate does
    // One frame. now: seconds; early: it was done before its time; only_sixty: the screen cannot show 40 evenly.
    // limit: the rate now, most: the player's own limit.
    // Returns true when the rate changed.
    bool Frame(double now, bool early, int limit, bool only_sixty, int most = 60, double gpu = 0) {
        if (last_ < 0) { last_ = now; Rest(now, 2); return false; }
        const double took = now - last_;
        last_ = now;
        if (took > 0.15) {  // a load, a scene change, a hitch
            if (took > 1) { wait_ = kFirstWait; retry_at_ = now; }  // another place: what was learnt before it does not count
            Rest(now, took > 1 ? 4 : 1);
            return false;
        }
        if (now < rest_until_) return false;
        if (frames_ == 0) start_ = now - took;
        ++frames_;
        early_ += early;
        const double secs = now - start_;
        if (secs < 2) return false;
        const double fps = frames_ / secs;
        const bool spare = early_ > frames_ * 8 / 10, late = fps < limit * (limit == 40 ? 0.85 : 0.9);  // 34 of 40 is still better than 30
        frames_ = early_ = 0;
        late_ = late ? late_ + 1 : 0;
        spare_ = spare ? spare_ + 1 : 0;
        if (limit == 40 && two && late_ >= 1) {
            two = false; two_at_ = now + two_wait_; two_wait_ = std::min(two_wait_ * 2, 480.0);
            Rest(now, 1);
            return false;
        }
        if (limit == 40 && !two && !late && !trying_ && now >= two_at_ && gpu > 0 && gpu < 0.5 / 40) two = true;
        if (late_ >= (trying_ ? 2 : 3) && limit > 30) {  // 6 s in a row; a try is given up sooner
            if (trying_) { wait_ = std::min(wait_ * 2, 120.0); retry_at_ = now + wait_; }
            else retry_at_ = now + wait_;
            const int down = fps >= 54 && limit > 60 ? 60 : fps >= 34 && limit > 40 && !only_sixty ? 40 : 30;
            was = fps;
            return Go(now, down, false);
        }
        if (trying_ && !late && now - changed_ > 10) { trying_ = false; wait_ = kFirstWait; }  // the step up held
        if (step && spare_ >= 1 && now >= retry_at_) {
            was = fps;
            if (step < 40 && two) { two = false; two_at_ = now + two_wait_; }  // the try has one thing to prove
            return Go(now, step < 40 && !only_sixty ? 40 : step < 60 && most > 60 ? 60 : 0, true);
        }
        return false;
    }
    double was = 0;  // frames per second before the latest change
private:
    static constexpr double kFirstWait = 8;
    double last_ = -1, start_ = 0, rest_until_ = 0, changed_ = 0, retry_at_ = 0, wait_ = kFirstWait, two_at_ = 0, two_wait_ = 60;
    int frames_ = 0, early_ = 0, late_ = 0, spare_ = 0;
    bool trying_ = false;
    void Rest(double now, double secs) { rest_until_ = std::max(rest_until_, now + secs); frames_ = early_ = late_ = spare_ = 0; }
    bool Go(double now, int to, bool up) {
        step = to; trying_ = up; changed_ = now;
        Rest(now, 1);  // the clocks need a moment to follow
        return true;
    }
};
}  // namespace native
