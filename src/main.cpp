// Fly Brain plays Geometry Dash - the Geode side.
// Everything about the brain and learning lives in brain.hpp / fly_agent.hpp (no game code there).
// This file only connects the game to it:
//   * reads the level's objects straight from the game (never takes screenshots)
//   * runs the brain once per game frame, using a fixed 1/60 s step so the game waits for the brain
//   * presses jump when the fly's jump cells fire; ignores the keyboard/mouse while the fly plays
//   * tells the fly about deaths, new bests and hazards passed
//   * talks to the dashboard (a local web page) through dash_server.hpp
#include <Geode/Geode.hpp>
#include <Geode/modify/GJBaseGameLayer.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <Geode/utils/web.hpp>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <string>
#include <vector>
#include <chrono>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <thread>

#include "dash_server.hpp"
#include "fly_agent.hpp"

using namespace geode::prelude;
namespace fs = std::filesystem;

namespace {

struct Fly {
    fly::Agent agent;
    fly::DashServer server;
    fly::Scene scene;
    struct Cand { GameObject* o; uint8_t kind; };
    std::vector<Cand> cands;   // every hazard / block / slope of the level (for real hitbox vision)
    bool realVision = false;
    int realQuadFallbacks = 0;

    std::atomic<bool> brainReady{false};
    std::atomic<bool> brainFailed{false};
    bool autoloadDone = false;
    bool browserOpened = false;

    bool paused = false;
    std::string speed = "normal";  // normal | slow | fast
    int slowTick = 0;

    bool replay = false;
    int replayFrame = 0;
    bool injecting = false;  // true while WE press a button, so we can tell it from the keyboard
    bool heldNow = false;
    bool dead = false;
    bool completed = false;
    PlayLayer* sceneFor = nullptr;
    float groundY = 90.f;

    int sincePublish = 0;
    int sinceSave = 0;
    std::string brainsDir;
    std::vector<std::string> slots;
    std::chrono::steady_clock::time_point slotsAt{};

