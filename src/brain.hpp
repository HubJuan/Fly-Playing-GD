// Whole-brain fruit fly simulation (leaky integrate-and-fire neurons on the real wiring diagram),
// plus dopamine-gated learning at the mushroom body. No external dependencies.
//
// Neuron model = Shiu et al. 2024 (Nature):  rest/reset -52 mV, threshold -45 mV, membrane 20 ms,
// synapse 5 ms, refractory 2.2 ms, synaptic delay 1.8 ms, 0.275 mV per synapse (sign = transmitter).
// Learning  = Kenyon cell -> output cell synapses are weakened when dopamine arrives while the
// Kenyon cell was recently active (Hige et al. 2015; set-up follows Asis 2026 / Bennett et al. 2021).
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include "minijson.hpp"

namespace fly {

struct Retina {
    std::vector<uint32_t> idx;
    std::vector<float> u, v;
    std::vector<uint8_t> eye;
};

struct Roles {
    Retina r16, r7, r8;
    std::vector<uint32_t> kc, ppl1, pam, jump, mbon, eye, visualKc;
    std::vector<float> painShare, rewardShare;  // per output cell: listens to pain / reward dopamine
};

struct Params {
    // neuron model (Shiu et al. 2024)
    double dtMs = 0.5;  // 0.1 is the paper's step; 0.5 is ~5x faster and close enough for a game
    float vRest = -52.f, vTh = -45.f;
    double tauM = 20.0, tauS = 5.0, tRef = 2.2, tDelay = 1.8;
    float wSyn = 0.275f;
    // learning (authored; tune in settings)
    double eta = 0.35;            // learning speed (per second of simulated time, per unit trace*dopamine)
    double recoverPerSec = 0.004; // slow drift of changed synapses back toward the original wiring
    double tauEligMs = 400.0;     // how long a Kenyon cell "remembers" it was just active
    double tauDopaMs = 120.0;     // smoothing of the dopamine cells' own firing rate
    float wMin = 0.1f, wMax = 1.0f;
    double plastPeriodMs = 10.0;
    double rateTauMs = 60.0;      // smoothing used for the rate read-outs
    // general reward/pain-gated rule on the synapses that feed the jump cells (authored)
    double jEta = 0.08;           // learning speed
    double jPainTogether = 0.15;  // how strongly pain weakens "looking AND jumping" (a jump that was only badly timed should not be punished as hard as not jumping)
    double jPainFlip = 1.2;       // after pain: how strongly "I was looking at this and did NOT act" is strengthened
    double jForgetPerSec = 0.002; // slow drift back to the original wiring
    double jPostTauMs = 350.0;    // click memory: how long a jump cell's own activity is remembered (default = same as jTauMs)
    double jTauMs = 350.0;        // how long a cell "remembers" it was just active
    float jMin = 0.2f, jMax = 3.0f;
    double noiseHz = 3.0;         // background twitching of the jump cells (spontaneous activity = trial and error)
    float eyeKcGain = 3.f;        // authored: strengthens eye-cell -> visual Kenyon cell synapses (paper used x8 for smell)
};

enum Group { G_KC = 0, G_OUT_PAIN, G_OUT_REWARD, G_PPL1, G_PAM, G_JUMP, G_COUNT };

class Brain {
public:
    Params P;
    Roles R;
    int n = 0;
    uint64_t edges = 0;

