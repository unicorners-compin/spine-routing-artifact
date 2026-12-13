#!/usr/bin/env python3
"""Verify quantitative results reported in the SPINE IEEE Network manuscript
directly from the packet-level ns-3.43 CSV and JSON outputs."""
import csv
import json
import statistics
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
RESULTS_V2 = ROOT / "results" / "v2"
CL_FINAL = ROOT / "sim_closedloop" / "results" / "final" / "closedloop_final_summary.json"
CL_ABLAT = ROOT / "sim_closedloop" / "results" / "ablation" / "closedloop_ablation_summary.json"
DIAG_DIR = ROOT / "sim_closedloop" / "results" / "diagnostics" / "deep_dive"


def load_suite(s: str):
    d = {}
    with (RESULTS_V2 / f"suite_{s}.csv").open() as f:
        for r in csv.DictReader(f):
            k = (r["method"], r["topology"], r["scenario"], int(float(r["link_rate_mbps"])), r["variant"])
            d.setdefault(k, {})[r["metric"]] = float(r["mean"])
    return d


def main():
    A = load_suite("A")
    B = load_suite("B")
    C = load_suite("C")
    E = load_suite("E")
    G = load_suite("G")
    cl = json.loads(CL_FINAL.read_text())
    ab = json.loads(CL_ABLAT.read_text())

    bare_wire = E[("neura", "er", "hotspot", 5, "bare")]["total_wire_ctrl_bytes"]
    ref_wire = E[("neura", "er", "hotspot", 5, "+Accum+Refractory")]["total_wire_ctrl_bytes"]
    full_wire = E[("neura", "er", "hotspot", 5, "Full NEURA")]["total_wire_ctrl_bytes"]
    bare_churn = E[("neura", "er", "hotspot", 5, "bare")]["tail_fib_rewrites"]
    ref_churn = E[("neura", "er", "hotspot", 5, "+Accum+Refractory")]["tail_fib_rewrites"]
    mem_churn = E[("neura", "er", "hotspot", 5, "+Accum+Refractory+Memory")]["tail_fib_rewrites"]
    full_churn = E[("neura", "er", "hotspot", 5, "Full NEURA")]["tail_fib_rewrites"]

    wire_cut_ref = (1.0 - ref_wire / bare_wire) * 100.0
    wire_cut_full = (1.0 - full_wire / bare_wire) * 100.0
    churn_cut_full = (1.0 - full_churn / bare_churn) * 100.0

    print(f"[Fig. 4 Ablation] Temporal-only wire cut: {wire_cut_ref:.1f}%, churn: {bare_churn:.0f} -> {ref_churn:.0f}")
    print(f"[Fig. 4 Ablation] +Memory churn: {mem_churn:.1f}; Full SPINE wire cut: {wire_cut_full:.1f}%, churn cut: {churn_cut_full:.1f}% ({full_churn:.1f})")
    assert round(wire_cut_ref) == 46
    assert round(wire_cut_full, 1) == 79.7
    assert round(churn_cut_full, 1) == 99.3

    q_reds = [(1.0 - cl[k]["closed"]["qdrops"] / cl[k]["open"]["qdrops"]) * 100.0 for k in ["abilene12", "geant23", "er50"]]
    w_reds = [(1.0 - cl[k]["closed"]["post_kib"] / cl[k]["open"]["post_kib"]) * 100.0 for k in ["abilene12", "geant23", "er50"]]
    print(f"[Fig. 3 Cross-Tier] 3-topology nominal -30% drop reduction: {min(q_reds):.1f}%-{max(q_reds):.1f}% | wire reduction: {min(w_reds):.0f}%-{max(w_reds):.0f}%")
    assert round(min(q_reds), 1) == 96.3 and round(max(q_reds), 1) == 97.0

    er_sp = ab["false_escalation"]["er50_burst"]["spine"]["compressed_pct"]
    er_ea = ab["false_escalation"]["er50_burst"]["eager"]["compressed_pct"]
    print(f"[Sec. IV-B False Alerts] Reroutable ER-50 burst adapted flows: SPINE {er_sp:.1f}% vs. eager {er_ea:.1f}%")
    assert er_sp == 0.0 and round(er_ea, 1) == 10.7

    # Self-masking overload diagnostic (5 seeds on ER-50 sustained overload)
    hold_js = [json.loads((DIAG_DIR / f"q2_er50_over_qhold_600_s{s}.json").read_text()) for s in range(1, 6)]
    spine_js = [json.loads((DIAG_DIR / f"q2_er50_over_spine_lif_s{s}.json").read_text()) for s in range(1, 6)]
    t_hold = statistics.mean(j["first_alert_time_s"] for j in hold_js if j["first_alert_time_s"] > 0)
    t_spine = statistics.mean(j["first_alert_time_s"] for j in spine_js if j["first_alert_time_s"] > 0)
    d_hold = statistics.mean(j["queue_drops"] for j in hold_js)
    d_spine = statistics.mean(j["queue_drops"] for j in spine_js)
    print(f"[Sec. IV-B Self-Masking] Single-link 600ms timer: {t_hold:.2f}s ({d_hold:.0f} drops) vs. SPINE: {t_spine:.2f}s ({d_spine:.0f} drops)")
    assert round(t_hold, 2) == 6.53 and round(t_spine, 2) == 4.30

    bdel_spine = G[("neura", "rgg", "sustained_shift", 1, "rgg300-k8-prio")]["burst_delivery_ratio"] * 100.0
    bdel_sdn = G[("sdn_te", "rgg", "sustained_shift", 1, "rgg300-k8-prio")]["burst_delivery_ratio"] * 100.0
    print(f"[Fig. 5 300-Node CS6] SPINE delivery: {bdel_spine:.1f}% vs. SDN-TE: {bdel_sdn:.1f}%")
    assert round(bdel_spine, 1) == 99.5 and round(bdel_sdn, 1) == 17.7
    assert round(A[("neura", "er", "hotspot", 5, "threshold=0.8,refractoryMs=150")]["p95_delay_ms"], 1) == 16.2
    assert round((1.0 - B[("neura", "er", "repeated", 1, "default")]["total_energy_ctrl_mj"] / B[("ospf_te", "er", "repeated", 1, "default")]["total_energy_ctrl_mj"]) * 100.0, 1) == 66.5
    c_dels = [v["burst_delivery_ratio"] * 100.0 for (m, _, sc, lr, var), v in C.items() if m == "neura" and sc == "hotspot" and lr == 5 and var == "default"]
    print(f"[Sec. V-C Multi-Topology] SPINE burst completion range: {min(c_dels):.1f}%-{max(c_dels):.1f}%")
    assert round(min(c_dels), 1) == 94.4 and round(max(c_dels), 1) == 99.9

    print("ALL SPINE QUANTITATIVE CLAIMS VERIFIED SUCCESSFULLY.")


if __name__ == "__main__":
    main()
