// One spike, many tries: does the fly get better or worse at the very first jump over time?
//   spike_test <resources dir> <tries> <jPainTogether> <jumpHz> [seed] [painHz]
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include "../src/fly_agent.hpp"
using namespace fly;
int main(int argc, char** argv) {
    std::string dir = argv[1];
    int tries = atoi(argv[2]);
    Agent a; Params p; p.noiseHz = 3; p.jPainTogether = atof(argv[3]); a.brain.P = p;
    a.S.jumpHz = atof(argv[4]);
    a.S.onSpikes = 14; a.S.offSpikes = 9;
    if (argc > 6) a.S.painHz = atof(argv[6]);
    std::string err;
    if (!a.brain.load(dir + "/brain.bin", dir + "/roles.json", &err)) { printf("load failed %s\n", err.c_str()); return 1; }
    a.buildEye();
    a.brain.setSeed(argc > 5 ? atoi(argv[5]) : 1);
    Scene sc; sc.objs.push_back({260, 0, 290, 30, 1}); sc.objs.push_back({-500, -60, 9000, 0, 0}); sc.finish();
    const float levelLen = 520;
    int wins = 0, bucketWins = 0, bucketN = 0;
    for (int t = 1; t <= tries; ++t) {
        a.beginAttempt(&sc);
        float px = 0, py = 15, vy = 0; bool ground = true, dead = false;
        while (!dead && px < levelLen) {
            bool held = a.frame(px, py, 100.f * px / levelLen, ground);
            if (held && ground) { vy = 603; ground = false; }
            for (int s = 0; s < 4; ++s) {
                const float dt = 1.f / 240;
                px += 311.58f * dt; vy -= 2750 * dt; py += vy * dt;
                if (py <= 15) { py = 15; vy = 0; ground = true; }
                if (px + 8 > 260 + 8 && px - 8 < 290 - 8 && py - 15 < 30 - 10) dead = true;
            }
        }
        if (dead) a.onDeath(100.f * px / levelLen, 0); else { a.onLevelComplete(); ++wins; ++bucketWins; }
        ++bucketN;
        if (t % 50 == 0) { printf("tries %4d-%4d: cleared the spike %3.0f%%\n", t - 49, t, 100.0 * bucketWins / bucketN); fflush(stdout); bucketWins = bucketN = 0; }
    }
    printf("TOTAL cleared %d/%d  (jPainTogether %.2f, jumpHz %.0f)\n", wins, tries, p.jPainTogether, a.S.jumpHz);
}