    // ---- loading -------------------------------------------------------------------
    bool load(const std::string& binPath, const std::string& rolesPath, std::string* err = nullptr) {
        auto fail = [&](const std::string& m) { if (err) *err = m; return false; };
        std::ifstream f(binPath, std::ios::binary);
        if (!f) return fail("cannot open " + binPath);
        char magic[4]; uint32_t ver, nn; uint64_t ne;
        f.read(magic, 4); f.read(reinterpret_cast<char*>(&ver), 4);
        f.read(reinterpret_cast<char*>(&nn), 4); f.read(reinterpret_cast<char*>(&ne), 8);
        if (!f || std::memcmp(magic, "FLYB", 4) != 0 || ver != 1) return fail("brain.bin has the wrong format");
        n = static_cast<int>(nn); edges = ne;
        rowPtr_.resize(n + 1); col_.resize(ne); wBase_.resize(ne);
        f.read(reinterpret_cast<char*>(rowPtr_.data()), (n + 1) * 4);
        f.read(reinterpret_cast<char*>(col_.data()), ne * 4);
        f.read(reinterpret_cast<char*>(wBase_.data()), ne * 2);
        if (!f) return fail("brain.bin is truncated");

        std::ifstream rf(rolesPath);
        if (!rf) return fail("cannot open " + rolesPath);
        std::stringstream ss; ss << rf.rdbuf();
        mj::Value root;
        if (!mj::parse(ss.str(), root)) return fail("roles.json is not valid");
        auto readRetina = [&](const mj::Value& v, Retina& r) {
            r.idx = v["index"].numbers<uint32_t>();
            r.u = v["u"].numbers<float>();
            r.v = v["v"].numbers<float>();
            r.eye = v["eye"].numbers<uint8_t>();
        };
        readRetina(root["R16"], R.r16); readRetina(root["R7"], R.r7); readRetina(root["R8"], R.r8);
        R.kc = root["KC"].numbers<uint32_t>();
        R.ppl1 = root["PPL1"].numbers<uint32_t>();
        R.pam = root["PAM"].numbers<uint32_t>();
        R.jump = root["JUMP"].numbers<uint32_t>();
        R.eye = root["EYE"]["index"].numbers<uint32_t>();
        R.visualKc = root["VISUAL_KC"].numbers<uint32_t>();
        R.mbon = root["MBON"]["index"].numbers<uint32_t>();
        R.painShare = root["MBON"]["pain_share"].numbers<float>();
        R.rewardShare = root["MBON"]["reward_share"].numbers<float>();
        if (R.kc.empty() || R.mbon.empty() || R.jump.empty()) return fail("roles.json is missing groups");

        setupGroups();
        setupPlastic();
        setupJumpInputs();
        allocState();
        reset();
        return true;
    }

    // ---- state ---------------------------------------------------------------------
    // Clears activity (voltages, traces). Learned synapses are kept.
    void reset() {
        std::fill(v_.begin(), v_.end(), P.vRest);
        std::fill(g_.begin(), g_.end(), 0.f);
        std::fill(refr_.begin(), refr_.end(), 0);
        for (auto& s : ring_) s.clear();
        std::fill(kcTrace_.begin(), kcTrace_.end(), 0.f);
        std::fill(kcCount_.begin(), kcCount_.end(), 0);
        std::fill(preTrace_.begin(), preTrace_.end(), 0.f); std::fill(preCount_.begin(), preCount_.end(), 0);
        std::fill(postTrace_.begin(), postTrace_.end(), 0.f); std::fill(postCount_.begin(), postCount_.end(), 0);
        std::fill(std::begin(rateTrace_), std::end(rateTrace_), 0.0);
        dopaPain_ = dopaReward_ = 0.0;
        painHz_ = rewardHz_ = 0.0;
        step_ = 0; stepsSincePlast_ = 0; ppl1Count_ = pamCount_ = 0;
        spikesLastStep = 0;
    }

    // Forgets everything it learned (fresh fly).
    void forgetEverything() {
        std::fill(factor_.begin(), factor_.end(), 1.f);
        for (size_t s = 0; s < plasticEdge_.size(); ++s) wf_[plasticEdge_[s]] = wBaseF(plasticEdge_[s]);
        std::fill(jFactor_.begin(), jFactor_.end(), 1.f);
        for (size_t s = 0; s < jEdge_.size(); ++s) wf_[jEdge_[s]] = wBaseF(jEdge_[s]);
        totalDopaminePain = totalDopamineReward = 0;
    }

    void setSeed(uint64_t s) { rng_ = 0x9E3779B97F4A7C15ull ^ (s * 0xD1B54A32D192ED03ull); if (!rng_) rng_ = 1; }

    // ---- inputs --------------------------------------------------------------------
    // Sets which neurons are driven by outside input and at what rate (Hz). Replaces the previous set.
    void setDrive(const std::vector<std::pair<uint32_t, float>>& d) {
        driveIdx_.clear(); driveProb_.clear();
        for (auto& p : d) {
            if (p.second <= 0.f || p.first >= (uint32_t)n) continue;
            driveIdx_.push_back(p.first);
            driveProb_.push_back(static_cast<float>(p.second * P.dtMs * 1e-3));
        }
    }
    // The brain's own dopamine cells get driven (stand-in for pain / reward sensors that the fly model lacks).
    void setPain(double hz) { painHz_ = hz; }
    void setReward(double hz) { rewardHz_ = hz; }

