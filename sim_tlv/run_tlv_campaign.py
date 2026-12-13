#!/usr/bin/env python3
"""Paired 300-node MTU multi-destination TLV batching evaluation (5 seeds each)
strictly aligned with Suites F & G parameters, plus baseline parity check."""
import concurrent.futures
import json
import subprocess
from pathlib import Path
import statistics

BIN = Path(__file__).resolve().parent / "build" / "neura_v2_sim"
OUT = Path(__file__).resolve().parent / "results"
OUT.mkdir(parents=True, exist_ok=True)
MIB = 1048576.0

COMMON = dict(
    method="neura",
    nodes=300,
    scenario="sustained_shift",
    simSeconds=22,
    warmupSec=4,
    bootJitterMs=400,
    stopOnBreaker=0,
    maxControlPackets=3000000,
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
)

REGIMES = [
    ("rgg300-sub", dict(topology="rgg", rggRadius=0.11, linkRateMbps=2, linkDelayMs=10, numHotspots=4, numFlows=120, hotspotShare=0.75, burstMult=2.0, ctrlDscp=0)),
    ("er300-k4",   dict(topology="er",  erP=0.025,      linkRateMbps=2, linkDelayMs=10, numHotspots=4, numFlows=120, hotspotShare=0.75, burstMult=3.5, ctrlDscp=0)),
    ("rgg300-k8",  dict(topology="rgg", rggRadius=0.11, linkRateMbps=1, linkDelayMs=15, numHotspots=8, numFlows=200, hotspotShare=0.80, burstMult=3.0, ctrlDscp=0)),
    ("rgg300-k8-cs6", dict(topology="rgg", rggRadius=0.11, linkRateMbps=1, linkDelayMs=15, numHotspots=8, numFlows=200, hotspotShare=0.80, burstMult=3.0, ctrlDscp=48)),
]


def run_one(tag, params):
    out_json = OUT / f"{tag}.json"
    cmd = [str(BIN)] + [f"--{k}={v}" for k, v in sorted(params.items())] + [f"--summaryJson={out_json}"]
    res = subprocess.run(cmd, capture_output=True, text=True, timeout=300)
    if res.returncode != 0:
        raise RuntimeError(f"{tag} failed ({res.returncode}): {res.stderr[-400:]}")
    return tag, json.loads(out_json.read_text())


def main():
    jobs = []
    # 1. Parity check: rgg300-sub seed 1 with tlvBatch=0
    jobs.append(("parity_rgg300-sub_s1_unbundled", COMMON | REGIMES[0][1] | dict(seed=1, tlvBatch=0)))
    # 2. All 4 regimes x 5 seeds with tlvBatch=1 (MTU 1472 B UDP payload)
    for rname, extra in REGIMES:
        for s in range(1, 6):
            jobs.append((f"tlv_{rname}_s{s}", COMMON | extra | dict(seed=s, tlvBatch=1, tlvMaxPayload=1472)))

    results = {}
    with concurrent.futures.ThreadPoolExecutor(max_workers=10) as ex:
        futs = [ex.submit(run_one, tag, p) for tag, p in jobs]
        for f in concurrent.futures.as_completed(futs):
            tag, data = f.result()
            results[tag] = data
            print(
                f"DONE {tag:34s} | total={data['total_wire_ctrl_bytes']/MIB:6.2f} MiB | "
                f"post={data['burst_wire_ctrl_bytes']/MIB:5.2f} MiB | "
                f"pkts={data['total_ctrl_packets']:7d} | "
                f"post_cdrop={data.get('post_warmup_control_queue_drops', 0):5.0f} | "
                f"bdel={data['burst_delivery_ratio']*100:6.2f}% | "
                f"reach={data['final_reachability_ratio']*100:6.2f}% | "
                f"ltfib={data.get('late_tail_fib_rewrites', 0):6.1f} | "
                f"conv={data.get('converged', 0)}",
                flush=True,
            )

    summary = {}
    print("\n================ PAIRED 5-SEED SUMMARY (TLV BATCHING) ================")
    for rname, _ in REGIMES:
        rows = [results[f"tlv_{rname}_s{s}"] for s in range(1, 6)]
        tot_mib = [r["total_wire_ctrl_bytes"] / MIB for r in rows]
        post_mib = [r["burst_wire_ctrl_bytes"] / MIB for r in rows]
        cold_mib = [(r["total_wire_ctrl_bytes"] - r["burst_wire_ctrl_bytes"]) / MIB for r in rows]
        pkts = [r["total_ctrl_packets"] for r in rows]
        cdrop_total = [r.get("control_queue_drops", 0) for r in rows]
        cdrop_post = [r.get("post_warmup_control_queue_drops", 0) for r in rows]
        bdel = [r["burst_delivery_ratio"] * 100.0 for r in rows]
        reach = [r["final_reachability_ratio"] * 100.0 for r in rows]
        ltfib = [r.get("late_tail_fib_rewrites", 0) for r in rows]
        loops = [r["final_persistent_loop_ratio"] * 100.0 for r in rows]
        conv = [r.get("converged", 0) * 100.0 for r in rows]
        rec = dict(
            total_mib=statistics.mean(tot_mib),
            cold_mib=statistics.mean(cold_mib),
            post_mib=statistics.mean(post_mib),
            total_pkts=statistics.mean(pkts),
            cdrop_total=statistics.mean(cdrop_total),
            cdrop_post=statistics.mean(cdrop_post),
            bdel_pct=statistics.mean(bdel),
            reach_pct=statistics.mean(reach),
            ltfib_mean=statistics.mean(ltfib),
            ltfib_median=statistics.median(ltfib),
            loops_pct=statistics.mean(loops),
            conv_pct=statistics.mean(conv),
        )
        summary[rname] = rec
        print(
            f"{rname:14s} | Total={rec['total_mib']:5.2f} MiB (Cold={rec['cold_mib']:5.2f}, Post={rec['post_mib']:5.2f}) | "
            f"Pkts={rec['total_pkts']:8.0f} | PostCDrop={rec['cdrop_post']:6.1f} | "
            f"Conv={rec['conv_pct']:5.1f}% | BDel={rec['bdel_pct']:6.2f}% | Reach={rec['reach_pct']:6.2f}% | "
            f"LTFib={rec['ltfib_mean']:6.1f} (med {rec['ltfib_median']:.1f}) | Loops={rec['loops_pct']:.2f}%"
        )

    summary["parity_rgg300_sub_s1"] = results["parity_rgg300-sub_s1_unbundled"]
    (OUT / "tlv_summary.json").write_text(json.dumps(summary, indent=2) + "\n")
    print("\nSaved summary to", OUT / "tlv_summary.json")


if __name__ == "__main__":
    main()
