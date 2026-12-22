// Everything between the game and the fly brain. Contains NO Geometry Dash / Geode code, so it can be
// tested on its own. The game side only has to hand over: the level's hazards and blocks, where the
// player is, and "you died" / "new frame" calls.
//
// What the fly is given:
//   * a small picture of what is ahead of the player (hazards drive the "red" eye cells, blocks drive
//     the "other colour" eye cells). Nothing else. No speed, no jump arc, no timing, no hints.
// What the fly can do:
//   * its jump cells fire -> the mod presses jump.
// What the fly feels:
//   * pain when it dies, reward for a new best, a smaller reward for getting past a hazard.
#pragma once
#include <algorithm>
#include <chrono>
#include <cmath>
#include <deque>
#include <fstream>
#include <map>
#include <mutex>
#include <random>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include "brain.hpp"

namespace fly {

// ------------------------------------------------------------------------------------------------
// Level snapshot (taken once when an attempt starts, not every frame)
// ------------------------------------------------------------------------------------------------
struct SceneObj {
    float x0, y0, x1, y1;
    uint8_t kind;  // 0 = solid block, 1 = hazard
};

struct Scene {
    std::vector<SceneObj> objs;      // sorted by x0
    std::vector<float> clusterEnd;   // x where each group of hazards ends, sorted ("a jump")
    float maxWidth = 30.f;

