#pragma once
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <deque>

namespace sher {
// Sender-side control that keeps remote operation responsive.
//
// The result of a remote click or drag is only visible once the next video frame
// arrives, so every byte of video queued in front of it is latency. Two signals:
//  * Queueing delay: RTT above the recent minimum. This sees queues anywhere on
//    the path (SCTP, the TCP relay, the tunnel, Wi-Fi), which the send-buffer size
//    alone cannot. Growth beyond a small margin lowers the bitrate promptly.
//  * Send queue: while the local queue exceeds its budget (80 ms, or 32 ms
//    at 120 fps, with a minimum byte allowance), the encoder pauses instead
//    of queuing more frames; it then encodes the newest screen.
// Bitrate rises again only slowly, and only while the queueing delay stays low.
// Pure logic (no clocks, no I/O) so it can be simulated and unit-tested.
class LatencyControl {
public:
    static constexpr unsigned floor_bps = 400000;

    void reset(unsigned start_bps, unsigned max_bps, int fps=60) {
        max_ = std::max(max_bps, floor_bps);
        bitrate_ = std::clamp(start_bps, floor_bps, max_);
        high_fps_ = fps == 120;
        confirm_growth_ = high_fps_ || bitrate_ < max_;
        samples_.clear();raw_.clear();jitter_ = 0;
        holding_ = local_ = drain_ = false;
        last_eval_ = last_down_ = last_up_ = up_blocked_until_ = 0;
        fresh_ = false;
        episode_ = {};drain_t_ = idle_t_ = probe_t_ = 0;probe_q_ = -1;probe_n_ = 0;force_drain_ = false;rebases_ = 0;
        mark_t_ = mark_bytes_ = capacity_t_ = sent_ms_ = late_sent_ = 0;mark_rtt_ = capacity_ = spike_q_ = late_q_ = 0;calm_bitrate_ = 0;cap_last_ = 0;cap_streak_ = false;
        // A new grant/profile must not inherit a partial measurement window.
        drain_blocked_until_ = 0;buffered_sum_ = 0;buffered_n_ = 0;
        acc_ = {};eval_ms_ = 1000;
    }
    unsigned bitrate() const noexcept { return bitrate_; }
    bool holding() const noexcept { return holding_; }
    unsigned rebases() const noexcept { return rebases_; }
    // The SCTP low-water notification and hold() must open at the same byte
    // count. Keep this derived from the current bitrate, including after cuts.
    std::size_t resume_bytes() const noexcept { return hold_bytes() / 2 - 1; }

