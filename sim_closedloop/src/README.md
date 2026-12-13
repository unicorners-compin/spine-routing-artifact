# NEURA v2 ns-3.43 suite

Build from the repository root:

```bash
NS3_ROOT=/opt/ns-3.43 ./sim_closedloop/src/build.sh
ulimit -v 4194304 && timeout 30s build/v2/neura_v2_tests
```

CMake uses the existing build tree's headers and libraries directly, replacing the
exported `/usr/local/include` and `/usr/local/lib` locations with
`$NS3_ROOT/build/include` and `$NS3_ROOT/build/lib`. Both targets use C++20,
`-O2 -Wall -Wextra -Werror`, with a build-tree library RPATH. No ns-3 patch,
dependency installation, global routing helper, or v1 source is needed.
`BUILD_JOBS` defaults to 2. `--PrintHelp` lists all simulator options.

The host validation command above runs only the small unit fixtures (including
10-node simulator subprocesses for repeatability). Run smoke/pilot/matrix suites
only inside the reviewed, hard-capped Docker container. No ER(50)/ER(100)
simulator invocation or suite execution is part of host validation.

## Modules and capability boundary

- `wire.{h,cc}`: exact big-endian PV/LSA/SDN byte encoders and checked decoders.
  Sizes exclude Ethernet/PPP framing and include 28 bytes for IPv4/UDP in metrics.
  Reserved, flags and checksum fields round-trip; the LSA checksum is an opaque
  field (default zero), not an additional reliability mechanism.
- `topology.{h,cc}`: deterministic connected ER/RGG rejection sampling, BA
  preferential attachment, fixed backbones, grid, Brandes betweenness, closeness,
  and alternative-path diagnostics. Only setup and the offline observer use it.
- `engines.h`, `*_engine.cc`: engines receive `IRouter` capabilities: local
  incident-link samples, local stress, timer scheduling, FIB writes and serialized
  UDP sends. They receive no topology, node container, device or remote FIB.
  `spf.h` accepts only each engine's learned LSA/telemetry database.
- `routing_protocol.{h,cc}`: one forwarding implementation for all five methods.
  Control reception binds the wildcard address; a separate canonically bound
  sending socket makes ns-3's IPv4 route lookup see the actual UDP header. Direct
  neighbor destinations bypass the FIB; canonical destinations use flow-stable
  5-tuple ECMP. SDN's management table is separate from its data FIB.
- `sim_runner.{h,cc}`: construction, workload generation, fault injection and
  offline observation. `neura_v2_sim.cc` is the command-line entrypoint.
- `neura_v2_tests.cc`: nine deterministic acceptance tests, including actual
  simulator subprocess repeatability and physical-link congestion assertions.

By default (`ctrlDscp=0`), each directed device uses a single shared DropTail
packet FIFO (P2P helper flow control disabled and root qdisc removed). When
`ctrlDscp>0` (e.g., `48` for DSCP CS6), a two-band strict `PrioQueueDisc` with
40-packet `FifoQueueDisc` bands isolates control traffic in band 0 from data
traffic in band 1. All protocols sample every `sampleMs` (default 50 ms).

NEURA has no periodic route refresh. Received paths include the advertising node,
end at the destination, and may have at most 16 IDs on the wire. A received path
with 16 IDs, a local-node occurrence, invalid ID or repeated ID is ineligible for
extension. Invalid-incumbent eviction bypasses the NEURA guard. Path changes and withdrawals bypass the metric threshold, including changes with
an unchanged first hop, but obey per-destination trailing-edge pacing:
`coalesceMs=10.0` ms. If the last broadcast is old enough, advertise immediately;
otherwise retain the latest accepted state and schedule one flush at the deadline.
Metric-only updates require accumulator threshold and refractory eligibility.
`TickCandidate` returns a boolean trigger and resets its accumulator to zero.
NEURA advertises `Q_neighbor - local_link_cost - w_p * local_stress` upstream;
Triggered-DV sets `w_p=0`. HELLO replies contain locally learned routes and are
unicast only to the requester, deduplicated per neighbor for 500 ms. A restored
link sends one HELLO to that neighbor. Discovery replies do not reset broadcast
pacing or clear a pending update to other neighbors. DV shares these checks, with delta/MRAI/RFD/hold-down/hysteresis policy; MRAI expiry is a precise
simulator event; bootstrap observes the common coalescing floor, and steady-state
DV uses the larger of `coalesceMs` and `mraiMs`. OSPF variants share one LSDB, reliable ACK/retransmit flooding,
MinLSArrival, LSA pacing/refresh and timed exponential SPF throttling implementation.
Only SPF next-hop installation differs between OSPF-TE and OSPF-ECMP.