    void finish() {
        std::sort(objs.begin(), objs.end(), [](const SceneObj& a, const SceneObj& b) { return a.x0 < b.x0; });
        maxWidth = 30.f;
        for (auto& o : objs) maxWidth = std::max(maxWidth, o.x1 - o.x0);
        std::vector<std::pair<float, float>> hz;  // (x0, x1)
        for (auto& o : objs) if (o.kind == 1) hz.push_back({o.x0, o.x1});
        clusterEnd.clear();
        float curEnd = -1e9f; bool open = false;
        for (auto& h : hz) {
            if (open && h.first - curEnd < 60.f) curEnd = std::max(curEnd, h.second);
            else { if (open) clusterEnd.push_back(curEnd); curEnd = h.second; open = true; }
        }
        if (open) clusterEnd.push_back(curEnd);
        std::sort(clusterEnd.begin(), clusterEnd.end());
    }
};

// ------------------------------------------------------------------------------------------------
// The fly's picture: 6 columns ahead x 4 rows around the player; two colour channels.
// ------------------------------------------------------------------------------------------------
struct Vision {
    static constexpr int COLS = 12, ROWS = 8, ZONES = COLS * ROWS;
    // distance ahead of the player (game units; one block = 30) and height around the player's middle.
    // Fine near the player, coarser far away; rows line up with the 30-unit block grid, so every
    // stair step lands in its own row.
    static constexpr float colEdge[COLS + 1] = {0, 20, 40, 60, 85, 110, 140, 175, 215, 260, 310, 370, 440};
    static constexpr float rowEdge[ROWS + 1] = {-105, -45, -15, 15, 45, 75, 105, 135, 195};
    float hazard[ZONES] = {0};  // 0..1  ("red")
    float solid[ZONES] = {0};   // 0..1  ("grey")
};

inline void computeVision(const Scene& sc, float px, float py, Vision& out) {
    const float* colEdge = Vision::colEdge;
    const float* rowEdge = Vision::rowEdge;
    std::fill(std::begin(out.hazard), std::end(out.hazard), 0.f);
    std::fill(std::begin(out.solid), std::end(out.solid), 0.f);
    const float xa = px + colEdge[0], xb = px + colEdge[Vision::COLS];
    // first object that could still reach into view
    size_t lo = 0, hi = sc.objs.size();
    const float xmin = xa - sc.maxWidth;
    while (lo < hi) { size_t m = (lo + hi) / 2; if (sc.objs[m].x0 < xmin) lo = m + 1; else hi = m; }
    for (size_t i = lo; i < sc.objs.size() && sc.objs[i].x0 < xb; ++i) {
        const SceneObj& o = sc.objs[i];
        if (o.x1 <= xa) continue;
        for (int c = 0; c < Vision::COLS; ++c) {
            const float cx0 = px + colEdge[c], cx1 = px + colEdge[c + 1];
            const float ox = std::min(o.x1, cx1) - std::max(o.x0, cx0);
            if (ox <= 0) continue;
            for (int r = 0; r < Vision::ROWS; ++r) {
                const float ry0 = py + rowEdge[r], ry1 = py + rowEdge[r + 1];
                const float oy = std::min(o.y1, ry1) - std::max(o.y0, ry0);
                if (oy <= 0) continue;
                const float cov = (ox * oy) / ((cx1 - cx0) * (ry1 - ry0));
                float& dst = (o.kind == 1 ? out.hazard : out.solid)[r * Vision::COLS + c];
                dst += cov;
            }
        }
    }
    for (int z = 0; z < Vision::ZONES; ++z) {
        out.hazard[z] = std::min(1.f, out.hazard[z] * 2.5f);  // thin spikes still read clearly
        out.solid[z] = std::min(1.f, out.solid[z] * 1.5f);
    }
}

// ------------------------------------------------------------------------------------------------
// Real hitbox vision (optional): the game's own collision boxes, rotated, exactly as they are at
// this very frame (so moving objects are where they really are now). Nothing about the future.
// ------------------------------------------------------------------------------------------------
struct Quad {
    float x[4], y[4];  // four corners in order around the box
    uint8_t kind;      // 0 = solid block, 1 = hazard
};

// area of the part of a convex polygon (n<=8 points) inside the rectangle [rx0,rx1] x [ry0,ry1]
inline float clipArea(const Quad& q, float rx0, float ry0, float rx1, float ry1) {
    float ax[10], ay[10], bx[10], by[10];
    int n = 4;
    for (int i = 0; i < 4; ++i) { ax[i] = q.x[i]; ay[i] = q.y[i]; }
    // four half-planes: x>=rx0, x<=rx1, y>=ry0, y<=ry1
    for (int side = 0; side < 4 && n > 0; ++side) {
        int m = 0;
        auto val = [&](float x, float y) {
            switch (side) { case 0: return x - rx0; case 1: return rx1 - x; case 2: return y - ry0; default: return ry1 - y; }
        };
        for (int i = 0; i < n; ++i) {
            const int j = (i + 1) % n;
            const float vi = val(ax[i], ay[i]), vj = val(ax[j], ay[j]);
            if (vi >= 0) { bx[m] = ax[i]; by[m] = ay[i]; ++m; }
            if ((vi >= 0) != (vj >= 0)) {
                const float t = vi / (vi - vj);
                bx[m] = ax[i] + (ax[j] - ax[i]) * t; by[m] = ay[i] + (ay[j] - ay[i]) * t; ++m;
            }
        }
        n = m;
        for (int i = 0; i < n; ++i) { ax[i] = bx[i]; ay[i] = by[i]; }
    }
    if (n < 3) return 0.f;
    float a = 0.f;
    for (int i = 0; i < n; ++i) { const int j = (i + 1) % n; a += ax[i] * ay[j] - ax[j] * ay[i]; }
    return std::fabs(a) * 0.5f;
}

// Grow a box outward by m units on every side, keeping its rotation. A spike's real hitbox is tiny
// (about 6x12), far smaller than the spike you see; drawn at true size the eye would barely notice it,
// so hazards get a margin to read as clearly as in the classic vision. Shape and turn are kept.
inline void inflateQuad(Quad& q, float m) {
    const Quad o = q;   // read from the original corners while moving the copy
    for (int i = 0; i < 4; ++i) {
        // each corner moves away from the centre along both box axes: its two neighbours' directions
        const int a = (i + 1) % 4, b = (i + 3) % 4;
        float ux = o.x[a] - o.x[i], uy = o.y[a] - o.y[i], vx = o.x[b] - o.x[i], vy = o.y[b] - o.y[i];
        const float lu = std::sqrt(ux * ux + uy * uy), lv = std::sqrt(vx * vx + vy * vy);
        if (lu < 1e-3f || lv < 1e-3f) return;
        ux /= lu; uy /= lu; vx /= lv; vy /= lv;
        // move opposite to the edges (outward)
        q.x[i] = o.x[i] - (ux + vx) * m; q.y[i] = o.y[i] - (uy + vy) * m;
    }
}

inline void computeVisionQuads(const std::vector<Quad>& quads, float px, float py, Vision& out) {
    std::fill(std::begin(out.hazard), std::end(out.hazard), 0.f);
    std::fill(std::begin(out.solid), std::end(out.solid), 0.f);
    const float* colEdge = Vision::colEdge;
    const float* rowEdge = Vision::rowEdge;
    for (const Quad& q : quads) {
        float minx = q.x[0], maxx = q.x[0], miny = q.y[0], maxy = q.y[0];
        for (int i = 1; i < 4; ++i) { minx = std::min(minx, q.x[i]); maxx = std::max(maxx, q.x[i]); miny = std::min(miny, q.y[i]); maxy = std::max(maxy, q.y[i]); }
        for (int c = 0; c < Vision::COLS; ++c) {
            const float cx0 = px + colEdge[c], cx1 = px + colEdge[c + 1];
            if (maxx <= cx0 || minx >= cx1) continue;
            for (int r = 0; r < Vision::ROWS; ++r) {
                const float ry0 = py + rowEdge[r], ry1 = py + rowEdge[r + 1];
                if (maxy <= ry0 || miny >= ry1) continue;
                const float cov = clipArea(q, cx0, ry0, cx1, ry1) / ((cx1 - cx0) * (ry1 - ry0));
                (q.kind == 1 ? out.hazard : out.solid)[r * Vision::COLS + c] += cov;
            }
        }
    }
    for (int z = 0; z < Vision::ZONES; ++z) {
        out.hazard[z] = std::min(1.f, out.hazard[z] * 2.5f);
        out.solid[z] = std::min(1.f, out.solid[z] * 1.5f);
    }
}

// ------------------------------------------------------------------------------------------------
// Settings
// ------------------------------------------------------------------------------------------------
struct AgentSettings {
    double hazardHz = 90, solidHz = 50;      // eye cell rate when a zone is completely full
    double painHz = 100, painMs = 150;       // dopamine "ouch" on death
    double bestHz = 100, bestMs = 250;       // big reward: new best
    double jumpHz = 35, jumpMs = 90;         // small reward: got past a hazard
    int onSpikes = 17, offSpikes = 12;       // jump cells' spikes in the last 50 ms: press / let go
    double blurCols = 0.6, blurRows = 0.4;   // eye cells see a little of the neighbouring patches too (overlapping view), so what it learns about one distance carries over to the next
    int bestEveryPercent = 3;                // after passing the old best, another reward every N %
};

struct Event {
    double t;
    std::string kind;  // jump | pain | best | clear | info
    std::string text;
};

// ------------------------------------------------------------------------------------------------
// The agent
// ------------------------------------------------------------------------------------------------
class Agent {
public:
    Brain brain;
    AgentSettings S;
    bool ready = false;
    bool realVision = false;       // optional: eyes read the game's real (rotated, live) hitboxes
    std::vector<Quad> quads;       // filled by the game side every frame when realVision is on

