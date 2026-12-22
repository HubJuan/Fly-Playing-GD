// One spike, many tries: does the fly get better or worse at the very first jump over time?
//   spike_test <resources dir> <tries> <jPainTogether> <jumpHz> [seed] [noiseHz] [onSpikes] [offSpikes]
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <vector>
#include "../src/fly_agent.hpp"
using namespace fly;
int main(int argc, char** argv) {
    std::string dir = argv[1];
    int tries = atoi(argv[2]);
    Agent a; Params p; p.noiseHz = argc > 6 ? atof(argv[6]) : 3; p.jPainTogether = atof(argv[3]); p.jPostTauMs = getenv("PTAU") ? atof(getenv("PTAU")) : 350; if (getenv("JETA")) p.jEta = atof(getenv("JETA")); a.brain.P = p;
    a.S.jumpHz = atof(argv[4]);
    a.S.onSpikes = argc > 7 ? atoi(argv[7]) : 17; a.S.offSpikes = argc > 8 ? atoi(argv[8]) : 12;
    std::string err;
    if (!a.brain.load(dir + "/brain.bin", dir + "/roles.json", &err)) { printf("load failed %s\n", err.c_str()); return 1; }
    a.buildEye();
    if (getenv("BLUR")) { a.S.blurCols = atof(getenv("BLUR")); a.S.blurRows = a.S.blurCols * 0.65; }
    a.brain.setSeed(argc > 5 ? atoi(argv[5]) : 1);
    // SPIKES=multi: four obstacles (single, single, double, single), like the start of a real level
    std::vector<float> spikes = {260};
    float levelLen = 520;
    if (getenv("SPIKES")) { spikes = {260, 520, 800, 830, 1080}; levelLen = 1350; }
    Scene sc; for (float x0 : spikes) sc.objs.push_back({x0, 0, x0 + 30, 30, 1});
    sc.objs.push_back({-500, -60, 9000, 0, 0}); sc.finish();
    double sumReach = 0; long jumpsTotal = 0, pointless = 0;
    // empty flat ground: how often does it press jump for no reason? (20 s of game time)
    auto spam = [&](const char* when) {
        Scene flat; flat.objs.push_back({-500, -60, 90000, 0, 0}); flat.finish();
        a.beginAttempt(&flat);
        int presses = 0; bool prev = false; float px = 0;
        for (int f = 0; f < 1200; ++f) { bool h = a.frame(px, 15, 0, true); if (h && !prev) ++presses; prev = h; px += 5.2f; }
        printf("%s: on empty ground it pressed jump %d times in 20 s\n", when, presses); fflush(stdout);
    };
    spam("untrained");
    int wins = 0, bucketWins = 0, bucketN = 0;
    for (int t = 1; t <= tries; ++t) {
        a.beginAttempt(&sc);
        float px = 0, py = 15, vy = 0; bool ground = true, dead = false;
        while (!dead && px < levelLen) {
            bool held = a.frame(px, py, 100.f * px / levelLen, ground);
            if (held && ground) {
                vy = 603; ground = false; ++jumpsTotal;
                float d = 1e9f; for (float x0 : spikes) if (x0 + 30 > px) d = std::min(d, x0 - px);
                if (d > 280) ++pointless;   // took off with nothing within ~9 blocks ahead
            }
            for (int s = 0; s < 4; ++s) {
                const float dt = 1.f / 240;
                px += 311.58f * dt; vy -= 2750 * dt; py += vy * dt;
                if (py <= 15) { py = 15; vy = 0; ground = true; }
                for (float x0 : spikes) if (px + 8 > x0 + 8 && px - 8 < x0 + 30 - 8 && py - 15 < 30 - 10) dead = true;
            }
        }
        sumReach += 100.0 * px / levelLen;
        if (dead) a.onDeath(100.f * px / levelLen, 0); else { a.onLevelComplete(); ++wins; ++bucketWins; }
        ++bucketN;
        if (t % 50 == 0) { printf("tries %4d-%4d: finished %3.0f%%   average distance reached %3.0f%%   jumps/try %.1f  (pointless %.1f)\n", t - 49, t, 100.0 * bucketWins / bucketN, sumReach / bucketN, (double)jumpsTotal / bucketN, (double)pointless / bucketN); jumpsTotal = pointless = 0; fflush(stdout); bucketWins = bucketN = 0; sumReach = 0; }
    }
    spam("after training");
    printf("TOTAL cleared %d/%d  (jPainTogether %.2f, jumpHz %.0f)\n", wins, tries, p.jPainTogether, a.S.jumpHz);
}
