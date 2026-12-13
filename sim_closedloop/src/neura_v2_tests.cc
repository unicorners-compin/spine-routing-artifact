#include "sim_runner.h"
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <ns3/simulator.h>
#include <set>
#include <sstream>
#include <stdexcept>
namespace {
using namespace neura;
const std::vector<std::string> methods{"neura", "triggered_dv", "ospf_te",
                                       "ospf_ecmp", "sdn_te"};
void Require(bool value, const std::string &message) {
  if (!value)
    throw std::runtime_error(message);
}
void Near(double a, double b, const std::string &message) {
  Require(std::abs(a - b) < 1e-9, message + " (" + std::to_string(a) +
                                      " != " + std::to_string(b) + ")");
}
Graph Diamond() {
  return {6, {{0, 1}, {0, 2}, {1, 3}, {2, 3}, {3, 4}, {3, 5}, {4, 5}, {1, 2}}};
}
Config Small(const std::string &method) {
  Config c;
  c.method = method;
  c.nodes = 10;
  c.erP = 0.4;
  c.seed = 19;
  c.simSeconds = 4;
  c.numFlows = 0;
  c.burstMult = 1;
  c.sdnControllerNode = 0;
  return c;
}
void Safe(const RunResult &r) {
  Near(r.values.at("final_persistent_loop_ratio"), 0,
       r.config.method + " final loops");
  Near(r.values.at("final_reachability_ratio"), 1,
       r.config.method + " final reachability");
  Near(r.values.at("ttl_loop_drops"), 0, r.config.method + " TTL drops");
}
void TestWireSerializationRoundTrip() {
  for (unsigned len : {1u, 2u, 4u, 6u, 16u}) {
    PvUpdatePacket p;
    p.src_id = 10;
    p.dst_id = 10 + len - 1;
    p.seq = 0xfedcba98;
    p.metric_milli = -7654321;
    p.stress_milli = 654;
    p.flags = 0x91;
    p.reserved = 7;
    for (unsigned i = 0; i < len; ++i)
      p.path.push_back(10 + i);
    auto b = p.Serialize();
    Require(b.size() == 20 + 2 * len, "PV payload size");
    Require(28 + b.size() == 48 + 2 * len, "PV wire size");
    Require(b[0] == 0x4e && b[1] == 0x56 && b[8] == 0xfe && b[11] == 0x98,
            "network byte order");
    Require(PvUpdatePacket::Deserialize(b) == p, "PV fields");
    auto truncated = b;
    truncated.pop_back();
    bool bad = false;
    try {
      PvUpdatePacket::Deserialize(truncated);
    } catch (const std::invalid_argument &) {
      bad = true;
    }
    Require(bad, "PV truncation rejection");
  }
  for (auto type : {PvUpdatePacket::WITHDRAW, PvUpdatePacket::HELLO}) {
    PvUpdatePacket p;
    p.msg_type = type;
    auto b = p.Serialize();
    Require(b.size() == 20 && PvUpdatePacket::Deserialize(b) == p,
            "PV empty control");
  }
  for (unsigned n : {0u, 1u, 6u, 23u}) {
    OspfLsaPacket p;
    p.adv_router = 33;
    p.ls_seq = 0xdeadbeef;
    p.age_ms = 100;
    p.checksum = 0x1234;
    p.reserved = 0xaabbccdd;
    p.flags = 3;
    SdnControlPacket t;
    t.node_id = 45;
    t.seq = 0xf0010002;
    t.flags = 5;
    t.reserved = 0xabcdef12;
    SdnControlPacket f = t;
    f.msg_type = SdnControlPacket::FLOW_MOD;
    for (unsigned i = 0; i < n; ++i) {
      LinkRecord l{uint16_t(i), uint32_t(1234 + i), uint16_t(i % 2)};
      p.links.push_back(l);
      t.links.push_back(l);
      f.flows.push_back({uint16_t(i), uint16_t(i + 1), uint16_t(i % 2)});
    }
    auto b = p.Serialize();
    Require(b.size() + 28 == 48 + 8 * n, "LSA wire size");
    Require(OspfLsaPacket::Deserialize(b) == p, "LSA fields");
    auto tb = t.Serialize(), fb = f.Serialize();
    Require(tb.size() + 28 == 44 + 8 * n && fb.size() + 28 == 44 + 6 * n,
            "SDN wire sizes");
    Require(SdnControlPacket::Deserialize(tb) == t &&
                SdnControlPacket::Deserialize(fb) == f,
            "SDN fields");
    for (auto bytes : {b, tb, fb}) {
      bytes.push_back(0);
      bool bad = false;
      try {
        if (Magic(bytes) == 0x4f53)
          OspfLsaPacket::Deserialize(bytes);
        else
          SdnControlPacket::Deserialize(bytes);
      } catch (const std::invalid_argument &) {
        bad = true;
      }
      Require(bad, "trailing byte rejection");
    }
  }
  for (auto type : {SdnControlPacket::FLOW_ACK,
                    SdnControlPacket::TELEMETRY_ACK}) {
    SdnControlPacket p;
    p.msg_type = type;
    p.node_id = 23;
    p.seq = 0xfedcba98;
    p.flags = 5;
    p.reserved = 0xabcdef12;
    auto bytes = p.Serialize();
    Require(bytes.size() == 16 && SdnControlPacket::Deserialize(bytes) == p,
            "SDN ACK fields and size");
    // ACKs must reject record counts even when the payload is long enough.
    bytes[11] = 1;
    bytes.resize(24);
    bool bad = false;
    try {
      SdnControlPacket::Deserialize(bytes);
    } catch (const std::invalid_argument &) {
      bad = true;
    }
    Require(bad, "SDN ACK rejects nonzero record count");
    for (bool withLinks : {false, true}) {
      auto invalid = p;
      if (withLinks)
        invalid.links.push_back({1, 1000, 1});
      else
        invalid.flows.push_back({2, 1, 1});
      bad = false;
      try {
        invalid.Serialize();
      } catch (const std::invalid_argument &) {
        bad = true;
      }
      Require(bad, "SDN ACK rejects payload on serialization");
    }
  }
  for (auto type : {OspfLsaPacket::HELLO, OspfLsaPacket::LSA_ACK}) {
    OspfLsaPacket p;
    p.msg_type = type;
    Require(p.Serialize().size() == 20 &&
                OspfLsaPacket::Deserialize(p.Serialize()) == p,
            "OSPF ACK/HELLO");
  }
  for (auto name : {"er", "ba", "rgg", "abilene", "geant", "grid36"}) {
    Config c;
    c.topology = name;
    auto a = MakeTopology(c), b = MakeTopology(c);
    Require(a.Connected() && a.edges == b.edges,
            "deterministic connected topology " + c.topology);
    if (c.topology == "abilene")
      Require(a.nodes == 12 && a.edges.size() == 15, "Abilene dimensions");
    if (c.topology == "geant")
      Require(a.nodes == 23 && a.edges.size() == 37, "GEANT dimensions");
    if (c.topology == "grid36")
      Require(a.nodes == 36 && a.edges.size() == 60, "grid dimensions");
  }
}
void TestQuiescenceAndPreShockSilence() {
  for (auto &method : methods) {
    auto c = Small(method);
    auto r = RunSimulation(c);
    Safe(r);
    Near(r.values.at("pre_shock_ctrl_bytes_per_sec"), 0,
         method + " quiescent wire bytes");
    Near(r.values.at("pre_shock_ctrl_packets"), 0,
         method + " quiescent packets");
    std::cout << "  " << method << ": pre-shock 0 B/s, reachability 1\n";
  }
}
struct FakeRouter final : IRouter {
  double time = 0, stress = 0;
  std::vector<LocalLink> links{{1, true, 1, 0}, {2, true, 1, 0}};
  std::map<uint16_t, std::vector<uint16_t>> fib;
  std::vector<Bytes> sent;
  std::vector<uint16_t> peers;
  std::multimap<double, std::function<void()>> deferred;
  void Advance(double until) {
    while (!deferred.empty() && deferred.begin()->first <= until) {
      auto event = deferred.extract(deferred.begin());
      time = event.key();
      event.mapped()();
    }
    time = until;
  }
  uint16_t Self() const override { return 0; }
  uint16_t Size() const override { return 6; }
  double NowMs() const override { return time; }
  const std::vector<LocalLink> &Links() const override { return links; }
  double Stress() const override { return stress; }
  void SetFib(uint16_t d, std::vector<uint16_t> n) override {
    fib[d] = std::move(n);
  }
  void SendNeighbor(uint16_t n, const Bytes &b) override {
    sent.push_back(b);
    peers.push_back(n);
  }
  void SendTo(uint16_t, const Bytes &b) override { sent.push_back(b); }
  void Cpu(uint64_t) override {}
  void Defer(double ms, std::function<void()> fn) override {
    deferred.emplace(time + ms, std::move(fn));
  }
};
void EvictionRules() {
  FakeRouter r;
  Config c;
  c.switchGuard = 100;
  c.threshold = 100;
  auto e = MakeNeura(r, c);
  auto update = [&](uint16_t n, uint32_t seq, int32_t quality,
                    std::vector<uint16_t> path) {
    PvUpdatePacket p;
    p.src_id = n;
    p.dst_id = 5;
    p.seq = seq;
    p.metric_milli = quality;
    p.path = std::move(path);
    e->Receive(n, p.Serialize());
  };
  update(1, 1, -1000, {1, 5});
  update(2, 1, -4000, {2, 4, 5});
  Require(r.fib[5] == std::vector<uint16_t>{1}, "initial best incumbent");
  auto count = r.sent.size();
  update(1, 2, -1000, {1, 0, 5});
  Require(r.fib[5] == std::vector<uint16_t>{2},
          "cycle rejection and guard-bypass eviction");
  r.Advance(c.coalesceMs);
  Require(r.sent.size() > count,
          "switch emits path update at coalescing deadline");
  auto p = PvUpdatePacket::Deserialize(r.sent.back());
  Require(p.path == std::vector<uint16_t>({0, 2, 4, 5}),
          "switched path is advertised");
  count = r.sent.size();
  e->LinkChange(2, false);
  Require(r.fib[5].empty(), "last route eviction");
  r.Advance(2 * c.coalesceMs);
  Require(r.sent.size() > count &&
              PvUpdatePacket::Deserialize(r.sent.back()).msg_type ==
                  PvUpdatePacket::WITHDRAW,
          "mandatory withdrawal");
  FakeRouter stable;
  auto quiet = MakeNeura(stable, Config{});
  PvUpdatePacket initial;
  initial.src_id = 1;
  initial.dst_id = 5;
  initial.seq = 1;
  initial.path = {1, 5};
  initial.metric_milli = -1000;
  quiet->Receive(1, initial.Serialize());
  stable.stress = 0.5;
  for (unsigned i = 0; i < 5; ++i) {
    stable.time += 50;
    quiet->Sample();
  }
  stable.stress = 0;
  for (unsigned i = 0; i < 100; ++i) {
    stable.time += 50;
    quiet->Sample();
  }
  count = stable.sent.size();
  for (unsigned i = 0; i < 100; ++i) {
    stable.time += 50;
    quiet->Sample();
  }
  Require(count == stable.sent.size(),
          "passive memory decay must not trigger advertisements");
}
void TestNoPersistentLoopsAndEviction() {
  EvictionRules();
  for (auto &method : methods) {
    auto c = Small(method);
    c.scenario = "link_failure";
    c.simSeconds = 8;
    c.numFlows = 2;
    c.baseFlowRateMbps = 0.01;
    RunOptions o;
    o.graph = Diamond();
    o.failureTime = 2.5;
    o.failureEdge = {1, 3};
    o.flows = {{0, 4}, {5, 0}};
    auto r = RunSimulation(c, o);
    Safe(r);
    std::cout << "  " << method
              << ": failed 1-3; loops 0, reachability 1, TTL drops 0\n";
  }
}
void CheckStreaming(const RunResult &r, const Graph &g) {
  uint64_t bytes = 0, packets = 0, preBytes = 0, prePackets = 0, burstBytes = 0,
           data = 0, burstFib = 0, tailFib = 0;
  double last = 0;
  std::array<uint64_t, 4> blast{}, blastPackets{};
  auto hops = HopDistances(g, r.config.hotspotNode);
  auto burst = [&](double t) {
    return r.config.scenario == "repeated"
               ? ((t >= 3 && t < 5) || (t >= 7 && t < 9) || (t >= 11 && t < 13))
               : t >= r.config.warmupSec && t < 6;
  };
  for (const auto &t : r.transmissions) {
    if (!t.control) {
      data += t.bytes;
      continue;
    }
    bytes += t.bytes;
    ++packets;
    if (t.time >= 2 && t.time < 3) {
      preBytes += t.bytes;
      ++prePackets;
    }
    if (burst(t.time))
      burstBytes += t.bytes;
    auto h = std::min(3, hops[t.node]);
    blast[h] += t.bytes;
    ++blastPackets[h];
  }
  for (const auto &f : r.rewrites) {
    burstFib += burst(f.time);
    tailFib += f.time >= (r.config.scenario == "repeated" ? 13 : 6);
    last = std::max(last, f.time);
  }
  for (auto [key, value] : std::map<std::string, double>{
           {"total_wire_ctrl_bytes", double(bytes)},
           {"total_ctrl_packets", double(packets)},
           {"pre_shock_ctrl_bytes_per_sec", double(preBytes)},
           {"pre_shock_ctrl_packets", double(prePackets)},
           {"burst_wire_ctrl_bytes", double(burstBytes)},
           {"data_tx_bytes", double(data)},
           {"total_fib_rewrites", double(r.rewrites.size())},
           {"burst_fib_rewrites", double(burstFib)},
           {"tail_fib_rewrites", double(tailFib)},
           {"last_fib_rewrite_time_s", last}})
    Near(r.values.at(key), value, "streaming event sum: " + key);
  Require(blast == r.blastBytes && blastPackets == r.blastPackets,
          "streaming hop buckets");
}
void TestOspfEcmpZeroExtraControl() {
  RunOptions o;
  o.recordEvents = true;
  o.graph = Diamond();
  o.flows = {{0, 4}, {0, 5}, {0, 3}, {0, 4}};
  o.applyScenario = false;
  auto c = Small("ospf_te");
  c.simSeconds = 7;
  c.hotspotNode = 1;
  c.baseFlowRateMbps = 0.015;
  c.numFlows = 4;
  auto single = RunSimulation(c, o);
  c.method = "ospf_ecmp";
  auto multi = RunSimulation(c, o);
  Safe(single);
  Safe(multi);
  CheckStreaming(single, o.graph);
  CheckStreaming(multi, o.graph);
  o.recordEvents = false;
  auto streaming = RunSimulation(c, o);
  Require(streaming.Json(false) == multi.Json(false),
          "recording leaves every summary metric identical");
  Require(streaming.timeline == multi.timeline, "streaming timeline parity");
  Require(streaming.transmissions.empty() &&
              streaming.controlAttempts.empty() &&
              streaming.receptions.empty() && streaming.rewrites.empty(),
          "normal runs retain no events");
  Near(single.values.at("total_wire_ctrl_bytes"),
       multi.values.at("total_wire_ctrl_bytes"), "ECMP adds no control bytes");
  Near(single.values.at("total_ctrl_packets"),
       multi.values.at("total_ctrl_packets"), "ECMP adds no control packets");
  std::set<uint16_t> used;
  for (auto t : multi.transmissions)
    if (t.node == 0 && !t.control && t.time >= 1)
      used.insert(t.peer);
  Require(used.contains(1) && used.contains(2),
          "four real data flows must split over both diamond branches");
}
void TestInBandMultiHopWireAccounting() {
  Graph line{4, {{0, 1}, {1, 2}, {2, 3}}};
  for (auto method : {"sdn_te", "ospf_te"}) {
    auto c = Small(method);
    c.simSeconds = 2;
    c.hotspotNode = 1;
    RunOptions o;
    o.graph = line;
    o.recordEvents = true;
    o.applyScenario = false;
    auto clean = RunSimulation(c, o);
    CheckStreaming(clean, line);
    uint64_t bytes = 0, packets = 0;
    std::map<uint64_t, std::vector<TxEvent>> paths;
    for (auto t : clean.transmissions)
      if (t.control) {
        bytes += t.bytes;
        ++packets;
        paths[t.uid].push_back(t);
        Require(t.bytes >= 44, "wire includes complete headers");
      }
    Near(bytes, clean.values.at("total_wire_ctrl_bytes"),
         "exact physical byte sum");
    Near(packets, clean.values.at("total_ctrl_packets"),
         "exact physical packet sum");
    if (c.method == "sdn_te") {
      bool telemetry = false, flow = false;
      for (auto &[uid, hops] : paths) {
        static_cast<void>(uid);
        std::set<uint16_t> nodes;
        for (auto t : hops)
          nodes.insert(t.node);
        if (nodes.size() >= 3) {
          if (hops[0].type == 1)
            telemetry = true;
          if (hops[0].type == 2)
            flow = true;
        }
      }
      Require(telemetry && flow, "same real SDN datagram must traverse three "
                                 "physical hops in both directions");
    } else {
      bool middle = false;
      for (auto t : clean.transmissions)
        if (t.control && t.node == 1 && t.type == OspfLsaPacket::LSA)
          middle = true;
      Require(middle, "OSPF forwards LSAs on middle router");
    }
    c.linkRateMbps = 0.05;
    c.queuePackets = 2;
    c.baseFlowRateMbps = 2;
    c.numFlows = 2;
    c.simSeconds = 3;
    o.flows = {{3, 0}, {0, 3}};
    o.trafficStart = 0.01;
    // Exercise congestion during bootstrap and a new link-cost event, not a
    // synthetic loss injector.
    c.sdnHeartbeatMs = 200;
    c.lsRefreshMs = 200;
    auto congested = RunSimulation(c, o);
    CheckStreaming(congested, line);
    std::cout << "  congestion " << c.method
              << ": queue_drops=" << congested.values.at("queue_drops")
              << ", ctrl_drops=" << congested.values.at("control_queue_drops")
              << ", data_rx=" << congested.values.at("data_rx_bytes")
              << ", reach=" << congested.values.at("final_reachability_ratio")
              << std::endl;
    Require(congested.values.at("control_queue_drops") > 0,
            "real FIFO congestion drops control packets for " + c.method);
    double maxLatency = 0;
    std::map<uint64_t, double> first;
    for (auto t : congested.controlAttempts)
      if (!first.contains(t.uid) || first[t.uid] > t.time)
        first[t.uid] = t.time;
    for (auto r : congested.receptions)
      if (first.contains(r.uid))
        maxLatency = std::max(maxLatency, r.time - first[r.uid]);
    std::cout << "  max delivered control latency: " << maxLatency * 1000
              << " ms\n";
    Require(maxLatency > 0.02,
            "real congestion delays received control packets for " + c.method);
    // Nonzero events in pre-shock, burst and tail windows exercise every
    // bucket.
    c = Small(method);
    c.hotspotNode = 1;
    c.simSeconds = 7.5;
    c.lsRefreshMs = 500;
    c.spfInitMs = 10;
    c.spfHoldMs = 20;
    c.spfMaxHoldMs = 50;
    c.sdnHeartbeatMs = 500;
    o.graph = Diamond();
    o.flows.clear();
    o.setup = [](SimNetwork &net) {
      for (double t : {2.1, 3.1, 6.1}) {
        ns3::Simulator::Schedule(ns3::Seconds(t), [&net] { net.Fail(1, 3); });
        ns3::Simulator::Schedule(ns3::Seconds(t + 0.5),
                                 [&net] { net.Fail(1, 3, false); });
      }
    };
    auto windows = RunSimulation(c, o);
    CheckStreaming(windows, o.graph);
    for (const char *key : {"pre_shock_ctrl_packets", "burst_wire_ctrl_bytes",
                            "burst_fib_rewrites", "tail_fib_rewrites"})
      Require(windows.values.at(key) > 0,
              std::string("nonempty streaming window: ") + key);
  }
}
void TestTriggeredDvStabilityAndFallback() {
  Config c;
  c.method = "triggered_dv";
  c.topology = "er";
  c.nodes = 50;
  c.erP = 0.12;
  c.seed = 5;
  c.linkRateMbps = 5;
  c.scenario = "repeated";
  c.numFlows = 30;
  c.baseLoadTarget = 0.6;
  c.refreshMs = 60000;
  auto res = RunSimulation(c);
  Safe(res);
  Near(res.values.at("pre_shock_ctrl_bytes_per_sec"), 0.0,
       "triggered_dv pre-shock silence");
  Require(res.values.at("total_wire_ctrl_bytes") < 6000000,
          "triggered_dv avoids self-sustaining post-shock storm");
}
void TestOspfEcmpAbileneNoOscillation() {
  Config c;
  c.method = "ospf_ecmp";
  c.topology = "abilene";
  c.nodes = 12;
  c.seed = 4;
  c.linkRateMbps = 5;
  c.scenario = "hotspot";
  c.numFlows = 30;
  c.baseLoadTarget = 0.6;
  c.lsRefreshMs = 60000;
  c.spfMaxHoldMs = 800;
  auto res = RunSimulation(c);
  Safe(res);
  Near(res.values.at("pre_shock_ctrl_bytes_per_sec"), 0.0,
       "ospf_ecmp abilene pre-shock silence");
  Require(res.values.at("last_fib_rewrite_time_s") < 13.5,
          "ospf_ecmp abilene settles post-shock without Khanna-Zinky cycle");
}
void TestSdnLinkFailureGeant() {
  Config c;
  c.method = "sdn_te";
  c.topology = "geant";
  c.nodes = 23;
  c.seed = 1;
  c.scenario = "link_failure";
  c.numFlows = 30;
  c.baseLoadTarget = 0.6;
  c.sdnHeartbeatMs = 60000;
  c.sdnRetransmitMs = 200;
  auto res = RunSimulation(c);
  Safe(res);
}
void TestSdnReliableDeliveryAndQuiescentCpu() {
  Config c;
  c.method = "sdn_te";
  c.topology = "geant";
  c.nodes = 23;
  c.scenario = "hotspot";
  c.numFlows = 30;
  c.baseLoadTarget = 0.6;
  c.sdnHeartbeatMs = 60000;
  c.sdnRetransmitMs = 200;
  auto congested = RunSimulation(c);
  Require(congested.nodes == 23, "SDN reliability uses 23-node GEANT");
  Safe(congested);
  Near(congested.values.at("effective_base_flow_rate_mbps"),
       c.baseLoadTarget * c.linkRateMbps /
           congested.values.at("max_initial_edge_flows"),
       "capacity-normalized auto rate");

  c = Config{};
  c.method = "neura";
  c.topology = "er";
  c.nodes = 20;
  c.simSeconds = 6;
  c.numFlows = 0;
  auto quiet = RunSimulation(c);
  Safe(quiet);
  Require(quiet.values.at("total_cpu_ops") < 500000,
          "quiescent NEURA skips full-table candidate evaluation");
}
void TestHelloAndCoalescing() {
  FakeRouter r;
  Config c;
  c.threshold = 100;
  auto e = MakeNeura(r, c);
  PvUpdatePacket p;
  p.src_id = 1;
  p.dst_id = 5;
  p.seq = 1;
  p.path = {1, 5};
  e->Receive(1, p.Serialize());
  auto count = r.sent.size();
  p.seq++;
  p.path = {1, 4, 5};
  r.Advance(1);
  e->Receive(1, p.Serialize());
  p.seq++;
  p.path = {1, 3, 5};
  r.Advance(2);
  e->Receive(1, p.Serialize());
  Require(r.sent.size() == count && r.deferred.size() == 1,
          "one trailing flush");
  r.Advance(10);
  Require(r.sent.size() == count + 2 &&
              PvUpdatePacket::Deserialize(r.sent.back()).path ==
                  std::vector<uint16_t>({0, 1, 3, 5}),
          "flush advertises latest path once per neighbor");
  p.msg_type = PvUpdatePacket::HELLO;
  p.path.clear();
  count = r.sent.size();
  e->Receive(1, p.Serialize());
  auto replies = r.sent.size();
  Require(replies > count, "HELLO response");
  for (auto i = count; i < replies; ++i)
    Require(r.peers[i] == 1, "HELLO unicast only");
  e->Receive(1, p.Serialize());
  r.Advance(509);
  e->Receive(1, p.Serialize());
  Require(r.sent.size() == replies, "500 ms HELLO dedup");
  r.Advance(510);
  e->Receive(1, p.Serialize());
  Require(r.sent.size() > replies, "HELLO dedup expiry");
  count = r.sent.size();
  e->LinkChange(2, true);
  Require(r.sent.size() == count + 1 && r.peers.back() == 2 &&
              PvUpdatePacket::Deserialize(r.sent.back()).msg_type ==
                  PvUpdatePacket::HELLO,
          "link-up discovers only restored neighbor");
  // Metric-only changes cannot bypass threshold; propagated quality includes
  // stress.
  FakeRouter stressed;
  stressed.stress = 0.5;
  auto engine = MakeNeura(stressed, c);
  p.msg_type = PvUpdatePacket::UPDATE;
  p.seq = 1;
  p.path = {1, 5};
  engine->Receive(1, p.Serialize());
  Near(PvUpdatePacket::Deserialize(stressed.sent.back()).metric_milli, -1500,
       "local stress propagates upstream");
  count = stressed.sent.size();
  stressed.Advance(100);
  p.seq++;
  p.metric_milli = -100;
  engine->Receive(1, p.Serialize());
  engine->Sample();
  Require(stressed.sent.size() == count,
          "pure metric below threshold stays silent");
}
void TestPhysicalEnergyRateScaling() {
  auto c = Small("neura");
  c.simSeconds = 1;
  RunOptions o;
  o.graph = {2, {{0, 1}}};
  o.applyScenario = false;
  c.linkRateMbps = 1;
  auto slow = RunSimulation(c, o);
  c.linkRateMbps = 10;
  auto fast = RunSimulation(c, o);
  Near(slow.values.at("total_wire_ctrl_bytes"),
       fast.values.at("total_wire_ctrl_bytes"), "same energy workload bytes");
  for (const auto *r : {&slow, &fast}) {
    double bytes = r->values.at("total_wire_ctrl_bytes");
    Near(r->values.at("total_energy_tx_mj"),
         c.txPowerW * 8 * bytes / (r->config.linkRateMbps * 1e6) * 1e3,
         "TX physical formula");
    Near(r->values.at("total_energy_rx_mj"),
         c.rxPowerW * 8 * bytes / (r->config.linkRateMbps * 1e6) * 1e3,
         "RX physical formula");
    Near(r->values.at("total_energy_cpu_mj"),
         c.cpuPowerW * r->values.at("total_cpu_time_us") * 1e-3,
         "CPU physical formula");
  }
  double low = slow.values.at("total_energy_tx_mj") +
               slow.values.at("total_energy_rx_mj");
  double high = fast.values.at("total_energy_tx_mj") +
                fast.values.at("total_energy_rx_mj");
  Require(low > 5 * high && high > 0, "1 Mbps TX+RX energy >5x 10 Mbps");
  // A live device change must override the nominal configuration rate.
  double deferredAt = -1;
  o.setup = [&deferredAt](SimNetwork &net) {
    net.routers[0]->Defer(0.25, [&deferredAt] {
      deferredAt = ns3::Simulator::Now().GetSeconds();
    });
    net.Degrade(0, 0.1);
    net.Degrade(1, 0.1);
  };
  auto degraded = RunSimulation(c, o);
  Near(deferredAt, 0.00025, "fractional-millisecond flush scheduling");
  Near(degraded.values.at("total_energy_tx_mj"),
       slow.values.at("total_energy_tx_mj"), "live TX rate");
  Near(degraded.values.at("total_energy_rx_mj"),
       slow.values.at("total_energy_rx_mj"), "live RX rate");
}
void TestControlCircuitBreaker() {
  char program[] = "test", arg[] = "--maxControlPackets=10";
  char *argv[] = {program, arg};
  auto parsed = ParseCommandLine(2, argv);
  auto c = Small("neura");
  c.maxControlPackets = parsed.maxControlPackets;
  RunOptions o;
  o.graph = Diamond();
  o.applyScenario = false;
  bool caught = false;
  try {
    RunSimulation(c, o);
  } catch (const std::runtime_error &e) {
    caught =
        std::string(e.what()) == "circuit breaker: maxControlPackets exceeded";
  }
  Require(caught, "aggregate circuit breaker throws exact error");
  c.maxControlPackets = 0;
  auto uncapped = RunSimulation(c, o);
  Safe(uncapped);
  Require(uncapped.values.at("total_ctrl_packets") > 10,
          "zero disables budget and exception cleanup allows next run");
}
void TestSdnChunkedFlowModLargeTable() {
  struct MockControllerRouter final : IRouter {
    double time = 0;
    std::vector<LocalLink> links{{1, true, 1, 0}};
    std::vector<std::pair<uint16_t, Bytes>> sent;
    uint16_t Self() const override { return 0; }
    uint16_t Size() const override { return 300; }
    double NowMs() const override { return time; }
    const std::vector<LocalLink> &Links() const override { return links; }
    double Stress() const override { return 0; }
    void SetFib(uint16_t, std::vector<uint16_t>) override {}
    void SendNeighbor(uint16_t n, const Bytes &b) override {
      sent.emplace_back(n, b);
    }
    void SendTo(uint16_t d, const Bytes &b) override {
      sent.emplace_back(d, b);
    }
    void Cpu(uint64_t) override {}
    void Defer(double, std::function<void()>) override {}
  };
  MockControllerRouter router;
  Config c;
  c.sdnComputeIntervalMs = 0;
  c.sdnReportIntervalMs = 100;
  c.sdnRetransmitMs = 200;
  c.sdnHeartbeatMs = 60000;
  auto ctrl = MakeSdn(router, c, 0);
  // Inject a connected 300-node ring via valid SDN TELEMETRY from every node.
  for (uint16_t u = 0; u < 300; ++u) {
    SdnControlPacket t;
    t.msg_type = SdnControlPacket::TELEMETRY;
    t.node_id = u;
    t.seq = 1;
    t.links.push_back({uint16_t((u + 1) % 300), 1000, 1});
    t.links.push_back({uint16_t((u + 299) % 300), 1000, 1});
    ctrl->Receive(u, t.Serialize());
  }
  router.sent.clear();
  router.time = 200;
  ctrl->Sample();
  std::vector<SdnControlPacket> node1Pkts;
  for (const auto &[dst, bytes] : router.sent) {
    Require(bytes.size() <= 1472,
            "all SDN chunked control payloads must fit Ethernet MTU");
    auto pkt = SdnControlPacket::Deserialize(bytes);
    if (dst == 1 && pkt.msg_type == SdnControlPacket::FLOW_MOD)
      node1Pkts.push_back(pkt);
  }
  Require(node1Pkts.size() == 2,
          "300-node switch initial FLOW_MOD must split into 2 MTU-safe chunks");
  Require(node1Pkts[0].flows.size() == 200 && node1Pkts[1].flows.size() == 99,
          "chunk sizes must be 200 and 99");
  // Drop chunk 0, ACK only chunk 1, and verify only the dropped 200 resend.
  SdnControlPacket ack1;
  ack1.msg_type = SdnControlPacket::FLOW_ACK;
  ack1.node_id = 1;
  ack1.seq = node1Pkts[1].seq;
  ctrl->Receive(1, ack1.Serialize());
  router.sent.clear();
  router.time = 450;
  ctrl->Sample();
  std::vector<SdnControlPacket> retries;
  for (const auto &[dst, bytes] : router.sent) {
    if (dst == 1) {
      auto pkt = SdnControlPacket::Deserialize(bytes);
      if (pkt.msg_type == SdnControlPacket::FLOW_MOD)
        retries.push_back(pkt);
    }
  }
  Require(retries.size() == 1 && retries[0].flows.size() == 200,
          "partial FLOW_ACK retries only unacked 200 entries");
  SdnControlPacket ackRetry;
  ackRetry.msg_type = SdnControlPacket::FLOW_ACK;
  ackRetry.node_id = 1;
  ackRetry.seq = retries[0].seq;
  ctrl->Receive(1, ackRetry.Serialize());
  router.sent.clear();
  router.time = 700;
  ctrl->Sample();
  for (const auto &[dst, bytes] : router.sent) {
    if (dst == 1) {
      auto pkt = SdnControlPacket::Deserialize(bytes);
      Require(pkt.msg_type != SdnControlPacket::FLOW_MOD,
              "no stale FLOW_MOD resends after all chunks acked");
    }
  }
}
void TestMultiHotspotAndLargePath() {
  PvUpdatePacket longPkt;
  longPkt.src_id = 1;
  longPkt.dst_id = 25;
  longPkt.seq = 7;
  for (uint16_t i = 1; i <= 25; ++i)
    longPkt.path.push_back(i);
  auto bytes = longPkt.Serialize();
  Require(PvUpdatePacket::Deserialize(bytes) == longPkt,
          "25-hop path round-trip succeeds under raised kMaxPath");
  PvUpdatePacket overLimit;
  overLimit.src_id = 1;
  overLimit.dst_id = uint16_t(kMaxPath + 1);
  for (uint16_t i = 1; i <= kMaxPath + 1; ++i)
    overLimit.path.push_back(i);
  bool rejected = false;
  try {
    overLimit.Serialize();
  } catch (const std::invalid_argument &) {
    rejected = true;
  }
  Require(rejected, "kMaxPath + 1 path rejected");

  Config er15;
  er15.topology = "er";
  er15.nodes = 15;
  er15.erP = 0.25;
  er15.seed = 3;
  auto g15 = MakeTopology(er15);
  std::array<double, 3> refSum{}, refCnt{};
  auto h15 = HopDistances(g15, 0);
  for (uint16_t u = 0; u < g15.nodes; ++u)
    for (uint16_t d = 0; d < g15.nodes; ++d)
      if (u != d && h15[u] > 0) {
        auto p = ShortestPath(g15, u, d);
        if (p.size() < 2)
          continue;
        auto alt = HopDistances(g15, u, u, p[1]);
        if (alt[d] >= 0) {
          auto b = std::min(3, h15[u]) - 1;
          refSum[b] += alt[d] - double(p.size() - 1);
          ++refCnt[b];
        }
      }
  for (unsigned i = 0; i < 3; ++i)
    if (refCnt[i])
      refSum[i] /= refCnt[i];
  auto fast = AltPathSlack(g15, 0);
  for (unsigned i = 0; i < 3; ++i)
    Near(fast[i], refSum[i], "AltPathSlack equivalence");

  Config c;
  c.method = "neura";
  c.topology = "er";
  c.nodes = 30;
  c.erP = 0.2;
  c.seed = 2;
  c.scenario = "multi_hotspot";
  c.numHotspots = 3;
  c.numFlows = 24;
  c.simSeconds = 10;
  c.stopOnBreaker = false;
  c.maxControlPackets = 0;
  auto r = RunSimulation(c);
  Safe(r);
  Near(r.values.at("hotspots_count"), 3.0, "multi_hotspot count");
  Near(r.values.at("circuit_breaker_tripped"), 0.0, "no breaker trip");
  Require(r.values.contains("converged") &&
              r.values.contains("late_tail_fib_rewrites") &&
              r.values.contains("post_warmup_affected_nodes_ratio"),
          "stress metrics emitted");
}
void TestSustainedShiftAndBootJitter() {
  for (const char *m : {"neura", "ospf_te", "sdn_te"}) {
    Config c;
    c.method = m;
    c.topology = "er";
    c.nodes = 30;
    c.erP = 0.2;
    c.seed = 4;
    c.scenario = "sustained_shift";
    c.numHotspots = 3;
    c.numFlows = 24;
    c.burstMult = 2.5;
    c.bootJitterMs = 200.0;
    c.simSeconds = 10;
    c.stopOnBreaker = false;
    c.maxControlPackets = 0;
    auto r = RunSimulation(c);
    Safe(r);
    Near(r.values.at("pre_shock_ctrl_bytes_per_sec"), 0.0,
         std::string(m) + " sustained_shift pre-shock silence with boot jitter");
    Near(r.values.at("hotspots_count"), 3.0,
         std::string(m) + " sustained_shift hotspot count");
  }
}
std::string Read(const std::filesystem::path &path) {
  std::ifstream f(path);
  std::ostringstream s;
  s << f.rdbuf();
  return s.str();
}
std::string WithoutWall(std::string s) {
  auto pos = s.find("  \"wall_time_ms\"");
  Require(pos != std::string::npos, "JSON wall clock field");
  auto end = s.find('\n', pos);
  s.erase(pos, end - pos + 1);
  return s;
}

void TestControlPriorityIsolation() {
  Graph line{4, {{0, 1}, {1, 2}, {2, 3}}};
  auto runMode = [&](uint32_t dscp) {
    auto c = Small("sdn_te");
    c.ctrlDscp = dscp;
    c.hotspotNode = 1;
    c.linkRateMbps = 0.20;
    c.queuePackets = 8;
    c.baseFlowRateMbps = 2;
    c.numFlows = 2;
    c.simSeconds = 4;
    c.sdnHeartbeatMs = 200;
    RunOptions o;
    o.graph = line;
    o.recordEvents = true;
    o.applyScenario = false;
    o.flows = {{3, 0}, {0, 3}};
    o.trafficStart = 0.01;
    auto res = RunSimulation(c, o);
    CheckStreaming(res, line);
    return res;
  };
  auto shared = runMode(0);
  auto prio = runMode(48);
  std::cout << "  shared (ctrlDscp=0): queue_drops="
            << shared.values.at("queue_drops")
            << ", ctrl_drops=" << shared.values.at("control_queue_drops")
            << "\n  priority (ctrlDscp=48): queue_drops="
            << prio.values.at("queue_drops")
            << ", ctrl_drops=" << prio.values.at("control_queue_drops")
            << std::endl;
  Require(shared.values.at("control_queue_drops") > 0,
          "shared FIFO drops control packets under 3-hop bottleneck");
  Require(prio.values.at("queue_drops") > 0,
          "congested data band 1 still experiences real tail drops");
  Require(prio.values.at("control_queue_drops") == 0,
          "strict-priority DSCP 48 protects control packets across 3 hops");
}

void TestDeterministicRepeatability(const std::filesystem::path &executable) {
  auto dir = std::filesystem::current_path() / "results/v2/validation";
  std::filesystem::create_directories(dir);
  auto sim = executable.parent_path() / "neura_v2_sim";
  for (int n = 1; n <= 2; ++n) {
    auto file = dir / ("repeat-" + std::to_string(n) + ".json"),
         csv = dir / ("repeat-" + std::to_string(n) + ".csv");
    // Executable and output paths are shell quoted; no user-controlled CLI text
    // is interpolated.
    auto quote = [](const std::string &s) {
      std::string out = "'";
      for (char ch : s)
        out += ch == '\'' ? "'\\''" : std::string(1, ch);
      return out + "'";
    };
    std::string command =
        quote(sim.string()) +
        " --nodes=10 --erP=0.4 --seed=19 --simSeconds=4 --numFlows=4 "
        "--baseFlowRateMbps=0.02 --summaryJson=" +
        quote(file.string()) + " --timelineCsv=" + quote(csv.string()) +
        " > /dev/null";
    Require(std::system(command.c_str()) == 0,
            "simulator subprocess execution");
  }
  Require(WithoutWall(Read(dir / "repeat-1.json")) ==
              WithoutWall(Read(dir / "repeat-2.json")),
          "identical seed/params JSON excluding wall_time_ms");
  Require(Read(dir / "repeat-1.csv") == Read(dir / "repeat-2.csv"),
          "identical timeline");
}
} // namespace
int main(int argc, char **argv) {
  static_cast<void>(argc);
  int passed = 0;
  std::vector<std::pair<std::string, std::function<void()>>> tests{
      {"TestWireSerializationRoundTrip", TestWireSerializationRoundTrip},
      {"TestQuiescenceAndPreShockSilence", TestQuiescenceAndPreShockSilence},
      {"TestNoPersistentLoopsAndEviction", TestNoPersistentLoopsAndEviction},
      {"TestOspfEcmpZeroExtraControl", TestOspfEcmpZeroExtraControl},
      {"TestInBandMultiHopWireAccounting", TestInBandMultiHopWireAccounting},
      {"TestTriggeredDvStabilityAndFallback",
       TestTriggeredDvStabilityAndFallback},
      {"TestOspfEcmpAbileneNoOscillation", TestOspfEcmpAbileneNoOscillation},
      {"TestSdnLinkFailureGeant", TestSdnLinkFailureGeant},
      {"TestSdnReliableDeliveryAndQuiescentCpu",
       TestSdnReliableDeliveryAndQuiescentCpu},
      {"TestHelloAndCoalescing", TestHelloAndCoalescing},
      {"TestPhysicalEnergyRateScaling", TestPhysicalEnergyRateScaling},
      {"TestControlCircuitBreaker", TestControlCircuitBreaker},
      {"TestSdnChunkedFlowModLargeTable", TestSdnChunkedFlowModLargeTable},
      {"TestMultiHotspotAndLargePath", TestMultiHotspotAndLargePath},
      {"TestSustainedShiftAndBootJitter", TestSustainedShiftAndBootJitter},
      {"TestControlPriorityIsolation", TestControlPriorityIsolation},
      {"TestDeterministicRepeatability", [&] {
         TestDeterministicRepeatability(std::filesystem::absolute(argv[0]));
       }}};
  for (auto &[name, test] : tests) {
    std::cout << "RUN " << name << std::endl;
    try {
      test();
      ++passed;
      std::cout << "PASS " << name << std::endl;
    } catch (const std::exception &e) {
      std::cerr << "FAIL " << name << ": " << e.what() << std::endl;
    }
  }
  std::cout << passed << "/" << tests.size() << " tests passed\n";
  return passed == int(tests.size()) ? 0 : 1;
}
