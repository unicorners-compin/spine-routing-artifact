#!/usr/bin/env python3
"""Closed-loop cross-tier ablation & selectivity validation (Sec. IV-B):
1) Step-size sensitivity on GEANT-23 (4.0x cut) & ER-50 (4.5x cut):
   open-loop vs. -15% (0.85), -30% (0.70), -45% (0.55) step sizes (5 seeds each).
2) False-escalation test on reroutable local hotspot bursts (GEANT-23 & ER-50, 5 seeds):
   eager first-crossing queue alert (ECN-like, minFires=1, thresh=0.15)
   vs. SPINE persistent boundary alert (minFires=3, thresh=0.35).
"""
import concurrent.futures
import json
import statistics
import subprocess
from pathlib import Path

BIN = Path(__file__).resolve().parent / "build" / "neura_v2_sim"
OUT = Path(__file__).resolve().parent / "results" / "ablation")
OUT.mkdir(parents=True, exist_ok=True)
KIB = 1024.0

BASE = dict(
    method="neura",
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

SPINE_ALERT = dict(
    enableClosedLoopAlert=1,
    alertStressThresh=0.35,
    alertWindowMs=1500,
    alertMinFires=3,
    alertCooldownMs=2000,
    alertDelayMs=150,
)

EAGER_ALERT = dict(
    enableClosedLoopAlert=1,
    alertStressThresh=0.15,
    alertWindowMs=1500,
    alertMinFires=1,
    alertCooldownMs=500,
    alertDelayMs=150,
    appCompressScale=0.70,
)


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

    # --- Exp A: Step-size sensitivity under physical cut saturation ---
    cut_regimes = [
        ("geant23", dict(scenario="sustained_shift", topology="geant", nodes=23, linkRateMbps=2, linkDelayMs=5, numFlows=40, hotspotShare=0.75, burstMult=4.0)),
        ("er50",    dict(scenario="sustained_shift", topology="er",    nodes=50, erP=0.12, linkRateMbps=2, linkDelayMs=5, numFlows=60, hotspotShare=0.80, burstMult=4.5)),
    ]
    scales = [
        ("open",  dict(enableClosedLoopAlert=0)),
        ("s15",   SPINE_ALERT | dict(appCompressScale=0.85)),
        ("s30",   SPINE_ALERT | dict(appCompressScale=0.70)),
        ("s45",   SPINE_ALERT | dict(appCompressScale=0.55)),
    ]
    for name, extra in cut_regimes:
        for stag, sparams in scales:
            for s in range(1, 6):
                jobs.append((f"sens_{name}_{stag}_s{s}", BASE | extra | sparams | dict(seed=s)))

    # --- Exp B: Reroutable local burst (should NOT disturb upper-layer agents!) ---
    reroutable_regimes = [
        ("geant23_burst", dict(scenario="hotspot", topology="geant", nodes=23, linkRateMbps=5, linkDelayMs=5, numFlows=40, hotspotShare=0.60, burstMult=2.5)),
        ("er50_burst",    dict(scenario="hotspot", topology="er",    nodes=50, erP=0.12, linkRateMbps=5, linkDelayMs=5, numFlows=60, hotspotShare=0.60, burstMult=2.5)),
    ]
    for name, extra in reroutable_regimes:
        for mode, mparams in [
            ("open",  dict(enableClosedLoopAlert=0)),
            ("spine", SPINE_ALERT | dict(appCompressScale=0.70)),
            ("eager", EAGER_ALERT),
        ]:
            for s in range(1, 6):
                jobs.append((f"false_{name}_{mode}_s{s}", BASE | extra | mparams | dict(seed=s)))

    res = {}
    with concurrent.futures.ThreadPoolExecutor(max_workers=12) as ex:
        for tag, data in ex.map(lambda x: run_one(*x), jobs):
            res[tag] = data

    summary = {"sensitivity": {}, "false_escalation": {}}

    print("=== EXP A: COMPRESSION STEP-SIZE SENSITIVITY (5 seeds) ===")
    for name, extra in cut_regimes:
        nflows = extra["numFlows"]
        summary["sensitivity"][name] = {}
        open_tx = statistics.mean(res[f"sens_{name}_open_s{s}"]["application_tx_bytes"] for s in range(1, 6))
        open_rx = statistics.mean(res[f"sens_{name}_open_s{s}"]["data_rx_bytes"] for s in range(1, 6))
        for stag, _ in scales:
            rows = [res[f"sens_{name}_{stag}_s{s}"] for s in range(1, 6)]
            tx = statistics.mean(r["application_tx_bytes"] for r in rows)
            rx = statistics.mean(r["data_rx_bytes"] for r in rows)
            rec = dict(
                qdrops=statistics.mean(r["queue_drops"] for r in rows),
                bdel_pct=statistics.mean(r["burst_delivery_ratio"] * 100.0 for r in rows),
                tail_del_pct=statistics.mean(r["post_shock_delivery_ratio"] * 100.0 for r in rows),
                post_kib=statistics.mean(r["burst_wire_ctrl_bytes"] / KIB for r in rows),
                ltfib=statistics.mean(r["late_tail_fib_rewrites"] for r in rows),
                alerts=statistics.mean(r.get("alerts_emitted", 0) for r in rows),
                compressed_flows=statistics.mean(r.get("compressed_flows", 0) for r in rows),
                compressed_pct=statistics.mean(r.get("compressed_flows", 0) for r in rows) / nflows * 100.0,
                app_tx_delta_pct=(tx / open_tx - 1.0) * 100.0,
                goodput_delta_pct=(rx / open_rx - 1.0) * 100.0,
                p95_ms=statistics.mean(r["p95_delay_ms"] for r in rows),
            )
            summary["sensitivity"][name][stag] = rec
            print(
                f"{name:8s} [{stag:4s}] | QDrop={rec['qdrops']:6.1f} | TailDel={rec['tail_del_pct']:6.2f}% | "
                f"PostKiB={rec['post_kib']:6.1f} | LTFib={rec['ltfib']:5.1f} | "
                f"Alerts={rec['alerts']:4.1f} | CF={rec['compressed_flows']:4.1f}/{nflows} ({rec['compressed_pct']:4.1f}%) | "
                f"TxΔ={rec['app_tx_delta_pct']:+5.1f}% | RxΔ={rec['goodput_delta_pct']:+5.1f}%"
            )

    print("\n=== EXP B: REROUTABLE BURST FALSE-ESCALATION TEST (5 seeds) ===")
    for name, extra in reroutable_regimes:
        nflows = extra["numFlows"]
        summary["false_escalation"][name] = {}
        open_tx = statistics.mean(res[f"false_{name}_open_s{s}"]["application_tx_bytes"] for s in range(1, 6))
        for mode in ["open", "spine", "eager"]:
            rows = [res[f"false_{name}_{mode}_s{s}"] for s in range(1, 6)]
            tx = statistics.mean(r["application_tx_bytes"] for r in rows)
            rec = dict(
                qdrops=statistics.mean(r["queue_drops"] for r in rows),
                bdel_pct=statistics.mean(r["burst_delivery_ratio"] * 100.0 for r in rows),
                alerts=statistics.mean(r.get("alerts_emitted", 0) for r in rows),
                compressed_flows=statistics.mean(r.get("compressed_flows", 0) for r in rows),
                compressed_pct=statistics.mean(r.get("compressed_flows", 0) for r in rows) / nflows * 100.0,
                app_tx_delta_pct=(tx / open_tx - 1.0) * 100.0,
                p95_ms=statistics.mean(r["p95_delay_ms"] for r in rows),
            )
            summary["false_escalation"][name][mode] = rec
            print(
                f"{name:14s} [{mode:5s}] | BDel={rec['bdel_pct']:6.2f}% | QDrop={rec['qdrops']:5.1f} | "
                f"Alerts={rec['alerts']:4.1f} | CF={rec['compressed_flows']:4.1f}/{nflows} ({rec['compressed_pct']:4.1f}%) | "
                f"TxΔ={rec['app_tx_delta_pct']:+5.1f}% | p95={rec['p95_ms']:5.1f}ms"
            )

    (OUT / "closedloop_ablation_summary.json").write_text(json.dumps(summary, indent=2) + "\n")
    print("\nSaved:", OUT / "closedloop_ablation_summary.json")


if __name__ == "__main__":
    main()