    std::atomic<bool> plays{true};
    bool flyPlays() const { return plays; }
    bool active(PlayLayer* pl) const {
        return pl && brainReady && flyPlays() && !pl->m_isPlatformer && !pl->m_isEditor;
    }
};

Fly& G() {
    static Fly f;
    return f;
}

// find a packaged file no matter how Geode laid the resources folder out
std::string findResource(const char* name) {
    const std::string res = Mod::get()->getResourcesDir().string(), tmp = Mod::get()->getTempDir().string(), id = Mod::get()->getID();
    const std::vector<std::string> tries = {
        res + "/" + name, res + "/" + id + "/" + name, res + "/resources/" + name,
        tmp + "/" + name, tmp + "/resources/" + name, tmp + "/resources/" + id + "/" + name,
    };
    std::error_code ec;
    for (auto& p : tries) if (fs::exists(p, ec)) return p;
    // last resort: look anywhere inside the mod's unpacked folder
    for (auto& e : fs::recursive_directory_iterator(tmp, ec))
        if (e.is_regular_file(ec) && e.path().filename() == name) return e.path().string();
    return tries[0];
}

std::string readFile(const std::string& p) {
    std::ifstream f(p, std::ios::binary);
    std::stringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

std::string cleanSlot(std::string s) {
    std::string o;
    for (char c : s) if (std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '-') o.push_back(c);
    if (o.size() > 24) o.resize(24);
    return o;
}

void refreshSlots(Fly& g) {
    const auto now = std::chrono::steady_clock::now();
    if (now - g.slotsAt < std::chrono::seconds(2)) return;
    g.slotsAt = now;
    g.slots.clear();
    std::error_code ec;
    for (auto& e : fs::directory_iterator(g.brainsDir, ec))
        if (e.path().extension() == ".flyl") g.slots.push_back(e.path().stem().string());
    std::sort(g.slots.begin(), g.slots.end());
}

void publish(Fly& g) {
    refreshSlots(g);
    std::string j;
    if (!g.brainReady) {
        j = std::string("{\"ready\":0,\"level\":0,\"attempts\":0,\"best\":0,\"last\":0,\"now\":0,\"playSeconds\":0,\"frameMs\":0,"
                        "\"urge\":0,\"pressed\":0,\"beat\":0,\"hasReplay\":0,\"thought\":\"") +
            (g.brainFailed ? "The brain failed to load. Check the Geode log." : "Waking up...") +
            "\",\"mood\":\"loading\",\"hazard\":[],\"solid\":[],\"history\":[],\"deathMap\":[],"
            "\"killers\":{\"spike\":0,\"block\":0,\"other\":0},\"learned\":{\"jump\":0,\"memory\":0,\"pain\":0,\"reward\":0},"
            "\"settings\":{\"painHz\":100,\"bestHz\":100,\"jumpHz\":35,\"mistimed\":15,\"onSpikes\":17},\"events\":[]}";
    } else {
        j = g.agent.stateJson();
    }
    j.pop_back();  // drop the closing brace and add the mod's own fields
    j += ",\"speed\":\"" + g.speed + "\",\"paused\":" + (g.paused ? "1" : "0") + ",\"replay\":" + (g.replay ? "1" : "0") + ",\"slots\":[";
    for (size_t i = 0; i < g.slots.size(); ++i) j += (i ? ",\"" : "\"") + g.slots[i] + "\"";
    j += "]}";
    g.server.publish(std::move(j));
}

void buildScene(PlayLayer* pl, Fly& g) {
    fly::Scene& sc = g.scene;
    sc.objs.clear();
    int hazards = 0, solids = 0, rectMismatch = 0;
    g.cands.clear();
    for (auto* o : CCArrayExt<GameObject*>(pl->m_objects)) {
        if (!o || o->m_isNoTouch || o->m_isDecoration) continue;
        uint8_t kind;
        switch (o->m_objectType) {
            case GameObjectType::Hazard: kind = 1; break;
            case GameObjectType::Solid:
            case GameObjectType::Slope: kind = 0; break;
            default: continue;
        }
        g.cands.push_back({o, kind});
        CCRect r = o->getObjectRect();
        if (r.size.width <= 0.f || r.size.height <= 0.f) {  // not measured yet: fall back to a 1-block box
            r = CCRect(o->getPositionX() - 15.f, o->getPositionY() - 15.f, 30.f, 30.f);
        }
        {   // sanity check: the box must sit where the object sits. If not, trust the object's position.
            const float ox = o->getPositionX(), oy = o->getPositionY();
            if (std::fabs((r.getMinX() + r.getMaxX()) * 0.5f - ox) > 45.f || std::fabs((r.getMinY() + r.getMaxY()) * 0.5f - oy) > 45.f) {
                ++rectMismatch;
                r = CCRect(ox - 15.f, oy - 15.f, 30.f, 30.f);
            }
        }
        float pad = kind == 1 ? 4.f : 0.f;  // hazard hitboxes are smaller than they look
        sc.objs.push_back({r.getMinX() - pad, r.getMinY() - pad, r.getMaxX() + pad, r.getMaxY() + pad, kind});
        (kind == 1 ? hazards : solids)++;
    }
    // the ground is not a normal object, so the fly gets a flat floor at the height the player starts on
    float py = pl->m_player1 ? pl->m_player1->getPositionY() : 105.f;
    g.groundY = py - 15.f;
    sc.objs.push_back({-1e4f, g.groundY - 400.f, 1e7f, g.groundY, 0});
    sc.finish();
    g.sceneFor = pl;
    g.realVision = Mod::get()->getSettingValue<bool>("real-vision");
    g.agent.realVision = g.realVision;
    {
        char b[220];
        std::string first = "none";
        for (auto& ob : sc.objs) if (ob.kind == 1) { char c[64]; std::snprintf(c, sizeof c, "%.0f..%.0f", ob.x0, ob.x1); first = c; break; }
        std::snprintf(b, sizeof b, "debug: scene has %d hazards, %d blocks, %d boxes were off-position; first hazard x=%s",
                      hazards, solids, rectMismatch, first.c_str());
        g.agent.note("debug", b);
    }
    if (g.realVision) g.agent.note("info", "Vision: REAL hitboxes (rotated + moving objects). Use a new fly for this mode.");
    log::info("Fly Brain: level scene built ({} hazards, {} blocks, {} hazard groups)", hazards, solids, sc.clusterEnd.size());
}

// Real hitbox vision: this frame's actual collision boxes (rotated, and wherever moving objects are right now)
void gatherQuads(Fly& g, float px, float py) {
    auto& qs = g.agent.quads;
    qs.clear();
    for (auto& c : g.cands) {
        GameObject* o = c.o;
        if (o->m_isGroupDisabled) continue;
        const double ox = o->m_positionX, oy = o->m_positionY;   // the game's live position (updated by move triggers)
        if (ox < px - 120.0 || ox > px + 560.0 || oy < py - 300.0 || oy > py + 300.0) continue;
        fly::Quad q; q.kind = c.kind;
        bool ok = false;
        if (OBB2D* b = o->getOrientedBox()) {
            float cx = 0.f, cy = 0.f;
            for (int i = 0; i < 4; ++i) { q.x[i] = b->m_corners[i].x; q.y[i] = b->m_corners[i].y; cx += q.x[i] * 0.25f; cy += q.y[i] * 0.25f; }
            // sane: the box centre sits near the object, and the box is not empty
            ok = std::fabs(cx - static_cast<float>(ox)) < 60.f && std::fabs(cy - static_cast<float>(oy)) < 60.f
              && fly::clipArea(q, -1e6f, -1e6f, 1e6f, 1e6f) > 1.f;
        }
        if (!ok) {   // fall back to the plain box the game keeps for this object
            ++g.realQuadFallbacks;
            const CCRect r = o->getObjectRect();
            if (r.size.width <= 0.f || r.size.height <= 0.f) continue;
            q.x[0] = r.getMinX(); q.y[0] = r.getMinY(); q.x[1] = r.getMaxX(); q.y[1] = r.getMinY();
            q.x[2] = r.getMaxX(); q.y[2] = r.getMaxY(); q.x[3] = r.getMinX(); q.y[3] = r.getMaxY();
        }
        if (c.kind == 1) fly::inflateQuad(q, 12.f);   // hazards: true hitbox is tiny; give it a margin so the eye notices it
        qs.push_back(q);
    }
    // the ground: a flat floor at the height the player starts on
    fly::Quad f; f.kind = 0;
    f.x[0] = px - 200.f; f.x[1] = px + 700.f; f.x[2] = px + 700.f; f.x[3] = px - 200.f;
    f.y[0] = g.groundY - 400.f; f.y[1] = g.groundY - 400.f; f.y[2] = g.groundY; f.y[3] = g.groundY;
    qs.push_back(f);
}

void say(Fly& g, const std::string& msg) { g.server.setToast(msg); }

void applyHeld(GJBaseGameLayer* layer, Fly& g, bool held) {
    if (held == g.heldNow) return;
    g.heldNow = held;
    g.injecting = true;
    layer->handleButton(held, 1, true);
    g.injecting = false;
}

void flyProcessCommands(PlayLayer* pl, Fly& g) {
    for (auto& c : g.server.takeCommands()) {
        if (c.name == "speed") {
            if (c.value == "pause") g.paused = true;
            else if (c.value == "slow" || c.value == "normal" || c.value == "fast") { g.paused = false; g.speed = c.value; }
        } else if (c.name == "replay") {
            if (c.value == "1" && g.agent.bestFrames() > 0) {
                g.replay = true; g.paused = false;
                say(g, "Replaying its best run.");
                pl->resetLevel();
            } else if (c.value == "0" && g.replay) {
                g.replay = false;
                pl->resetLevel();
            }
        } else if (c.name == "save") {
            std::string n = cleanSlot(c.value);
            if (n.empty()) { say(g, "Give the brain a name first."); continue; }
            std::error_code ec; fs::create_directories(g.brainsDir, ec);
            say(g, g.agent.save(g.brainsDir, n) ? "Saved brain '" + n + "'." : "Could not save (disk problem?).");
            g.slotsAt = {};
        } else if (c.name == "load") {
            std::string n = cleanSlot(c.value), err;
            if (g.agent.load(g.brainsDir, n, &err)) { say(g, "Loaded brain '" + n + "'."); pl->resetLevel(); }
            else say(g, err.empty() ? "Could not load that brain." : err);
        } else if (c.name == "newfly") {
            g.agent.newFly();
            say(g, "New fly. It remembers nothing.");
            pl->resetLevel();
        } else if (c.name == "painHz") g.agent.S.painHz = std::clamp(std::atof(c.value.c_str()), 0.0, 300.0);
        else if (c.name == "bestHz") g.agent.S.bestHz = std::clamp(std::atof(c.value.c_str()), 0.0, 300.0);
        else if (c.name == "jumpHz") g.agent.S.jumpHz = std::clamp(std::atof(c.value.c_str()), 0.0, 300.0);
        else if (c.name == "mistimed") g.agent.brain.P.jPainTogether = std::clamp(std::atof(c.value.c_str()), 0.0, 100.0) / 100.0;
    }
}

void autosave(Fly& g) {
    std::error_code ec; fs::create_directories(g.brainsDir, ec);
    g.agent.save(g.brainsDir, "autosave");
}

}  // namespace

// -------------------------------------------------------------------------------------------------
// start-up: load the brain on a side thread (takes about a second) and open the dashboard server
// -------------------------------------------------------------------------------------------------
$on_mod(Loaded) {
    auto& g = G();
    g.brainsDir = Mod::get()->getSaveDir().string() + "/brains";
    g.plays = Mod::get()->getSettingValue<bool>("fly-plays");
    listenForSettingChanges<bool>("fly-plays", [](bool v) { G().plays = v; });
    std::error_code ec; fs::create_directories(g.brainsDir, ec);

    const auto page = readFile(findResource("dashboard.html"));
    const int port = static_cast<int>(Mod::get()->getSettingValue<int64_t>("port"));
    if (page.empty()) log::error("Fly Brain: dashboard.html was not found in the mod's resources");
    if (g.server.start(port, page.empty() ? "<h1>dashboard.html is missing</h1>" : page))
        log::info("Fly Brain dashboard: http://127.0.0.1:{}/", port);
    else
        log::error("Fly Brain: could not start the dashboard on port {} (change it in the mod settings)", port);

    const auto bin = findResource("brain.bin"), roles = findResource("roles.json");
    std::thread([bin, roles] {
        auto& g = G();
        std::string err;
        if (!g.agent.brain.load(bin, roles, &err)) {
            log::error("Fly Brain: brain failed to load: {}", err);
            g.brainFailed = true;
            return;
        }
        g.agent.buildEye();
        log::info("Fly Brain: loaded {} neurons, {} connections", g.agent.brain.n, g.agent.brain.edges);
        g.brainReady = true;
    }).detach();
}

// -------------------------------------------------------------------------------------------------
// the game loop: one brain frame per fixed 1/60 s game step
// -------------------------------------------------------------------------------------------------
class $modify(FlyBaseLayer, GJBaseGameLayer) {
    // while the fly plays, ignore the real keyboard / mouse so the person can't accidentally steer
    void handleButton(bool down, int button, bool isPlayer1) {
        auto& g = G();
        auto* pl = PlayLayer::get();
        if (pl && static_cast<GJBaseGameLayer*>(pl) == static_cast<GJBaseGameLayer*>(this) && g.active(pl) && !g.injecting) return;
        GJBaseGameLayer::handleButton(down, button, isPlayer1);
    }