    // ---- running -------------------------------------------------------------------
    void step() {
        const int slot = static_cast<int>(step_ % delaySteps_);
        auto& arriving = ring_[slot];
        // 1. spikes that left 1.8 ms ago arrive
        for (uint32_t src : arriving) {
            const uint64_t a = rowPtr_[src], b = rowPtr_[src + 1];
            for (uint64_t e = a; e < b; ++e) g_[col_[e]] += wf_[e];
        }
        arriving.clear();
        auto& out = arriving;  // reuse the slot for the new spikes

        // 2. outside input and dopamine drive: forced spikes
        const float dtS = static_cast<float>(P.dtMs * 1e-3);
        for (size_t i = 0; i < driveIdx_.size(); ++i)
            if (rnd() < driveProb_[i]) forceSpike(driveIdx_[i], out);
        if (painHz_ > 0) { float p = static_cast<float>(painHz_) * dtS; for (uint32_t i : R.ppl1) if (rnd() < p) forceSpike(i, out); }
        if (P.noiseHz > 0) { float p = static_cast<float>(P.noiseHz) * dtS; for (uint32_t i : R.jump) if (rnd() < p) forceSpike(i, out); }
        if (rewardHz_ > 0) { float p = static_cast<float>(rewardHz_) * dtS; for (uint32_t i : R.pam) if (rnd() < p) forceSpike(i, out); }

        // 3. integrate every neuron one step (exact solution of the two linked equations)
        const float vr = P.vRest, vth = P.vTh;
        for (int i = 0; i < n; ++i) {
            if (refr_[i] > 0) { --refr_[i]; continue; }
            const float gi = g_[i];
            const float vp = v_[i] - vr;
            if (gi == 0.f && vp == 0.f) continue;
            const float vn = vp * aM_ + gi * bM_;
            g_[i] = gi * aS_;
            v_[i] = vr + vn;
            if (v_[i] > vth) {
                v_[i] = vr; g_[i] = 0.f; refr_[i] = refrSteps_;
                out.push_back(static_cast<uint32_t>(i));
            }
            else if (std::fabs(vn) < 1e-4f && std::fabs(g_[i]) < 1e-4f) { v_[i] = vr; g_[i] = 0.f; }
        }

        // 4. bookkeeping for read-outs and learning
        if (!debugCounts.empty()) for (uint32_t s : out) ++debugCounts[s];
        for (uint32_t s : out) {
            int8_t gr = groupOf_[s];
            if (gr >= 0) { rateTrace_[gr] += 1.0; ++spikeTotal[gr]; }
            int32_t k = kcIndex_[s];
            if (k >= 0) ++kcCount_[k];
            int32_t ps = preSlotOf_[s]; if (ps >= 0) ++preCount_[ps];
            int32_t js = jumpSlotOf_[s]; if (js >= 0) ++postCount_[js];
            if (gr == G_PPL1) ++ppl1Count_;
            if (gr == G_PAM) ++pamCount_;
        }
        spikesLastStep = static_cast<int>(out.size());
        for (int g = 0; g < G_COUNT; ++g) rateTrace_[g] *= rateDecay_;
        ++step_;
        if (++stepsSincePlast_ >= plastSteps_) plasticTick();
    }

    void run(double ms) {
        int steps = static_cast<int>(std::lround(ms / P.dtMs));
        for (int i = 0; i < steps; ++i) step();
    }