    // ---- level bookkeeping --------------------------------------------------------------------
    int levelId = 0;
    int attempts = 0;
    float bestPercent = 0;
    float lastPercent = 0;
    float percentNow = 0;
    std::vector<float> history;          // percent reached, per attempt (last 400)
    int deathMap[100] = {0};             // deaths per 1 % of the level
    int killedBySpike = 0, killedByBlock = 0, killedByOther = 0;
    long lifetimeAttempts = 0;
    double playSeconds = 0;              // game time the fly has lived through
    std::vector<int> bestPresses;        // frame numbers where it pressed / let go, best attempt
    int bestPressesAttempt = 0;
    bool beatLevel = false;
    int practiceAttempts = 0;           // practice / start-position runs (kept apart from the level's real tries)

    // ---- live state (for the dashboard) --------------------------------------------------------
    Vision vision;
    bool pressed = false;
    double urge = 0;                     // 0..1+  how close the jump cells are to deciding
    double frameMs = 0;                  // wall-clock cost of one brain frame (smoothed)
    std::deque<Event> events;
    double clock = 0;                    // seconds since the agent started (for event times)
    std::string lastThought;

    // ---- API: level ----------------------------------------------------------------------------
    void setLevel(int id) {
        if (id == levelId) return;
        levelId = id;
        attempts = 0; bestPercent = 0; lastPercent = 0; history.clear();
        std::fill(std::begin(deathMap), std::end(deathMap), 0);
        killedBySpike = killedByBlock = killedByOther = 0;
        bestPresses.clear(); bestPressesAttempt = 0; beatLevel = false;
    }

    // practice: the game says this run was started from a start position / in practice mode
    void beginAttempt(const Scene* scene, bool practice = false) {
        scene_ = scene;
        practiceFlag_ = isPractice_ = practice; startKnown_ = false; fromPercent_ = 0;
        lastReleaseFrame_ = lastLandFrame_ = -1000; rewardReportPending_ = false; brain.takeRewardReport();
        flushPain();
        brain.reset();
        painLeftMs_ = painRestMs_ = 0;
        frameNo_ = 0; nextCluster_ = 0; curPresses_.clear(); pendingClears_.clear(); pendingEnds_.clear(); warmup_ = 3; adaptInit_ = false; lastPx_ = 0; lastAirFrame_ = lastPressFrame_ = -1000; prevGrounded_ = true;
        pressed_ = false; pressed = false; urge = 0;
        std::fill(std::begin(winSpikes_), std::end(winSpikes_), 0);
        rewardLeftMs_ = 0; rewardHz_ = 0;
        bestAtStart_ = bestPercent; nextBestMark_ = bestPercent + 0.01f;
        lastJumpSpikes_ = brain.spikeTotal[G_JUMP];
        std::fill(std::begin(vision.hazard), std::end(vision.hazard), 0.f);
        std::fill(std::begin(vision.solid), std::end(vision.solid), 0.f);
        percentNow = 0;
        note("start", practice ? "--- Practice try #" + std::to_string(practiceAttempts + 1) + " starts ---"
                               : "--- New try #" + std::to_string(attempts + 1) + " starts ---");
    }

