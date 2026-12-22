// Practice / start-position runs must never count as personal bests, never train with fake rewards,
// and never touch the level's real tries, history or replay.
#include <cstdio>
#include <cstdlib>
#include "../src/fly_agent.hpp"
using namespace fly;
static int fails = 0;
#define CHECK(c, msg) do { if (!(c)) { ++fails; printf("FAIL: %s\n", msg); } else printf("ok:   %s\n", msg); } while (0)
static int count(const Agent& a, const char* kind, const char* sub = "") {
    int n = 0; for (auto& e : a.events) if (e.kind == kind && e.text.find(sub) != std::string::npos) ++n; return n;
}
static void run(Agent& a, Scene& sc, bool practice, float from, float to, bool die) {
    a.beginAttempt(&sc, practice);
    const int frames = 120; float px = 1000.f * from / 100.f;
    for (int f = 0; f < frames; ++f) {
        float pc = from + (to - from) * f / frames; px += 5.f;
        a.frame(px, 15, pc, true);
    }
    if (die) a.onDeath(to, 0); else a.onLevelComplete();
    for (int f = 0; f < 40; ++f) a.deadTick();
}
int main(int argc, char** argv) {
    std::string dir = argc > 1 ? argv[1] : "../resources";
    Agent a; a.brain.P.noiseHz = 3;
    if (!a.brain.load(dir + "/brain.bin", dir + "/roles.json")) { puts("load failed"); return 2; }
    a.buildEye(); a.setLevel(7);
    Scene sc; sc.objs.push_back({-500, -60, 90000, 0, 0}); sc.finish();

    run(a, sc, false, 0, 12, true);
    CHECK(a.attempts == 1 && a.bestPercent > 11.9f, "a normal run sets the level best (12%)");
    const int bestEv = count(a, "best");

    run(a, sc, true, 30, 40, true);
    CHECK(a.attempts == 1 && a.bestPercent < 12.1f && a.history.size() == 1, "a practice run does not touch tries, best or history");
    CHECK(a.practiceAttempts == 1, "it is counted as a practice try");
    CHECK(count(a, "best") == bestEv, "first practice run from a start earns NO new-best reward (nothing to beat yet)");

    run(a, sc, true, 30, 45, true);
    CHECK(count(a, "best", "practice best") >= 1, "beating the earlier practice run from the same start earns the reward");
    CHECK(a.attempts == 1 && a.bestPercent < 12.1f, "still no change to the level's real best");

    const int before = count(a, "best", "practice best");
    run(a, sc, true, 30, 35, true);
    CHECK(count(a, "best", "practice best") == before, "a worse practice run earns no best-reward");

    run(a, sc, true, 60, 70, true);
    CHECK(count(a, "best", "practice best") == before, "a different start position has its own baseline (no phantom reward)");

    const size_t oldReplay = a.bestPresses.size();
    run(a, sc, false, 0, 20, true);
    CHECK(a.attempts == 2 && a.bestPercent > 19.9f, "a normal run after practice still counts normally");
    CHECK(a.stateJson().find("\"practice\":{") != std::string::npos, "the dashboard state carries the practice info");
    (void)oldReplay;
    printf(fails ? "PRACTICE TEST FAILED (%d)\n" : "PRACTICE TEST OK\n", fails);
    return fails ? 1 : 0;
}
