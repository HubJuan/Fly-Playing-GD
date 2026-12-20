#!/usr/bin/env python3
"""
Builds the files the mod needs from the published fly brain data.

Inputs (all public, free):
  * Connectivity_783.parquet + Completeness_783.csv
      from https://github.com/philshiu/Drosophila_brain_model   (Shiu et al., Nature 2024)
  * Supplemental_file1_neuron_annotations.tsv
      from https://github.com/flyconnectome/flywire_annotations (supplemental_files/)

Outputs (into --out):
  * brain.bin   - the wiring (who connects to whom, how strongly, excitatory/inhibitory)
  * roles.json  - which neurons are the eyes, the learning center, the dopamine cells
                  and the "jump" output group

Usage:
  python prepare_brain.py --shiu path/to/Drosophila_brain_model \
                          --annot path/to/flywire_annotations/supplemental_files \
                          --out ../resources
"""
import argparse, json, struct, os
import numpy as np
import pandas as pd
import scipy.sparse as sp

ap = argparse.ArgumentParser()
ap.add_argument("--shiu", required=True)
ap.add_argument("--annot", required=True)
ap.add_argument("--out", default="../resources")
ap.add_argument("--floor", type=int, default=5,
                help="drop connections made of fewer synapses than this (paper used 5; 1 = everything)")
ap.add_argument("--eye-min", type=int, default=4, help="min synapses onto visual Kenyon cells for an eye cell")
ap.add_argument("--eye-count", type=int, default=96, help="how many eye cells")
ap.add_argument("--jump-count", type=int, default=16, help="how many descending neurons form the jump group")
args = ap.parse_args()
os.makedirs(args.out, exist_ok=True)

comp = pd.read_csv(os.path.join(args.shiu, "Completeness_783.csv"), index_col=0)
ids = comp.index.values
n = len(ids)
idx = {int(v): i for i, v in enumerate(ids)}

ann = pd.read_csv(os.path.join(args.annot, "Supplemental_file1_neuron_annotations.tsv"),
                  sep="\t", low_memory=False)
ann = ann[ann.root_id.isin(ids)].copy()
ann["i"] = ann.root_id.map(idx)
ct = ann.cell_type.astype(str)

con = pd.read_parquet(os.path.join(args.shiu, "Connectivity_783.parquet"))
con = con[con.Connectivity >= args.floor].sort_values("Presynaptic_Index", kind="stable")
pre = con.Presynaptic_Index.values.astype(np.int64)
post = con.Postsynaptic_Index.values.astype(np.uint32)
wgt = con["Excitatory x Connectivity"].values.astype(np.int16)
E = len(con)
row_ptr = np.zeros(n + 1, dtype=np.uint32)
np.add.at(row_ptr, pre + 1, 1)
row_ptr = np.cumsum(row_ptr, dtype=np.uint64).astype(np.uint32)

with open(os.path.join(args.out, "brain.bin"), "wb") as f:
    f.write(b"FLYB")
    f.write(struct.pack("<IIQ", 1, n, E))
    f.write(row_ptr.tobytes())
    f.write(post.tobytes())
    f.write(wgt.tobytes())
print(f"brain.bin: {n} neurons, {E} connections (floor {args.floor})")

# ---- graph helpers for role selection ------------------------------------------------
A = sp.csr_matrix((np.abs(wgt).astype(np.float32), (pre, post)), shape=(n, n))
S = sp.csr_matrix((wgt.astype(np.float32), (pre, post)), shape=(n, n))
intot = np.asarray(A.sum(0)).ravel(); intot[intot == 0] = 1
Sn = S @ sp.diags(1 / intot)


def ix(mask):
    return ann.i[mask].values.astype(int)


def vec(ii):
    v = np.zeros(n, np.float32); v[ii] = 1; return v


# ---- the eyes ------------------------------------------------------------------------
def retina(mask, label):
    sub = ann[mask]
    out = {"index": [], "u": [], "v": [], "eye": []}
    for side, eye in (("left", 0), ("right", 1)):
        s = sub[sub.side == side]
        if len(s) < 10:
            continue
        P = s[["pos_x", "pos_y", "pos_z"]].values.astype(float)
        P = P - P.mean(0)
        _, _, vt = np.linalg.svd(P, full_matrices=False)
        uv = P @ vt[:2].T
        for k in range(2):  # normalise each axis to 0..1 using robust percentiles
            lo, hi = np.percentile(uv[:, k], [1, 99])
            uv[:, k] = np.clip((uv[:, k] - lo) / max(hi - lo, 1e-9), 0, 1)
        out["index"] += s.i.astype(int).tolist()
        out["u"] += [round(float(x), 4) for x in uv[:, 0]]
        out["v"] += [round(float(x), 4) for x in uv[:, 1]]
        out["eye"] += [eye] * len(s)
    print(f"{label}: {len(out['index'])} cells")
    return out


roles = {
    "R16": retina(ct == "R1-6", "R1-6 (brightness cells)"),
    "R7": retina(ct == "R7", "R7 (colour cells)"),
    "R8": retina(ct == "R8", "R8 (colour cells)"),
}