    // ---- API: one game frame (1/60 s) ----------------------------------------------------------
    // Returns whether jump should be held down during this frame.
    bool frame(float px, float py, float percent, bool grounded = true) {
        using clk = std::chrono::steady_clock;
        const auto t0 = clk::now();
        percentNow = percent;
        if (!ready || !scene_) return false;

        // A sudden jump in position (an old reading right after a reset, a teleport) must never be
        // mistaken for gameplay: sit out a few frames, skip every hazard that is already behind us,
        // and let the brain see nothing and press nothing meanwhile.
        if (frameNo_ > 0 && (px < lastPx_ - 1.f || px > lastPx_ + 80.f)) { warmup_ = 3; adaptInit_ = false; }
        lastPx_ = px;
        if (warmup_ > 0) {
            --warmup_;
            while (nextCluster_ < scene_->clusterEnd.size() && px > scene_->clusterEnd[nextCluster_] + 20.f) ++nextCluster_;
            pendingClears_.clear(); pendingEnds_.clear();
            pressed_ = pressed = false; urge = 0;
            ++frameNo_;
            return false;
        }

        // where this run really started (read after the warm-up frames, not at the reset)
        if (!startKnown_) {
            startKnown_ = true; fromPercent_ = percent;
            if (isPractice_) {
                // "new best" in practice means beating the farthest earlier practice run from this same start;
                // the very first run from a start has nothing to beat, so it earns no best-reward at all
                const auto it = practiceBest_.find(static_cast<int>(std::lround(percent)));
                bestAtStart_ = it != practiceBest_.end() ? it->second : 1e9f;
                nextBestMark_ = bestAtStart_ + 0.01f;
                note("info", "Practicing from " + pct(percent) + ".");
            }
        }

        // 1. eyes
        if (realVision) computeVisionQuads(quads, px, py, vision); else computeVision(*scene_, px, py, vision);
        adaptSolid();
        blurDrive();
        brain.setDrive(driveFromVision());

        // 2. dopamine drip (reward events that were queued)
        if (rewardLeftMs_ > 0) { brain.setReward(rewardHz_); rewardLeftMs_ -= 1000.0 / 60.0; }
        else {
            brain.setReward(0); rewardHz_ = 0;
            if (rewardReportPending_) {   // the reward just finished: say what it did (a read-out only)
                rewardReportPending_ = false;
                note("learn", "Reward DONE (" + rewardKind_ + "): " + std::to_string(brain.takeRewardReport()) + " connections strengthened toward what he was doing.");
            }
        }

        // 3. let the brain think for 1/60 s
        brain.run(1000.0 / 60.0);

        // 4. read the jump cells
        const uint64_t tot = brain.spikeTotal[G_JUMP];
        winSpikes_[frameNo_ % 3] = static_cast<int>(tot - lastJumpSpikes_);
        lastJumpSpikes_ = tot;
        const int recent = winSpikes_[0] + winSpikes_[1] + winSpikes_[2];
        urge = std::min(1.5, static_cast<double>(recent) / std::max(1, S.onSpikes));
        const bool was = pressed_;
        if (!pressed_ && recent >= S.onSpikes) pressed_ = true;
        else if (pressed_ && recent < S.offSpikes) pressed_ = false;
        if (pressed_ != was) { curPresses_.push_back(frameNo_); if (pressed_) lastPressFrame_ = frameNo_; else lastReleaseFrame_ = frameNo_; }
        if (!prevGrounded_ && grounded) lastLandFrame_ = frameNo_;
        // what the GAME says happened: the cube really left the ground (shortly after a press)
        if (!grounded) lastAirFrame_ = frameNo_;
        if (prevGrounded_ && !grounded && frameNo_ - lastPressFrame_ <= 8)
            note("jump", "Jumped! (try #" + tryLabel() + ", at " + pct(percent) + ", x=" + num(px) + ", next hazard starts x=" + num(nextHazardX(px)) + ")");
        prevGrounded_ = grounded;
        pressed = pressed_;

        // 5. rewards from what just happened
        while (nextCluster_ < scene_->clusterEnd.size() && px > scene_->clusterEnd[nextCluster_] + 20.f) {
            ++nextCluster_;
            if (frameNo_ - lastAirFrame_ > 45) continue;  // never left the ground near it: nothing to reward
            pendingClears_.push_back(frameNo_); pendingEnds_.push_back(scene_->clusterEnd[nextCluster_ - 1]);  // paid only if it is still alive a moment later
        }
        while (!pendingClears_.empty() && frameNo_ - pendingClears_.front() >= CLEAR_DELAY_FRAMES) {
            const float endX = pendingEnds_.front();
            pendingClears_.erase(pendingClears_.begin()); pendingEnds_.erase(pendingEnds_.begin());
            queueReward(S.jumpHz, S.jumpMs); rewardKind_ = "got past a hazard"; rewardReportPending_ = true;
            note("clear", "Got past a hazard. Small reward. (try #" + tryLabel() + ", at " + pct(percentNow) + ", x=" + num(lastPx_) + ", it ended at x=" + num(endX) + ")");
        }
        if (percent > nextBestMark_ && percent > bestAtStart_ && attemptsBeforeBestReward()) {
            queueReward(S.bestHz, S.bestMs); rewardKind_ = "new best"; rewardReportPending_ = true;
            note("best", isPractice_ ? "New practice best! Big reward." : "New best! Big reward.");
            nextBestMark_ = percent + static_cast<float>(S.bestEveryPercent);
        }

        ++frameNo_;
        playSeconds += 1.0 / 60.0;
        clock += 1.0 / 60.0;
        const double ms = std::chrono::duration<double, std::milli>(clk::now() - t0).count();
        frameMs = frameMs == 0 ? ms : frameMs * 0.95 + ms * 0.05;
        updateThought();
        return pressed_;
    }