    // ---- read-outs -----------------------------------------------------------------
    // average firing rate per neuron in the group, in Hz (smoothed over ~60 ms)
    double rate(Group g) const {
        double cells = std::max<size_t>(1, groupSize_[g]);
        return rateTrace_[g] / (P.rateTauMs * 1e-3) / cells;
    }
    double dopaminePain() const { return dopaPain_; }      // 0..~1.5 (1.0 = 100 Hz)
    double dopamineReward() const { return dopaReward_; }
    int spikesLastStep = 0;
    uint64_t spikeTotal[G_COUNT] = {0, 0, 0, 0, 0, 0};  // running spike count per group (for decisions)
    std::vector<uint32_t> debugCounts;  // optional: per-neuron spike totals (diagnostics)
    double meanWeakening() const {  // average % the learned synapses have been weakened
        if (factor_.empty()) return 0;
        double s = 0; for (float f : factor_) s += 1.0 - f;
        return 100.0 * s / factor_.size();
    }
    size_t plasticCount() const { return factor_.size(); }
    size_t jumpInputCount() const { return jEdge_.size(); }
    double jumpMeanChange() const {  // average % change in how strongly the jump cells are driven
        if (jFactor_.empty()) return 0; double a = 0; for (size_t i = 0; i < jFactor_.size(); ++i) a += std::fabs(jFactor_[i] - 1.f); return 100.0 * a / jFactor_.size(); }
    double totalDopaminePain = 0, totalDopamineReward = 0;  // running totals, for the dashboard

    // ---- save / load learned synapses ----------------------------------------------
    bool saveLearning(const std::string& path) const {
        std::ofstream f(path, std::ios::binary);
        if (!f) return false;
        uint32_t cnt = static_cast<uint32_t>(factor_.size()), cnt2 = static_cast<uint32_t>(jFactor_.size());
        f.write("FLYL", 4); f.write(reinterpret_cast<const char*>(&cnt), 4); f.write(reinterpret_cast<const char*>(&cnt2), 4);
        f.write(reinterpret_cast<const char*>(factor_.data()), cnt * 4);
        f.write(reinterpret_cast<const char*>(jFactor_.data()), cnt2 * 4);
        return static_cast<bool>(f);
    }
    bool loadLearning(const std::string& path) {
        std::ifstream f(path, std::ios::binary);
        if (!f) return false;
        char m[4]; uint32_t cnt, cnt2;
        f.read(m, 4); f.read(reinterpret_cast<char*>(&cnt), 4); f.read(reinterpret_cast<char*>(&cnt2), 4);
        if (!f || std::memcmp(m, "FLYL", 4) != 0 || cnt != factor_.size() || cnt2 != jFactor_.size()) return false;
        std::vector<float> tmp(cnt), tmp2(cnt2);
        f.read(reinterpret_cast<char*>(tmp.data()), cnt * 4);
        f.read(reinterpret_cast<char*>(tmp2.data()), cnt2 * 4);
        if (!f) return false;
        factor_ = tmp; jFactor_ = tmp2;
        applyFactors();
        return true;
    }

    // Copy of the plastic weights, used to snapshot "the best brain so far".
    struct PainReport { int weakened = 0, strengthened = 0; double weakAmt = 0, strongAmt = 0; };
    // What the last "ouch" did to the jump connections (read-only summary; clears the tally).
    PainReport takePainReport() {
        PainReport r;
        for (auto& b : jDbg_) { if (b & 1) ++r.weakened; if (b & 2) ++r.strengthened; b &= ~3; }
        r.weakAmt = dbgWeak_; r.strongAmt = dbgStrong_; dbgWeak_ = dbgStrong_ = 0;
        return r;
    }
    // How many jump connections the last reward strengthened (read-only summary; clears that tally).
    int takeRewardReport() { int n = 0; for (auto& b : jDbg_) { if (b & 4) ++n; b &= ~4; } return n; }
    std::vector<float> snapshot() const { std::vector<float> o = factor_; o.insert(o.end(), jFactor_.begin(), jFactor_.end()); return o; }
    void restore(const std::vector<float>& f) {
        if (f.size() != factor_.size() + jFactor_.size()) return;
        std::copy(f.begin(), f.begin() + factor_.size(), factor_.begin());
        std::copy(f.begin() + factor_.size(), f.end(), jFactor_.begin());
        applyFactors();
    }

private:
    std::vector<uint32_t> rowPtr_, col_;
    std::vector<int16_t> wBase_;
    std::vector<float> wf_, v_, g_;
    std::vector<int16_t> refr_;
    std::vector<std::vector<uint32_t>> ring_;
    std::vector<int8_t> groupOf_;
    std::vector<int32_t> kcIndex_;
    size_t groupSize_[G_COUNT] = {0, 0, 0, 0, 0, 0};
    double rateTrace_[G_COUNT] = {0, 0, 0, 0, 0, 0};

