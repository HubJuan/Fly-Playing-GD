// Command-line checks for the brain engine (no game needed).
//   brain_probe speed          how fast does one second of brain time run?
//   brain_probe eye            does the eye reach the learning centre, and how selectively?
//   brain_probe learn          does pain at the right moment change the output?
#include <chrono>
#include <cstdio>
#include <set>
#include "../src/brain.hpp"
using namespace fly;
using Clock = std::chrono::steady_clock;
static double secs(Clock::time_point a) { return std::chrono::duration<double>(Clock::now() - a).count(); }

static std::vector<std::pair<uint32_t, float>> patch(const Brain& b, float u0, float u1, float v0, float v1, float hz,
                                                     bool colour) {
    std::vector<std::pair<uint32_t, float>> d;
    auto add = [&](const Retina& r) {
        for (size_t i = 0; i < r.idx.size(); ++i)
            if (r.u[i] >= u0 && r.u[i] < u1 && r.v[i] >= v0 && r.v[i] < v1) d.push_back({r.idx[i], hz});
    };
    if (colour) { add(b.R.r7); add(b.R.r8); } else add(b.R.r16);
    return d;
}

int main(int argc, char** argv) {
    std::string mode = argc > 1 ? argv[1] : "speed";
    std::string dir = argc > 2 ? argv[2] : "../resources";
    Brain b;
    std::string err;
    auto t0 = Clock::now();
    if (!b.load(dir + "/brain.bin", dir + "/roles.json", &err)) { printf("load failed: %s\n", err.c_str()); return 1; }
    printf("loaded %d neurons, %llu connections, %zu learnable synapses in %.2fs\n", b.n, (unsigned long long)b.edges,
           b.plasticCount(), secs(t0));

    if (mode == "speed") {
        b.setDrive(patch(b, 0, 1, 0, 1, 100, false));
        b.run(200);  // warm up
        auto t = Clock::now(); long sp = 0;
        for (int i = 0; i < 2000; ++i) { b.step(); sp += b.spikesLastStep; }
        double w = secs(t);
        printf("1000 ms of brain time took %.2fs  (%.1f ms per 60fps game frame), %.0f spikes/ms\n", w, w * 1000 / 60.0, sp / 1000.0);
    }
    if (mode == "eye") {
        // light up different parts of the visual field; see which Kenyon cells and jump cells answer
        struct Spot { const char* name; float u0, u1, v0, v1; };
        Spot spots[] = {{"left", 0, .33f, 0, 1}, {"middle", .33f, .66f, 0, 1}, {"right", .66f, 1, 0, 1}, {"all", 0, 1, 0, 1}};
        std::vector<std::set<uint32_t>> kcs;
        for (bool colour : {false, true}) for (auto& s : spots) {
            b.reset();
            b.setDrive(patch(b, s.u0, s.u1, s.v0, s.v1, 100, colour));
            std::set<uint32_t> active; double jr = 0, mr = 0;
            for (int i = 0; i < 1000; ++i) {  // 500 ms
                b.step();
                jr += b.rate(G_JUMP); mr += b.rate(G_OUT_PAIN) + b.rate(G_OUT_REWARD);
            }
            printf("%s %-6s  jump-group %.3f Hz   output cells %.3f Hz   kenyon %.3f Hz\n", colour ? "colour" : "bright", s.name, jr / 1000, mr / 1000, b.rate(G_KC));
        }
    }
    if (mode == "vis") {  // drive part of the eye cells, look at what the learning centre and output do
        float gain = argc > 3 ? std::atof(argv[3]) : 8.f; float hz = argc > 4 ? std::atof(argv[4]) : 150.f;
        Params p; p.eyeKcGain = gain;
        Brain c; c.P = p; c.load(dir + "/brain.bin", dir + "/roles.json");
        printf("eye gain x%.0f, eye cells driven at %.0f Hz\n", gain, hz);
        for (int pattern = 0; pattern < 4; ++pattern) {
            c.reset(); c.debugCounts.assign(c.n, 0);
            std::vector<std::pair<uint32_t, float>> d;
            for (size_t i = 0; i < c.R.eye.size(); ++i) if ((i * 2654435761u >> (3 + pattern)) % 3 == 0) d.push_back({c.R.eye[i], hz});
            c.setDrive(d);
            c.run(500);
            int kcAct = 0, vAct = 0, mbAct = 0, jAct = 0;
            for (uint32_t k : c.R.kc) kcAct += c.debugCounts[k] > 0;
            for (uint32_t k : c.R.visualKc) vAct += c.debugCounts[k] > 0;
            for (uint32_t k : c.R.mbon) mbAct += c.debugCounts[k] > 0;
            for (uint32_t k : c.R.jump) jAct += c.debugCounts[k] > 0;
            long tot = 0; for (auto x : c.debugCounts) tot += x;
            printf("pattern %d: driven %zu eye cells -> kenyon active %d (visual %d/%zu), output cells %d/%zu, jump cells %d/%zu, total spikes %ld\n",
                   pattern, d.size(), kcAct, vAct, c.R.visualKc.size(), mbAct, c.R.mbon.size(), jAct, c.R.jump.size(), tot);
        }
    }
    if (mode == "learn") {  // scene A is paired with pain; scene B never is
        double eta = argc > 3 ? std::atof(argv[3]) : 0.35; int trials = argc > 4 ? std::atoi(argv[4]) : 10;
        double painHz = argc > 5 ? std::atof(argv[5]) : 100;
        Params p; p.eyeKcGain = 3.f; p.eta = eta; Brain c; c.P = p; c.load(dir + "/brain.bin", dir + "/roles.json");
        auto scene = [&](int k) { std::vector<std::pair<uint32_t, float>> d;
            for (size_t i = 0; i < c.R.eye.size(); ++i) if (((i * 2654435761u) >> (3 + k)) % 3 == 0) d.push_back({c.R.eye[i], 90.f}); return d; };
        auto probe = [&](int k, double* jump, double* mb) { double J = 0, M = 0; const int reps = 12;
            for (int r = 0; r < reps; ++r) { c.reset(); c.setDrive(scene(k)); c.run(150);
                double j = 0, m = 0; int n2 = 0; for (int i = 0; i < 600; ++i) { c.step(); j += c.rate(G_OUT_REWARD) - c.rate(G_OUT_PAIN); m += c.rate(G_OUT_PAIN); ++n2; }
                J += j / n2; M += m / n2; }
            *jump = J / reps; *mb = M / reps; };
        double ja, ma, jb, mb_; probe(0, &ja, &ma); probe(2, &jb, &mb_);
        printf("before:  scene A balance %.3f (pain-side %.3f)   scene B balance %.3f (pain-side %.3f)\n", ja, ma, jb, mb_);
        for (int t2 = 0; t2 < trials; ++t2) {
            c.reset(); c.setDrive(scene(0)); c.run(300);          // look at scene A for 300 ms
            if (argc > 6) c.setReward(painHz); else c.setPain(painHz); c.run(300);                          // then pain (dopamine cells fire)
            c.setPain(0); c.setReward(0); c.run(100);
        }
        probe(0, &ja, &ma); probe(2, &jb, &mb_);
        printf("after:   scene A balance %.3f (pain-side %.3f)   scene B balance %.3f (pain-side %.3f)   weakened %.3f%%\n", ja, ma, jb, mb_, c.meanWeakening());
    }
    if (mode == "dump") {  // all photoreceptors, 1 s, write per-neuron spike counts for analysis
        b.debugCounts.assign(b.n, 0);
        b.setDrive(patch(b, 0, 1, 0, 1, std::atof(argc > 3 ? argv[3] : "100"), argc > 4));
        b.run(1000);
        FILE* f = fopen("/tmp/ref/work/counts.bin", "wb");
        fwrite(b.debugCounts.data(), 4, b.n, f); fclose(f);
        printf("dumped\n");
    }
    return 0;
}