    // ---- API: died ---------------------------------------------------------------------------
    // kind: 0 spike/saw, 1 block, 2 other
    void onDeath(float percent, int kind) {
        const int bin = std::max(0, std::min(99, static_cast<int>(percent)));
        ++deathMap[bin];
        (kind == 0 ? killedBySpike : kind == 1 ? killedByBlock : killedByOther)++;
        deathFrame_ = frameNo_;
        if (isPractice_) {
            // practice runs are tracked on their own: they never touch the level's tries, best, history or replay
            ++practiceAttempts;
            if (startKnown_) {
                float& pb = practiceBest_[static_cast<int>(std::lround(fromPercent_))];
                pb = std::max(pb, percent);
            }
        } else {
            ++attempts; ++lifetimeAttempts;
            lastPercent = percent;
            history.push_back(percent);
            if (history.size() > 400) history.erase(history.begin());
            if (percent > bestPercent + 1e-4f) {
                bestPercent = percent;
                bestPresses = curPresses_; bestPressesAttempt = attempts;
            }
        }
        // dying right after a hazard cancels the "got past it" reward that was still waiting
        pendingClears_.clear(); pendingEnds_.clear();
        if (ready) {  // pain: the "ouch" cells fire while it is still looking at what killed it
            brain.setReward(0);
            brain.setPain(S.painHz);
            brain.takePainReport();  // start a fresh tally for this death
            diedHolding_ = pressed_ || (frameNo_ - lastPressFrame_ <= 6);
            painReportPending_ = true;
            painLeftMs_ = S.painMs; painRestMs_ = 60;  // played out a frame at a time by deadTick() so the game does not hitch
        }
        note("pain", "Ouch! Died at " + pct(percent) + (isPractice_ ? " (practice from " + pct(fromPercent_) + ")." : "."));
        pressed_ = pressed = false;
    }

    // Called once per game frame while the player is dead (the death animation): plays out the pain
    // in small slices instead of one long freeze.
    void deadTick() {
        if (!ready) return;
        if (painLeftMs_ > 0) {
            brain.run(1000.0 / 60.0);
            painLeftMs_ -= 1000.0 / 60.0;
            if (painLeftMs_ <= 0) brain.setPain(0);
        } else if (painRestMs_ > 0) {
            brain.run(1000.0 / 60.0);
            painRestMs_ -= 1000.0 / 60.0;
        }
        if (painLeftMs_ <= 0 && painRestMs_ <= 0 && painReportPending_) reportPain();
    }
    // One plain line saying what the "ouch" just did to him (a read-out only; it changes nothing).
    void reportPain() {
        painReportPending_ = false;
        const auto r = brain.takePainReport();
        const std::string pen = num(static_cast<float>(brain.P.jPainTogether * 100.0));
        auto secs = [&](int f) { char b[24]; std::snprintf(b, sizeof b, "%.2f", (deathFrame_ - f) / 60.0); return std::string(b); };
        std::string tl = " Timeline: ";
        tl += lastPressFrame_ > -500 ? "last press " + secs(lastPressFrame_) + " s before death" : "no press this try";
        tl += diedHolding_ ? ", still holding" : (lastReleaseFrame_ > -500 ? ", let go " + secs(lastReleaseFrame_) + " s before" : "");
        tl += lastLandFrame_ > -500 ? "; last landing " + secs(lastLandFrame_) + " s before" : "";
        tl += prevGrounded_ ? "; on the ground at death." : "; in the air at death.";
        if (diedHolding_)
            note("learn", "He was holding jump when he died. Mistimed-jump penalty DONE (" + pen + "%): " + std::to_string(r.weakened) +
                          " connections weakened, " + std::to_string(r.strengthened) + " pushed toward jumping." + tl);
        else
            note("learn", "He wasn't pressing when he died. Pain DONE: " + std::to_string(r.strengthened) + " connections pushed toward jumping, " +
                          std::to_string(r.weakened) + " weakened (penalty " + pen + "%)." + tl);
    }
    void flushPain() {  // finish any pain that is still playing out (the level reset came early)
        while (ready && (painLeftMs_ > 0 || painRestMs_ > 0)) deadTick();
    }

    void onLevelComplete() {
        if (isPractice_) { ++practiceAttempts; note("best", "Reached the end in practice mode (it doesn't count as beating the level)."); return; }
        beatLevel = true;
        if (percentNow < 100) percentNow = 100;
        lastPercent = 100; bestPercent = 100; ++attempts; ++lifetimeAttempts;
        history.push_back(100);
        bestPresses = curPresses_; bestPressesAttempt = attempts;
        note("best", "It beat the level!");
    }

