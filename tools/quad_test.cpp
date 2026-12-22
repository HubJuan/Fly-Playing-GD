// Real hitbox vision: the rotated-box rasteriser must (1) agree with the classic one on plain boxes,
// (2) show a rotated spike where it really is, (3) follow a moving object, (4) never need the future.
//   g++ -O2 -std=c++17 -I../src quad_test.cpp -o quad_test && ./quad_test
#include <cstdio>
#include <cmath>
#include "fly_agent.hpp"
using namespace fly;
static int fails = 0;
#define CHECK(c, msg) do { if (!(c)) { ++fails; std::printf("FAIL: %s\n", msg); } else std::printf("ok:   %s\n", msg); } while (0)
static Quad box(float x0, float y0, float x1, float y1, uint8_t k) { Quad q{{x0,x1,x1,x0},{y0,y0,y1,y1},k}; return q; }
static Quad rot(float cx, float cy, float w, float h, float deg, uint8_t k) {
    Quad q; q.kind = k; const float a = deg * 3.14159265f / 180.f, c = std::cos(a), s = std::sin(a);
    const float dx[4] = {-w/2, w/2, w/2, -w/2}, dy[4] = {-h/2, -h/2, h/2, h/2};
    for (int i = 0; i < 4; ++i) { q.x[i] = cx + dx[i]*c - dy[i]*s; q.y[i] = cy + dx[i]*s + dy[i]*c; }
    return q;
}
int main() {
    // (1) same as classic on axis-aligned boxes
    Scene sc; std::vector<Quad> qs;
    struct B { float x0,y0,x1,y1; uint8_t k; } bs[] = {{100,90,130,120,1},{160,60,220,90,0},{230,90,260,150,0},{300,75,330,105,1}};
    for (auto& b : bs) { sc.objs.push_back({b.x0,b.y0,b.x1,b.y1,b.k}); qs.push_back(box(b.x0,b.y0,b.x1,b.y1,b.k)); }
    sc.finish();
    Vision a, b; computeVision(sc, 50.f, 105.f, a); computeVisionQuads(qs, 50.f, 105.f, b);
    float md = 0; for (int z = 0; z < Vision::ZONES; ++z) md = std::max({md, std::fabs(a.hazard[z]-b.hazard[z]), std::fabs(a.solid[z]-b.solid[z])});
    CHECK(md < 1e-4f, "plain boxes: identical to the classic vision");
    // (2) a spike box turned 45 degrees: same area, spread differently; a 90-degree turn of a 10x30 box swaps its shape
    Vision v1, v2;
    computeVisionQuads({rot(120.f,105.f,10.f,30.f,0.f,1)}, 50.f, 105.f, v1);
    computeVisionQuads({rot(120.f,105.f,10.f,30.f,90.f,1)}, 50.f, 105.f, v2);
    auto sum = [](const float* p){ float s = 0; for (int i = 0; i < Vision::ZONES; ++i) s += p[i]; return s; };
    int n1 = 0, n2 = 0; for (int i = 0; i < Vision::ZONES; ++i) { n1 += v1.hazard[i] > 0; n2 += v2.hazard[i] > 0; }
    CHECK(sum(v1.hazard) > 0 && sum(v2.hazard) > 0, "rotated spike is visible");
    CHECK(std::fabs(clipArea(rot(0,0,10,30,37,1), -100,-100,100,100) - 300.f) < 0.5f, "rotation keeps the box area");
    CHECK(n1 != n2 || std::fabs(sum(v1.hazard) - sum(v2.hazard)) > 1e-3f, "turning the box changes what the eye sees");
    // (3) moving object: same call, new position -> new picture (nothing is cached)
    Vision m1, m2;
    computeVisionQuads({box(200,90,230,120,1)}, 50.f, 105.f, m1);
    computeVisionQuads({box(120,90,150,120,1)}, 50.f, 105.f, m2);
    int c1 = -1, c2 = -1; for (int c = 0; c < Vision::COLS; ++c) for (int r = 0; r < Vision::ROWS; ++r) { if (m1.hazard[r*Vision::COLS+c] > 0 && c1 < 0) c1 = c; if (m2.hazard[r*Vision::COLS+c] > 0 && c2 < 0) c2 = c; }
    CHECK(c1 > c2 && c2 >= 0, "an object that moved closer shows up in a nearer column");
    // (4) things behind or outside the view are not seen
    Vision z; computeVisionQuads({box(-300,90,-250,120,1), box(900,90,930,120,1)}, 50.f, 105.f, z);
    CHECK(sum(z.hazard) == 0, "nothing behind the player or beyond the view range is seen");
    {   // inflating keeps the turn and adds the margin on every side
        Quad q = rot(0.f, 0.f, 6.f, 12.f, 30.f, 1); inflateQuad(q, 12.f);
        const float area = clipArea(q, -1e6f, -1e6f, 1e6f, 1e6f);
        CHECK(std::fabs(area - 30.f * 36.f) < 1.f, "inflated hazard box is (6+24) x (12+24) and still turned");
        Vision h; computeVisionQuads({box(120,95,126,107,1)}, 50.f, 105.f, h);
        Quad r = box(120,95,126,107,1); inflateQuad(r, 12.f); Vision h2; computeVisionQuads({r}, 50.f, 105.f, h2);
        float m1 = 0, m2 = 0; for (int i = 0; i < Vision::ZONES; ++i) { m1 = std::max(m1, h.hazard[i]); m2 = std::max(m2, h2.hazard[i]); }
        std::printf("      strongest red cell: true size %.2f -> with margin %.2f\n", m1, m2);
        CHECK(m2 > m1 * 2.f, "with the margin a real spike hitbox reads much stronger");
    }
    std::printf(fails ? "QUAD TEST FAILED\n" : "QUAD TEST OK\n");
    return fails;
}
