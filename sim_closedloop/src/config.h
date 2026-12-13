#pragma once
#include <cstdint>
#include <string>
namespace neura {
struct Config {
  std::string method = "neura", topology = "er", scenario = "hotspot",
              summaryJson, timelineCsv;
  uint32_t nodes = 50, seed = 1, numFlows = 30, queuePackets = 40, baM = 3,
           ctrlDscp = 0;
  double erP = 0.12, rggRadius = 0.26, linkRateMbps = 5, linkDelayMs = 2,
         kappa = 4, c0 = 1;
  double simSeconds = 14, warmupSec = 3, sampleMs = 50, burstMult = 3,
         hotspotShare = 0.6, baseFlowRateMbps = -1;
  double baseLoadTarget = 0.60;
  int hotspotNode = -1, sdnControllerNode = -1;
  uint32_t numHotspots = 1;
  double shockDurationSec = 2.0, shockStaggerSec = 1.5;
  double bootJitterMs = 0.0;
  bool stopOnBreaker = true;
  double w_p = 1, w_n = 0.5, w_l = 0.5, leak = 0.2, threshold = 1.2,
         refractoryMs = 300, memoryDecay = 0.8, switchGuard = 0.65;
  double deselBoost = 0.2, guardSlope = 0.25, coalesceMs = 10.0;
  bool tlvBatch = false;
  uint32_t tlvMaxPayload = 1472;
  bool enableClosedLoopAlert = false;
  uint32_t alertMode = 0; // 0 = SPINE 3-spike LIF, 1 = continuous queue-hold timer
  double alertHoldMs = 600.0;
  double alertStressThresh = 0.25;
  double alertWindowMs = 1500.0;
  uint32_t alertMinFires = 3;
  double alertCooldownMs = 2000.0;
  double alertDelayMs = 150.0;
  double appCompressScale = 0.70;
  bool disableAccum = false, disableRefractory = false, disableMemory = false,
       disableGuard = false;
  double lsaDeltaThreshold = 0.4, minLsIntervalMs = 300, minLsArrivalMs = 20,
         lsRefreshMs = 60000;
  double spfInitMs = 50, spfHoldMs = 200, spfMaxHoldMs = 800, ecmpSlack = 0.05,
         lsaRetransmitMs = 200;
  double dvDeltaThreshold = 0.25, mraiMs = 300, refreshMs = 60000,
         rfdPenalty = 1, rfdHalfLifeMs = 1500;
  double rfdSuppressThresh = 2, rfdReuseThresh = 0.75, holdDownMs = 500,
         hysteresis = 0.45;
  double sdnDeltaThreshold = 0.4, sdnReportIntervalMs = 200,
         sdnHeartbeatMs = 60000, sdnComputeIntervalMs = 200;
  double sdnRetransmitMs = 200.0;
  // Deterministic virtual CPU/energy model; reported as estimates, not measured
  // hardware energy.
  double cpuOpsPerUs = 100, txPowerW = 1.5, rxPowerW = 1.0, cpuPowerW = 2.0;
  uint64_t maxControlPackets = 500000;
  uint64_t tcpFlowBytes = 250000;
};
} // namespace neura