    // ---- replay ------------------------------------------------------------------------------
    // Returns whether jump is held at this frame of a replay.
    bool replayHeld(int frame) const {
        bool held = false;
        for (int f : bestPresses) { if (f > frame) break; held = !held; }
        return held;
    }
    int bestFrames() const { return bestPresses.empty() ? 0 : bestPresses.back() + 120; }

    // ---- misc ----------------------------------------------------------------------------------
    void note(const std::string& kind, const std::string& text) {
        events.push_back({clock, kind, text});
        while (events.size() > 40) events.pop_front();
    }

    // ---- saving --------------------------------------------------------------------------------
    bool save(const std::string& dir, const std::string& slot) const {
        const std::string base = dir + "/" + slot;
        if (!brain.saveLearning(base + ".flyl")) return false;
        std::ofstream f(base + ".json");
        if (!f) return false;
        f << "{\"levelId\":" << levelId << ",\"attempts\":" << attempts << ",\"best\":" << bestPercent
          << ",\"last\":" << lastPercent << ",\"lifetime\":" << lifetimeAttempts << ",\"playSeconds\":" << playSeconds
          << ",\"killedBySpike\":" << killedBySpike << ",\"killedByBlock\":" << killedByBlock
          << ",\"killedByOther\":" << killedByOther << ",\"bestPressesAttempt\":" << bestPressesAttempt
          << ",\"beat\":" << (beatLevel ? 1 : 0);
        f << ",\"history\":["; for (size_t i = 0; i < history.size(); ++i) f << (i ? "," : "") << history[i];
        f << "],\"deathMap\":["; for (int i = 0; i < 100; ++i) f << (i ? "," : "") << deathMap[i];
        f << "],\"bestPresses\":["; for (size_t i = 0; i < bestPresses.size(); ++i) f << (i ? "," : "") << bestPresses[i];
        f << "]}";
        return static_cast<bool>(f);
    }

    bool load(const std::string& dir, const std::string& slot, std::string* err = nullptr) {
        const std::string base = dir + "/" + slot;
        if (!brain.loadLearning(base + ".flyl")) { if (err) *err = "no saved brain called '" + slot + "' that fits this version's eyes"; return false; }
        std::ifstream f(base + ".json");
        if (f) {
            std::stringstream ss; ss << f.rdbuf();
            mj::Value v;
            if (mj::parse(ss.str(), v)) {
                levelId = static_cast<int>(v["levelId"].num);
                attempts = static_cast<int>(v["attempts"].num);
                bestPercent = static_cast<float>(v["best"].num);
                lastPercent = static_cast<float>(v["last"].num);
                lifetimeAttempts = static_cast<long>(v["lifetime"].num);
                playSeconds = v["playSeconds"].num;
                killedBySpike = static_cast<int>(v["killedBySpike"].num);
                killedByBlock = static_cast<int>(v["killedByBlock"].num);
                killedByOther = static_cast<int>(v["killedByOther"].num);
                bestPressesAttempt = static_cast<int>(v["bestPressesAttempt"].num);
                beatLevel = v["beat"].num > 0;
                history = v["history"].numbers<float>();
                auto dm = v["deathMap"].numbers<int>();
                for (int i = 0; i < 100; ++i) deathMap[i] = i < (int)dm.size() ? dm[i] : 0;
                bestPresses = v["bestPresses"].numbers<int>();
            }
        }
        note("info", "Loaded brain '" + slot + "'.");
        return true;
    }

    void newFly() {  // forget everything it learned and all stats
        brain.forgetEverything();
        int id = levelId; levelId = -1; setLevel(id);
        lifetimeAttempts = 0; playSeconds = 0;
        events.clear();
        note("info", "A brand new fly. It remembers nothing.");
    }