# ---- learning centre -----------------------------------------------------------------
kc = ix(ann.cell_class == "Kenyon_Cell")
mb = ix(ct.str.startswith("MBON"))
ppl1 = ix(ct.str.startswith("PPL1"))
pam = ix(ct.str.startswith("PAM"))
roles["KC"] = kc.tolist()
roles["PPL1"] = ppl1.tolist()   # pain / punishment dopamine cells
roles["PAM"] = pam.tolist()     # reward dopamine cells

# Which dopamine group touches each output cell's compartment decides whether that
# output cell "listens" to pain or to reward.
cp = np.asarray(A[ppl1][:, mb].sum(0)).ravel()
cr = np.asarray(A[pam][:, mb].sum(0)).ravel()
tot = np.maximum(cp + cr, 1e-9)
roles["MBON"] = {
    "index": mb.tolist(),
    "pain_share": [round(float(x), 4) for x in cp / tot],
    "reward_share": [round(float(x), 4) for x in cr / tot],
}
mbp = mb[cp > cr]
mbr = mb[cr >= cp]


# ---- the "eye" that the learning centre actually listens to -------------------------
# In the real wiring the mushroom body does not get a pixel map. Its visual Kenyon cells
# (KCg-d) are fed by wide-field medulla / lobula cells. These are the cells the mod drives
# with its scene code, so the picture can actually reach the learning centre.
vis_kc = ix(ct == "KCg-d")
m = con[con.Postsynaptic_Index.isin(vis_kc)]
m = m[~m.Presynaptic_Index.isin(kc) & ~m.Presynaptic_Index.isin(ppl1) & ~m.Presynaptic_Index.isin(pam)]
t = m.groupby("Presynaptic_Index").Connectivity.sum()
tmap = ann.set_index("i").cell_type.astype(str)
scmap = ann.set_index("i").super_class.astype(str)
t = t[[scmap.get(i, "") in ("optic", "visual_projection") for i in t.index]]
t = t[t >= args.eye_min].sort_values(ascending=False)
roles["EYE"] = {"index": [int(i) for i in t.index], "synapses": [int(x) for x in t.values],
                "type": [tmap.get(i, "?") for i in t.index]}
roles["VISUAL_KC"] = vis_kc.tolist()
print("eye cells:", len(t), "  main types:", pd.Series(roles["EYE"]["type"]).value_counts().head(8).to_dict())
print("visual Kenyon cells:", len(vis_kc))

# ---- "jump" output group -------------------------------------------------------------
# Descending neurons (the cells that send commands down to the body) whose drive from the
# learning centre's output cells is the clearest: switched ON by the reward-side output
# cells and held DOWN by the pain-side ones. Chosen once, from the wiring alone.
def infl(g, hops=2):
    cur = vec(g); out = np.zeros(n)
    for h in range(hops):
        cur = Sn.T @ cur
        out += (0.5 ** h) * cur
    return out

score = infl(mbr) - infl(mbp)
dn = ix(ann.super_class == "descending")
order = dn[np.argsort(-score[dn])]
jump = order[: args.jump_count]
roles["JUMP"] = jump.tolist()
roles["JUMP_types"] = sorted(set(ct[ann.i.isin(jump)].tolist()))
print("jump group cell types:", roles["JUMP_types"])

# ---- visual escape pathway (default) ----------------------------------------------------
# The first version drove the learning centre and picked "jump" cells from its outputs, but in the real
# wiring that route carries almost no visual signal (tested: nothing could be learned through it).
# The fly's own visual reaction route is different: wide-field visual cells -> descending cells that
# command the legs/wings (in real flies this is how a looming shape triggers take-off).
#   jump cells = the descending cells most strongly driven by vision
#   eye cells  = the visual cells that wire most strongly into those jump cells
# Both are picked from the wiring alone, by strength. Nothing here says what to do about a hazard.
vp = ix(ann.super_class.isin(["optic", "visual_projection"]))
x = vec(vp)
h1 = Sn.T @ x
h2 = Sn.T @ h1
dscore = h1 + 0.5 * h2
dn_all = ix(ann.super_class == "descending")
cand = dn_all[dscore[dn_all] > 0]
jump2 = cand[np.argsort(-dscore[cand])][: args.jump_count]
jv = vec(jump2)
w1 = np.asarray(Sn @ jv).ravel()
w2 = np.asarray(Sn @ w1).ravel()
w3 = np.asarray(Sn @ w2).ravel()
infl = w1 + 0.5 * w2 + 0.25 * w3
vpc = vp[infl[vp] > 0]
eye2 = vpc[np.argsort(-infl[vpc])][: args.eye_count]
tmap2 = ann.set_index("i").cell_type.astype(str)
roles["JUMP"] = jump2.tolist()
roles["JUMP_types"] = sorted(set(tmap2[jump2].tolist()))
roles["EYE"] = {"index": eye2.tolist(), "type": [tmap2[i] for i in eye2], "influence": [round(float(infl[i]), 5) for i in eye2]}
print("escape pathway: jump cells", len(jump2), roles["JUMP_types"])
print("escape pathway: eye cells", len(eye2), pd.Series(roles["EYE"]["type"]).value_counts().head(8).to_dict(), "mean pull", float(infl[eye2].mean()))

with open(os.path.join(args.out, "roles.json"), "w") as f:
    json.dump(roles, f, separators=(",", ":"))
print("roles.json written")
