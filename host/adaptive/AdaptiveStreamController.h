// AdaptiveStreamController — closed-loop operating-point controller for the
// MS2109 / MS2109S MJPEG capture path (Linux FFmpeg backend & Windows MF).
//
// Background (see reports/fedora-flicker-2026-12-21/README.md §14–§16):
//  * 1080p@30 with high-entropy content on old MS2109 (534d:2109) produces
//    structurally invalid MJPEG at the default 0xF807 value (0x0C): ~300
//    illegal 0xFF xx markers per 1.92 MB frame, 100 % decode failures.
//  * 1080p@20 (2.17 MB frames) and 720p@30 (0.63 MB frames) are clean.
//  * 0xF807=0x00 is clean but collapses to ~2 fps (last-resort only).
//  * Normal desktop content (low entropy) is clean at 1080p@30, so the
//    controller must stay there unless it actually observes corruption.
//
// This module is deliberately Qt-free and clock-injected (nowMs), so it can be
// unit-tested on a host without a KVM and reused from any backend.
//
// SPDX-License-Identifier: GPL-3.0-or-later

#ifndef OPENTERFACE_ADAPTIVE_STREAM_CONTROLLER_H
#define OPENTERFACE_ADAPTIVE_STREAM_CONTROLLER_H

#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <string>
#include <vector>

namespace openterface {

/// One operating point on the quality ladder. ladder[0] is best, back() safest.
struct StreamProfile {
    std::string id;       ///< "1080p30", "1080p20", "720p30", "1080p30+f807:0"
    int width = 1920;
    int height = 1080;
    int fps = 30;
    int f807 = -1;        ///< -1: leave MS2109 0xF807 untouched; >=0: write this value
};

/// Structural MJPEG validity check (same state machine as scripts/check_mjpeg.py).
/// Returns true only when SOI/headers/SOS are well-formed and the entropy-coded
/// segment contains no illegal marker (0xFF followed by anything other than
/// 0x00 stuffing, RST0-7 or the final EOI). Runs in O(n) with a memchr-style
/// scan; expected < 1 ms for a 1.9 MB 1080p frame on a Celeron J4125.
bool isMjpegFrameValid(const uint8_t* data, size_t size);

class AdaptiveStreamController {
public:
    struct Hooks {
        /// Apply the UVC mode (resolution / fps). Return false if the backend
        /// refused or could not restart the stream.
        std::function<bool(const StreamProfile&)> applyProfile;
        /// Write MS2109 0xF807 (value >= 0) or restore the original value (-1).
        /// Return true only after readback verification succeeded.
        std::function<bool(int value)> applyF807;
        /// Optional: read the current 0xF807 so the original can be restored.
        std::function<int()> readF807;
        /// Log / telemetry hook, called on the controller's thread.
        std::function<void(const std::string& event, const std::string& detail)> log;
    };

    struct Config {
        int64_t settleMs = 1500;             ///< ignore health right after a switch
        int64_t windowMs = 1500;             ///< sliding health window
        int consecutiveBadTrigger = 2;       ///< N back-to-back bad frames => degrade
        int minBadInWindow = 3;              ///< or >= this many bad in window ...
        double badRateTrigger = 0.03;        ///< ... and >= this bad rate
        int64_t probeWindowMs = 5000;        ///< how long an upward trial runs
        int64_t backoffBaseMs = 20000;       ///< clean time before first upward probe
        int64_t backoffMaxMs = 300000;       ///< exponential backoff cap
        int64_t minSwitchIntervalMs = 3000;  ///< never switch faster than this
    };

    AdaptiveStreamController();
    explicit AdaptiveStreamController(Config cfg);
    ~AdaptiveStreamController();

    AdaptiveStreamController(const AdaptiveStreamController&) = delete;
    AdaptiveStreamController& operator=(const AdaptiveStreamController&) = delete;

    /// ladder[0] is the best profile, ladder.back() the safest.
    void start(std::vector<StreamProfile> ladder, int initialIndex, Hooks hooks, int64_t nowMs);

    /// Call when the stream is restarted for an EXTERNAL reason (device replug,
    /// user-selected mode). Do NOT call for switches initiated by this
    /// controller — applyProfile() already resets the settle window.
    void onStreamStarted(int64_t nowMs);

    /// Feed health of every received frame. `structuralValid` comes from
    /// isMjpegFrameValid(), `decoded` is false only when a decode attempt was
    /// made and failed (frame-drop throttling must not be reported as failure).
    void onFrame(bool structuralValid, bool decoded, int64_t bytes, int64_t nowMs);

    /// Stop adaptation and restore 0xF807 if the controller changed it.
    void stop();

    int currentIndex() const { return current_; }
    bool probing() const { return state_ == State::ProbingUp; }
    const std::vector<StreamProfile>& ladder() const { return ladder_; }
    const StreamProfile* currentProfile() const;
    int failures() const { return failures_; }
    int64_t nextProbeAt() const { return nextProbeAt_; }

private:
    enum class State { Idle, Stable, ProbingUp };
    struct Sample {
        int64_t ts;
        bool bad;
    };

    bool applyProfileAt(int index, int64_t nowMs);
    void degrade(int64_t nowMs);
    void resetWindow(int64_t nowMs);
    int64_t probeWaitMs() const;
    size_t windowBadCount() const;

    Config cfg_;
    std::vector<StreamProfile> ladder_;
    Hooks hooks_;
    State state_ = State::Idle;
    int current_ = 0;
    int probeIndex_ = -1;
    int failures_ = 0;
    bool currentWasPromoted_ = false;
    bool f807Touched_ = false;
    int f807Original_ = -1;

    int64_t settleUntil_ = 0;
    int64_t probeEndsAt_ = 0;
    int64_t nextProbeAt_ = 0;
    int64_t lastSwitchMs_ = 0;
    std::deque<Sample> window_;
    int consecutiveBad_ = 0;
};

} // namespace openterface

#endif // OPENTERFACE_ADAPTIVE_STREAM_CONTROLLER_H