    // One RTT measurement (ms) taken at now_ms. sent_ms / sent_bytes (optional):
    // when that ping was sent, and how many video bytes had been handed to the
    // transport by then. They let a sudden queue be sized in one step:
    // between two pings sent dt apart, B bytes went in and the queueing delay
    // grew by dq, so the bottleneck forwarded B in dt + dq.
    void rtt(double ms, std::uint64_t now_ms, std::uint64_t sent_ms, std::uint64_t sent_bytes) {
        if (!(ms >= 0 && ms < 10000)) return;
        if (mark_t_ && sent_ms > mark_t_ && sent_bytes >= mark_bytes_) {
            const double dt = double(sent_ms - mark_t_), dq = ms - mark_rtt_;
            const double bytes = double(sent_bytes - mark_bytes_);
            // Only an interval that carried real video (not a still screen or a
            // drain, which send little) says anything about what the path carries.
            const bool loaded = bytes >= 16 * 1024 && bytes * 8.0 * 1000.0 / dt >= 0.5 * double(bitrate_);
            if (loaded && dq > std::max(10.0, 2.0 * jitter_) && dt + dq > 0) {
                // Two growing intervals in a row: a single step in the RTT is more
                // likely a longer route than a queue, and must not size the rate.
                const double estimate = bytes * 8.0 * 1000.0 / (dt + dq);
                if (cap_streak_) { capacity_ = std::max(estimate, cap_last_); capacity_t_ = now_ms; }
                cap_last_ = estimate; cap_streak_ = true;
            } else {
                cap_streak_ = false;   // growth must be continuous, without idle gaps
            }
        }
        // Move the reference point only once the interval holds enough data (or
        // time) to measure: at low rates consecutive pings carry too little.
        if (!mark_t_ || (sent_ms > mark_t_ && (sent_bytes - mark_bytes_ >= 16 * 1024 || sent_ms - mark_t_ >= 400)) ||
            sent_bytes < mark_bytes_) {
            mark_t_ = sent_ms; mark_bytes_ = sent_bytes; mark_rtt_ = ms;
        }
        sample(ms, now_ms, sent_ms);
    }
    void rtt(double ms, std::uint64_t now_ms) {
        if (!(ms >= 0 && ms < 10000)) return;
        sample(ms, now_ms, now_ms > std::uint64_t(ms) ? now_ms - std::uint64_t(ms) : 0);
    }
    // A ping still unanswered (0: none; the app passes the second-oldest, so a
    // single lost ping does not count). While it is out, the queue is at least
    // its age minus the base RTT. Pings wait in the same queues as
    // video, so a stalled path otherwise shows no new sample at all until the
    // queue has drained (over a second on a deep buffer).
    void outstanding(std::uint64_t sent_ms, std::uint64_t now_ms) {
        const double b = base();
        late_sent_ = sent_ms;
        late_q_ = (sent_ms && b >= 0 && now_ms > sent_ms) ? std::max(0.0, double(now_ms - sent_ms) - b) : 0.0;
    }
private:
    void sample(double ms, std::uint64_t now_ms, std::uint64_t sent_ms) {
        sent_ms_ = sent_ms;
        const double floor_ms = base();
        spike_q_ = (floor_ms >= 0 && !raw_.empty() && ms > raw_.back()) ? ms - floor_ms : 0.0;
        // Jitter is the path's noise: a growing queue is not noise and must not
        // widen the margin it is judged by.
        if (!raw_.empty() && (floor_ms < 0 || ms - floor_ms < 2.0 * margin()))
            jitter_ += (std::abs(ms - raw_.back()) - jitter_) / 8.0;
        raw_.push_back(ms);
        if (raw_.size() > 3) raw_.pop_front();
        // Median of the last three raw samples: one late or early packet is noise.
        double v = ms;
        if (raw_.size() == 3) {
            const double a = raw_[0], b = raw_[1], c = raw_[2];
            v = std::max(std::min(a, b), std::min(std::max(a, b), c));
        }
        samples_.push_back({now_ms, v});
        while (samples_.size() > 512 || (!samples_.empty() && samples_.front().t + window_ms < now_ms))
            samples_.pop_front();
        fresh_ = true;
        if (drain_ && idle_t_) {
            if (probe_q_ < 0) {
                // The median RTT trails a sudden rise by one sample. Inferring
                // the send time from it can classify a queued pre-drain ping
                // as an idle probe, then undo every rate cut while saturated.
                // Use the locally recorded transmit time of this actual ping.
                if (sent_ms >= idle_t_ + 200) {
                    probe_q_ = queue_delay(); probe_t_ = now_ms; probe_n_ = 0;
                }
            } else ++probe_n_;
        }
    }
public:
    // Lowest smoothed RTT in the window: the path without our own queue.
    double base() const {
        double b = -1;
        for (const auto& s : samples_) if (b < 0 || s.ms < b) b = s.ms;
        return b;
    }
    double recent() const { return samples_.empty() ? -1 : samples_.back().ms; }
    double queue_delay() const {
        const auto b = base(), r = recent();
        return (b < 0 || r < 0) ? 0 : std::max(0.0, r - b);
    }
    // Allowed queueing delay before backing off (ms): at least 20 ms, more on
    // long or jittery paths so ordinary Wi-Fi noise does not throttle video.
    double margin() const {
        const auto b = base();
        return std::max({20.0, b > 0 ? b * 0.25 : 0.0, std::min(60.0, 3.0 * jitter_)});
    }