    // plastic synapses: Kenyon cell -> output cell
    std::vector<uint64_t> plasticEdge_;
    std::vector<int32_t> plasticKc_, plasticMbon_;
    std::vector<float> factor_;
    std::vector<float> kcTrace_;
    std::vector<int> kcCount_;
    std::vector<float> painShareOf_, rewardShareOf_;  // by MBON slot

    // general learning rule: every synapse that feeds a jump cell
    std::vector<uint64_t> jEdge_;
    std::vector<int32_t> jPre_, jPost_;   // slot of the sending cell, slot of the jump cell
    std::vector<float> jSign_, jFactor_;
    std::vector<uint8_t> jDbg_;   // report only: which jump-input connections the last pain weakened (1) / strengthened (2)
    double dbgWeak_ = 0, dbgStrong_ = 0;
    std::vector<float> preTrace_, postTrace_;
    std::vector<int> preCount_, postCount_;
    std::vector<int32_t> preSlotOf_, jumpSlotOf_;

    std::vector<uint32_t> driveIdx_;
    std::vector<float> driveProb_;
    double painHz_ = 0, rewardHz_ = 0;
    double dopaPain_ = 0, dopaReward_ = 0;
    int ppl1Count_ = 0, pamCount_ = 0;

    uint64_t step_ = 0;
    int stepsSincePlast_ = 0, plastSteps_ = 20, delaySteps_ = 4;
    int16_t refrSteps_ = 4;
    float aM_ = 0, aS_ = 0, bM_ = 0;
    double rateDecay_ = 0.99;
    uint64_t rng_ = 0x9E3779B97F4A7C15ull;

    void applyFactors() {
        for (size_t s = 0; s < plasticEdge_.size(); ++s) wf_[plasticEdge_[s]] = wBaseF(plasticEdge_[s]) * factor_[s];
        for (size_t s = 0; s < jEdge_.size(); ++s) wf_[jEdge_[s]] = wBaseF(jEdge_[s]) * jFactor_[s];
    }
    float wBaseF(uint64_t e) const { return static_cast<float>(wBase_[e]) * P.wSyn; }

    float rnd() {  // xorshift64*, uniform in [0,1)
        rng_ ^= rng_ >> 12; rng_ ^= rng_ << 25; rng_ ^= rng_ >> 27;
        return static_cast<float>(((rng_ * 0x2545F4914F6CDD1Dull) >> 40) * (1.0 / 16777216.0));
    }
    void forceSpike(uint32_t i, std::vector<uint32_t>& out) {
        v_[i] = P.vRest; g_[i] = 0.f; refr_[i] = 0;
        out.push_back(i);
    }

    void setupGroups() {
        groupOf_.assign(n, -1);
        kcIndex_.assign(n, -1);
        auto tag = [&](const std::vector<uint32_t>& ids, Group g) {
            for (uint32_t i : ids) if (i < (uint32_t)n) groupOf_[i] = static_cast<int8_t>(g);
            groupSize_[g] = ids.size();
        };
        tag(R.kc, G_KC); tag(R.ppl1, G_PPL1); tag(R.pam, G_PAM); tag(R.jump, G_JUMP);
        // output cells split by which dopamine group tends their compartment
        std::vector<uint32_t> outPain, outReward;
        for (size_t m = 0; m < R.mbon.size(); ++m) {
            float ps = m < R.painShare.size() ? R.painShare[m] : 0.f, rs = m < R.rewardShare.size() ? R.rewardShare[m] : 0.f;
            if (ps > rs) outPain.push_back(R.mbon[m]); else if (rs > ps) outReward.push_back(R.mbon[m]);
        }
        tag(outPain, G_OUT_PAIN); tag(outReward, G_OUT_REWARD);
        for (size_t k = 0; k < R.kc.size(); ++k) kcIndex_[R.kc[k]] = static_cast<int32_t>(k);
    }

    void setupPlastic() {
        std::vector<int32_t> mbonSlot(n, -1);
        for (size_t m = 0; m < R.mbon.size(); ++m) mbonSlot[R.mbon[m]] = static_cast<int32_t>(m);
        plasticEdge_.clear(); plasticKc_.clear(); plasticMbon_.clear();
        for (uint32_t kc : R.kc)
            for (uint64_t e = rowPtr_[kc]; e < rowPtr_[kc + 1]; ++e)
                if (mbonSlot[col_[e]] >= 0) {
                    plasticEdge_.push_back(e);
                    plasticKc_.push_back(kcIndex_[kc]);
                    plasticMbon_.push_back(mbonSlot[col_[e]]);
                }
        factor_.assign(plasticEdge_.size(), 1.f);
        painShareOf_ = R.painShare; rewardShareOf_ = R.rewardShare;
        painShareOf_.resize(R.mbon.size(), 0.f); rewardShareOf_.resize(R.mbon.size(), 0.f);
    }