    // ---- what the dashboard shows ---------------------------------------------------------------
    std::string stateJson() const {
        std::ostringstream o;
        o.setf(std::ios::fixed); o.precision(3);
        o << "{\"ready\":" << (ready ? 1 : 0) << ",\"level\":" << levelId << ",\"attempts\":" << attempts
          << ",\"best\":" << bestPercent << ",\"last\":" << lastPercent << ",\"now\":" << percentNow
          << ",\"lifetime\":" << lifetimeAttempts << ",\"playSeconds\":" << playSeconds
          << ",\"frameMs\":" << frameMs << ",\"urge\":" << urge << ",\"pressed\":" << (pressed ? 1 : 0)
          << ",\"beat\":" << (beatLevel ? 1 : 0) << ",\"hasReplay\":" << (bestPresses.empty() ? 0 : 1)
          << ",\"practice\":{\"on\":" << (isPractice_ ? 1 : 0) << ",\"from\":" << fromPercent_ << ",\"tries\":" << practiceAttempts
          << ",\"best\":" << practiceBestNow() << "}"
          << ",\"visionMode\":\"" << (realVision ? "real" : "classic") << "\"" << ",\"thought\":\"" << esc(lastThought) << "\",\"mood\":\"" << mood() << "\"";
        o << ",\"cols\":" << Vision::COLS << ",\"rows\":" << Vision::ROWS << ",\"colEdges\":["; for (int i = 0; i <= Vision::COLS; ++i) o << (i ? "," : "") << Vision::colEdge[i];
        o << "],\"rowEdges\":["; for (int i = 0; i <= Vision::ROWS; ++i) o << (i ? "," : "") << Vision::rowEdge[i];
        o << "],\"hazard\":["; for (int i = 0; i < Vision::ZONES; ++i) o << (i ? "," : "") << vision.hazard[i];
        o << "],\"solid\":["; for (int i = 0; i < Vision::ZONES; ++i) o << (i ? "," : "") << vision.solid[i];
        o << "],\"history\":["; for (size_t i = 0; i < history.size(); ++i) o << (i ? "," : "") << history[i];
        o << "],\"deathMap\":["; for (int i = 0; i < 100; ++i) o << (i ? "," : "") << deathMap[i];
        o << "],\"killers\":{\"spike\":" << killedBySpike << ",\"block\":" << killedByBlock << ",\"other\":" << killedByOther << "}";
        o << ",\"learned\":{\"jump\":" << brain.jumpMeanChange() << ",\"memory\":" << brain.meanWeakening()
          << ",\"pain\":" << brain.dopaminePain() << ",\"reward\":" << brain.dopamineReward() << "}";
        o << ",\"settings\":{\"painHz\":" << S.painHz << ",\"bestHz\":" << S.bestHz << ",\"jumpHz\":" << S.jumpHz << ",\"mistimed\":" << brain.P.jPainTogether * 100.0
          << ",\"onSpikes\":" << S.onSpikes << "}";
        o << ",\"events\":["; bool first = true;
        for (auto it = events.rbegin(); it != events.rend() && std::distance(events.rbegin(), it) < 14; ++it) {
            o << (first ? "" : ",") << "{\"t\":" << it->t << ",\"k\":\"" << it->kind << "\",\"x\":\"" << esc(it->text) << "\"}";
            first = false;
        }
        o << "]}";
        return o.str();
    }

private:
    const Scene* scene_ = nullptr;
    int frameNo_ = 0;
    size_t nextCluster_ = 0;
    int lastAirFrame_ = -1000, lastPressFrame_ = -1000;
    bool prevGrounded_ = true;
    float solidAvg_[Vision::ZONES] = {0}, solidDrive_[Vision::ZONES] = {0}, hazDrive_[Vision::ZONES] = {0};
    bool adaptInit_ = false;
    int warmup_ = 3;
    float lastPx_ = 0;
    bool diedHolding_ = false, painReportPending_ = false;
    bool practiceFlag_ = false, isPractice_ = false, startKnown_ = false, rewardReportPending_ = false;
    float fromPercent_ = 0;
    int deathFrame_ = 0, lastReleaseFrame_ = -1000, lastLandFrame_ = -1000;
    std::string rewardKind_;
    std::map<int, float> practiceBest_;
    float practiceBestNow() const { if (!isPractice_ || !startKnown_) return -1.f; auto it = practiceBest_.find(static_cast<int>(std::lround(fromPercent_))); return it == practiceBest_.end() ? -1.f : it->second; }
    std::string tryLabel() const { return isPractice_ ? "P" + std::to_string(practiceAttempts + 1) : std::to_string(attempts + 1); }
    double painLeftMs_ = 0, painRestMs_ = 0;
    std::vector<int> pendingClears_;
    std::vector<float> pendingEnds_;
    static constexpr int CLEAR_DELAY_FRAMES = 20;  // ~1/3 s alive after the hazard before it counts
    bool pressed_ = false;
    std::vector<int> curPresses_;
    int winSpikes_[3] = {0, 0, 0};
    uint64_t lastJumpSpikes_ = 0;
    double rewardLeftMs_ = 0, rewardHz_ = 0;
    float bestAtStart_ = 0, nextBestMark_ = 0;
    std::vector<uint32_t> eyeCell_;
    std::vector<int> eyeZone_;
    std::vector<uint8_t> eyeChannel_;  // 0 hazard, 1 solid
    std::vector<std::pair<uint32_t, float>> drive_;

public:
    // Called once after the brain is loaded: decides which eye cell looks at which zone and colour.
    void buildEye() {
        eyeCell_ = brain.R.eye;
        const int n = static_cast<int>(eyeCell_.size());
        std::vector<int> perm(Vision::ZONES);
        for (int i = 0; i < Vision::ZONES; ++i) perm[i] = i;
        std::mt19937 rng(12345);  // fixed, so a saved brain always sees the same way
        std::shuffle(perm.begin(), perm.end(), rng);
        eyeZone_.assign(n, 0); eyeChannel_.assign(n, 0);
        int hz = 0, sl = 0;
        for (int k = 0; k < n; ++k) {
            const bool solid = (k % 3 == 2);
            eyeChannel_[k] = solid ? 1 : 0;
            eyeZone_[k] = perm[(solid ? sl++ : hz++) % Vision::ZONES];
        }
        drive_.reserve(n);
        ready = n > 0;
    }

private:
    // Eyes get used to things that never change (the floor under the cube): that part fades out of what
    // the eye cells are driven by, while anything NEW (a block coming into view) still gets through.
    // The picture on the dashboard still shows everything.
    void adaptSolid() {
        constexpr float alpha = 1.f / 36.f;  // ~0.6 s
        for (int z = 0; z < Vision::ZONES; ++z) {
            if (!adaptInit_) solidAvg_[z] = vision.solid[z];
            solidAvg_[z] += (vision.solid[z] - solidAvg_[z]) * alpha;
            solidDrive_[z] = std::max(0.f, vision.solid[z] - 0.9f * solidAvg_[z]);
        }
        adaptInit_ = true;
    }
    void blurOne(const float* in, float* out) const {
        constexpr int C = Vision::COLS, R = Vision::ROWS;
        const float bc = static_cast<float>(S.blurCols), br = static_cast<float>(S.blurRows);
        for (int r = 0; r < R; ++r)
            for (int c = 0; c < C; ++c) {
                float m = in[r * C + c];
                if (c > 0) m = std::max(m, bc * in[r * C + c - 1]);
                if (c < C - 1) m = std::max(m, bc * in[r * C + c + 1]);
                if (r > 0) m = std::max(m, br * in[(r - 1) * C + c]);
                if (r < R - 1) m = std::max(m, br * in[(r + 1) * C + c]);
                out[r * C + c] = m;
            }
    }
    void blurDrive() {
        blurOne(vision.hazard, hazDrive_);
        float tmp[Vision::ZONES];
        std::copy(std::begin(solidDrive_), std::end(solidDrive_), tmp);
        blurOne(tmp, solidDrive_);
    }
    std::vector<std::pair<uint32_t, float>> driveFromVision() {
        drive_.clear();
        for (size_t k = 0; k < eyeCell_.size(); ++k) {
            const int z = eyeZone_[k];
            const float c = eyeChannel_[k] ? solidDrive_[z] : hazDrive_[z];
            if (c > 0.02f) drive_.push_back({eyeCell_[k], static_cast<float>(c * (eyeChannel_[k] ? S.solidHz : S.hazardHz))});
        }
        return drive_;
    }