    // Encoder gate. Pauses new frames (with hysteresis) while
    //  * the local video send queue exceeds its budget, or
    //  * the path's queueing delay is far above normal ("drain": let the
    //    network queue empty instead of adding to it; resume below 2x margin).
    // While draining with nothing of ours left to send, a queue of our own must
    // shrink about 1 ms per ms. If it does not, the route itself got longer (new
    // path, roaming) or someone else fills it: the baseline moves to the new RTT,
    // the cuts made meanwhile are undone and video resumes.
    bool hold(std::size_t buffered, std::uint64_t now_ms) {
        if (buffered > hold_bytes()) local_ = true;
        else if (buffered <= resume_bytes()) local_ = false;
        // A single sample far above normal and still rising is enough to start
        // a drain (it costs one round trip if it was only noise); cuts wait for
        // the smoothed delay.
        const double q = std::max({queue_delay(), spike_q_, late_q_}), m = margin();
        if (!drain_) {
            if (samples_.size() >= 3 && now_ms >= drain_blocked_until_ &&
                (force_drain_ || q > std::max(150.0, 6 * m) ||
                 late_q_ > std::max(60.0, 3 * m))) { // two unanswered pings, not a single outlier
                drain_ = true;drain_t_ = now_ms;idle_t_ = 0;probe_q_ = -1;
            }
            force_drain_ = false;
        } else if (q < 2 * m) {
            drain_ = false;
            clear_window(now_ms);       // the frames held while draining are not a new problem
        } else {
            if (buffered <= idle_bytes) { if (!idle_t_) idle_t_ = now_ms; }
            else { idle_t_ = 0; probe_q_ = -1; }
            if (probe_q_ >= 0 && probe_n_ >= 3 && now_ms >= probe_t_ + 800) {
                // Our own queue loses ~1 ms of delay per ms (or is gone); one that
                // barely moved (less than a quarter of the time, or half of
                // itself) is not ours.
                const double qd = queue_delay(), shrink = probe_q_ - qd;
                if (qd > 2 * m && shrink < std::min(0.25 * double(now_ms - probe_t_), 0.5 * probe_q_)) rebase(now_ms);
                else { probe_q_ = qd; probe_t_ = now_ms; probe_n_ = 0; } // shrinking: keep draining
            }
            if (drain_ && now_ms > drain_t_ + 5000) {
                // Never pause video longer than this: resume at a lower rate and
                // do not start another drain right away on the same old delay.
                drain_ = false;
                drain_blocked_until_ = now_ms + 1500;
                spike_q_ = 0;
                clear_window(now_ms);
                down(now_ms, 0.7, 3000);
            }
            const std::uint64_t last = samples_.empty() ? drain_t_ : samples_.back().t;
            if (drain_ && now_ms > last + 2000 && now_ms > drain_t_ + 2000) {
                // No RTT samples at all: stop guessing, resume slowly.
                drain_ = false;
                drain_blocked_until_ = now_ms + 1500;
                spike_q_ = 0;
                clear_window(now_ms);
                down(now_ms, 0.5, 3000);
            }
        }
        holding_ = local_ || drain_;
        return holding_;
    }
    bool draining() const noexcept { return drain_; }

