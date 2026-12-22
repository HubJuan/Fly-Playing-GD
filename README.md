# Fly Brain plays Geometry Dash

A real fruit fly brain (the published FlyWire connectome: 138,639 neurons, 2.7 million connections) plays
Geometry Dash. It feels **pain** when it dies, a **big reward** for a new best and a **small reward** for getting
past a hazard. A dashboard in your browser shows what it sees, what it "thinks", and whether it is improving.

For GD **2.2091**, Geode **6.0.0**, Windows. Classic (non-platformer) levels. Cube levels work best.

## Honest status (read this first)

* **The Geode part has not been compiled or run in the real game.** I could not build it where I wrote it.
  The brain, learning, vision, save/load, replay timing and dashboard server were built and tested on Linux, and every
  Geode / GD function used was checked against the 2.2091 bindings and Geode SDK source. An independent read found no
  compile errors, but expect to fix small things on first build.
* **Learning is weak so far.** Tested on a stand-in game (a simple cube runner, same code path, same inputs):
  seed 1 improved from about 24% to 30% of the level while the no-learning control stayed flat; a longer seed 2 run
  improved only about 1 point vs a flat control. So there is a real signal but it is small. Expect to tune the reward and
  pain sliders and the thresholds, and expect many attempts. It may not beat hard levels. Start with an easy one.
* **The memory rule is something I added, not pure fly biology.** The fly's own learning centre (mushroom body)
  barely receives vision in the real wiring, and pairing a scene with pain through it changed nothing measurable.
  So learning happens on the synapses feeding the fly's "jump" cells (descending cells driven by vision, the same
  looming-reaction route real flies use to take off). Rule: pain or reward strengthens or weakens whichever connections
  were just active, depending on whether the jump cells were firing. No AI, no trajectory, no jump timing is given to it.
* **Its eyes are my design.** It sees 12 columns ahead (fine near the player, coarser far away) x 8 rows around the
  player (rows line up with the 30-unit block grid, so each stair step is its own row): hazards (red channel) and solid
  blocks (other channel), through 288 of the fly's visual cells. Each eye cell also sees a little of the neighbouring patches (overlapping views), the floor fades out of what the eyes
  are driven by once it stops changing, and the jump cells need 17 spikes in 50 ms to press (12 to let go), with a little
  random twitching (3 Hz). Brains saved with the older 6x4 eyes do not fit and must be
  replaced by a new fly. It gets no speed, no jump arc and no hints. Which eye cell watches which patch was chosen once
  at random and is fixed.

## Build it (Windows)

1. Install Geode: https://docs.geode-sdk.org/getting-started/ (Geode CLI, set up the SDK, install the toolchain).
2. In this folder:
   ```
   geode build
   ```
   This produces `yourname.fly-brain.geode`. Put it in your Geode `mods` folder (or use `geode install`).
3. Before publishing it anywhere, change `id` and `developer` in `mod.json`.

`resources/brain.bin` (16 MB) and `resources/roles.json` are already generated. To rebuild them from the public data:
```
pip install pandas pyarrow scipy numpy
python tools/prepare_brain.py --shiu <Drosophila_brain_model> --annot <flywire_annotations/supplemental_files> --out resources
```
(`Drosophila_brain_model` = github.com/philshiu/Drosophila_brain_model, `flywire_annotations` = github.com/flyconnectome/flywire_annotations.)

## Using it

1. Start GD, open any level. The dashboard opens in your browser (or go to http://127.0.0.1:8765/). It only works on
   your own computer.
2. The fly plays. Your clicks are ignored while it does (turn **Fly plays** off in the mod settings to play yourself).
3. Dashboard: what it sees, its thought and urge-to-jump bar, attempts/best, an "is it getting better" graph, a death map,
   what kills it, an event feed, speed buttons (pause, slow-mo, normal, fast-forward), **Watch its best run**,
   **Save / Load brain**, **New fly**, and sliders for how strong ouch / new-best / small reward feel.
4. Its brain is autosaved every 20 deaths and on quitting the level, and restored next launch.

## Notes

* It never looks at your screen. It reads the level's objects from the game, so you can use other windows. Keep GD open
  behind them; a minimized game may throttle.
* The game runs on a fixed 1/60 s step, so the game waits for the brain. If your PC is slow the game just looks slower.
  Fast-forward skips the waiting but the game's own death animation still plays.
* The brain saves are named files in the mod's save folder under `brains/`.
* Moving the thresholds: `AgentSettings` in `src/fly_agent.hpp` (jump-cell spike thresholds, reward sizes) and `Params`
  in `src/brain.hpp` (`jEta` learning speed, `noiseHz` random twitching).

## Test tools (Linux/anywhere with g++)
`tools/mock_gd.cpp` (stand-in game: `mock_gd resources 300 learn|nolearn seed on off jEta dt noise`),
`tools/probe_vision.cpp`, `tools/brain_probe.cpp`, `tools/agent_selftest.cpp`.

## Practice runs (start positions)

If a run starts from a start position, or you are in practice or test mode, the mod calls it a *practice run*:

* the fly feels pain and rewards exactly as usual and keeps everything it learns;
* practice runs never count as tries, never move the level's best, never enter the learning graph and never replace the best-run replay;
* "new best" in practice means beating the farthest earlier practice run from the *same* start (the first run from a start has nothing to beat, so it earns no best-reward);
* the dashboard shows a "practicing from X%" chip and a practice-tries counter (these counters are not saved).

## Reading the event list

Purple lines say what learning just did: after each death, how many connections the pain weakened or strengthened,
plus a timeline (last press, still holding or not, last landing); after a reward, how many connections it strengthened.
They only report; they change nothing.

## Real hitbox vision (optional, off by default)
Setting **Real hitbox vision (new fly only)**. When on, the fly's eyes are fed from the game's own collision
boxes read fresh every frame (`getOrientedBox()` corners, so rotated spikes/slopes are rotated and objects
moved by move triggers are where they are right now), instead of the level's starting layout. Same 12x8
grid, same red (hazard) / blue (block) channels, nothing about the future. Boxes that can't be read fall back
to the object's plain rectangle. Slopes are seen as their (rotated) box, not as a triangle.
Do not switch a fly that was trained without it (e.g. Jose): start a new fly. `tools/quad_test.cpp` checks
the geometry (`g++ -O2 -std=c++17 -I../src quad_test.cpp -o quad_test`).