    void queueReward(double hz, double ms) {
        rewardHz_ = std::max(rewardHz_, hz);
        rewardLeftMs_ = std::max(rewardLeftMs_, ms);
    }
    bool attemptsBeforeBestReward() const { return true; }

    static std::string num(float v) { char b[32]; std::snprintf(b, sizeof b, "%.0f", v); return b; }
    float nextHazardX(float px) const {
        if (!scene_) return -1;
        for (auto& o : scene_->objs) if (o.kind == 1 && o.x1 > px) return o.x0;
        return -1;
    }
    static std::string pct(float p) { char b[32]; std::snprintf(b, sizeof b, "%.0f%%", p); return b; }
    static std::string esc(const std::string& s) {
        std::string o;
        for (char c : s) { if (c == '"' || c == '\\') o.push_back('\\'); if (c == '\n') o += "\\n"; else o.push_back(c); }
        return o;
    }

    const char* mood() const {
        if (!ready) return "loading";
        if (brain.dopaminePain() > 0.15) return "hurt";
        if (brain.dopamineReward() > 0.15) return "happy";
        return "calm";
    }

    // Plain-language read-out. It is a summary of what the cells are doing, not a real thought.
    void updateThought() {
        float nearHaz = 0, mid = 0, nearSolid = 0, farHaz = 0;
        for (int r = 0; r < Vision::ROWS; ++r)
            for (int c = 0; c < Vision::COLS; ++c) {
                const float h = vision.hazard[r * Vision::COLS + c];
                if (c <= 2) nearHaz = std::max(nearHaz, h);          // closer than ~2 blocks
                else if (c <= 6) mid = std::max(mid, h);             // ~2 to 6 blocks
                else farHaz = std::max(farHaz, h);
                if (c <= 1 && r >= 2 && r <= 5) nearSolid = std::max(nearSolid, vision.solid[r * Vision::COLS + c]);  // above the floor
            }
        std::string t;
        if (pressed_) t = "Decided to jump!";
        else if (urge > 0.7) t = "Getting ready to jump...";
        else if (nearHaz > 0.25) t = "Sees a hazard RIGHT in front of it!";
        else if (mid > 0.25) t = "Sees a hazard coming up fast.";
        else if (farHaz > 0.25) t = "Sees a hazard far ahead.";
        else if (nearSolid > 0.4) t = "Sees a wall or block ahead.";
        else t = "Nothing dangerous in sight.";
        lastThought = t;
    }
};

}  // namespace fly
