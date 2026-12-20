// How strongly do the jump cells react to a spike at different distances ahead?
#include <cstdio>
#include <cstdlib>
#include "../src/fly_agent.hpp"
using namespace fly;
int main(int argc, char** argv) {
    std::string dir = argc > 1 ? argv[1] : "../resources";
    Agent a; Params p; p.noiseHz = argc > 4 ? atof(argv[4]) : 3; a.brain.P = p;
    if (argc > 2) a.S.hazardHz = atof(argv[2]);
    if (argc > 3) a.S.solidHz = atof(argv[3]);
    if (!a.brain.load(dir + "/brain.bin", dir + "/roles.json")) return 1;
    a.buildEye();
    for (int d : {-1, 10, 50, 90, 140, 200, 260, 330}) {
        Scene sc; if (d >= 0) sc.objs.push_back({(float)d, 0, (float)d + 30, 30, 1});
        sc.objs.push_back({-500, -60, 9000, 0, 0}); sc.finish();
        double sum = 0; int cnt = 0, over = 0; double mx = 0;
        for (int rep = 0; rep < 4; ++rep) {
            a.beginAttempt(&sc);
            for (int f = 0; f < 70; ++f) {
                a.frame(0, 15, 0);
                if (f >= 10) { sum += a.urge * a.S.onSpikes; ++cnt; over += a.urge >= 1.0; mx = std::max(mx, a.urge * a.S.onSpikes); }
            }
        }
        printf("spike %4d units ahead: mean jump-cell spikes/50ms %.1f  (max %.0f)  frames over threshold %.0f%%\n", d, sum / cnt, mx, 100.0 * over / cnt);
    }
}
