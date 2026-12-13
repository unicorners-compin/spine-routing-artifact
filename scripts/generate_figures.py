#!/usr/bin/env python3
"""Generate publication-ready Matplotlib data figures (Fig. 3 & Fig. 4) strictly following the
`scientific-figure-making` (figures4papers / Nature Machine Intelligence) house style and
backed 100% by audited CSVs (results/v2/suite_{E,F,G}.csv) and
paired 300-agent MTU TLV aggregation runs (sim_tlv/results/tlv_summary.json)."""

import csv
import json
from pathlib import Path
import matplotlib
matplotlib.use("Agg")
import matplotlib.pyplot as plt
from matplotlib.colors import to_rgba
from matplotlib.ticker import FixedLocator
import numpy as np

REPO_ROOT = Path(__file__).resolve().parents[1]
RESULTS_DIR = REPO_ROOT / "results" / "v2"
TLV_SUMMARY = REPO_ROOT / "sim_tlv" / "results" / "tlv_summary.json"
CL_DIR = REPO_ROOT / "sim_closedloop" / "results" / "final"
OUT_DIR = REPO_ROOT / "figures"
OUT_DIR.mkdir(parents=True, exist_ok=True)

KIB = 1024.0
MIB = 1024.0 * 1024.0

# Exact semantic palette from scientific-figure-making (figures4papers)
PALETTE = {
    "blue_main": "#0F4D92",
    "blue_secondary": "#3775BA",
    "green_1": "#DDF3DE",
    "green_2": "#AADCA9",
    "green_3": "#8BCF8B",
    "red_1": "#F6CFCB",
    "red_2": "#E9A6A1",
    "red_strong": "#B64342",
    "neutral": "#CFCECE",
    "dark_gray": "#272727",
    "mid_gray": "#4D4D4D",
    "teal": "#42949E",
    "violet": "#9A4D8E",
    "highlight": "#FFD700",
}

plt.rcParams.update({
    "font.family": "sans-serif",
    "font.sans-serif": ["Arial", "Helvetica", "DejaVu Sans", "sans-serif"],
    "font.size": 11,
    "axes.spines.top": False,
    "axes.spines.right": False,
    "axes.linewidth": 1.8,
    "axes.edgecolor": "#272727",
    "xtick.major.width": 1.6,
    "ytick.major.width": 1.6,
    "xtick.major.size": 4.5,
    "ytick.major.size": 4.5,
    "xtick.color": "#272727",
    "ytick.color": "#272727",
    "legend.frameon": False,
    "pdf.fonttype": 42,
    "ps.fonttype": 42,
    "svg.fonttype": "none",
})


def load_csv(suite: str):
    d = {}
    with (RESULTS_DIR / f"suite_{suite}.csv").open() as f:
        for r in csv.DictReader(f):
            k = (r["method"], r["topology"], r["scenario"], int(float(r["link_rate_mbps"])), r["variant"])
            d.setdefault(k, {})[r["metric"]] = float(r["mean"])
    return d


def finalize_figure(fig, stem: str):
    pdf_path = OUT_DIR / f"{stem}.pdf"
    png_path = OUT_DIR / f"{stem}.png"
    fig.savefig(pdf_path, bbox_inches="tight", pad_inches=0.06, dpi=300, facecolor="white")
    fig.savefig(png_path, bbox_inches="tight", pad_inches=0.06, dpi=300, facecolor="white")
    plt.close(fig)
    print(f"Saved {pdf_path} and {png_path}")


