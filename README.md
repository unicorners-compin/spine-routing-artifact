# SPINE Reproduction Artifact

Packet-level `ns-3.43` simulation source code, audited experiment outputs, and figure-reproduction scripts for:

> **An Agentic Data Plane for Intellicise 6G Networks: From Local Autonomy to Cross-Tier Coordination**
> Tao Zhang, Zhiyuan Ren, Haowei Wang, and Wenchi Cheng

*(Note: Inside the C++ engine and CSV schema, the method identifier `neura` / `neura_v2` denotes **SPINE**.)*

## Repository Structure

- `sim_closedloop/src/`: Packet-level `ns-3.43` C++ implementation of SPINE, OSPF-TE, OSPF-ECMP, Triggered-DV, and in-band SDN-TE, including pure-local 500 ms active-flow observation, destination-level cross-tier alert aggregation, single-link persistence timer comparison, and hop-delta switching diagnostics.
- `sim_closedloop/results/`: Paired 5-seed cross-tier overload/burst runs (`final/`, `ablation/`) and 10-seed / 5-seed mechanistic diagnostic runs (`diagnostics/deep_dive/`).
- `sim_tlv/`: 300-node MTU TLV aggregation `ns-3.43` campaign source and parity reference outputs.
- `results/v2/`: Audited multi-seed summary CSV tables (`suite_A.csv` through `suite_G.csv`) across 12 to 300 nodes.
- `scripts/verify_claims.py`: Automated verification of all headline numerical claims in the article.
- `scripts/generate_figures.py`: Rebuilds the data figures (`figures/Fig3_cross_tier_adaptation.pdf`, `figures/Fig4_oscillation_ablation.pdf`, and `figures/Fig5_scale300_convergence.pdf`).

## Quick Verification and Figure Generation

```bash
python3 -m pip install -r requirements.txt
python3 scripts/verify_claims.py
python3 scripts/generate_figures.py
```

## Building the Packet-Level `ns-3.43` Simulator from Source

With a built `ns-3.43` tree (providing `core`, `network`, `internet`, `point-to-point`, `applications`, `flow-monitor`, `energy`, and `traffic-control` modules):

```bash
NS3_ROOT=/path/to/ns-3.43 ./sim_closedloop/src/build.sh
ctest --test-dir sim_closedloop/build --output-on-failure
python3 sim_closedloop/run_closedloop_final.py
python3 sim_closedloop/run_closedloop_ablation.py
```