    void setupJumpInputs() {
        jumpSlotOf_.assign(n, -1);
        for (size_t j = 0; j < R.jump.size(); ++j) jumpSlotOf_[R.jump[j]] = static_cast<int32_t>(j);
        preSlotOf_.assign(n, -1);
        jEdge_.clear(); jPre_.clear(); jPost_.clear(); jSign_.clear();
        int slots = 0;
        for (int src = 0; src < n; ++src)
            for (uint64_t e = rowPtr_[src]; e < rowPtr_[src + 1]; ++e) {
                int js = jumpSlotOf_[col_[e]];
                if (js < 0) continue;
                if (preSlotOf_[src] < 0) preSlotOf_[src] = slots++;
                jEdge_.push_back(e); jPre_.push_back(preSlotOf_[src]); jPost_.push_back(js);
                jSign_.push_back(wBase_[e] >= 0 ? 1.f : -1.f);
            }
        jFactor_.assign(jEdge_.size(), 1.f);
        preTrace_.assign(slots, 0.f); preCount_.assign(slots, 0);
        postTrace_.assign(R.jump.size(), 0.f); postCount_.assign(R.jump.size(), 0);
    }

    void applyEyeGain() {
        std::vector<uint8_t> isVkc(n, 0);
        for (uint32_t k : R.visualKc) isVkc[k] = 1;
        for (uint32_t src : R.eye)
            for (uint64_t e = rowPtr_[src]; e < rowPtr_[src + 1]; ++e)
                if (isVkc[col_[e]]) wf_[e] *= P.eyeKcGain;
    }

    void allocState() {
        v_.assign(n, P.vRest); g_.assign(n, 0.f); refr_.assign(n, 0);
        wf_.resize(edges);
        for (uint64_t e = 0; e < edges; ++e) wf_[e] = wBaseF(e);
        applyEyeGain();
        kcTrace_.assign(R.kc.size(), 0.f); kcCount_.assign(R.kc.size(), 0);
        const double dt = P.dtMs;
        aM_ = static_cast<float>(std::exp(-dt / P.tauM));
        aS_ = static_cast<float>(std::exp(-dt / P.tauS));
        // exact solution of dv/dt=(rest-v+g)/tauM, dg/dt=-g/tauS over one step:
        //   v' = v'0*e^{-dt/tauM} + g0 * tauS/(tauM-tauS) * (e^{-dt/tauM} - e^{-dt/tauS})
        bM_ = static_cast<float>((P.tauS / (P.tauM - P.tauS)) * (std::exp(-dt / P.tauM) - std::exp(-dt / P.tauS)));
        delaySteps_ = std::max(1, static_cast<int>(std::lround(P.tDelay / dt)));
        refrSteps_ = static_cast<int16_t>(std::max(0L, std::lround(P.tRef / dt)));
        plastSteps_ = std::max(1, static_cast<int>(std::lround(P.plastPeriodMs / dt)));
        rateDecay_ = std::exp(-dt / P.rateTauMs);
        ring_.assign(delaySteps_, {});
    }