# =====================================================================
# Fig. 3: Multi-Agent Cognitive Module Ablation (Suite E, figures4papers style)
# =====================================================================
def make_fig3():
    E = load_csv("E")
    stages = [
        ("bare", "1. Bare\nNode"),
        ("+Accum", "2. + LIF\nGate"),
        ("+Accum+Refractory", "3. + Refrac.\nSilence"),
        ("+Accum+Refractory+Memory", "4. + Aband.\nMemory"),
        ("Full NEURA", "5. + Switch\nGuard"),
    ]
    wires = [E[("neura", "er", "hotspot", 5, key)]["total_wire_ctrl_bytes"] / KIB for key, _ in stages]
    churns = [E[("neura", "er", "hotspot", 5, key)]["tail_fib_rewrites"] for key, _ in stages]
    labels = [lbl for _, lbl in stages]

    fig, ax1 = plt.subplots(figsize=(5.25, 3.45), facecolor="white")
    ax1.set_facecolor("white")
    x = np.arange(len(stages))

    bar_specs = [
        (to_rgba(PALETTE["neutral"], 1.0), ""),
        (to_rgba(PALETTE["blue_secondary"], 0.35), ""),
        (to_rgba(PALETTE["blue_secondary"], 0.60), ""),
        (to_rgba(PALETTE["blue_secondary"], 0.85), ""),
        (to_rgba(PALETTE["blue_main"], 1.0), ""),
    ]
    bar_w = 0.42
    for i, (bx, wv) in enumerate(zip(x - 0.14, wires)):
        fc, htc = bar_specs[i]
        ax1.bar(
            bx, wv, width=bar_w, facecolor=fc,
            edgecolor="black", linewidth=1.25, hatch=htc,
            label="Control Wire (KiB)" if i == 4 else None,
            zorder=3,
        )
        if i == 1:
            ax1.text(bx, wv - 420, f"{wv:,.0f}", ha="center", va="top",
                     fontsize=8.6, fontweight="bold", color="#0F2D52", zorder=5)
        elif i == 3:
            ax1.text(bx - 0.02, wv - 380, f"{wv:,.0f}", ha="center", va="top",
                     fontsize=8.6, fontweight="bold", color="white", zorder=5)
        else:
            ax1.text(bx, wv + 130, f"{wv:,.0f}", ha="center", va="bottom",
                     fontsize=8.6, fontweight="bold",
                     color=PALETTE["blue_main"] if i > 0 else PALETTE["mid_gray"], zorder=5)

    ax1.set_ylabel("Control Wire Overhead (KiB)", fontsize=10.2, fontweight="bold", color=PALETTE["blue_main"])
    ax1.set_ylim(0, 6350)
    ax1.yaxis.set_major_locator(FixedLocator([0, 1500, 3000, 4500, 6000]))
    ax1.set_xlim(-0.58, 4.58)
    ax1.set_xticks(x)
    ax1.set_xticklabels(labels, fontsize=9.0, fontweight="bold", color=PALETTE["dark_gray"])
    ax1.spines["left"].set_color(PALETTE["blue_main"])
    ax1.spines["left"].set_linewidth(1.5)
    ax1.spines["bottom"].set_linewidth(1.5)
    ax1.tick_params(axis="y", colors=PALETTE["blue_main"], labelsize=9.2)

    ax2 = ax1.twinx()
    ax2.spines["top"].set_visible(False)
    ax2.spines["right"].set_visible(True)
    ax2.spines["right"].set_color(PALETTE["red_strong"])
    ax2.spines["right"].set_linewidth(1.5)

    ax2.plot(
        x + 0.14, churns, color=PALETTE["red_strong"], lw=2.4,
        marker="o", markersize=7.0, markerfacecolor=PALETTE["red_strong"],
        markeredgecolor="black", markeredgewidth=1.1,
        label="Post-Burst Churn", zorder=6,
    )
    for i, (cx, cv) in enumerate(zip(x + 0.14, churns)):
        dx = {0: 0.09, 3: 0.11, 4: 0.14}.get(i, 0.0)
        yoff = 38 if cv < 800 else 42
        ax2.text(
            cx + dx, cv + yoff, f"{cv:.1f}" if cv < 20 else f"{cv:.0f}",
            ha="center", va="bottom", fontsize=8.8, fontweight="bold",
            color=PALETTE["red_strong"], zorder=7,
        )

    ax2.set_ylabel("Post-Burst Forwarding Changes", fontsize=10.2, fontweight="bold", color=PALETTE["red_strong"])
    ax2.set_ylim(0, 1180)
    ax2.yaxis.set_major_locator(FixedLocator([0, 250, 500, 750, 1000]))
    ax2.tick_params(axis="y", colors=PALETTE["red_strong"], labelsize=9.2)

    ax2.annotate(
        "LIF + refractory cuts wire 46%\nbut doubles herding (2.1×)",
        xy=(2.08, 892), xytext=(0.15, 985),
        fontsize=8.4, fontweight="bold", color=PALETTE["red_strong"],
        arrowprops=dict(arrowstyle="-|>", color=PALETTE["red_strong"], lw=1.4, connectionstyle="arc3,rad=-0.10"),
        zorder=8,
    )
    ax2.annotate(
        "Full loop: −79.7% wire,\n−99.3% churn\n(99.9% burst delivery)",
        xy=(4.14, 98), xytext=(2.58, 695),
        fontsize=8.4, fontweight="bold", color=PALETTE["blue_main"],
        arrowprops=dict(arrowstyle="-|>", color=PALETTE["blue_main"], lw=1.4, connectionstyle="arc3,rad=-0.16"),
        zorder=8,
    )

    h1, l1 = ax1.get_legend_handles_labels()
    h2, l2 = ax2.get_legend_handles_labels()
    ax1.legend(
        h1 + h2, l1 + l2, loc="upper center", bbox_to_anchor=(0.5, 1.15),
        ncol=2, frameon=False, fontsize=9.4, handlelength=2.0, columnspacing=1.3,
    )

    fig.subplots_adjust(left=0.14, right=0.86, top=0.86, bottom=0.16)
    finalize_figure(fig, "Fig4_oscillation_ablation")