    void update(float dt) {
        auto& g = G();
        auto* pl = PlayLayer::get();
        if (!pl || static_cast<GJBaseGameLayer*>(pl) != static_cast<GJBaseGameLayer*>(this)) {
            GJBaseGameLayer::update(dt);
            return;
        }
        if (g.brainReady && !g.autoloadDone) {  // pick up where it left off last time
            g.autoloadDone = true;
            std::string err;
            if (g.agent.load(g.brainsDir, "autosave", &err)) log::info("Fly Brain: restored the autosaved brain");
        }
        if (!g.active(pl) || !pl->m_player1 || g.sceneFor != pl) {
            GJBaseGameLayer::update(dt);
            if (++g.sincePublish >= 10) { g.sincePublish = 0; publish(g); }
            return;
        }

        flyProcessCommands(pl, g);

        if (g.paused) {
            if (++g.sincePublish >= 10) { g.sincePublish = 0; publish(g); }
            return;  // the game is frozen until you press play
        }
        if (g.speed == "slow" && (++g.slowTick % 4) != 0) return;

        // fixed time step: the fly always lives through exactly 1/60 s per frame, however slow the brain is
        constexpr float step = 1.f / 60.f;
        const auto t0 = std::chrono::steady_clock::now();
        int frames = 0;
        do {
            PlayerObject* p = pl->m_player1;
            const bool dead = p->m_isDead || g.dead;
            if (!dead) {
                bool held;
                if (g.replay) {
                    held = g.agent.replayHeld(g.replayFrame++);
                } else {
                    if (g.realVision) gatherQuads(g, p->getPositionX(), p->getPositionY());
                    held = g.agent.frame(p->getPositionX(), p->getPositionY(), pl->getCurrentPercent(), p->m_isOnGround);
                }
                applyHeld(this, g, held);
            } else if (!g.replay) {
                g.agent.deadTick();
            }
            GJBaseGameLayer::update(step);
            ++frames;
            const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
            if (g.speed != "fast" || ms > 12.0 || frames >= 600 || g.completed || g.dead) break;
        } while (true);

        if (++g.sincePublish >= (g.speed == "fast" ? 1 : 4)) { g.sincePublish = 0; publish(g); }
    }
};

// -------------------------------------------------------------------------------------------------
// the events the fly feels
// -------------------------------------------------------------------------------------------------
class $modify(FlyPlayLayer, PlayLayer) {
    void setupHasCompleted() {
        PlayLayer::setupHasCompleted();
        auto& g = G();
        if (!g.brainReady) return;
        buildScene(this, g);
        g.agent.setLevel(m_level ? m_level->m_levelID.value() : 0);
        if (!g.browserOpened && Mod::get()->getSettingValue<bool>("auto-open")) {
            g.browserOpened = true;
            const std::string url = "http://127.0.0.1:" + std::to_string(g.server.port()) + "/";
            geode::utils::web::openLinkInBrowser(url);
        }
    }

