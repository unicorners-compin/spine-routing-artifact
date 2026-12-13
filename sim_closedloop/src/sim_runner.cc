#include "sim_runner.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <deque>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <ns3/core-module.h>
#include <ns3/internet-module.h>
#include <ns3/point-to-point-module.h>
#include <ns3/queue-disc.h>
#include <ns3/tcp-cubic.h>
#include <ns3/fifo-queue-disc.h>
#include <ns3/ipv4-queue-disc-item.h>
#include <ns3/packet-filter.h>
#include <ns3/prio-queue-disc.h>
#include <ns3/traffic-control-helper.h>
#include <ns3/traffic-control-layer.h>
#include <numeric>
#include <random>
#include <set>
#include <sstream>
#include <stdexcept>
namespace neura {
using namespace ns3;
namespace {

class DscpPriorityFilter final : public PacketFilter {
public:
  static TypeId GetTypeId() {
    static TypeId tid =
        TypeId("neura::DscpPriorityFilter")
            .SetParent<PacketFilter>()
            .AddConstructor<DscpPriorityFilter>()
            .AddAttribute("ControlDscp", "DSCP value routed to priority band 0.",
                          UintegerValue(48),
                          MakeUintegerAccessor(&DscpPriorityFilter::controlDscp_),
                          MakeUintegerChecker<uint8_t>(0, 63));
    return tid;
  }

private:
  uint8_t controlDscp_ = 48;
  bool CheckProtocol(Ptr<QueueDiscItem> item) const override {
    return DynamicCast<const Ipv4QueueDiscItem>(item) != nullptr;
  }
  int32_t DoClassify(Ptr<QueueDiscItem> item) const override {
    auto ipItem = DynamicCast<const Ipv4QueueDiscItem>(item);
    if (!ipItem)
      return PF_NO_MATCH;
    return uint8_t(ipItem->GetHeader().GetDscp()) == controlDscp_ ? 0 : 1;
  }
};
NS_OBJECT_ENSURE_REGISTERED(DscpPriorityFilter);

ObserverMetadata AccountingWindows(const Config &c) {
  ObserverMetadata o;
  o.preStart = std::max(0.0, c.warmupSec - 1.0);
  o.preEnd = c.warmupSec;
  if (c.scenario == "repeated") {
    o.bursts = {{3, 5}, {7, 9}, {11, 13}};
    o.tailStart = 13;
    o.lateTailStart = std::max(o.tailStart, c.simSeconds - 2.0);
  } else if (c.scenario == "multi_hotspot") {
    double burstEnd =
        std::max(c.warmupSec + c.shockDurationSec, c.simSeconds - 4.0);
    o.bursts = {{c.warmupSec, burstEnd}};
    o.tailStart = burstEnd;
    o.lateTailStart = std::max(o.tailStart, c.simSeconds - 2.0);
  } else if (c.scenario == "sustained_shift") {
    o.bursts = {{c.warmupSec, c.simSeconds}};
    o.tailStart = std::max(c.warmupSec + 2.0, c.simSeconds - 6.0);
    o.lateTailStart = std::max(o.tailStart, c.simSeconds - 4.0);
  } else {
    o.tailStart =
        c.scenario == "link_failure" ? c.simSeconds
        : (c.scenario == "gray_failure" || c.scenario == "sdn_degraded") ? 7
                                                                         : 6;
    o.bursts = {
        {c.warmupSec, c.scenario == "sdn_degraded" ? 6.0 : o.tailStart}};
    o.lateTailStart = std::max(o.tailStart, c.simSeconds - 2.0);
  }
  return o;
}
std::vector<std::pair<double, double>> HotspotBursts(const Config &c,
                                                     uint32_t k, uint32_t K) {
  double burstEnd =
      std::max(c.warmupSec + c.shockDurationSec, c.simSeconds - 4.0);
  double period = std::max(
      c.shockDurationSec + 1.0,
      double(std::max<uint32_t>(1, K)) * c.shockStaggerSec);
  std::vector<std::pair<double, double>> windows;
  for (double t = c.warmupSec + k * c.shockStaggerSec; t < burstEnd - 1e-9;
       t += period) {
    double end = std::min(t + c.shockDurationSec, burstEnd);
    if (end > t + 1e-9)
      windows.emplace_back(t, end);
  }
  return windows;
}
} // namespace
SimNetwork::SimNetwork(const Config &c, const Graph &g, bool recordEvents,
                       double failureTime)
    : cfg(c), graph(g) {
  auto central = Centrality(g);
  hotspot = c.hotspotNode < 0
                ? std::distance(central.betweenness.begin(),
                                std::max_element(central.betweenness.begin(),
                                                 central.betweenness.end()))
                : c.hotspotNode;
  controller = c.sdnControllerNode < 0
                   ? std::distance(central.closeness.begin(),
                                   std::max_element(central.closeness.begin(),
                                                    central.closeness.end()))
                   : c.sdnControllerNode;
  if (hotspot >= g.nodes || controller >= g.nodes)
    throw std::invalid_argument("hotspot/controller outside topology");
  RngSeedManager::SetSeed(c.seed);
  RngSeedManager::SetRun(1);
  ns3::Config::SetDefault("ns3::TcpL4Protocol::SocketType",
                          TypeIdValue(TcpCubic::GetTypeId()));
  ns3::Config::SetDefault("ns3::TcpSocket::SegmentSize", UintegerValue(1400));
  nodes.Create(g.nodes);
  InternetStackHelper stack;
  stack.Install(nodes);
  auto adj = g.Adj();
  hotspots = {hotspot};
  auto minHotDist = HopDistancesAdj(adj, hotspot);
  if ((c.scenario == "multi_hotspot" || c.scenario == "sustained_shift") &&
      c.numHotspots > 1) {
    uint32_t targetK =
        std::min<uint32_t>(c.numHotspots, g.nodes > 2 ? g.nodes - 2 : 1);
    std::vector<bool> chosen(g.nodes, false);
    chosen[hotspot] = true;
    while (hotspots.size() < targetK) {
      int best = -1, bestDist = -1;
      double bestBetw = -1.0;
      for (uint16_t u = 0; u < g.nodes; ++u) {
        if (chosen[u])
          continue;
        if (minHotDist[u] > bestDist ||
            (minHotDist[u] == bestDist &&
             central.betweenness[u] > bestBetw)) {
          best = u;
          bestDist = minHotDist[u];
          bestBetw = central.betweenness[u];
        }
      }
      if (best < 0)
        break;
      chosen[best] = true;
      hotspots.push_back(uint16_t(best));
      auto distBest = HopDistancesAdj(adj, uint16_t(best));
      for (uint16_t u = 0; u < g.nodes; ++u)
        if (distBest[u] >= 0 &&
            (minHotDist[u] < 0 || distBest[u] < minHotDist[u]))
          minHotDist[u] = distBest[u];
    }
  }
  budget = std::make_shared<ControlBudget>();
  for (uint16_t u = 0; u < g.nodes; ++u) {
    auto ipv4 = nodes.Get(u)->GetObject<Ipv4>();
    auto router = CreateObject<DistributedRoutingProtocol>();
    auto observer = AccountingWindows(c);
    observer.hotspotHopBucket = std::min(3, std::max(0, minHotDist[u]));
    observer.recordEvents = recordEvents;
    observer.loadStart = failureTime - 1;
    observer.loadEnd = failureTime;
    router->Configure(u, g.nodes, c, observer, budget);
    ipv4->SetRoutingProtocol(router);
    ipv4->AddAddress(
        0, Ipv4InterfaceAddress(CanonicalIp(u), Ipv4Mask("255.255.255.255")));
    routers.push_back(router);
  }
  uint32_t subnet = 0;
  for (auto [u, v] : g.edges) {
    PointToPointHelper p;
    if (c.ctrlDscp == 0) {
      p.DisableFlowControl();
      p.SetQueue(
          "ns3::DropTailQueue<Packet>", "MaxSize",
          QueueSizeValue(QueueSize(std::to_string(c.queuePackets) + "p")));
    } else {
      p.SetQueue("ns3::DropTailQueue<Packet>", "MaxSize",
                 QueueSizeValue(QueueSize("1p")));
    }
    p.SetDeviceAttribute(
        "DataRate", DataRateValue(DataRate(uint64_t(c.linkRateMbps * 1e6))));
    p.SetChannelAttribute("Delay", TimeValue(MilliSeconds(c.linkDelayMs)));
    auto devices = p.Install(nodes.Get(u), nodes.Get(v));
    // /30 addresses occupy 10.1.0.0 upward, disjoint from canonical 10.200/16.
    Ipv4AddressHelper addresses;
    addresses.SetBase(Ipv4Address(((10u << 24) | (1u << 16)) + (subnet++ * 4)),
                      Ipv4Mask("255.255.255.252"));
    auto ips = addresses.Assign(devices);
    for (uint32_t deviceIndex = 0; deviceIndex < devices.GetN();
         ++deviceIndex) {
      auto dev = devices.Get(deviceIndex);
      auto tc = dev->GetNode()->GetObject<TrafficControlLayer>();
      if (tc->GetRootQueueDiscOnDevice(dev))
        tc->DeleteRootQueueDiscOnDevice(dev);
    }
    if (c.ctrlDscp > 0) {
      TrafficControlHelper tch;
      uint16_t root = tch.SetRootQueueDisc(
          "ns3::PrioQueueDisc", "Priomap",
          StringValue("1 1 1 1 1 1 1 1 1 1 1 1 1 1 1 1"));
      auto cids = tch.AddQueueDiscClasses(root, 2, "ns3::QueueDiscClass");
      const auto qsize =
          QueueSizeValue(QueueSize(std::to_string(c.queuePackets) + "p"));
      tch.AddChildQueueDisc(root, cids[0], "ns3::FifoQueueDisc", "MaxSize",
                            qsize);
      tch.AddChildQueueDisc(root, cids[1], "ns3::FifoQueueDisc", "MaxSize",
                            qsize);
      tch.AddPacketFilter(root, "neura::DscpPriorityFilter", "ControlDscp",
                          UintegerValue(c.ctrlDscp));
      tch.Install(devices);
    }
    for (unsigned side = 0; side < 2; ++side) {
      auto a = side ? v : u, b = side ? u : v;
      auto ip = nodes.Get(a)->GetObject<Ipv4>();
      auto dev = DynamicCast<PointToPointNetDevice>(devices.Get(side));
      auto tc = dev->GetNode()->GetObject<TrafficControlLayer>();
      auto qd = (c.ctrlDscp > 0 && tc) ? tc->GetRootQueueDiscOnDevice(dev)
                                       : ns3::Ptr<ns3::QueueDisc>(nullptr);
      auto i = ip->GetInterfaceForDevice(dev);
      ip->SetForwarding(i, true);
      routers[a]->AddLink({b, uint32_t(i), ips.GetAddress(side),
                           ips.GetAddress(1 - side), dev, qd, 0});
    }
  }
  for (uint16_t u = 0; u < g.nodes; ++u) {
    auto &r = *routers[u];
    std::unique_ptr<IRoutingEngine> engine;
    if (c.method == "neura")
      engine = MakeNeura(r, c);
    else if (c.method == "triggered_dv")
      engine = MakeTriggeredDv(r, c);
    else if (c.method == "ospf_te" || c.method == "ospf_ecmp")
      engine = MakeOspf(r, c, c.method == "ospf_ecmp");
    else if (c.method == "sdn_te")
      engine = MakeSdn(r, c, controller);
    else
      throw std::invalid_argument("unknown method: " + c.method);
    routers[u]->SetEngine(std::move(engine));
  }
  RefreshManagementRoutes();
}
void SimNetwork::RefreshManagementRoutes(int excludeU, int excludeV) {
  if (cfg.method != "sdn_te")
    return;
  Graph upGraph{graph.nodes, {}};
  for (auto [u, v] : graph.edges) {
    if ((u == excludeU && v == excludeV) || (u == excludeV && v == excludeU))
      continue;
    bool uUp = false, vUp = false;
    auto ipU = nodes.Get(u)->GetObject<Ipv4>();
    auto ipV = nodes.Get(v)->GetObject<Ipv4>();
    for (const auto &l : routers.at(u)->Interfaces())
      if (l.peer == v && ipU->IsUp(l.index))
        uUp = true;
    for (const auto &l : routers.at(v)->Interfaces())
      if (l.peer == u && ipV->IsUp(l.index))
        vUp = true;
    if (uUp && vUp)
      upGraph.edges.emplace_back(u, v);
  }
  auto adj = upGraph.Adj();
  auto allDists = AllHopDistances(upGraph);
  for (uint16_t u = 0; u < graph.nodes; ++u) {
    // Management-only channel failover over live physical links; never seeds the
    // SDN data FIB or observedGraph.
    std::map<uint16_t, std::vector<uint16_t>> routes;
    const auto &toU = allDists[u];
    for (uint16_t d = 0; d < graph.nodes; ++d)
      if (d != u) {
        const auto &hops = allDists[d];
        if (hops[u] < 0)
          continue;
        for (auto n : adj[u])
          if (hops[n] >= 0 && toU[n] >= 0 && hops[n] < toU[n] + hops[u])
            routes[d].push_back(n);
        std::sort(routes[d].begin(), routes[d].end(), [&](auto a, auto b) {
          return std::pair(hops[a], a) < std::pair(hops[b], b);
        });
      }
    routers[u]->SetManagementRoutes(std::move(routes));
  }
}
SimNetwork::~SimNetwork() {
  Simulator::Destroy();
  routers.clear();
  nodes = NodeContainer();
}
void SimNetwork::Start() {
  for (auto r : routers)
    Simulator::ScheduleNow(&DistributedRoutingProtocol::Start, r);
}
void SimNetwork::Fail(uint16_t u, uint16_t v, bool down) {
  if (down)
    RefreshManagementRoutes(u, v);
  for (auto [a, b] : std::vector<std::pair<uint16_t, uint16_t>>{{u, v}, {v, u}})
    for (auto &l : routers.at(a)->Interfaces())
      if (l.peer == b) {
        auto ip = nodes.Get(a)->GetObject<Ipv4>();
        if (down)
          ip->SetDown(l.index);
        else
          ip->SetUp(l.index);
      }
  if (!down)
    RefreshManagementRoutes();
}
void SimNetwork::Degrade(uint16_t u, double fraction) {
  for (auto &l : routers.at(u)->Interfaces())
    l.device->SetDataRate(
        DataRate(uint64_t(cfg.linkRateMbps * 1e6 * fraction)));
}
uint16_t SimNetwork::Peer(uint16_t u, uint32_t i) const {
  for (auto &l : routers[u]->Interfaces())
    if (l.index == i)
      return l.peer;
  throw std::logic_error("unknown FIB interface");
}
Audit SimNetwork::Observe() const {
  Audit result;
  for (uint16_t d = 0; d < graph.nodes; ++d) {
    std::vector<int> state(graph.nodes), reach(graph.nodes);
    std::vector<bool> loop(graph.nodes);
    std::function<bool(uint16_t)> visit = [&](uint16_t u) {
      if (u == d)
        return true;
      if (state[u] == 1) {
        loop[u] = true;
        return false;
      }
      if (state[u] == 2)
        return bool(reach[u]);
      state[u] = 1;
      auto it = routers[u]->Fib().find(d);
      bool ok = it != routers[u]->Fib().end() && !it->second.empty();
      if (ok)
        for (auto i : it->second) {
          if (!nodes.Get(u)->GetObject<Ipv4>()->IsUp(i)) {
            ok = false;
            continue;
          }
          auto v = Peer(u, i);
          bool good = visit(v);
          loop[u] = loop[u] || loop[v];
          ok = ok && good;
        }
      state[u] = 2;
      reach[u] = ok;
      return ok;
    };
    for (uint16_t u = 0; u < graph.nodes; ++u)
      if (u != d) {
        ++result.pairs;
        if (visit(u))
          ++result.reachable;
        if (loop[u])
          ++result.loops;
      }
  }
  return result;
}
namespace {
bool Burst(const Config &c, double t) {
  return AccountingWindows(c).InBurst(t);
}
double TailStart(const Config &c) { return AccountingWindows(c).tailStart; }
struct Delivered {
  double sent = 0, received = 0;
  uint32_t bytes = 0;
};
struct Sent {
  double time = 0;
  uint32_t bytes = 0;
};
class Traffic {
public:
  SimNetwork &net;
  const Config &cfg;
  double start, baseRateMbps;
  bool tcp;
  std::vector<std::pair<double, double>> burstWindows;
  uint16_t src, dst;
  uint16_t port;
  Ptr<Socket> sender, sink, accepted;
  EventId event;
  uint64_t sentBytes = 0, rxBytes = 0, retransmissions = 0, cwndDrops = 0;
  double completed = -1;
  double compressFactor = 1.0;
  bool compressed = false;
  uint32_t compressSteps = 0;
  double lastCompressS = -1e9;
  void ApplySemanticCompression(double scale, double floorScale = 0.50) {
    double now = Simulator::Now().GetSeconds();
    if (now - lastCompressS < 1.5)
      return;
    double next = std::max(floorScale, compressFactor * scale);
    if (next < compressFactor - 1e-6) {
      compressed = true;
      compressFactor = next;
      ++compressSteps;
      lastCompressS = now;
    }
  }
  std::vector<Sent> sent;
  std::vector<Delivered> delivered;
  std::map<uint64_t, Sent> outstanding;
  std::deque<Sent> stream;
  std::set<uint32_t> tcpSequences;
  Traffic(SimNetwork &n, uint16_t s, uint16_t d, uint16_t p, double t,
          std::vector<std::pair<double, double>> windows, bool useTcp,
          double baseRate)
      : net(n), cfg(n.cfg), start(t), baseRateMbps(baseRate), tcp(useTcp),
        burstWindows(std::move(windows)), src(s), dst(d), port(p) {}
  ~Traffic() {
    event.Cancel();
    if (sender)
      sender->Close();
    if (sink)
      sink->Close();
    if (accepted)
      accepted->Close();
  }
  void Install() {
    auto factory =
        tcp ? TcpSocketFactory::GetTypeId() : UdpSocketFactory::GetTypeId();
    sink = Socket::CreateSocket(net.nodes.Get(dst), factory);
    sink->Bind(InetSocketAddress(CanonicalIp(dst), port));
    if (tcp) {
      sink->Listen();
      sink->SetAcceptCallback(MakeCallback(&Traffic::Accept, this),
                              MakeCallback(&Traffic::Accepted, this));
    } else
      sink->SetRecvCallback(MakeCallback(&Traffic::Receive, this));
    Simulator::Schedule(Seconds(start), &Traffic::Start, this);
  }
  bool Accept(Ptr<Socket>, const Address &) { return true; }
  void Accepted(Ptr<Socket> s, const Address &) {
    accepted = s;
    s->SetRecvCallback(MakeCallback(&Traffic::Receive, this));
  }
  void Cwnd(uint32_t old, uint32_t current) {
    if (current < old)
      ++cwndDrops;
  }
  void TcpTx(Ptr<const Packet> p, const TcpHeader &h,
             Ptr<const TcpSocketBase>) {
    if (p->GetSize() &&
        !tcpSequences.insert(h.GetSequenceNumber().GetValue()).second)
      ++retransmissions;
  }
  void Start() {
    sender = Socket::CreateSocket(net.nodes.Get(src),
                                  tcp ? TcpSocketFactory::GetTypeId()
                                      : UdpSocketFactory::GetTypeId());
    sender->Bind(InetSocketAddress(CanonicalIp(src), port));
    if (tcp) {
      sender->TraceConnectWithoutContext("CongestionWindow",
                                         MakeCallback(&Traffic::Cwnd, this));
      sender->TraceConnectWithoutContext("Tx",
                                         MakeCallback(&Traffic::TcpTx, this));
    }
    sender->Connect(InetSocketAddress(CanonicalIp(dst), port));
    Send();
  }
  void Send() {
    double now = Simulator::Now().GetSeconds();
    if (now >= cfg.simSeconds - 0.1)
      return;
    uint32_t bytes = tcp ? 1400 : 1000;
    if (tcp) {
      if (sentBytes >= cfg.tcpFlowBytes)
        return;
      bytes = std::min<uint64_t>(bytes, cfg.tcpFlowBytes - sentBytes);
    }
    auto p = Create<Packet>(bytes);
    int wrote = sender->Send(p);
    if (wrote > 0) {
      Sent s{now, uint32_t(wrote)};
      sent.push_back(s);
      sentBytes += wrote;
      if (tcp)
        stream.push_back(s);
      else
        outstanding[p->GetUid()] = s;
    }
    bool inBurst = false;
    for (auto [wStart, wEnd] : burstWindows)
      if (now >= wStart && now < wEnd) {
        inBurst = true;
        break;
      }
    double rate = baseRateMbps;
    if (inBurst &&
        (cfg.scenario == "hotspot" || cfg.scenario == "repeated" ||
         cfg.scenario == "tcp_cubic" || cfg.scenario == "sdn_degraded" ||
         cfg.scenario == "multi_hotspot" || cfg.scenario == "sustained_shift"))
      rate *= cfg.burstMult;
    rate *= compressFactor;
    if (rate > 0)
      event = Simulator::Schedule(Seconds(bytes * 8 / (rate * 1e6)),
                                  &Traffic::Send, this);
  }
  void Receive(Ptr<Socket> s) {
    while (auto p = s->Recv()) {
      uint32_t bytes = p->GetSize();
      if (!bytes)
        break;
      rxBytes += bytes;
      double now = Simulator::Now().GetSeconds();
      if (tcp) {
        while (bytes && !stream.empty()) {
          auto &chunk = stream.front();
          auto n = std::min(bytes, chunk.bytes);
          delivered.push_back({chunk.time, now, n});
          bytes -= n;
          chunk.bytes -= n;
          if (!chunk.bytes)
            stream.pop_front();
        }
        if (rxBytes >= cfg.tcpFlowBytes && completed < 0)
          completed = now - start;
      } else {
        auto it = outstanding.find(p->GetUid());
        if (it != outstanding.end()) {
          delivered.push_back({it->second.time, now, bytes});
          outstanding.erase(it);
        }
      }
    }
  }
};
struct FlowSpec {
  uint16_t src = 0, dst = 0;
  int hotspotIndex = -1;
};
std::vector<std::pair<uint16_t, uint16_t>>
SelectFlows(const Graph &g, const std::vector<std::vector<uint16_t>> &adj,
            const std::vector<std::vector<int>> &allDists, uint16_t hot,
            const Config &cfg) {
  std::vector<std::pair<uint16_t, uint16_t>> through, other;
  for (uint16_t s = 0; s < g.nodes; ++s)
    for (uint16_t d = 0; d < g.nodes; ++d)
      if (s != d && s != hot && d != hot) {
        auto p = ShortestPathFromDists(adj, allDists[d], s, d);
        auto &list =
            std::find(p.begin(), p.end(), hot) != p.end() ? through : other;
        list.emplace_back(s, d);
      }
  std::mt19937 rng(cfg.seed);
  // Explicit Fisher-Yates gives stable choice independent of standard library
  // shuffle.
  auto shuffle = [&](auto &v) {
    for (std::size_t i = v.size(); i > 1; --i)
      std::swap(v[i - 1], v[rng() % i]);
  };
  shuffle(through);
  shuffle(other);
  std::vector<std::pair<uint16_t, uint16_t>> out;
  uint32_t target = std::lround(cfg.hotspotShare * cfg.numFlows);
  for (uint32_t i = 0; i < cfg.numFlows; ++i) {
    auto &list = i < target && !through.empty() ? through : other;
    if (list.empty()) {
      if (through.empty())
        throw std::invalid_argument("no eligible flow endpoints");
      out.push_back(through[i % through.size()]);
    } else
      out.push_back(list[i % list.size()]);
  }
  return out;
}
std::vector<FlowSpec>
SelectMultiHotspotFlows(const Graph &g,
                        const std::vector<std::vector<uint16_t>> &adj,
                        const std::vector<std::vector<int>> &allDists,
                        const std::vector<uint16_t> &hotspots,
                        const Config &cfg) {
  std::vector<int> hotIdx(g.nodes, -1);
  for (std::size_t k = 0; k < hotspots.size(); ++k)
    hotIdx[hotspots[k]] = int(k);
  std::vector<std::vector<std::pair<uint16_t, uint16_t>>> buckets(
      hotspots.size());
  std::vector<std::pair<uint16_t, uint16_t>> other;
  for (uint16_t s = 0; s < g.nodes; ++s) {
    if (hotIdx[s] >= 0)
      continue;
    for (uint16_t d = 0; d < g.nodes; ++d) {
      if (d == s || hotIdx[d] >= 0)
        continue;
      int match = -1;
      uint16_t cur = s;
      const auto &distToD = allDists[d];
      if (distToD[cur] < 0)
        continue;
      while (cur != d) {
        uint16_t nextHop = cur;
        bool found = false;
        for (auto v : adj[cur])
          if (distToD[v] == distToD[cur] - 1) {
            nextHop = v;
            found = true;
            break;
          }
        if (!found)
          break;
        cur = nextHop;
        if (cur != d && hotIdx[cur] >= 0 && match < 0) {
          match = hotIdx[cur];
          break;
        }
      }
      if (match >= 0)
        buckets[match].emplace_back(s, d);
      else
        other.emplace_back(s, d);
    }
  }
  std::mt19937 rng(cfg.seed);
  auto shuffle = [&](auto &v) {
    for (std::size_t i = v.size(); i > 1; --i)
      std::swap(v[i - 1], v[rng() % i]);
  };
  for (auto &b : buckets)
    shuffle(b);
  shuffle(other);
  std::vector<std::size_t> pos(buckets.size(), 0);
  std::size_t otherPos = 0;
  std::vector<FlowSpec> out;
  uint32_t target = std::lround(cfg.hotspotShare * cfg.numFlows);
  bool anyBucket = std::any_of(buckets.begin(), buckets.end(),
                               [](const auto &b) { return !b.empty(); });
  if (!anyBucket && other.empty())
    throw std::invalid_argument("no eligible flow endpoints");
  auto pickHot = [&](uint32_t step) -> FlowSpec {
    for (std::size_t off = 0; off < buckets.size(); ++off) {
      std::size_t k = (step + off) % buckets.size();
      if (!buckets[k].empty()) {
        auto [fs, fd] = buckets[k][pos[k]++ % buckets[k].size()];
        return {fs, fd, int(k)};
      }
    }
    auto [fs, fd] = other[otherPos++ % other.size()];
    return {fs, fd, -1};
  };
  for (uint32_t i = 0; i < cfg.numFlows; ++i) {
    if (i < target && anyBucket)
      out.push_back(pickHot(i));
    else if (!other.empty()) {
      auto [fs, fd] = other[otherPos++ % other.size()];
      out.push_back({fs, fd, -1});
    } else
      out.push_back(pickHot(i));
  }
  return out;
}
void WriteFile(const std::string &path, const std::string &value) {
  if (path.empty())
    return;
  std::filesystem::path p(path);
  if (p.has_parent_path())
    std::filesystem::create_directories(p.parent_path());
  std::ofstream f(path);
  if (!f)
    throw std::runtime_error("cannot write " + path);
  f << value;
  if (!f)
    throw std::runtime_error("write failed " + path);
}
} // namespace
RunResult RunSimulation(Config cfg, const RunOptions &opt) {
  auto wall = std::chrono::steady_clock::now();
  auto g = opt.graph.nodes ? opt.graph : MakeTopology(cfg);
  SimNetwork net(cfg, g, opt.recordEvents, opt.failureTime);
  RunResult result;
  result.config = cfg;
  result.nodes = g.nodes;
  result.edges = g.edges.size();
  auto &v = result.values;
  result.slack = AltPathSlack(g, net.hotspot);
  auto adj = g.Adj();
  auto allDists = AllHopDistances(g);
  std::vector<std::pair<uint16_t, uint16_t>> flows;
  std::vector<FlowSpec> flowSpecs;
  if (opt.flows.empty()) {
    if (cfg.scenario == "multi_hotspot" || cfg.scenario == "sustained_shift") {
      flowSpecs =
          SelectMultiHotspotFlows(g, adj, allDists, net.hotspots, cfg);
      for (const auto &fs : flowSpecs)
        flows.emplace_back(fs.src, fs.dst);
    } else {
      flows = SelectFlows(g, adj, allDists, net.hotspot, cfg);
    }
  } else {
    flows = opt.flows;
  }
  std::vector<int> hotIdx(g.nodes, -1);
  for (std::size_t k = 0; k < net.hotspots.size(); ++k)
    hotIdx[net.hotspots[k]] = int(k);
  std::vector<std::unique_ptr<Traffic>> traffic;
  std::map<std::pair<uint16_t, uint16_t>, uint32_t> edgeFlows;
  uint32_t maxEdgeFlows = 1, maxHotEdgeFlows = 1;
  std::vector<std::vector<uint16_t>> flowPaths(flows.size());
  for (std::size_t i = 0; i < flows.size(); ++i) {
    auto [s, d] = flows[i];
    flowPaths[i] = ShortestPathFromDists(adj, allDists[d], s, d);
    for (std::size_t j = 1; j < flowPaths[i].size(); ++j) {
      auto u = flowPaths[i][j - 1], w = flowPaths[i][j];
      auto count = ++edgeFlows[{u, w}];
      maxEdgeFlows = std::max(maxEdgeFlows, count);
      if (hotIdx[u] >= 0 || hotIdx[w] >= 0)
        maxHotEdgeFlows = std::max(maxHotEdgeFlows, count);
    }
  }
  double effectiveBaseRate = cfg.baseFlowRateMbps < 0
                                 ? cfg.baseLoadTarget * cfg.linkRateMbps /
                                       maxEdgeFlows
                                 : cfg.baseFlowRateMbps;
  v["effective_base_flow_rate_mbps"] = effectiveBaseRate;
  v["max_initial_edge_flows"] = maxEdgeFlows;
  v["max_hotspot_edge_flows"] = maxHotEdgeFlows;
  auto defaultBursts = AccountingWindows(cfg).bursts;
  for (std::size_t i = 0; i < flows.size(); ++i) {
    auto [s, d] = flows[i];
    const auto &path = flowPaths[i];
    std::vector<std::pair<double, double>> windows;
    if (cfg.scenario == "multi_hotspot" || cfg.scenario == "sustained_shift") {
      int hk = -1;
      if (!flowSpecs.empty())
        hk = flowSpecs[i].hotspotIndex;
      else if (path.size() > 2) {
        for (std::size_t j = 1; j + 1 < path.size(); ++j)
          if (hotIdx[path[j]] >= 0) {
            hk = hotIdx[path[j]];
            break;
          }
      }
      if (hk >= 0) {
        if (cfg.scenario == "sustained_shift")
          windows = {{cfg.warmupSec, cfg.simSeconds}};
        else
          windows = HotspotBursts(cfg, uint32_t(hk),
                                  uint32_t(net.hotspots.size()));
      }
    } else {
      bool hot = path.size() > 2 &&
                 std::find(path.begin() + 1, path.end() - 1, net.hotspot) !=
                     path.end() - 1;
      if (hot)
        windows = defaultBursts;
    }
    auto f = std::make_unique<Traffic>(net, s, d, 10000 + i,
                                       opt.trafficStart + 0.001 * i,
                                       std::move(windows),
                                       cfg.scenario == "tcp_cubic",
                                       effectiveBaseRate);
    f->Install();
    traffic.push_back(std::move(f));
  }
  if (cfg.scenario == "tcp_cubic") {
    // Independent paced UDP burst competes in the very same FIFO with TCP.
    for (std::size_t i = 0; i < flows.size(); ++i) {
      auto [s, d] = flows[i];
      const auto &path = flowPaths[i];
      bool hot = path.size() > 2 &&
                 std::find(path.begin() + 1, path.end() - 1, net.hotspot) !=
                     path.end() - 1;
      if (!hot)
        continue;
      auto f = std::make_unique<Traffic>(net, s, d, 20000 + i, 3 + 0.001 * i,
                                         defaultBursts, false,
                                         effectiveBaseRate);
      f->Install();
      traffic.push_back(std::move(f));
    }
  }
  double firstAlertTimeS = -1.0;
  std::set<uint16_t> alertedNodes;
  uint64_t subscribedAlertsEmitted = 0;
  std::map<uint16_t, double> lastNodeAlertS;
  std::map<std::tuple<uint16_t, uint16_t, uint16_t>, Traffic *> flowByTuple;
  for (auto &f : traffic)
    flowByTuple[{f->src, f->dst, f->port}] = f.get();
  if (cfg.enableClosedLoopAlert) {
    for (auto &r : net.routers) {
      r->SetAlertSink(
          [&](uint16_t reporter, uint16_t dst, double,
              const std::vector<std::pair<uint16_t, uint16_t>> &observedFlows) {
            std::vector<Traffic *> matched;
            for (const auto &[src, port] : observedFlows) {
              auto it = flowByTuple.find({src, dst, port});
              if (it != flowByTuple.end())
                matched.push_back(it->second);
            }
            if (matched.empty())
              return;
            double nowS = Simulator::Now().GetSeconds();
            if (firstAlertTimeS < 0.0)
              firstAlertTimeS = nowS;
            if (!lastNodeAlertS.count(reporter) ||
                nowS - lastNodeAlertS[reporter] >=
                    cfg.alertCooldownMs / 1000.0) {
              lastNodeAlertS[reporter] = nowS;
              ++subscribedAlertsEmitted;
            }
            alertedNodes.insert(reporter);
            Simulator::Schedule(MilliSeconds(cfg.alertDelayMs),
                                [matched, scale = cfg.appCompressScale] {
                                  for (auto *f : matched)
                                    f->ApplySemanticCompression(scale, 0.50);
                                });
          });
    }
  }
  net.Start();
  if (opt.setup)
    opt.setup(net);
  if (opt.applyScenario) {
    if (cfg.scenario == "gray_failure" || cfg.scenario == "sdn_degraded") {
      auto target =
          cfg.scenario == "sdn_degraded" ? net.controller : net.hotspot;
      Simulator::Schedule(Seconds(cfg.warmupSec), &SimNetwork::Degrade, &net,
                          target, 0.3);
      Simulator::Schedule(Seconds(7), &SimNetwork::Degrade, &net, target, 1.0);
    } else if (cfg.scenario == "link_failure") {
      Simulator::Schedule(Seconds(opt.failureTime), [&] {
        int a = opt.failureEdge.first, b = opt.failureEdge.second;
        if (a < 0) {
          a = net.hotspot;
          uint64_t maxBytes = 0;
          for (auto &l : net.routers[a]->Interfaces())
            if (g.Connected(a, l.peer)) {
              uint64_t bytes = l.load_window_data_bytes;
              if (b < 0 || bytes > maxBytes) {
                b = l.peer;
                maxBytes = bytes;
              }
            }
        }
        if (b < 0 || !g.Connected(a, b))
          throw std::runtime_error("no non-bridge failure edge available");
        net.Fail(a, b);
        v["failed_link_u"] = a;
        v["failed_link_v"] = b;
      });
    }
  }
  uint64_t loopPairs = 0, allPairs = 0;
  double lastBad = cfg.warmupSec;
  std::ostringstream csv;
  csv << "time_s,wire_ctrl_bytes,ctrl_packets,fib_rewrites,cpu_ops,cpu_time_us,"
         "energy_ctrl_mj,queue_drops,ttl_loop_drops,loop_ratio,reachability_"
         "ratio,delivered_bytes,sent_bytes,alerts_emitted,compressed_flows,"
         "active_firing_nodes\n";
  std::function<void()> observe;
  observe = [&] {
    double now = Simulator::Now().GetSeconds();
    auto a = net.Observe();
    loopPairs += a.loops;
    allPairs += a.pairs;
    uint64_t bytes = 0, packets = 0, fib = 0, ops = 0, drops = 0, ttl = 0,
             delivered = 0, sentAll = 0, alertsAll = 0, compFlows = 0,
             activeFiring = 0;
    double us = 0, energy = 0;
    double nowMs = now * 1000.0;
    for (auto r : net.routers) {
      auto &s = r->Stats();
      bytes += s.wire_ctrl_bytes;
      packets += s.ctrl_packets;
      fib += s.total_fib_rewrites;
      ops += s.cpu_ops;
      us += s.cpu_time_us;
      energy += s.energy_ctrl_mj;
      drops += s.queue_drops;
      ttl += s.ttl_drops;
      alertsAll = subscribedAlertsEmitted;
      if (nowMs - r->LastSpikeTimeMs() <= 250.0)
        ++activeFiring;
    }
    for (auto &f : traffic) {
      delivered += f->rxBytes;
      sentAll += f->sentBytes;
      if (f->compressed)
        ++compFlows;
    }
    if (now >= cfg.warmupSec && (a.loops || a.reachable < a.pairs))
      lastBad = now;
    csv << std::fixed << std::setprecision(6) << now << ',' << bytes << ','
        << packets << ',' << fib << ',' << ops << ',' << us << ',' << energy
        << ',' << drops << ',' << ttl << ',' << double(a.loops) / a.pairs << ','
        << double(a.reachable) / a.pairs << ',' << delivered << ',' << sentAll
        << ',' << alertsAll << ',' << compFlows << ',' << activeFiring << '\n';
    if (now + 0.1 <= cfg.simSeconds + 1e-8)
      Simulator::Schedule(MilliSeconds(100), observe);
  };
  Simulator::ScheduleNow(observe);
  Simulator::Stop(Seconds(cfg.simSeconds) + NanoSeconds(1));
  Simulator::Run();
  auto final = net.Observe();
  v["final_persistent_loop_ratio"] = double(final.loops) / final.pairs;
  v["final_reachability_ratio"] = double(final.reachable) / final.pairs;
  v["transient_loop_ratio"] = allPairs ? double(loopPairs) / allPairs : 0;
  v["convergence_time_ms"] = (lastBad - cfg.warmupSec) * 1000;
  for (auto name :
       {"total_wire_ctrl_bytes", "burst_wire_ctrl_bytes", "total_ctrl_packets",
        "pre_shock_ctrl_packets", "pre_shock_ctrl_bytes_per_sec",
        "total_fib_rewrites", "burst_fib_rewrites", "tail_fib_rewrites",
        "late_tail_fib_rewrites", "total_cpu_ops", "total_cpu_time_us",
        "total_energy_ctrl_mj", "ttl_loop_drops", "queue_drops",
        "control_queue_drops", "post_warmup_control_queue_drops", "burst_control_queue_drops", "malformed_control_packets",
        "switch_equal_hop", "switch_longer_hop", "switch_shorter_hop", "switch_on_sample", "switch_on_rx",
        "tail_sw_equal", "tail_sw_longer", "tail_sw_shorter", "tail_sw_sample", "tail_sw_rx"})
    v[name] = 0;
  uint64_t affectedNodes = 0, tailNodes = 0, lateTailNodes = 0;
  for (auto r : net.routers) {
    auto &s = r->Stats();
    v["total_wire_ctrl_bytes"] += s.wire_ctrl_bytes;
    v["total_ctrl_packets"] += s.ctrl_packets;
    v["total_cpu_ops"] += s.cpu_ops;
    v["total_cpu_time_us"] += s.cpu_time_us;
    v["total_energy_ctrl_mj"] += s.energy_ctrl_mj;
    v["ttl_loop_drops"] += s.ttl_drops;
    v["queue_drops"] += s.queue_drops;
    v["control_queue_drops"] += s.control_queue_drops;
    v["post_warmup_control_queue_drops"] += s.post_warmup_control_queue_drops;
    v["burst_control_queue_drops"] += s.burst_control_queue_drops;
    v["malformed_control_packets"] += s.malformed_control;
    v["pre_shock_ctrl_bytes_per_sec"] += s.pre_shock_ctrl_bytes;
    v["pre_shock_ctrl_packets"] += s.pre_shock_ctrl_packets;
    v["burst_wire_ctrl_bytes"] += s.burst_wire_ctrl_bytes;
    v["total_fib_rewrites"] += s.total_fib_rewrites;
    v["burst_fib_rewrites"] += s.burst_fib_rewrites;
    v["tail_fib_rewrites"] += s.tail_fib_rewrites;
    v["late_tail_fib_rewrites"] += s.late_tail_fib_rewrites;
    v["switch_equal_hop"] += s.switch_equal_hop;
    v["switch_longer_hop"] += s.switch_longer_hop;
    v["switch_shorter_hop"] += s.switch_shorter_hop;
    v["switch_on_sample"] += s.switch_on_sample;
    v["switch_on_rx"] += s.switch_on_rx;
    v["tail_sw_equal"] += s.tail_sw_equal;
    v["tail_sw_longer"] += s.tail_sw_longer;
    v["tail_sw_shorter"] += s.tail_sw_shorter;
    v["tail_sw_sample"] += s.tail_sw_sample;
    v["tail_sw_rx"] += s.tail_sw_rx;
    if (s.last_fib_rewrite_time_s >= cfg.warmupSec)
      ++affectedNodes;
    if (s.tail_fib_rewrites > 0)
      ++tailNodes;
    if (s.late_tail_fib_rewrites > 0)
      ++lateTailNodes;
    v["last_fib_rewrite_time_s"] =
        std::max(v["last_fib_rewrite_time_s"], s.last_fib_rewrite_time_s);
    v["data_tx_bytes"] += s.data_tx_bytes;
    v["total_energy_tx_mj"] += s.energy_tx_mj;
    v["total_energy_rx_mj"] += s.energy_rx_mj;
    v["total_energy_cpu_mj"] += s.energy_cpu_mj;
    for (std::size_t bucket = 0; bucket < 4; ++bucket) {
      result.blastBytes[bucket] += s.blast_radius_hop_bytes[bucket];
      result.blastPackets[bucket] += s.blast_radius_hop_pkts[bucket];
    }
    if (opt.recordEvents) {
      result.transmissions.insert(result.transmissions.end(), s.tx.begin(),
                                  s.tx.end());
      result.controlAttempts.insert(result.controlAttempts.end(),
                                    s.attempts.begin(), s.attempts.end());
      result.receptions.insert(result.receptions.end(), s.rx.begin(),
                               s.rx.end());
      result.rewrites.insert(result.rewrites.end(), s.fib.begin(), s.fib.end());
    }
  }
  v["mean_energy_ctrl_mj"] = v["total_energy_ctrl_mj"] / g.nodes;
  double tailWindowS = std::max(0.0, cfg.simSeconds - TailStart(cfg));
  v["tail_window_s"] = tailWindowS;
  v["tail_fib_rate_per_s"] =
      tailWindowS > 0 ? v["tail_fib_rewrites"] / tailWindowS : 0;
  v["post_warmup_affected_nodes_ratio"] = double(affectedNodes) / g.nodes;
  v["tail_churning_nodes_ratio"] = double(tailNodes) / g.nodes;
  v["late_tail_churning_nodes_ratio"] = double(lateTailNodes) / g.nodes;
  v["circuit_breaker_tripped"] = net.budget->breakerTripped ? 1.0 : 0.0;
  v["circuit_breaker_time_s"] = net.budget->breakerTripTimeS;
  v["hotspots_count"] = double(net.hotspots.size());
  uint64_t totalCompFlows = 0;
  for (auto &f : traffic)
    if (f->compressed)
      ++totalCompFlows;
  v["alerts_emitted"] = double(subscribedAlertsEmitted);
  v["alerted_boundary_nodes"] = double(alertedNodes.size());
  v["compressed_flows"] = double(totalCompFlows);
  v["first_alert_time_s"] = firstAlertTimeS;
  v["converged"] =
      (!net.budget->breakerTripped && final.loops == 0 &&
       final.reachable == final.pairs &&
       v["late_tail_fib_rewrites"] == 0)
          ? 1.0
          : 0.0;
  double lastChange = std::max(lastBad, v["last_fib_rewrite_time_s"]);
  v["convergence_time_ms"] = std::max(0.0, lastChange - cfg.warmupSec) * 1000;
  double tx = 0, rx = 0, bt = 0, br = 0, pt = 0, pr = 0, tcpRx = 0, fct = 0,
         complete = 0, tcpCount = 0, delaySum = 0;
  std::vector<double> delays;
  v["tcp_retransmissions"] = 0;
  v["tcp_cwnd_drops"] = 0;
  for (auto &f : traffic) {
    tx += f->sentBytes;
    rx += f->rxBytes;
    if (f->tcp) {
      tcpCount++;
      tcpRx += f->rxBytes;
      v["tcp_retransmissions"] += f->retransmissions;
      v["tcp_cwnd_drops"] += f->cwndDrops;
      if (f->completed >= 0) {
        fct += f->completed;
        complete++;
      }
    }
    for (auto s : f->sent) {
      if (Burst(cfg, s.time))
        bt += s.bytes;
      if (s.time >= TailStart(cfg))
        pt += s.bytes;
    }
    for (auto d : f->delivered) {
      if (Burst(cfg, d.sent))
        br += d.bytes;
      if (d.sent >= TailStart(cfg))
        pr += d.bytes;
      double delay = (d.received - d.sent) * 1000;
      delays.push_back(delay);
      delaySum += delay;
    }
  }
  v["overall_delivery_ratio"] = tx ? rx / tx : 1;
  v["burst_delivery_ratio"] = bt ? br / bt : 1;
  v["post_shock_delivery_ratio"] = pt ? pr / pt : 1;
  v["mean_delay_ms"] = delays.empty() ? 0 : delaySum / delays.size();
  std::sort(delays.begin(), delays.end());
  v["p95_delay_ms"] =
      delays.empty()
          ? 0
          : delays[std::min(delays.size() - 1,
                            std::size_t(std::ceil(delays.size() * 0.95) - 1))];
  v["tcp_goodput_mbps"] =
      tcpRx * 8 / (std::max(0.001, cfg.simSeconds - opt.trafficStart) * 1e6);
  v["tcp_fct_s"] = complete ? fct / complete : 0;
  v["tcp_completed_flows"] = complete;
  v["tcp_incomplete_flows"] = tcpCount - complete;
  v["application_tx_bytes"] = tx;
  v["data_rx_bytes"] = rx;
  result.timeline = csv.str();
  v["wall_time_ms"] = std::chrono::duration<double, std::milli>(
                          std::chrono::steady_clock::now() - wall)
                          .count();
  WriteFile(cfg.summaryJson, result.Json());
  WriteFile(cfg.timelineCsv, result.timeline);
  return result;
}
std::string RunResult::Json(bool includeWall) const {
  std::ostringstream o;
  o << std::setprecision(15) << "{\n  \"method\": \"" << config.method
    << "\",\n  \"topology\": \"" << config.topology << "\",\n  \"scenario\": \""
    << config.scenario << "\",\n  \"nodes\": " << nodes
    << ",\n  \"edges\": " << edges << ",\n  \"seed\": " << config.seed
    << ",\n  \"link_rate_mbps\": " << config.linkRateMbps
    << ",\n  \"burst_mult\": " << config.burstMult
    << ",\n  \"sim_seconds\": " << config.simSeconds;
  for (auto &[key, value] : values)
    if (includeWall || key != "wall_time_ms")
      o << ",\n  \"" << key << "\": " << value;
  auto blast = [&](const char *name, const auto &a) {
    o << ",\n  \"" << name << "\": {\"0\": " << a[0] << ", \"1\": " << a[1]
      << ", \"2\": " << a[2] << ", \"3plus\": " << a[3] << '}';
  };
  blast("blast_radius_hop_bytes", blastBytes);
  blast("blast_radius_hop_pkts", blastPackets);
  o << ",\n  \"mean_alt_path_slack_by_hop\": {\"1\": " << slack[0]
    << ", \"2\": " << slack[1] << ", \"3plus\": " << slack[2]
    << "},\n  \"cpu_time_model\": \"virtual_ops\",\n  \"energy_model\": "
       "\"physical_tx_rx_cpu\"\n}\n";
  return o.str();
}
Config ParseCommandLine(int argc, char **argv) {
  Config c;
  CommandLine cmd(__FILE__);
#define ARG(x) cmd.AddValue(#x, #x, c.x)
  ARG(method);
  ARG(topology);
  ARG(scenario);
  ARG(summaryJson);
  ARG(timelineCsv);
  ARG(nodes);
  ARG(seed);
  ARG(numFlows);
  ARG(queuePackets);
  ARG(baM);
  ARG(ctrlDscp);
  ARG(erP);
  ARG(rggRadius);
  ARG(linkRateMbps);
  ARG(linkDelayMs);
  ARG(kappa);
  ARG(c0);
  ARG(simSeconds);
  ARG(warmupSec);
  ARG(sampleMs);
  ARG(burstMult);
  ARG(hotspotShare);
  ARG(baseFlowRateMbps);
  ARG(baseLoadTarget);
  ARG(hotspotNode);
  ARG(sdnControllerNode);
  ARG(numHotspots);
  ARG(shockDurationSec);
  ARG(shockStaggerSec);
  ARG(bootJitterMs);
  ARG(stopOnBreaker);
  ARG(w_p);
  ARG(w_n);
  ARG(w_l);
  ARG(leak);
  ARG(threshold);
  ARG(refractoryMs);
  ARG(memoryDecay);
  ARG(switchGuard);
  ARG(deselBoost);
  ARG(guardSlope);
  ARG(tlvBatch);
  ARG(tlvMaxPayload);
  ARG(enableClosedLoopAlert);
  ARG(alertMode);
  ARG(alertHoldMs);
  ARG(alertStressThresh);
  ARG(alertWindowMs);
  ARG(alertMinFires);
  ARG(alertCooldownMs);
  ARG(alertDelayMs);
  ARG(appCompressScale);
  ARG(disableAccum);
  ARG(disableRefractory);
  ARG(disableMemory);
  ARG(disableGuard);
  ARG(lsaDeltaThreshold);
  ARG(minLsIntervalMs);
  ARG(minLsArrivalMs);
  ARG(lsRefreshMs);
  ARG(spfInitMs);
  ARG(spfHoldMs);
  ARG(spfMaxHoldMs);
  ARG(ecmpSlack);
  ARG(lsaRetransmitMs);
  ARG(dvDeltaThreshold);
  ARG(mraiMs);
  ARG(refreshMs);
  ARG(rfdPenalty);
  ARG(rfdHalfLifeMs);
  ARG(rfdSuppressThresh);
  ARG(rfdReuseThresh);
  ARG(holdDownMs);
  ARG(hysteresis);
  ARG(sdnDeltaThreshold);
  ARG(sdnReportIntervalMs);
  ARG(sdnHeartbeatMs);
  ARG(sdnRetransmitMs);
  ARG(sdnComputeIntervalMs);
  ARG(cpuOpsPerUs);
  ARG(txPowerW);
  ARG(rxPowerW);
  ARG(cpuPowerW);
  ARG(maxControlPackets);
  ARG(coalesceMs);
  ARG(tcpFlowBytes);
#undef ARG
  cmd.Parse(argc, argv);
  if (c.nodes < 2 || c.nodes > 1000 || !c.seed || !c.queuePackets ||
      c.linkRateMbps <= 0 || c.linkDelayMs < 0 || c.sampleMs <= 0 ||
      c.simSeconds <= 0 || c.c0 <= 0 || c.kappa < 0 || c.cpuOpsPerUs <= 0 ||
      c.hotspotShare < 0 || c.hotspotShare > 1 || c.memoryDecay < 0 ||
      c.memoryDecay >= 1 || c.rfdHalfLifeMs <= 0 || c.numFlows > 10000 ||
      c.ctrlDscp > 63 || c.coalesceMs < 0 || c.txPowerW < 0 || c.rxPowerW < 0 ||
      c.cpuPowerW < 0 || !(c.baseLoadTarget > 0 && c.baseLoadTarget <= 1.0) ||
      !(c.sdnRetransmitMs > 0) || !std::isfinite(c.sdnRetransmitMs) ||
      !std::isfinite(c.coalesceMs) ||
      !(c.numHotspots >= 1 && c.numHotspots <= 32) ||
      !(c.shockDurationSec > 0) || !std::isfinite(c.shockDurationSec) ||
      !(c.shockStaggerSec > 0) || !std::isfinite(c.shockStaggerSec) ||
      c.bootJitterMs < 0 || !std::isfinite(c.bootJitterMs) ||
      !std::isfinite(c.txPowerW) || !std::isfinite(c.rxPowerW) ||
      !std::isfinite(c.cpuPowerW) || !std::isfinite(c.cpuOpsPerUs))
    throw std::invalid_argument("invalid numeric configuration");

  const std::set<std::string> methods{"neura", "ospf_te", "ospf_ecmp",
                                      "triggered_dv", "sdn_te"},
      topologies{"er", "ba", "rgg", "abilene", "geant", "grid36"},
      scenarios{"hotspot",         "repeated",     "gray_failure",
                "link_failure",    "tcp_cubic",    "sdn_degraded",
                "multi_hotspot",   "sustained_shift"};
  if (!methods.contains(c.method) || !topologies.contains(c.topology) ||
      !scenarios.contains(c.scenario))
    throw std::invalid_argument("unknown method/topology/scenario");
  return c;
}
} // namespace neura