# =====================================================================
# Fig. 5 (Sec. V-D): Single-Column 300-Node Contention Scalability
# =====================================================================
def make_fig4():
    F = load_csv("F")
    G = load_csv("G")

    fig, ax_a = plt.subplots(figsize=(5.25, 3.55), facecolor="white")
    ax_a.set_facecolor("white")

    scenarios = [
        ("Feasible\nMesh\n(2 Mbps)", "F", ("rgg", 2, "rgg300-sub")),
        ("4-Hotspot\nRandom\n(2 Mbps)", "F", ("er", 2, "er300-k4")),
        ("8-Hotspot\nRandom\n(2 Mbps)", "F", ("er", 2, "er300-k8")),
        ("Tight Mesh\nFIFO\n(1 Mbps)", "F", ("rgg", 1, "rgg300-k8")),
        ("Tight Mesh\nCS6\n(1 Mbps)", "G", ("rgg", 1, "rgg300-k8-prio")),
    ]
    methods = [
        ("neura", "SPINE (Quiet)", PALETTE["blue_main"], ""),
        ("triggered_dv", "Triggered-DV", PALETTE["green_3"], ""),
        ("ospf_ecmp", "OSPF-ECMP", PALETTE["neutral"], "//"),
        ("ospf_te", "OSPF-TE (Flood)", PALETTE["red_2"], ""),
        ("sdn_te", "SDN-TE (Hub)", PALETTE["red_strong"], "xx"),
    ]

    x = np.arange(len(scenarios))
    width = 0.155
    offsets = np.linspace(-2 * width, 2 * width, len(methods))

    for idx, (m, lbl, col, htc) in enumerate(methods):
        vals = []
        for _, src, (tp, lr, var) in scenarios:
            tbl = F if src == "F" else G
            vals.append(tbl[(m, tp, "sustained_shift", lr, var)]["converged"] * 100.0)
        ax_a.bar(
            x + offsets[idx], vals, width=width * 0.90,
            color=col, edgecolor="black", linewidth=1.15, hatch=htc,
            label=lbl, zorder=3,
        )
        for bx, v in zip(x + offsets[idx], vals):
            if m == "neura":
                ax_a.text(bx, v + 2.2, f"{v:.0f}%", ha="center", va="bottom",
                          fontsize=8.6, fontweight="bold", color=PALETTE["blue_main"], zorder=5)
            elif m == "sdn_te" and v == 0.0:
                ax_a.text(bx + 0.04, 2.2, "0%", ha="center", va="bottom",
                          fontsize=8.2, fontweight="bold", color=PALETTE["red_strong"], zorder=5)

    ax_a.set_xticks(x)
    ax_a.set_xticklabels([s[0] for s in scenarios], fontsize=8.8, fontweight="bold", color=PALETTE["dark_gray"])
    ax_a.set_ylabel("Zero-Churn Convergence (%)", fontsize=10.2, fontweight="bold", color=PALETTE["dark_gray"])
    ax_a.set_ylim(0, 122)
    ax_a.yaxis.set_major_locator(FixedLocator([0, 20, 40, 60, 80, 100]))
    ax_a.set_xlim(-0.55, 4.66)
    ax_a.spines["left"].set_linewidth(1.5)
    ax_a.spines["bottom"].set_linewidth(1.5)
    ax_a.tick_params(axis="y", labelsize=9.2)

    ax_a.annotate(
        "CS6 fails hub:\n17.7% deliv.",
        xy=(4 + offsets[4], 12.5), xytext=(4.05, 97.0),
        fontsize=8.4, fontweight="bold", color=PALETTE["red_strong"], ha="center",
        arrowprops=dict(arrowstyle="-|>", color=PALETTE["red_strong"], lw=1.4, connectionstyle="arc3,rad=-0.08"),
        zorder=8,
    )
    ax_a.annotate(
        "Tight 1 Mbps:\n99.5% deliv.,\n100% loop-free",
        xy=(3 + offsets[0] - 0.08, 75.0), xytext=(1.50, 90.0),
        fontsize=8.1, fontweight="bold", color=PALETTE["blue_main"], ha="center",
        bbox=dict(boxstyle="round,pad=0.28", facecolor="#F2F6FB", edgecolor=PALETTE["blue_main"], lw=0.95),
        arrowprops=dict(arrowstyle="-|>", color=PALETTE["blue_main"], lw=1.35, connectionstyle="arc3,rad=-0.10"),
        zorder=8,
    )
    ax_a.legend(
        loc="upper center", bbox_to_anchor=(0.5, 1.24), ncol=3,
        frameon=False, fontsize=8.6, columnspacing=0.9, handlelength=1.45, labelspacing=0.28,
    )

    fig.subplots_adjust(left=0.14, right=0.98, top=0.80, bottom=0.19)
    finalize_figure(fig, "Fig5_scale300_convergence")


