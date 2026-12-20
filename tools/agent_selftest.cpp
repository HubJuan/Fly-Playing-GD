// Checks the non-game parts: save/load round trip, JSON validity, dashboard server, replay timing.
#include <cstdio>
#include <thread>
#include "../src/dash_server.hpp"
#include "../src/fly_agent.hpp"
using namespace fly;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); fails++; } } while (0)
int main(int argc, char** argv) {
    int fails = 0;
    std::string dir = argc > 1 ? argv[1] : "../resources";
    Agent a;
    CHECK(a.brain.load(dir + "/brain.bin", dir + "/roles.json"));
    a.buildEye();
    a.setLevel(42);
    Scene sc; sc.objs.push_back({300, 0, 330, 30, 1}); sc.objs.push_back({-500, -60, 9000, 0, 0}); sc.finish();
    a.beginAttempt(&sc);
    float x = 0;
    for (int f = 0; f < 120; ++f) { a.frame(x, 15, x / 10); x += 5.2f; }
    a.onDeath(12.5f, 0);
    CHECK(a.attempts == 1 && a.deathMap[12] == 1 && a.killedBySpike == 1);
    a.S.painHz = 100;
    const double chg = a.brain.jumpMeanChange();
    printf("jump weights changed after one death: %.4f%%\n", chg);
    CHECK(a.save("/tmp/ref/work", "selftest"));
    Agent b; b.brain.load(dir + "/brain.bin", dir + "/roles.json"); b.buildEye();
    std::string err; CHECK(b.load("/tmp/ref/work", "selftest", &err));
    CHECK(b.attempts == 1 && b.levelId == 42 && b.deathMap[12] == 1);
    CHECK(std::fabs(b.brain.jumpMeanChange() - chg) < 1e-3);
    CHECK(!b.load("/tmp/ref/work", "nope", &err));
    // replay presses
    Agent c; c.bestPresses = {10, 20, 50, 51};
    CHECK(!c.replayHeld(9) && c.replayHeld(10) && c.replayHeld(19) && !c.replayHeld(20) && !c.replayHeld(49) && c.replayHeld(50) && !c.replayHeld(51));
    std::ofstream("/tmp/ref/work/state.json") << a.stateJson();
    // server
    DashServer s; CHECK(s.start(18765, "<h1>hi</h1>"));
    s.publish(a.stateJson());
    std::thread t([&] { std::this_thread::sleep_for(std::chrono::seconds(6)); });
    printf("server up; testing with curl in the shell script\n"); fflush(stdout);
    FILE* f = fopen("/tmp/ref/work/ready", "w"); fclose(f);
    std::this_thread::sleep_for(std::chrono::seconds(5));
    auto cmds = s.takeCommands();
    printf("commands received: %zu\n", cmds.size());
    for (auto& cm : cmds) printf("  %s = %s\n", cm.name.c_str(), cm.value.c_str());
    t.join(); s.stop();
    printf(fails ? "SELFTEST FAILED (%d)\n" : "SELFTEST OK\n", fails);
    return fails;
}