    struct Window {          // counters since the previous call
        std::size_t buffered{};
        std::uint64_t received{}, lost{};   // frames reported by the receiver
        std::uint64_t sent{}, held{};       // frames encoded / skipped by the gate
        std::uint64_t bytes{};              // video bytes handed to the transport
    };
    // Call often. Returns true when bitrate() changed.
    bool update(std::uint64_t now_ms, const Window& w) {
        acc_.received += w.received; acc_.lost += w.lost; acc_.sent += w.sent; acc_.held += w.held;
        acc_.bytes += w.bytes;
        buffered_sum_ += double(w.buffered); ++buffered_n_;
        acc_.buffered = std::size_t(buffered_sum_ / double(buffered_n_));   // mean of the interval
        const auto before = bitrate_;
        // A ping overdue by far more than the margin is a sample too, and the
        // earliest one: react once per such ping (sent after the last cut).
        if (samples_.size() >= 3 && late_q_ > 4 * margin() && late_sent_ > last_down_ && now_ms >= last_down_ + 250 &&
            (!drain_ || last_down_ < drain_t_)) {   // while draining: at most one cut
            const bool sized = capacity_ > 0 && now_ms <= capacity_t_ + 1000 && capacity_ < double(bitrate_);
            if (sized) { down(now_ms, capacity_factor(), 3000); capacity_ = 0; }
            else down(now_ms, 0.60, 3000);
        }
        // Delay-based decrease, evaluated on every fresh RTT sample.
        if (fresh_ && samples_.size() >= 3) {
            fresh_ = false;
            const double q = queue_delay(), m = margin(), r = recent();
            track(now_ms, q, m, r);
            // One reaction per round trip: a ping sent before the last cut only
            // shows the queue that cut already answered.
            // One reaction per round trip, and while draining (nothing new enters
            // the queue) only the step to the measured capacity, no more cuts on
            // the delay the old queue still shows.
            if (sent_ms_ <= last_down_) goto periodic;
            const bool sized = capacity_ > 0 && now_ms <= capacity_t_ + 300 && capacity_ < double(bitrate_);
            // (A drain that started before any cut still gets one: otherwise it
            // would end at the same rate that caused it.)
            if (drain_ && !(q > 2 * m && sized) && last_down_ >= drain_t_) goto periodic;
            if (q > 2 * m && sized && now_ms >= last_down_ + 150) {
                // The queue is growing and we know roughly what the path carries:
                // go just below that at once instead of stepping down.
                down(now_ms, capacity_factor(), 3000);
                capacity_ = 0;
            }
            else if (q > 8 * m && now_ms >= last_down_ + 250) down(now_ms, 0.50, 3000);
            else if (q > 4 * m && now_ms >= last_down_ + 250) down(now_ms, 0.60, 3000);
            else if (q > m && now_ms >= last_down_ + std::uint64_t(std::max(400.0, r))) down(now_ms, 0.85, 2000);
        }
    periodic:
        if (now_ms < last_eval_ + 1000) return bitrate_ != before;
        eval_ms_ = last_eval_ ? now_ms - last_eval_ : 1000;
        last_eval_ = now_ms;
        const auto total = acc_.received + acc_.lost;
        const bool high_loss = total >= 5 && acc_.lost * 25 > total;
        const std::size_t high_water = std::max<std::size_t>(64 * 1024, bitrate_ / 8u / 8u);
        const bool held_often = acc_.held * 10 > acc_.held + acc_.sent && acc_.held >= 2;
        if (drain_) {}
        else if (acc_.buffered > high_water * 2) down(now_ms, 2.0 / 3.0, 3000);
        else if (acc_.buffered > high_water || high_loss || held_often) down(now_ms, 0.80, 2000);
        else if (now_ms >= up_blocked_until_ && acc_.lost == 0 && acc_.held == 0 && acc_.buffered < 32 * 1024 &&
                 queue_delay() <= 0.75 * margin() && used(now_ms) && delivery_confirmed(now_ms)) {
            // Up by a quarter, at most max/16 and at least 100 kbit/s per second
            // (larger steps measurably raised the delay on a deep-buffered relay).
            const unsigned step = std::clamp(bitrate_ / 4u, 100000u, std::max(100000u, max_ / 16u));
            bitrate_ = std::min(max_, bitrate_ + step);
            last_up_ = now_ms;
        }
        clear_window(now_ms);
        return bitrate_ != before;
    }

private:
    double capacity_factor() const noexcept {
        // Two loaded, growing RTT intervals gave a capacity estimate. During
        // a drain the normal 30% floor can still be several times the new
        // link speed, immediately filling the queue again on resume.
        return std::max(0.85 * capacity_ / double(bitrate_), drain_ ? 0.10 : 0.30);
    }
    std::size_t hold_bytes() const noexcept {
        // ~4 frames at 120 Hz instead of almost ten. Keep room for a full
        // 16 KiB SCTP slice plus overhead when the selected rate is very low.
        const auto floor = high_fps_ ? 24u * 1024 : 48u * 1024;
        const auto ms = high_fps_ ? 32u : 80u;
        return std::max<std::size_t>(floor, std::size_t(bitrate_ / 8u) * ms / 1000u);
    }
    bool delivery_confirmed(std::uint64_t now_ms) const noexcept {
        if (!confirm_growth_) return true;
        // Bytes accepted locally are not proof of capacity. Probe only when
        // the peer is currently receiving frames AND recent RTT samples agree.
        return samples_.size() >= 3 && now_ms <= samples_.back().t + 400 &&
               late_q_ <= margin() && acc_.received >= 3 && acc_.received * 2 >= acc_.sent;
    }
    struct Sample { std::uint64_t t; double ms; };
    struct Episode {          // one stretch of RTT above the margin
        bool on{};
        std::uint64_t t{};
        double ref_q{-1};     // delay one second in (after the first cuts)
        unsigned bitrate{}, cuts{};
    };
    static constexpr std::uint64_t window_ms = 30000;   // keeps the true minimum RTT (no slow drift)
    // Restart the evaluation window (also its clock, so the rate actually used
    // is measured over the time it covers).
    void clear_window(std::uint64_t now_ms) { acc_ = {}; buffered_sum_ = 0; buffered_n_ = 0; last_eval_ = now_ms; }
    // Raise the rate only when it is actually used: a still screen sends little,
    // and climbing then would overshoot as soon as it moves again.
    bool used(std::uint64_t) const {
        const double sent_bps = double(acc_.bytes) * 8.0 * 1000.0 / double(std::max<std::uint64_t>(eval_ms_, 1));
        return acc_.bytes == 0 && acc_.sent == 0 ? false : sent_bps >= 0.6 * double(bitrate_);
    }
    void down(std::uint64_t now_ms, double factor, std::uint64_t block_ms) {
        if (!last_down_ || now_ms > last_down_ + 5000) calm_bitrate_ = bitrate_; // first cut of a new episode
        bitrate_ = std::max(floor_bps, unsigned(double(bitrate_) * factor));
        last_down_ = now_ms;
        up_blocked_until_ = now_ms + block_ms;
        if (episode_.on) ++episode_.cuts;
    }
    // Our own queue shrinks when we send less. If several cuts leave the delay
    // where it was, ask hold() for a drain test (see there).
    void track(std::uint64_t now_ms, double q, double m, double r) {
        if (q <= m) { episode_ = {}; return; }
        if (!episode_.on) { episode_ = {}; episode_.on = true; episode_.t = now_ms; episode_.bitrate = bitrate_; return; }
        if (episode_.ref_q < 0 && now_ms >= episode_.t + 1000) episode_.ref_q = q;
        if (episode_.ref_q > 0 && episode_.cuts >= 3 && !drain_ &&
            now_ms >= episode_.t + std::uint64_t(std::max(2500.0, 4 * r)) && q >= 0.75 * episode_.ref_q) {
            // Cuts did not help: stop sending briefly and see whether the queue is ours.
            force_drain_ = true;
            episode_.ref_q = q;episode_.t = now_ms;
        }
    }
    void rebase(std::uint64_t now_ms) {
        const double r = recent();
        const unsigned calm = (last_down_ && now_ms <= last_down_ + 5000) ? calm_bitrate_ : 0u;   // this episode only
        const unsigned before = std::max(episode_.on ? episode_.bitrate : bitrate_, calm);
        samples_.clear();
        if (r >= 0) samples_.push_back({now_ms, r});
        raw_.clear();
        drain_ = force_drain_ = false;idle_t_ = 0;probe_q_ = -1;
        bitrate_ = std::max(bitrate_, before);
        up_blocked_until_ = now_ms;
        episode_ = {};
        clear_window(now_ms);       // the frames held while testing are not congestion
        spike_q_ = late_q_ = capacity_ = 0;cap_streak_ = false;
        ++rebases_;
    }
    unsigned bitrate_{floor_bps}, max_{floor_bps};
    std::deque<Sample> samples_;
    std::deque<double> raw_;
    double jitter_{};
    bool holding_{}, local_{}, drain_{}, fresh_{}, high_fps_{}, confirm_growth_{};
    static constexpr std::size_t idle_bytes = 32 * 1024;
    std::uint64_t eval_ms_{1000};
    double cap_last_{};
    bool cap_streak_{};
    std::uint64_t mark_t_{}, mark_bytes_{}, capacity_t_{}, sent_ms_{};
    double mark_rtt_{}, capacity_{}, spike_q_{}, late_q_{};
    std::uint64_t late_sent_{};
    unsigned calm_bitrate_{};   // rate before the cuts of the current episode
    std::uint64_t drain_blocked_until_{};
    double buffered_sum_{};
    std::uint64_t buffered_n_{};
    std::uint64_t last_eval_{}, last_down_{}, last_up_{}, up_blocked_until_{}, drain_t_{}, idle_t_{}, probe_t_{};
    double probe_q_{-1};
    unsigned probe_n_{};
    bool force_drain_{};
    Episode episode_{};
    unsigned rebases_{};
    Window acc_{};
};
}