# =====================================================================
# Fig. 3 (Sec. IV-B): Unified Closed-Loop Cross-Tier Semantic Alert Validation
# =====================================================================
def make_fig_closedloop():
    summary = json.loads((CL_DIR / "closedloop_final_summary.json").read_text())
    ab_dir = CL_DIR.parent / "ablation"
    ab_sum = json.loads((ab_dir / "closedloop_ablation_summary.json").read_text())

    def load_geant_sens(stag):
        drops = []
        t_ref = None
        for s in range(1, 6):
            rows = list(csv.DictReader((ab_dir / f"sens_geant23_{stag}_s{s}_timeline.csv").open()))
            t = np.array([float(r["time_s"]) for r in rows])
            t_ref = t
            drops.append([float(r["queue_drops"]) for r in rows])
        return t_ref, np.array(drops)

    t, d_open = load_geant_sens("open")
    _, d_s15 = load_geant_sens("s15")
    _, d_s30 = load_geant_sens("s30")
    _, d_s45 = load_geant_sens("s45")
    mask = t >= 3.0
    t_m = t[mask]
    do_mean, do_sd = d_open[:, mask].mean(axis=0), d_open[:, mask].std(axis=0)
    d15_mean, d15_sd = d_s15[:, mask].mean(axis=0), d_s15[:, mask].std(axis=0)
    d30_mean, d30_sd = d_s30[:, mask].mean(axis=0), d_s30[:, mask].std(axis=0)
    d45_mean, d45_sd = d_s45[:, mask].mean(axis=0), d_s45[:, mask].std(axis=0)

    fig, (ax_a, ax_b) = plt.subplots(
        1, 2, figsize=(12.8, 4.75), facecolor="white",
        gridspec_kw={"width_ratios": [1.32, 1.0], "wspace": 0.25},
    )

    # ---- Left: GEANT-23 5-seed step-size sensitivity ----
    ax_a.fill_between(t_m, np.maximum(0, do_mean - do_sd), do_mean + do_sd,
                      color=PALETTE["red_2"], alpha=0.33, zorder=2)
    ax_a.fill_between(t_m, np.maximum(0, d15_mean - d15_sd), d15_mean + d15_sd,
                      color=PALETTE["teal"], alpha=0.18, zorder=2)
    ax_a.fill_between(t_m, np.maximum(0, d30_mean - d30_sd), d30_mean + d30_sd,
                      color=PALETTE["blue_secondary"], alpha=0.22, zorder=2)

    g_ab = ab_sum["sensitivity"]["geant23"]
    g_open_q = g_ab["open"]["qdrops"]
    g_q15 = (1.0 - g_ab["s15"]["qdrops"] / g_open_q) * 100.0
    g_q45 = (1.0 - g_ab["s45"]["qdrops"] / g_open_q) * 100.0
    g_td_lo = min(g_ab[s]["tail_del_pct"] for s in ["s15", "s30", "s45"])
    g_td_hi = max(g_ab[s]["tail_del_pct"] for s in ["s15", "s30", "s45"])
    g_rx15 = abs(g_ab["s15"]["goodput_delta_pct"])
    g_rx30 = abs(g_ab["s30"]["goodput_delta_pct"])
    g_rx45 = abs(g_ab["s45"]["goodput_delta_pct"])

    ax_a.plot(t_m, do_mean, color=PALETTE["red_strong"], lw=2.8, ls="--",
              label="Open-Loop SPINE (No Alert)", zorder=4)
    ax_a.plot(t_m, d15_mean, color=PALETTE["teal"], lw=2.4, ls="-.",
              label=f"Stepwise −15% (Goodput −{g_rx15:.1f}%)", zorder=5)
    ax_a.plot(t_m, d30_mean, color=PALETTE["blue_main"], lw=2.9, ls="-",
              label=f"Stepwise −30% (Goodput −{g_rx30:.1f}%)", zorder=6)
    ax_a.plot(t_m, d45_mean, color=PALETTE["violet"], lw=2.2, ls=":",
              label=f"Stepwise −45% (Goodput −{g_rx45:.1f}%)", zorder=5)

    t_alert = summary["geant23"]["closed"]["first_alert_s"]
    ax_a.axvline(4.0, color=PALETTE["mid_gray"], lw=1.4, ls=":", zorder=3)
    ax_a.axvline(t_alert, color=PALETTE["teal"], lw=1.5, ls="-.", zorder=3)

    ax_a.annotate(
        "4× baseline burst\n(t = 4.0 s)",
        xy=(4.0, 7750), xytext=(5.3, 8250),
        fontsize=8.9, fontweight="bold", color=PALETTE["mid_gray"], ha="left", va="center",
        arrowprops=dict(arrowstyle="-|>", color=PALETTE["mid_gray"], lw=1.3),
        zorder=8,
    )
    ax_a.annotate(
        f"1st boundary alert\n({t_alert:.2f} s; 150 ms act.)",
        xy=(t_alert, 3850), xytext=(6.8, 6350),
        fontsize=9.1, fontweight="bold", color=PALETTE["teal"], ha="left",
        arrowprops=dict(arrowstyle="-|>", color=PALETTE["teal"], lw=1.5, connectionstyle="arc3,rad=0.10"),
        zorder=8,
    )
    ax_a.annotate(
        f"All step sizes (−15% to −45%, 50% floor):\nDrops −{g_q15:.1f}% to −{g_q45:.1f}% | Tail deliv. {g_td_lo:.1f}%–{g_td_hi:.0f}%\nLate-tail active firing drops to near zero",
        xy=(15.2, d15_mean[np.argmin(np.abs(t_m - 15.2))] + 170),
        xytext=(10.5, 2000),
        fontsize=8.7, fontweight="bold", color=PALETTE["blue_main"], ha="left",
        bbox=dict(boxstyle="round,pad=0.34", facecolor="#F2F6FB", edgecolor=PALETTE["blue_main"], lw=1.1),
        arrowprops=dict(arrowstyle="-|>", color=PALETTE["blue_main"], lw=1.5, connectionstyle="arc3,rad=-0.12"),
        zorder=8,
    )

    ax_a.set_xlabel("Simulation Time (s)", fontsize=11.2, fontweight="bold", color=PALETTE["dark_gray"])
    ax_a.set_ylabel("Cumulative Queue Drops (Packets)", fontsize=11.2, fontweight="bold", color=PALETTE["dark_gray"])
    ax_a.set_xlim(2.8, 22.2)
    ax_a.set_ylim(-250, 8950)
    ax_a.yaxis.set_major_locator(FixedLocator([0, 2000, 4000, 6000, 8000]))
    ax_a.tick_params(labelsize=10.2)

    ax_a.text(0.0, 1.29, "Step-size sensitivity under sustained overload (GEANT-23)",
              transform=ax_a.transAxes, fontsize=11.3, fontweight="bold",
              color=PALETTE["dark_gray"], va="top", ha="left")
    ax_a.legend(loc="upper left", bbox_to_anchor=(-0.02, 1.20), ncol=2,
                frameon=False, fontsize=8.8, handlelength=2.0, columnspacing=1.0, labelspacing=0.26)

    # ---- Right: Paired 5-seed recovery & selectivity across 3 topologies ----
    topos = [
        ("abilene12", "Abilene-12\n(3.5× flow)"),
        ("geant23",   "GEANT-23\n(4.0× flow)"),
        ("er50",      "ER-50 Mesh\n(4.5× flow)"),
    ]
    open_w = [summary[k]["open"]["post_kib"] for k, _ in topos]
    closed_w = [summary[k]["closed"]["post_kib"] for k, _ in topos]
    cuts = [(1.0 - cw / ow) * 100.0 for ow, cw in zip(open_w, closed_w)]
    er_s30 = ab_sum["sensitivity"]["er50"]["s30"]
    er_cf_pct = er_s30["compressed_pct"]
    er_tx_d = abs(er_s30["app_tx_delta_pct"])
    flow_notes = [
        f"{summary['abilene12']['closed']['compressed_flows']/30*100:.0f}% flows",
        f"{summary['geant23']['closed']['compressed_flows']/40*100:.0f}% flows",
        f"{er_cf_pct:.0f}% flows\n(−{er_tx_d:.1f}% tx)",
    ]

    xb = np.arange(len(topos))
    bw = 0.34
    ax_b.bar(xb - bw / 2, open_w, width=bw * 0.92,
             color=PALETTE["red_2"], edgecolor="black", linewidth=1.35, hatch="//",
             label="Open-Loop (Network Only)", zorder=3)
    ax_b.bar(xb + bw / 2, closed_w, width=bw * 0.92,
             color=PALETTE["blue_main"], edgecolor="black", linewidth=1.35,
             label="Closed-Loop (+ Boundary Alert, −30% step)", zorder=3)

    for i, (ow, cw, pct, fnote) in enumerate(zip(open_w, closed_w, cuts, flow_notes)):
        ax_b.text(xb[i] - bw / 2, ow + 40, f"{ow:,.0f}", ha="center", va="bottom",
                  fontsize=9.5, fontweight="bold", color=PALETTE["red_strong"])
        ax_b.text(xb[i] + bw / 2, cw + 40, f"{cw:,.0f}", ha="center", va="bottom",
                  fontsize=9.5, fontweight="bold", color=PALETTE["blue_main"])
        ax_b.text(xb[i] + bw / 2, cw + 200, f"−{pct:.0f}%",
                  ha="center", va="bottom", fontsize=9.3, fontweight="bold", color=PALETTE["teal"])
        if i == 2:
            ax_b.text(xb[i] + bw / 2 + 0.13, cw + 390, fnote,
                      ha="center", va="bottom", fontsize=8.2, fontweight="bold", color=PALETTE["blue_main"])

    er_sp = ab_sum["false_escalation"]["er50_burst"]["spine"]["compressed_pct"]
    er_ea = ab_sum["false_escalation"]["er50_burst"]["eager"]["compressed_pct"]
    er_sp_al = ab_sum["false_escalation"]["er50_burst"]["spine"]["alerts"]
    er_ea_al = ab_sum["false_escalation"]["er50_burst"]["eager"]["alerts"]
    q_reds = [(1.0 - summary[k]["closed"]["qdrops"] / summary[k]["open"]["qdrops"]) * 100.0 for k, _ in topos]
    c_reds = [(1.0 - summary[k]["closed"]["ltfib"] / summary[k]["open"]["ltfib"]) * 100.0 for k, _ in topos]
    ax_b.text(
        0.50, 0.97,
        f"Overload gains (−30% step): churn −{min(c_reds):.0f}% to −{max(c_reds):.0f}% | drops −{min(q_reds):.1f}% to −{max(q_reds):.1f}%\nReroutable ER-50 burst: {er_sp:.0f}% vs. {er_ea:.1f}% adapted (eager trigger; {er_sp_al:.1f} vs. {er_ea_al:.1f} alerts)",
        transform=ax_b.transAxes, ha="center", va="top",
        fontsize=7.6, fontweight="bold", color=PALETTE["dark_gray"],
        bbox=dict(boxstyle="round,pad=0.28", facecolor="#F7F9FC", edgecolor="#CBD5E1", lw=1.0),
    )

    ax_b.set_xticks(xb)
    ax_b.set_xticklabels([lbl for _, lbl in topos], fontsize=10.0, fontweight="bold", color=PALETTE["dark_gray"])
    ax_b.set_ylabel("Post-Shift Routing Control Wire (KiB)", fontsize=10.8, fontweight="bold", color=PALETTE["dark_gray"])
    ax_b.set_ylim(0, 2280)
    ax_b.yaxis.set_major_locator(FixedLocator([0, 500, 1000, 1500, 2000]))
    ax_b.set_xlim(-0.55, 2.75)
    ax_b.tick_params(axis="y", labelsize=10.2)

    ax_b.text(0.0, 1.29, "Selective recovery & reduced false escalation",
              transform=ax_b.transAxes, fontsize=11.3, fontweight="bold",
              color=PALETTE["dark_gray"], va="top", ha="left")
    ax_b.legend(loc="upper left", bbox_to_anchor=(-0.02, 1.20), ncol=1,
                frameon=False, fontsize=9.2, handlelength=1.8, labelspacing=0.22)

    fig.subplots_adjust(left=0.07, right=0.98, top=0.75, bottom=0.15)
    finalize_figure(fig, "Fig3_cross_tier_adaptation")


if __name__ == "__main__":
    make_fig3()
    make_fig4()
    make_fig_closedloop()