SDN bootstrap installs only management routes. Offline loop-free alternates obey
`distance(n,d) < distance(n,u) + distance(u,d)` and are ordered by hop distance.
A locally failed primary can use these precomputed backups. No graph is passed
to the controller: its database starts empty and is populated only by UDP
telemetry reception, including its own loopback telemetry. Data forwarding entries
are installed only on received FLOW_MODs. Arbitrary failures without a usable
management alternate can still isolate the controller; this is not repaired with
oracle topology access. UDP telemetry/FLOW_MOD loss is real, and stale controller
state or lost changed-entry updates can reduce reachability under congestion.
The reported final reachability is measured, never forced to one.

## Topology provenance

Abilene is the 12-node/15-edge SNDlib backbone. Node order is ATLAM5, ATLAng,
CHINng, DNVRng, HSTNng, IPLSng, KSCYng, LOSAng, NYCMng, SNVAng, STTLng, WASHng.
The edge fixture is independently shown in Figure 3 of
[Optimizing Gradual SDN Upgrades in ISP Networks](https://people.csail.mit.edu/gsmaragd/publications/ToN-SDN-upgrade/ToN-SDN-upgrade.pdf).

GEANT is the 23-node/37-edge research fixture from the authors of DRL-OR-S:
[Topology.txt](https://github.com/netlab-lcy/DRL-OR-S/blob/main/topology/GEA/Topology.txt),
Git blob `60f470e416cb6a77c9cc40780d3046b7e8e8f1f3`. Original IDs 1–23 are shifted
by minus one; original edge order is retained. Rates and propagation delays come
from the CLI, as required by the redesign spec. It is distinct from SNDlib's
22-node GEANT and Topology Zoo's larger GEANT variants. Grid36 is a non-wrapping
6-by-6 mesh, giving the specified 60 edges rather than the 72 edges of a torus.

## Metric definitions

- Wire bytes and control packets are counted at `PhyTxBegin` on every outgoing
  physical link, after decoding real PPP/IPv4/UDP bytes. Queued-but-dropped packets
  are not counted as transmitted. A three-hop SDN datagram contributes three
  transmissions. Local controller loopback packets contribute no link bytes.
- `pre_shock_*` uses exactly `[2,3)` seconds. Burst intervals are half-open;
  repeated shocks use `[3,5)`, `[7,9)`, `[11,13)`. Gray/controller degradation uses
  `[3,7)`; permanent link failure has no recovery tail within the run.
- Blast radius uses initial offline shortest-hop distance from the hotspot to the
  transmitting node; it includes all control transmissions. This distance is
  never supplied to routing engines.
- A FIB rewrite is a change of the complete outgoing-interface set for one local
  destination. CPU operations count sampling, packet processing, candidate work,
  FIB writes, and Dijkstra heap pushes/pops and relaxations. CPU microseconds use
  the explicit deterministic model `cpu_ops / cpuOpsPerUs` (default 100).
  Physical control energy is the sum of:
  - TX: `txPowerW * (8 * wire_bytes / live_bps) * 1e3` mJ at `PhyTxBegin`;
  - RX: `rxPowerW * (8 * wire_bytes / live_bps) * 1e3` mJ at `PhyRxEnd`;
  - CPU: `cpuPowerW * (cpu_time_us * 1e-6) * 1e3` mJ.
  Defaults are 1.5 W TX, 1.0 W RX and 2.0 W CPU, all CLI-configurable.
  Each physical callback queries its own device's current `DataRate`, including
  gray-failure rate changes. RX energy includes transit receptions; wire-control
  totals still count TX only. PPP framing is excluded consistently (28 B IPv4/UDP
  plus serialized payload). Local loopback has no transceiver energy. CPU is a
  deterministic operation model; idle hardware power is not charged. Component
  metrics are `total_energy_tx_mj`, `total_energy_rx_mj`, and
  `total_energy_cpu_mj`; their sum is `total_energy_ctrl_mj`.
- Delivery ratios are delivered application bytes divided by accepted application
  send bytes, classified by send time. Empty windows have ratio 1. Delay includes
  UDP transit time and TCP socket buffering/retransmission time, measured from
  accepted application writes. Mean/p95 use delivered UDP packets or TCP stream
  chunks. No-data delay is zero. TCP uses TcpCubic, 1400-byte MSS and paced finite
  streams plus competing UDP traffic. FCT averages completed streams only;
  `tcp_incomplete_flows` reports censoring. Retransmissions and CWND reductions are
  observed from TCP socket traces. Goodput excludes ACKs and UDP background.
- Offline loop/reachability probes run every 100 ms and inspect all ECMP branches.
  A pair is reachable only if all installed forwarding choices reach its
  destination without a down interface or cycle. TTL drops come from IPv4's drop
  trace. `convergence_time_ms` is the last post-disturbance FIB rewrite or bad
  reachability/loop sample relative to `warmupSec`; a nonconverged run must be
  interpreted alongside final reachability/loop metrics.
- Alternative-path slack is the shortest path avoiding the incumbent first edge
  minus baseline shortest-path length, grouped by the source's initial distance
  from the hotspot (1, 2, 3+). Missing alternatives are omitted; empty groups are
  zero. The specification provides no further Theorem 3 formula, so this explicit
  unit-cost diagnostic definition is used only offline.
- CSV rows are cumulative snapshots at 0.0, 0.1, … seconds; interval changes can be
  obtained by differencing. JSON excludes packet UIDs; wall time is the sole
  nondeterministic metric.

## Streaming accounting and circuit breaker

Control bytes/packets, pre-shock and burst totals, four blast-radius buckets,
FIB total/burst/tail counts, latest FIB rewrite time, physical data TX bytes and
energy are accumulated directly in the device/FIB callbacks. These accounting
counters use O(1) memory per node, independent of packet/event count. CSV snapshots
and final summaries read the counters; they do not replay event histories.
`data_tx_bytes` counts non-control IP bytes at each physical transmission (including
forwarding and TCP ACKs). `application_tx_bytes` separately counts accepted
application payload; delivery ratios continue to use application bytes.

Setup supplies a private `ObserverMetadata` value to each routing protocol:
only its hop bucket, pre-shock/burst/tail windows and the one-second load-selection
window preceding link failure. No observer metadata is exposed by `IRouter` or
`IRoutingEngine`. Per-interface streaming load counters preserve selection of the
most-loaded non-bridge hotspot edge without retaining transmission histories.
Completed deferred-event handles are removed rather than accumulated.

`RunOptions::recordEvents` defaults to false and is not a simulator CLI option.
The `tx`, `attempts`, `rx` and `fib` vectors are filled only in
`TestOspfEcmpZeroExtraControl` and `TestInBandMultiHopWireAccounting`. The recording
option changes neither summary values nor timelines. The O(1) claim applies to
these routing counters, not topology/route state or the existing application
transport and exact delay-sample bookkeeping.

A shared per-run counter counts all physical control transmissions, including
forwarding, across nodes. `--maxControlPackets=500000` is the default; zero disables
the cap. Transmission 500001 stops the simulator and throws
`circuit breaker: maxControlPackets exceeded`. The executable reports the error
and exits nonzero without writing a successful summary. The budget is reset for
each run, and exception unwinding destroys the ns-3 simulator state.

## Container suite tools

Run from the repository root inside the hard-capped container, after diff review:

```bash
python3 scripts/v2/run_ns3_v2_suite.py --suite smoke
python3 scripts/v2/audit_v2_results.py --suite smoke
python3 scripts/v2/plot_v2_figures.py
```

The runner accepts `--suite {smoke,pilot,A,B,C,D,E,all}`, `--workers` (18),
`--binary` (`build/v2/neura_v2_sim`), `--outDir` (`results/v2`) and `--force`.
Every simulator child receives a 4 GiB `RLIMIT_AS` and a 60 s timeout (120 s for
100 or more nodes). Fresh worker processes measure each simulator's own
`peak_rss_kb` using `RUSAGE_CHILDREN`; `manifest.json` is updated atomically after
each completion. Timeouts and nonzero exits are recorded as failures. A directory
lock prevents concurrent orchestrators from racing. No new dependencies are
needed for running/auditing; plotting requires Matplotlib.

Run IDs hash complete suite parameter sets. Valid finite JSON with matching
parameters, schema and simulator binary hash is reused; `--force` replaces it.
The manifest retains suite memberships, commands, status, limits, peak RSS and
binary hashes. Outputs live under `runs/<id>.json` and `logs/<id>.log`.
Identical configurations shared by suites run once. Pilot Pareto points use seed
1 and three spread parameter pairs per method (for two-value axes the middle
point uses the lower value).

| Suite | Configurations including seed | Purpose |
|---|---:|---|
| smoke | 10 | Abilene + ER(50), all methods |
| pilot | 80 memberships / 77 unique runs | ER(50) rate/scenario/seed checks, 15 Pareto memberships, ER(100) |
| A | 390 | Exact per-method Pareto grids |
| B | 400 | Four rates, hotspot and repeated |
| C | 300 | Six topologies/scales |
| D | 500 | Five disturbances/transports, two topologies |
| E | 100 | Five cumulative mechanism stages, two scenarios |

`all` includes smoke and pilot plus A–E (1580 unique parameter sets). Audit
regenerates the expected plan independently of the manifest, rejects missing or
non-finite/malformed summaries and mixed binary versions, and requires final loop
ratio 0 and reachability 1. It exits nonzero on any failure, writes detailed
`audit_<suite>.json`, `suite_<suite>.csv`, and `summary_tables.md`. CSVs contain
means and two-sided 95% Student t intervals across seeds, grouped by exact
non-seed configuration. Single-seed intervals are blank. Partial suites remain
explicitly marked as failing; no results are fabricated or silently omitted.

Plotting consumes available audited CSVs and produces `figures/pareto_frontier.pdf`,
`bandwidth_tightening.pdf`, `blast_radius_slack.pdf`, `disturbance_tcp.pdf`, and
`ablation.pdf` when their corresponding A–E data exist. Pareto envelopes minimize
control bytes and maximize delivery. Blast-radius plots show topology-specific
points against the offline alternative-path diagnostic, not a causal theorem
validation. Figures from incomplete/failing audits are visibly labeled.

## Validation scope

Acceptance tests use small deterministic graphs only. They verify serialization,
all-method idle quiescence, final failure recovery, NEURA eviction/notification,
ECMP path usage with identical OSPF control totals, real multi-hop control bytes,
FIFO drops/queueing delay, and two identical simulator subprocess outputs.
Additional regressions cover HELLO unicast/deduplication, latest-state coalescing,
upstream stress, threshold gating, exact streaming/event-sum equality in nonempty
pre/burst/tail windows, TX/RX/CPU energy formulas, 1-vs-10 Mbps scaling, live rate
changes, and the CLI-configured aggregate circuit breaker with cleanup.
Passing these tests does not establish performance or universal convergence over
all topologies, loads and multiple failures. No large simulation sweep is part of
this implementation task.