    void resetLevel() {
        PlayLayer::resetLevel();
        auto& g = G();
        if (!g.active(this)) return;
        if (g.sceneFor != this) buildScene(this, g);
        g.dead = false;
        g.completed = false;
        g.replayFrame = 0;
        if (g.heldNow) { g.heldNow = false; g.injecting = true; GJBaseGameLayer::handleButton(false, 1, true); g.injecting = false; }
        // started from a start position / in practice or test mode: those runs are kept apart from the real tries
        g.agent.beginAttempt(&g.scene, m_isPracticeMode || m_isTestMode || m_startPosObject != nullptr);
        log::info("Fly Brain: new try, player x={:.1f}, percent={:.2f}, first hazard group ends at x={:.1f}",
                  m_player1 ? m_player1->getPositionX() : -1.f, getCurrentPercent(),
                  g.scene.clusterEnd.empty() ? -1.f : g.scene.clusterEnd[0]);
    }

    void destroyPlayer(PlayerObject* player, GameObject* object) {
        auto& g = G();
        const bool was = m_player1 ? m_player1->m_isDead : true;
        PlayLayer::destroyPlayer(player, object);
        if (!g.active(this) || was || g.dead || !m_player1 || !m_player1->m_isDead) return;
        g.dead = true;
        if (g.replay) {  // watching a replay: nothing is learned
            g.replay = false;
            say(g, "Replay finished.");
            return;
        }
        int kind = 2;
        if (object) {
            if (object->m_objectType == GameObjectType::Hazard) kind = 0;
            else if (object->m_objectType == GameObjectType::Solid) kind = 1;
        }
        g.agent.onDeath(getCurrentPercent(), kind);  // the "ouch" happens here
        if (++g.sinceSave >= 20) { g.sinceSave = 0; autosave(g); }
    }

    void levelComplete() {
        PlayLayer::levelComplete();
        auto& g = G();
        if (!g.active(this)) return;
        g.completed = true;
        if (g.replay) { g.replay = false; say(g, "Replay finished: it beat the level."); return; }
        g.agent.onLevelComplete();
        autosave(g);
    }

    void onQuit() {
        auto& g = G();
        if (g.brainReady) autosave(g);
        g.sceneFor = nullptr;
        g.replay = false;
        g.paused = false;
        PlayLayer::onQuit();
    }
};
