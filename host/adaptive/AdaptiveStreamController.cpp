// SPDX-License-Identifier: GPL-3.0-or-later
#include "AdaptiveStreamController.h"

#include <algorithm>
#include <cstring>

namespace openterface {

bool isMjpegFrameValid(const uint8_t* fr, size_t n) {
    if (!fr || n < 4 || fr[0] != 0xFF || fr[1] != 0xD8) {
        return false;
    }
    size_t i = 2;
    bool sos = false;
    while (i + 1 < n) {
        if (fr[i] != 0xFF) {
            return false;
        }
        while (i < n && fr[i] == 0xFF) {
            ++i;
        }
        if (i >= n) {
            return false;
        }
        const uint8_t m = fr[i++];
        if (m == 0xD9) {
            return false;
        }
        if ((m >= 0xD0 && m <= 0xD7) || m == 0xD8 || m == 0x01) {
            continue;
        }
        if (i + 2 > n) {
            return false;
        }
        const size_t ln = (static_cast<size_t>(fr[i]) << 8) | fr[i + 1];
        if (m == 0xDA) {
            i += ln;
            sos = true;
            break;
        }
        if (ln < 2) {
            return false;
        }
        i += ln;
    }
    if (!sos) {
        return false;
    }
    // Entropy-coded segment: fast-forward to the next 0xFF, then validate.
    size_t j = i;
    while (j + 1 < n) {
        const uint8_t* p = static_cast<const uint8_t*>(std::memchr(fr + j, 0xFF, n - 1 - j));
        if (!p) {
            break;
        }
        j = static_cast<size_t>(p - fr);
        if (j + 1 >= n) {
            break;
        }
        const uint8_t k = fr[j + 1];
        if (k == 0x00 || (k >= 0xD0 && k <= 0xD7)) {
            j += 2;
            continue;
        }
        if (k == 0xD9) {
            return true;
        }
        return false;
    }
    return false;
}

AdaptiveStreamController::AdaptiveStreamController() = default;

AdaptiveStreamController::AdaptiveStreamController(Config cfg) : cfg_(cfg) {}

AdaptiveStreamController::~AdaptiveStreamController() {
    stop();
}

void AdaptiveStreamController::start(std::vector<StreamProfile> ladder, int initialIndex,
                                     Hooks hooks, int64_t nowMs) {
    stop();
    ladder_ = std::move(ladder);
    hooks_ = std::move(hooks);
    if (ladder_.empty()) {
        state_ = State::Idle;
        return;
    }
    current_ = std::max(0, std::min(initialIndex, static_cast<int>(ladder_.size()) - 1));
    probeIndex_ = -1;
    failures_ = 0;
    currentWasPromoted_ = false;
    f807Touched_ = false;
    // Only touch the 0xF807 register when the ladder actually contains an
    // f807 rung; otherwise stay away from HID completely.
    const bool ladderUsesF807 = std::any_of(ladder_.begin(), ladder_.end(),
                                            [](const StreamProfile& p) { return p.f807 >= 0; });
    f807Original_ = (ladderUsesF807 && hooks_.readF807) ? hooks_.readF807() : -1;
    state_ = State::Stable;
    resetWindow(nowMs);
    lastSwitchMs_ = nowMs - cfg_.minSwitchIntervalMs; // allow degrade as soon as settle ends
    if (hooks_.log) {
        hooks_.log("start", ladder_[current_].id);
    }
    // An initial profile that carries an f807 value must be applied once.
    if (ladder_[current_].f807 >= 0) {
        if (hooks_.applyF807 && hooks_.applyF807(ladder_[current_].f807)) {
            f807Touched_ = true;
        }
    }
}

void AdaptiveStreamController::onStreamStarted(int64_t nowMs) {
    if (state_ == State::Idle || ladder_.empty()) {
        return;
    }
    state_ = State::Stable;
    probeIndex_ = -1;
    resetWindow(nowMs);
    if (hooks_.log) {
        hooks_.log("stream_started", ladder_[current_].id);
    }
}

void AdaptiveStreamController::onFrame(bool structuralValid, bool decoded,
                                       int64_t /*bytes*/, int64_t nowMs) {
    if (state_ == State::Idle || ladder_.empty()) {
        return;
    }
    if (nowMs < settleUntil_) {
        // Warm-up / mode-transition frames (e.g. the 41 kB cached frames seen
        // right after feh starts) are not evidence about the new profile.
        return;
    }
    const bool bad = !structuralValid || !decoded;

    window_.push_back(Sample{nowMs, bad});
    while (!window_.empty() && window_.back().ts - window_.front().ts > cfg_.windowMs) {
        window_.pop_front();
    }
    consecutiveBad_ = bad ? consecutiveBad_ + 1 : 0;

    if (state_ == State::ProbingUp) {
        if (bad) {
            // Upward trial failed: revert to the rung we probed from.
            ++failures_;
            currentWasPromoted_ = false;
            if (hooks_.log) {
                hooks_.log("probe_failed", ladder_[probeIndex_].id + " -> " + ladder_[current_].id);
            }
            state_ = State::Stable;
            probeIndex_ = -1;
            applyProfileAt(current_, nowMs);
            resetWindow(nowMs);
        } else if (nowMs >= probeEndsAt_) {
            // Full probe window clean: promote.
            current_ = probeIndex_;
            probeIndex_ = -1;
            state_ = State::Stable;
            currentWasPromoted_ = true;
            failures_ = 0;
            nextProbeAt_ = nowMs + probeWaitMs();
            if (hooks_.log) {
                hooks_.log("promoted", ladder_[current_].id);
            }
        }
        return;
    }

    // State::Stable
    const size_t badInWin = windowBadCount();
    const bool winTrigger =
        window_.size() >= static_cast<size_t>(cfg_.minBadInWindow) &&
        badInWin >= static_cast<size_t>(cfg_.minBadInWindow) &&
        static_cast<double>(badInWin) / static_cast<double>(window_.size()) >= cfg_.badRateTrigger;
    const bool trigger = consecutiveBad_ >= cfg_.consecutiveBadTrigger || winTrigger;

    if (trigger) {
        if (nowMs >= lastSwitchMs_ + cfg_.minSwitchIntervalMs) {
            degrade(nowMs);
        }
        return; // do not probe in the same frame as a degrade decision
    }

    // Upward probe: only from a clean state and after the backoff wait.
    if (current_ > 0 && nowMs >= nextProbeAt_ &&
        nowMs >= lastSwitchMs_ + cfg_.minSwitchIntervalMs &&
        consecutiveBad_ == 0 && badInWin == 0) {
        const int target = current_ - 1;
        if (applyProfileAt(target, nowMs)) {
            probeIndex_ = target;
            state_ = State::ProbingUp;
            probeEndsAt_ = nowMs + cfg_.probeWindowMs;
            settleUntil_ = nowMs + cfg_.settleMs;
            lastSwitchMs_ = nowMs;
            window_.clear();
            consecutiveBad_ = 0;
            if (hooks_.log) {
                hooks_.log("probe", ladder_[target].id);
            }
        } else {
            ++failures_;
            nextProbeAt_ = nowMs + probeWaitMs();
            if (hooks_.log) {
                hooks_.log("probe_apply_failed", ladder_[target].id);
            }
        }
    }
}

void AdaptiveStreamController::stop() {
    if (f807Touched_ && hooks_.applyF807) {
        hooks_.applyF807(-1);
    }
    f807Touched_ = false;
    state_ = State::Idle;
    probeIndex_ = -1;
    window_.clear();
    consecutiveBad_ = 0;
}

const StreamProfile* AdaptiveStreamController::currentProfile() const {
    if (state_ == State::Idle || ladder_.empty()) {
        return nullptr;
    }
    return &ladder_[static_cast<size_t>(current_)];
}

int64_t AdaptiveStreamController::probeWaitMs() const {
    const int shift = std::min(failures_, 4);
    const int64_t wait = cfg_.backoffBaseMs << shift;
    return std::min(wait, cfg_.backoffMaxMs);
}

size_t AdaptiveStreamController::windowBadCount() const {
    size_t n = 0;
    for (const auto& s : window_) {
        if (s.bad) {
            ++n;
        }
    }
    return n;
}

void AdaptiveStreamController::resetWindow(int64_t nowMs) {
    window_.clear();
    consecutiveBad_ = 0;
    settleUntil_ = nowMs + cfg_.settleMs;
    nextProbeAt_ = settleUntil_ + probeWaitMs();
}

bool AdaptiveStreamController::applyProfileAt(int index, int64_t /*nowMs*/) {
    const StreamProfile& p = ladder_[static_cast<size_t>(index)];
    // Apply the register knob first so a failed 0xF807 write leaves the UVC
    // mode unchanged (the caller can then try the next rung cleanly).
    if (p.f807 >= 0) {
        if (!hooks_.applyF807 || !hooks_.applyF807(p.f807)) {
            if (hooks_.log) {
                hooks_.log("apply_f807_failed", p.id);
            }
            return false;
        }
        f807Touched_ = true;
    } else if (f807Touched_) {
        if (hooks_.applyF807) {
            hooks_.applyF807(-1);
        }
        f807Touched_ = false;
    }
    if (hooks_.applyProfile && !hooks_.applyProfile(p)) {
        if (hooks_.log) {
            hooks_.log("apply_profile_failed", p.id);
        }
        return false;
    }
    return true;
}

void AdaptiveStreamController::degrade(int64_t nowMs) {
    for (int t = current_ + 1; t < static_cast<int>(ladder_.size()); ++t) {
        if (!applyProfileAt(t, nowMs)) {
            continue;
        }
        if (currentWasPromoted_) {
            ++failures_;
        }
        currentWasPromoted_ = false;
        current_ = t;
        state_ = State::Stable;
        probeIndex_ = -1;
        lastSwitchMs_ = nowMs;
        resetWindow(nowMs);
        if (hooks_.log) {
            hooks_.log("degrade", ladder_[static_cast<size_t>(t)].id);
        }
        return;
    }
    // Already at the safest rung (or every switch was refused): keep running
    // here and retry later instead of hammering the device.
    if (hooks_.log) {
        hooks_.log("degrade_floor", ladder_[static_cast<size_t>(current_)].id);
    }
    lastSwitchMs_ = nowMs;
    window_.clear();
    consecutiveBad_ = 0;
    nextProbeAt_ = nowMs + probeWaitMs();
}

} // namespace openterface
