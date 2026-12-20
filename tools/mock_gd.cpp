// Stand-in for Geometry Dash, used only to test that the fly can learn through the real agent code.
// The fly gets exactly what it gets in the mod: the vision picture. Nothing about the physics.
//   mock_gd <resources dir> <seconds to run> [learn|nolearn] [seed] [onSpikes]
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include "../src/fly_agent.hpp"
using namespace fly;

int main(int argc, char** argv) {
    std::string dir = argc > 1 ? argv[1] : "../resources";
    double budget = argc > 2 ? std::atof(argv[2]) : 120;
    bool learn = !(argc > 3 && std::string(argv[3]) == "nolearn");
    int seed = argc > 4 ? std::atoi(argv[4]) : 1;
    Agent a;
    if (argc > 5) a.S.onSpikes = std::atoi(argv[5]);
    if (argc > 6) a.S.offSpikes = std::atoi(argv[6]);
    Params p; if (!learn) { p.eta = 0; p.jEta = 0; }
    if (argc > 7) p.jEta = std::atof(argv[7]);
    if (argc > 8) p.dtMs = std::atof(argv[8]);
    if (argc > 9) p.noiseHz = std::atof(argv[9]);
    a.brain.P = p;
    std::string err;
    if (!a.brain.load(dir + "/brain.bin", dir + "/roles.json", &err)) { printf("load failed %s\n", err.c_str()); return 1; }
    a.buildEye();
    a.brain.setSeed(seed);
    // level: spikes on the ground, gaps of 7-12 blocks, a few doubles
    Scene sc; std::mt19937 rng(777);
    float x = 700;
    for (int i = 0; i < 12; ++i) {
        int n = (rng() % 4 == 0) ? 2 : 1;
        for (int k = 0; k < n; ++k) sc.objs.push_back({x + 30.f * k, 0, x + 30.f * k + 30, 30, 1});
        x += 30 * n + 210 + rng() % 150;
    }
    sc.objs.push_back({-500, -60, 9000, 0, 0});  // the ground
    sc.finish();
    const float levelLen = x + 200;
    auto t0 = std::chrono::steady_clock::now();
    auto el = [&] { return std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count(); };
    int attempt = 0; double sumFirst = 0, sumLast = 0; std::vector<float> pcts;
    while (el() < budget) {
        a.beginAttempt(&sc);
        float px = 0, py = 15, vy = 0; bool ground = true; int jumps = 0; bool prevHeld = false; int f = 0; bool dead = false;
        while (!dead && px < levelLen && el() < budget + 30) {
            float pc = 100.f * px / levelLen;
            bool held = a.frame(px, py, pc, ground);
            if (held && !prevHeld) ++jumps; prevHeld = held;
            if (held && ground) { vy = 603; ground = false; }
            for (int s = 0; s < 4; ++s) {
                const float dt = 1.f / 240;
                px += 311.58f * dt; vy -= 2750 * dt; py += vy * dt;
                if (py <= 15) { py = 15; vy = 0; ground = true; }
                for (auto& o : sc.objs) if (o.kind == 1 && px + 8 > o.x0 + 8 && px - 8 < o.x1 - 8 && py - 15 < o.y1 - 10) dead = true;
            }
            ++f;
        }
        float pc = 100.f * px / levelLen;
        a.onDeath(pc, 0);
        pcts.push_back(pc); ++attempt;
        printf("attempt %3d  reached %5.1f%%  jumps %2d  %4.1f ms/frame  t=%3.0fs\n", attempt, pc, jumps, a.frameMs, el()); fflush(stdout);
    }
    int n = pcts.size(), k = std::max(1, n / 4);
    double first = 0, last = 0; for (int i = 0; i < k; ++i) { first += pcts[i]; last += pcts[n - 1 - i]; }
    printf("SUMMARY %s seed %d: %d attempts, first quarter avg %.1f%%, last quarter avg %.1f%%, best %.1f%%, jump-cell weights changed %.1f%%\n",
           learn ? "LEARN" : "NOLEARN", seed, n, first / k, last / k, a.bestPercent, a.brain.jumpMeanChange());
    return 0;
}
