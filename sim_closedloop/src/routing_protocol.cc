#include "routing_protocol.h"
#include <algorithm>
#include <cmath>
#include <ns3/ipv4-queue-disc-item.h>
#include <ns3/ppp-header.h>
#include <stdexcept>
namespace neura {
using namespace ns3;
NS_OBJECT_ENSURE_REGISTERED(DistributedRoutingProtocol);
Ipv4Address CanonicalIp(uint16_t n) {
  return Ipv4Address((10u << 24) | (200u << 16) | (uint32_t(n / 250) << 8) |
                     (n % 250 + 1));
}
namespace {
int CanonicalNodeId(Ipv4Address ip, uint16_t size) {
  uint32_t v = ip.Get();
  if ((v >> 16) != ((10u << 8) | 200u))
    return -1;
  uint32_t hi = (v >> 8) & 255u;
  uint32_t lo = v & 255u;
  if (lo == 0 || lo > 250)
    return -1;
  uint32_t n = hi * 250u + (lo - 1u);
  return n < size ? int(n) : -1;
}
} // namespace
TypeId DistributedRoutingProtocol::GetTypeId() {
  static TypeId t = TypeId("neura::DistributedRoutingProtocol")
                        .SetParent<Ipv4RoutingProtocol>()
                        .AddConstructor<DistributedRoutingProtocol>();
  return t;
}
void DistributedRoutingProtocol::Configure(
    uint16_t s, uint16_t n, const Config &c, ObserverMetadata observer,
    std::shared_ptr<ControlBudget> budget) {
  self_ = s;
  size_ = n;
  cfg_ = c;
  observer_ = observer;
  budget_ = std::move(budget);
}
void DistributedRoutingProtocol::AddLink(Interface l) {
  interfaces_.push_back(l);
  samples_.push_back({l.peer, true, cfg_.c0, 0});
  linkHoldMs_.push_back(0.0);
  l.device->TraceConnectWithoutContext(
      "PhyTxBegin", MakeCallback(&DistributedRoutingProtocol::PhysicalTx, this)
                        .Bind(interfaces_.size() - 1));
  l.device->TraceConnectWithoutContext(
      "PhyRxEnd", MakeCallback(&DistributedRoutingProtocol::PhysicalRx, this)
                      .Bind(interfaces_.size() - 1));
  l.device->GetQueue()->TraceConnectWithoutContext(
      "Drop", MakeCallback(&DistributedRoutingProtocol::QueueDrop, this));
  if (l.qdisc)
    l.qdisc->TraceConnectWithoutContext(
        "Drop", MakeCallback(&DistributedRoutingProtocol::QueueDiscDrop, this));
}
void DistributedRoutingProtocol::SetEngine(std::unique_ptr<IRoutingEngine> e) {
  engine_ = std::move(e);
}
void DistributedRoutingProtocol::SetManagementRoutes(
    std::map<uint16_t, std::vector<uint16_t>> routes) {
  management_.clear();
  for (auto &[d, ns] : routes)
    for (auto n : ns)
      for (auto &l : interfaces_)
        if (l.peer == n)
          management_[d].push_back(l.index);
}
double DistributedRoutingProtocol::NowMs() const {
  return Simulator::Now().GetSeconds() * 1000;
}
void DistributedRoutingProtocol::Start() {
  socket_ = Socket::CreateSocket(ipv4_->GetObject<Node>(),
                                 UdpSocketFactory::GetTypeId());
  if (socket_->Bind(InetSocketAddress(Ipv4Address::GetAny(), kControlPort)) < 0)
    throw std::runtime_error("control socket bind failed");
  txSocket_ = Socket::CreateSocket(ipv4_->GetObject<Node>(),
                                   UdpSocketFactory::GetTypeId());
  if (txSocket_->Bind(InetSocketAddress(CanonicalIp(self_), 0)) < 0)
    throw std::runtime_error("control TX bind failed");
  txSocket_->SetIpTos(cfg_.ctrlDscp << 2);
  socket_->SetRecvCallback(
      MakeCallback(&DistributedRoutingProtocol::Read, this));
  ipv4_->GetObject<Ipv4L3Protocol>()->TraceConnectWithoutContext(
      "Drop", MakeCallback(&DistributedRoutingProtocol::IpDrop, this));
  started_ = true;
  engine_->Start();
  double firstSample = cfg_.sampleMs;
  if (cfg_.bootJitterMs > 0)
    firstSample +=
        double((uint32_t(self_) * 2654435761u) % 1000) / 1000.0 *
        cfg_.bootJitterMs;
  tick_ = Simulator::Schedule(MilliSeconds(firstSample),
                              &DistributedRoutingProtocol::Sample, this);
}
void DistributedRoutingProtocol::Sample() {
  double sum = 0;
  unsigned up = 0;
  for (std::size_t i = 0; i < interfaces_.size(); ++i) {
    auto &l = interfaces_[i];
    auto &s = samples_[i];
    s.up = ipv4_->IsUp(l.index);
    uint32_t queuedBytes = l.device->GetQueue()->GetNBytes();
    if (l.qdisc)
      queuedBytes += l.qdisc->GetNBytes();
    s.rho = std::min(1.0, double(queuedBytes) / (cfg_.queuePackets * 1000.0));
    s.cost = cfg_.c0 + cfg_.kappa * s.rho;
    if (s.up) {
      sum += s.rho;
      ++up;
    }
  }
  stress_ = up ? sum / up : 0;
  Cpu(interfaces_.size() * 5);
  engine_->Sample();
  if (cfg_.enableClosedLoopAlert && cfg_.alertMode == 1 &&
      NowMs() >= cfg_.warmupSec * 1000.0) {
    for (std::size_t i = 0; i < interfaces_.size(); ++i) {
      if (samples_[i].up && samples_[i].rho >= cfg_.alertStressThresh) {
        linkHoldMs_[i] += cfg_.sampleMs;
        if (linkHoldMs_[i] + 1e-9 >= cfg_.alertHoldMs) {
          uint32_t oif = interfaces_[i].index;
          bool anyEmitted = false;
          for (const auto &[dst, oifs] : fib_) {
            if (std::find(oifs.begin(), oifs.end(), oif) != oifs.end()) {
              if (TryEmitLocalAlert(dst, samples_[i].rho))
                anyEmitted = true;
            }
          }
          if (anyEmitted)
            linkHoldMs_[i] = 0.0;
        }
      } else {
        linkHoldMs_[i] = 0.0;
      }
    }
  }
  tick_ = Simulator::Schedule(MilliSeconds(cfg_.sampleMs),
                              &DistributedRoutingProtocol::Sample, this);
}
void DistributedRoutingProtocol::Defer(double ms, std::function<void()> fn) {
  auto id = nextEvent_++;
  events_.emplace(id, Simulator::Schedule(NanoSeconds(static_cast<int64_t>(
                                              std::ceil(ms * 1e6))),
                                          [this, id, fn = std::move(fn)] {
                                            events_.erase(id);
                                            fn();
                                          }));
}
void DistributedRoutingProtocol::Cpu(uint64_t n) {
  stats_.cpu_ops += n;
  stats_.cpu_time_us += n / cfg_.cpuOpsPerUs;
  double energy = cfg_.cpuPowerW * (n / cfg_.cpuOpsPerUs * 1e-6) * 1e3;
  stats_.energy_cpu_mj += energy;
  stats_.energy_ctrl_mj += energy;
}
void DistributedRoutingProtocol::SetFib(uint16_t d, std::vector<uint16_t> ns) {
  std::vector<uint32_t> next;
  for (auto n : ns)
    for (auto &l : interfaces_)
      if (l.peer == n && ipv4_->IsUp(l.index))
        next.push_back(l.index);
  std::sort(next.begin(), next.end());
  next.erase(std::unique(next.begin(), next.end()), next.end());
  if (fib_[d] != next) {
    fib_[d] = std::move(next);
    double now = Simulator::Now().GetSeconds();
    ++stats_.total_fib_rewrites;
    stats_.burst_fib_rewrites += observer_.InBurst(now);
    stats_.tail_fib_rewrites += now >= observer_.tailStart;
    stats_.late_tail_fib_rewrites += now >= observer_.lateTailStart;
    stats_.last_fib_rewrite_time_s = now;
    if (observer_.recordEvents)
      stats_.fib.push_back({now, self_, d});
    Cpu(1 + fib_[d].size());
  }
}
void DistributedRoutingProtocol::Send(Ipv4Address destination,
                                      const Bytes &bytes) {
  auto p = Create<Packet>(bytes.data(), bytes.size());
  if (observer_.recordEvents)
    stats_.attempts.push_back({Simulator::Now().GetSeconds(), p->GetUid(),
                               self_, uint32_t(28 + bytes.size())});
  txSocket_->SendTo(p, 0, InetSocketAddress(destination, kControlPort));
}
void DistributedRoutingProtocol::SendNeighbor(uint16_t n, const Bytes &b) {
  for (auto &l : interfaces_)
    if (l.peer == n && ipv4_->IsUp(l.index)) {
      Send(l.remote, b);
      return;
    }
}
void DistributedRoutingProtocol::SendTo(uint16_t d, const Bytes &b) {
  Send(CanonicalIp(d), b);
}
void DistributedRoutingProtocol::Read(Ptr<Socket> s) {
  Address from;
  while (auto p = s->RecvFrom(from)) {
    auto ip = InetSocketAddress::ConvertFrom(from).GetIpv4();
    int peer = -1;
    for (auto &l : interfaces_)
      if (l.remote == ip)
        peer = l.peer;
    if (peer < 0)
      peer = CanonicalNodeId(ip, size_);
    if (peer < 0)
      continue;
    Bytes b(p->GetSize());
    p->CopyData(b.data(), b.size());
    try {
      if (b.size() < 3)
        throw std::invalid_argument("short control");
      if (observer_.recordEvents)
        stats_.rx.push_back({Simulator::Now().GetSeconds(), self_, Magic(b),
                             b[2], p->GetUid()});
      engine_->Receive(peer, b);
    } catch (const std::invalid_argument &) {
      ++stats_.malformed_control;
    }
  }
}
void DistributedRoutingProtocol::RecordSwitchDiag(int hopDelta, bool onSample) {
  double now = Simulator::Now().GetSeconds();
  if (now < observer_.preEnd)
    return;
  bool inTail = now >= observer_.tailStart;
  if (hopDelta == 0) {
    ++stats_.switch_equal_hop;
    if (inTail) ++stats_.tail_sw_equal;
  } else if (hopDelta > 0) {
    ++stats_.switch_longer_hop;
    if (inTail) ++stats_.tail_sw_longer;
  } else {
    ++stats_.switch_shorter_hop;
    if (inTail) ++stats_.tail_sw_shorter;
  }
  if (onSample) {
    ++stats_.switch_on_sample;
    if (inTail) ++stats_.tail_sw_sample;
  } else {
    ++stats_.switch_on_rx;
    if (inTail) ++stats_.tail_sw_rx;
  }
}
bool DistributedRoutingProtocol::TryEmitLocalAlert(uint16_t dst,
                                                   double localLinkRho) {
  double now = NowMs();
  auto it = lastAlertMs_.find(dst);
  double last = (it == lastAlertMs_.end()) ? -1e9 : it->second;
  if (now - last < cfg_.alertCooldownMs)
    return false;
  constexpr double kFlowRecencyMs = 500.0;
  std::vector<std::pair<uint16_t, uint16_t>> observed;
  auto fit = localActiveFlows_.find(dst);
  if (fit != localActiveFlows_.end()) {
    for (auto kv = fit->second.begin(); kv != fit->second.end();) {
      if (now - kv->second <= kFlowRecencyMs) {
        observed.push_back(kv->first);
        ++kv;
      } else {
        kv = fit->second.erase(kv);
      }
    }
  }
  if (observed.empty())
    return false;
  lastAlertMs_[dst] = now;
  if (alertSink_)
    alertSink_(self_, dst, localLinkRho, observed);
  return true;
}
void DistributedRoutingProtocol::ReportStressSpike(uint16_t dst,
                                                   double localLinkRho) {
  double now = NowMs();
  lastSpikeTimeMs_ = now;
  if (!cfg_.enableClosedLoopAlert || cfg_.alertMode != 0 ||
      now < cfg_.warmupSec * 1000.0)
    return;
  if (localLinkRho < cfg_.alertStressThresh)
    return;
  auto &hist = recentSpikes_[dst];
  hist.push_back(now);
  hist.erase(std::remove_if(hist.begin(), hist.end(),
                            [&](double t) {
                              return now - t > cfg_.alertWindowMs;
                            }),
             hist.end());
  if (hist.size() >= cfg_.alertMinFires) {
    if (TryEmitLocalAlert(dst, localLinkRho))
      hist.clear();
  }
}
bool DistributedRoutingProtocol::Local(Ipv4Address ip) const {
  for (uint32_t i = 0; i < ipv4_->GetNInterfaces(); ++i)
    for (uint32_t j = 0; j < ipv4_->GetNAddresses(i); ++j)
      if (ipv4_->GetAddress(i, j).GetLocal() == ip)
        return true;
  return false;
}
uint64_t DistributedRoutingProtocol::FlowHash(Ptr<const Packet> p,
                                              const Ipv4Header &h) {
  uint64_t hash = 1469598103934665603ULL;
  auto add = [&](uint32_t v) {
    for (unsigned i = 0; i < 4; ++i) {
      hash ^= (v >> (8 * i)) & 255;
      hash *= 1099511628211ULL;
    }
  };
  add(h.GetSource().Get());
  add(h.GetDestination().Get());
  add(h.GetProtocol());
  if (p && p->GetSize() >= 4 && h.GetFragmentOffset() == 0 &&
      (h.GetProtocol() == 6 || h.GetProtocol() == 17)) {
    uint8_t b[4];
    p->CopyData(b, 4);
    add(uint16_t(b[0]) * 256 + b[1]);
    add(uint16_t(b[2]) * 256 + b[3]);
  }
  hash ^= hash >> 33;
  hash *= 0xff51afd7ed558ccdULL;
  hash ^= hash >> 33;
  hash *= 0xc4ceb9fe1a85ec53ULL;
  hash ^= hash >> 33;
  return hash;
}
Ptr<Ipv4Route> DistributedRoutingProtocol::Via(uint32_t i, Ipv4Address dst,
                                               Ipv4Address src) const {
  auto rt = Create<Ipv4Route>();
  rt->SetGateway(Ipv4Address::GetZero());
  rt->SetDestination(dst);
  static_cast<void>(src);
  rt->SetSource(CanonicalIp(self_));
  rt->SetOutputDevice(ipv4_->GetNetDevice(i));
  for (auto &l : interfaces_)
    if (l.index == i)
      rt->SetGateway(l.remote);
  return rt;
}
Ptr<Ipv4Route> DistributedRoutingProtocol::Lookup(Ptr<const Packet> p,
                                                  const Ipv4Header &h,
                                                  Ptr<NetDevice> oif) {
  auto dst = h.GetDestination();
  if (Local(dst))
    return Via(0, dst, h.GetSource());
  for (auto &l : interfaces_)
    if (l.remote == dst && ipv4_->IsUp(l.index) && (!oif || oif == l.device))
      return Via(l.index, dst, h.GetSource());
  int d = CanonicalNodeId(dst, size_);
  if (d < 0)
    return nullptr;
  bool control = false;
  if (p && h.GetProtocol() == 17 && p->GetSize() >= 8) {
    UdpHeader u;
    p->PeekHeader(u);
    control = u.GetDestinationPort() == kControlPort;
  }
  const auto &table = control && !management_.empty() ? management_ : fib_;
  auto it = table.find(d);
  if (it == table.end())
    return nullptr;
  std::vector<uint32_t> live;
  for (auto i : it->second)
    if (ipv4_->IsUp(i) && (!oif || oif == ipv4_->GetNetDevice(i)))
      live.push_back(i);
  if (live.empty())
    return nullptr;
  auto key = h;
  if (!key.GetSource().IsInitialized() || key.GetSource().IsAny())
    key.SetSource(CanonicalIp(self_));
  auto i = control && !management_.empty()
               ? live.front()
               : live[FlowHash(p, key) % live.size()];
  return Via(i, dst, h.GetSource());
}
Ptr<Ipv4Route>
DistributedRoutingProtocol::RouteOutput(Ptr<Packet> p, const Ipv4Header &h,
                                        Ptr<NetDevice> oif,
                                        Socket::SocketErrno &err) {
  auto rt = Lookup(p, h, oif);
  err = rt ? Socket::ERROR_NOTERROR : Socket::ERROR_NOROUTETOHOST;
  return rt;
}
bool DistributedRoutingProtocol::RouteInput(
    Ptr<const Packet> p, const Ipv4Header &h, Ptr<const NetDevice> in,
    const UnicastForwardCallback &ucb, const MulticastForwardCallback &,
    const LocalDeliverCallback &lcb, const ErrorCallback &) {
  auto i = ipv4_->GetInterfaceForDevice(in);
  if (Local(h.GetDestination())) {
    lcb(p, h, i);
    return true;
  }
  if (!ipv4_->IsForwarding(i))
    return false;
  auto rt = Lookup(p, h, nullptr);
  if (!rt)
    return false;
  ucb(rt, p, h);
  return true;
}
void DistributedRoutingProtocol::NotifyLink(uint32_t i, bool up) {
  for (std::size_t k = 0; k < interfaces_.size(); ++k)
    if (interfaces_[k].index == i) {
      samples_[k].up = up;
      if (started_)
        engine_->LinkChange(interfaces_[k].peer, up);
    }
}
void DistributedRoutingProtocol::NotifyInterfaceUp(uint32_t i) {
  NotifyLink(i, true);
}
void DistributedRoutingProtocol::NotifyInterfaceDown(uint32_t i) {
  NotifyLink(i, false);
}
namespace {
bool Decode(Ptr<const Packet> packet, Ipv4Header &ip, Bytes &b) {
  auto p = packet->Copy();
  PppHeader ppp;
  if (p->GetSize() < 2)
    return false;
  p->RemoveHeader(ppp);
  if (ppp.GetProtocol() != 0x0021 || p->GetSize() < 20)
    return false;
  p->RemoveHeader(ip);
  if (ip.GetProtocol() != 17 || p->GetSize() < 8)
    return false;
  UdpHeader udp;
  p->RemoveHeader(udp);
  if (udp.GetDestinationPort() != kControlPort)
    return false;
  b.resize(p->GetSize());
  p->CopyData(b.data(), b.size());
  return b.size() >= 3;
}
} // namespace
void DistributedRoutingProtocol::ObserveLocalDataPacket(Ptr<const Packet> packet,
                                                        bool hasPpp) {
  if (!cfg_.enableClosedLoopAlert || !packet)
    return;
  auto p = packet->Copy();
  if (hasPpp) {
    PppHeader ppp;
    if (p->GetSize() < 2)
      return;
    p->RemoveHeader(ppp);
    if (ppp.GetProtocol() != 0x0021)
      return;
  }
  if (p->GetSize() < 20)
    return;
  Ipv4Header ip;
  p->RemoveHeader(ip);
  uint8_t proto = ip.GetProtocol();
  if ((proto != 6 && proto != 17) || p->GetSize() < 4 ||
      ip.GetFragmentOffset() != 0)
    return;
  uint8_t b[4];
  p->CopyData(b, 4);
  uint16_t dstPort = uint16_t(b[2]) * 256u + b[3];
  if (proto == 17 && dstPort == kControlPort)
    return;
  int src = CanonicalNodeId(ip.GetSource(), size_);
  int dst = CanonicalNodeId(ip.GetDestination(), size_);
  if (src < 0 || dst < 0)
    return;
  localActiveFlows_[uint16_t(dst)][{uint16_t(src), dstPort}] = NowMs();
}
double DistributedRoutingProtocol::Energy(std::size_t index, uint32_t bytes,
                                          double power) const {
  DataRateValue dr;
  interfaces_[index].device->GetAttribute("DataRate", dr);
  double bps = dr.Get().GetBitRate();
  return power * (8.0 * bytes / bps) * 1e3;
}
void DistributedRoutingProtocol::PhysicalTx(std::size_t index,
                                            Ptr<const Packet> p) {
  Ipv4Header ip;
  Bytes b;
  bool ctrl = Decode(p, ip, b);
  uint32_t bytes = ctrl ? 28 + b.size() : p->GetSize() - 2;
  double now = Simulator::Now().GetSeconds();
  auto &l = interfaces_[index];
  if (observer_.recordEvents)
    stats_.tx.push_back({now, self_, l.peer, ctrl ? Magic(b) : uint16_t(0),
                         ctrl ? b[2] : uint8_t(0), p->GetUid(), bytes, ctrl});
  if (ctrl) {
    stats_.wire_ctrl_bytes += bytes;
    ++stats_.ctrl_packets;
    if (now >= observer_.preStart && now < observer_.preEnd) {
      stats_.pre_shock_ctrl_bytes += bytes;
      ++stats_.pre_shock_ctrl_packets;
    }
    if (observer_.InBurst(now))
      stats_.burst_wire_ctrl_bytes += bytes;
    stats_.blast_radius_hop_bytes[observer_.hotspotHopBucket] += bytes;
    ++stats_.blast_radius_hop_pkts[observer_.hotspotHopBucket];
    double energy = Energy(index, bytes, cfg_.txPowerW);
    stats_.energy_tx_mj += energy;
    stats_.energy_ctrl_mj += energy;
    if (++budget_->transmissions > cfg_.maxControlPackets &&
        cfg_.maxControlPackets) {
      if (!budget_->breakerTripped) {
        budget_->breakerTripped = true;
        budget_->breakerTripTimeS = now;
        Simulator::Stop();
      }
      if (cfg_.stopOnBreaker)
        throw std::runtime_error("circuit breaker: maxControlPackets exceeded");
    }
  } else {
    stats_.data_tx_bytes += bytes;
    if (now >= observer_.loadStart && now < observer_.loadEnd)
      l.load_window_data_bytes += bytes;
    if (cfg_.enableClosedLoopAlert)
      ObserveLocalDataPacket(p, true);
  }
}
void DistributedRoutingProtocol::PhysicalRx(std::size_t index,
                                            Ptr<const Packet> p) {
  Ipv4Header ip;
  Bytes b;
  if (Decode(p, ip, b)) {
    double energy = Energy(index, 28 + b.size(), cfg_.rxPowerW);
    stats_.energy_rx_mj += energy;
    stats_.energy_ctrl_mj += energy;
  }
}
void DistributedRoutingProtocol::QueueDrop(Ptr<const Packet> p) {
  ++stats_.queue_drops;
  Ipv4Header ip;
  Bytes b;
  if (Decode(p, ip, b)) {
    ++stats_.control_queue_drops;
    double now = Simulator::Now().GetSeconds();
    if (now >= observer_.preEnd)
      ++stats_.post_warmup_control_queue_drops;
    if (observer_.InBurst(now))
      ++stats_.burst_control_queue_drops;
  } else if (cfg_.enableClosedLoopAlert) {
    ObserveLocalDataPacket(p, true);
  }
}
void DistributedRoutingProtocol::QueueDiscDrop(Ptr<const QueueDiscItem> item) {
  ++stats_.queue_drops;
  auto ipItem = DynamicCast<const Ipv4QueueDiscItem>(item);
  if (!ipItem)
    return;
  const auto &ip = ipItem->GetHeader();
  uint8_t proto = ip.GetProtocol();
  auto p = ipItem->GetPacket()->Copy();
  if (proto == 17 && p->GetSize() >= 8) {
    UdpHeader udp;
    p->RemoveHeader(udp);
    if (udp.GetDestinationPort() == kControlPort && p->GetSize() >= 3) {
      ++stats_.control_queue_drops;
      double now = Simulator::Now().GetSeconds();
      if (now >= observer_.preEnd)
        ++stats_.post_warmup_control_queue_drops;
      if (observer_.InBurst(now))
        ++stats_.burst_control_queue_drops;
      return;
    }
  }
  if (cfg_.enableClosedLoopAlert && (proto == 6 || proto == 17) &&
      ip.GetFragmentOffset() == 0) {
    auto dp = ipItem->GetPacket();
    if (dp && dp->GetSize() >= 4) {
      uint8_t b[4];
      dp->CopyData(b, 4);
      uint16_t dstPort = uint16_t(b[2]) * 256u + b[3];
      if (!(proto == 17 && dstPort == kControlPort)) {
        int src = CanonicalNodeId(ip.GetSource(), size_);
        int dst = CanonicalNodeId(ip.GetDestination(), size_);
        if (src >= 0 && dst >= 0)
          localActiveFlows_[uint16_t(dst)][{uint16_t(src), dstPort}] = NowMs();
      }
    }
  }
}
void DistributedRoutingProtocol::IpDrop(const Ipv4Header &, Ptr<const Packet>,
                                        Ipv4L3Protocol::DropReason reason,
                                        Ptr<Ipv4>, uint32_t) {
  if (reason == Ipv4L3Protocol::DROP_TTL_EXPIRED)
    ++stats_.ttl_drops;
}
void DistributedRoutingProtocol::PrintRoutingTable(Ptr<OutputStreamWrapper> s,
                                                   Time::Unit) const {
  for (auto &[d, next] : fib_) {
    *s->GetStream() << self_ << " -> " << d << ":";
    for (auto i : next)
      *s->GetStream() << " " << i;
    *s->GetStream() << "\n";
  }
}
void DistributedRoutingProtocol::DoDispose() {
  tick_.Cancel();
  for (auto &[id, event] : events_) {
    static_cast<void>(id);
    event.Cancel();
  }
  events_.clear();
  if (socket_) {
    socket_->SetRecvCallback(MakeNullCallback<void, Ptr<Socket>>());
    socket_->Close();
  }
  socket_ = nullptr;
  if (txSocket_)
    txSocket_->Close();
  txSocket_ = nullptr;
  engine_.reset();
  interfaces_.clear();
  ipv4_ = nullptr;
  Ipv4RoutingProtocol::DoDispose();
}
} // namespace neura