    // Every ~10 ms of brain time: dopamine cells' own firing sets how much the recently-active
    // Kenyon cell -> output cell synapses change.
    void plasticTick() {
        const double tickS = stepsSincePlast_ * P.dtMs * 1e-3;
        stepsSincePlast_ = 0;
        // dopamine level = firing rate of the dopamine cells themselves (1.0 == 100 Hz)
        const double kD = std::exp(-stepsPerTickMs() / P.tauDopaMs);
        const double instPain = ppl1Count_ / std::max<size_t>(1, groupSize_[G_PPL1]) / tickS / 100.0;
        const double instRew = pamCount_ / std::max<size_t>(1, groupSize_[G_PAM]) / tickS / 100.0;
        ppl1Count_ = pamCount_ = 0;
        dopaPain_ = dopaPain_ * kD + instPain * (1 - kD);
        dopaReward_ = dopaReward_ * kD + instRew * (1 - kD);
        totalDopaminePain += dopaPain_ * tickS;
        totalDopamineReward += dopaReward_ * tickS;

        const float kE = static_cast<float>(std::exp(-stepsPerTickMs() / P.tauEligMs));
        for (size_t k = 0; k < kcTrace_.size(); ++k) {
            kcTrace_[k] = kcTrace_[k] * kE + static_cast<float>(kcCount_[k]);
            kcCount_[k] = 0;
        }
        // ---- general rule on the synapses feeding the jump cells --------------------------
        {
            const float kJ = static_cast<float>(std::exp(-stepsPerTickMs() / P.jTauMs));
            for (size_t i = 0; i < preTrace_.size(); ++i) { preTrace_[i] = preTrace_[i] * kJ + static_cast<float>(preCount_[i]); preCount_[i] = 0; }
            const float kP = static_cast<float>(std::exp(-stepsPerTickMs() / P.jPostTauMs));
            for (size_t j = 0; j < postTrace_.size(); ++j) { postTrace_[j] = postTrace_[j] * kP + static_cast<float>(postCount_[j]); postCount_[j] = 0; }
            const float dj = static_cast<float>(P.jEta * tickS);
            const float rewardD = static_cast<float>(dopaReward_), painD = static_cast<float>(dopaPain_);
            const float flip = static_cast<float>(P.jPainFlip), pTog = static_cast<float>(P.jPainTogether);
            const float forget = static_cast<float>(1.0 - std::exp(-P.jForgetPerSec * tickS));
            const bool act = rewardD > 1e-3f || painD > 1e-3f;
            if (jDbg_.size() != jEdge_.size()) jDbg_.assign(jEdge_.size(), 0);
            for (size_t s2 = 0; s2 < jEdge_.size(); ++s2) {
                float f = jFactor_[s2];
                if (act) {
                    float pre = std::min(preTrace_[jPre_[s2]], 6.f);
                    if (pre > 0.f) {
                        float pt = postTrace_[jPost_[s2]];
                        float pj = pt / (pt + 3.f);              // 0 = jump cell quiet, ->1 = jump cell busy
                        float together = pre * pj;               // looking at it AND the jump cell was firing
                        float alone = pre * (1.f - pj);          // looking at it, jump cell stayed quiet
                        float d = (rewardD - painD * pTog) * together + painD * flip * alone;
                        f += jSign_[s2] * dj * d;                // excitatory: stronger; inhibitory: weaker inhibition
                        {   // bookkeeping only, for the "what just happened" report; never read by the learning itself
                            const float wk = painD * pTog * together, st = painD * flip * alone;
                            if (wk > 0.05f) jDbg_[s2] |= 1;
                            if (st > 0.05f) jDbg_[s2] |= 2;
                            if (rewardD * together > 0.05f) jDbg_[s2] |= 4;
                            dbgWeak_ += dj * wk; dbgStrong_ += dj * st;
                        }
                    }
                }
                f += (1.f - f) * forget;
                f = std::min(P.jMax, std::max(P.jMin, f));
                if (f != jFactor_[s2]) { jFactor_[s2] = f; wf_[jEdge_[s2]] = wBaseF(jEdge_[s2]) * f; }
            }
        }
        const bool learn = dopaPain_ > 1e-3 || dopaReward_ > 1e-3;
        const float rec = static_cast<float>(1.0 - std::exp(-P.recoverPerSec * tickS));
        const float dl = static_cast<float>(P.eta * tickS);
        for (size_t s = 0; s < factor_.size(); ++s) {
            float f = factor_[s];
            if (learn) {
                const float e = kcTrace_[plasticKc_[s]];
                if (e > 0.f) {
                    const int m = plasticMbon_[s];
                    const float d = static_cast<float>(painShareOf_[m] * dopaPain_ + rewardShareOf_[m] * dopaReward_);
                    f -= dl * e * d;
                }
            }
            f += (1.f - f) * rec;
            f = std::min(P.wMax, std::max(P.wMin, f));
            if (f != factor_[s]) { factor_[s] = f; wf_[plasticEdge_[s]] = wBaseF(plasticEdge_[s]) * f; }
        }
    }
    double stepsPerTickMs() const { return plastSteps_ * P.dtMs; }
};

}  // namespace fly
