#!/usr/bin/env python3
"""Paired 5-seed closed-loop cross-tier semantic-alert campaign (Sec. IV-B).
Evaluates Open-Loop NEURA vs. Closed-Loop NEURA (local boundary persistent-stress alert
-> 150 ms cross-tier actuation -> 30% adaptive semantic compression on traversing flows)
across three representative topologies (Abilene-12, GEANT-23, and 50-agent ER mesh),
plus exact zero-intrusion parity verification against sim_tlv.
"""
import concurrent.futures
import json
import statistics
import subprocess
from pathlib import Path

BIN = Path(__file__).resolve().parent / "build" / "neura_v2_sim"
OUT = Path(__file__).resolve().parent / "results" / "final")
TLV_REF = Path(__file__).resolve().parents[1] / "sim_tlv" / "results" / "tlv_rgg300-k8-cs6_s1.json"
OUT.mkdir(parents=True, exist_ok=True)
KIB = 1024.0

BASE = dict(
    method="neura",
    scenario="sustained_shift",
    simSeconds=22,
    warmupSec=4,
    stopOnBreaker=0,
    maxControlPackets=1000000,
    threshold=1.2,
    refractoryMs=300,
    coalesceMs=10,
    deselBoost=0.2,
    switchGuard=0.65,
    baseLoadTarget=0.6,
    txPowerW=1.5,
    rxPowerW=1,
    cpuPowerW=2,
    cpuOpsPerUs=100,
    tlvBatch=1,
    tlvMaxPayload=1472,
)

CLOSED_LOOP = dict(
    enableClosedLoopAlert=1,
    alertStressThresh=0.35,
    alertWindowMs=1500,
    alertMinFires=3,
    alertCooldownMs=2000,
    alertDelayMs=150,
    appCompressScale=0.70,
)

REGIMES = [
    ("abilene12", dict(topology="abilene", nodes=12, linkRateMbps=2, linkDelayMs=5, numFlows=30, hotspotShare=0.75, burstMult=3.5)),
    ("geant23",   dict(topology="geant",   nodes=23, linkRateMbps=2, linkDelayMs=5, numFlows=40, hotspotShare=0.75, burstMult=4.0)),
    ("er50",      dict(topology="er",      nodes=50, erP=0.12, linkRateMbps=2, linkDelayMs=5, numFlows=60, hotspotShare=0.80, burstMult=4.5)),
]


def run_one(tag, params):
    out_json = OUT / f"{tag}.json"
    out_csv = OUT / f"{tag}_timeline.csv"
    cmd = (
        [str(BIN)]
        + [f"--{k}={v}" for k, v in sorted(params.items())]
        + [f"--summaryJson={out_json}", f"--timelineCsv={out_csv}"]
    )
    res = subprocess.run(cmd, capture_output=True, text=True, timeout=300)
    if res.returncode != 0:
        raise RuntimeError(f"{tag} failed: {res.stderr[-400:]}")
    return tag, json.loads(out_json.read_text())


def main():
    jobs = []
    for name, extra in REGIMES:
        for s in range(1, 6):
            jobs.append((f"{name}_open_s{s}", BASE | extra | dict(seed=s, enableClosedLoopAlert=0)))
            jobs.append((f"{name}_closed_s{s}", BASE | extra | CLOSED_LOOP | dict(seed=s)))

    # Also verify exact parity with sim_tlv on 300-node rgg300-k8-cs6 seed 1
    parity_params = dict(
        method="neura", topology="rgg", nodes=300, rggRadius=0.11, scenario="sustained_shift",
        simSeconds=22, warmupSec=4, bootJitterMs=400, stopOnBreaker=0, maxControlPackets=3000000,
        threshold=1.2, refractoryMs=300, coalesceMs=10, deselBoost=0.2, switchGuard=0.65,
        baseLoadTarget=0.6, linkRateMbps=1, linkDelayMs=15, numHotspots=8, numFlows=200,
        hotspotShare=0.80, burstMult=3.0, ctrlDscp=48, seed=1, tlvBatch=1, tlvMaxPayload=1472,
        enableClosedLoopAlert=0,
    )
    jobs.append(("parity_rgg300_k8_cs6_s1", parity_params))

    res = {}
    with concurrent.futures.ThreadPoolExecutor(max_workers=10) as ex:
        for tag, data in ex.map(lambda x: run_one(*x), jobs):
            res[tag] = data

    if TLV_REF.exists():
        ref = json.loads(TLV_REF.read_text())
        cur = res["parity_rgg300_k8_cs6_s1"]
        for k in ["total_wire_ctrl_bytes", "burst_wire_ctrl_bytes", "late_tail_fib_rewrites", "converged", "queue_drops"]:
            assert abs(ref[k] - cur[k]) < 1e-9, f"PARITY MISMATCH on {k}"
        print("EXACT ZERO-INTRUSION PARITY VERIFIED against sim_tlv/tlv_rgg300-k8-cs6_s1.json!")

    summary = {}
    for name, _ in REGIMES:
        summary[name] = {}
        for mode in ["open", "closed"]:
            rows = [res[f"{name}_{mode}_s{s}"] for s in range(1, 6)]
            rec = dict(
                conv_pct=statistics.mean(r["converged"] * 100.0 for r in rows),
                bdel_pct=statistics.mean(r["burst_delivery_ratio"] * 100.0 for r in rows),
                tail_del_pct=statistics.mean(r["post_shock_delivery_ratio"] * 100.0 for r in rows),
                p95_ms=statistics.mean(r["p95_delay_ms"] for r in rows),
                qdrops=statistics.mean(r["queue_drops"] for r in rows),
                post_kib=statistics.mean(r["burst_wire_ctrl_bytes"] / KIB for r in rows),
                tfib=statistics.mean(r["tail_fib_rewrites"] for r in rows),
                ltfib=statistics.mean(r["late_tail_fib_rewrites"] for r in rows),
                loops_pct=statistics.mean(r["final_persistent_loop_ratio"] * 100.0 for r in rows),
                reach_pct=statistics.mean(r["final_reachability_ratio"] * 100.0 for r in rows),
                alerts=statistics.mean(r.get("alerts_emitted", 0) for r in rows),
                alerted_nodes=statistics.mean(r.get("alerted_boundary_nodes", 0) for r in rows),
                compressed_flows=statistics.mean(r.get("compressed_flows", 0) for r in rows),
                first_alert_s=statistics.mean(
                    [r["first_alert_time_s"] for r in rows if r.get("first_alert_time_s", -1) >= 0] or [-1.0]
                ),
            )
            summary[name][mode] = rec
            print(
                f"{name:10s} [{mode:6s}] | Conv={rec['conv_pct']:5.1f}% | "
                f"BDel={rec['bdel_pct']:6.2f}% (Tail={rec['tail_del_pct']:6.2f}%) | "
                f"p95={rec['p95_ms']:5.1f}ms | QDrop={rec['qdrops']:6.1f} | "
                f"PostKiB={rec['post_kib']:6.1f} | LTFib={rec['ltfib']:5.1f} | "
                f"Alerts={rec['alerts']:4.1f} (Nodes={rec['alerted_nodes']:3.1f}, CF={rec['compressed_flows']:4.1f}, t0={rec['first_alert_s']:.2f}s)"
            )

    (OUT / "closedloop_final_summary.json").write_text(json.dumps(summary, indent=2) + "\n")
    print("Saved:", OUT / "closedloop_final_summary.json")


if __name__ == "__main__":
    main()
