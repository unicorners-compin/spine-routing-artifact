#pragma once
#include "engines.h"
#include <array>
#include <map>
#include <ns3/internet-module.h>
#include <ns3/point-to-point-module.h>
#include <ns3/queue-disc.h>
namespace neura {
struct TxEvent {
  double time = 0;
  uint16_t node = 0, peer = 0, magic = 0;
  uint8_t type = 0;
  uint64_t uid = 0;
  uint32_t bytes = 0;
  bool control = false;
};
struct FibEvent {
  double time = 0;
  uint16_t node = 0, dst = 0;
};
struct RxEvent {
  double time = 0;
  uint16_t node = 0, magic = 0;
  uint8_t type = 0;
  uint64_t uid = 0;
};
struct ControlAttempt {
  double time = 0;
  uint64_t uid = 0;
  uint16_t node = 0;
  uint32_t bytes = 0;
};
// Offline observer inputs: used only for accounting, never exposed by IRouter.
struct ObserverMetadata {
  uint8_t hotspotHopBucket = 0;
  double preStart = 2, preEnd = 3, tailStart = 6, lateTailStart = 12;
  std::vector<std::pair<double, double>> bursts;
  double loadStart = 2, loadEnd = 3;
  bool recordEvents = false;
  bool InBurst(double t) const {
    for (auto [start, end] : bursts)
      if (t >= start && t < end)
        return true;
    return false;
  }
};
struct ControlBudget {
  uint64_t transmissions = 0;
  bool breakerTripped = false;
  double breakerTripTimeS = -1.0;
};
struct Metrics {
  uint64_t wire_ctrl_bytes = 0, ctrl_packets = 0, cpu_ops = 0, ttl_drops = 0,
           queue_drops = 0, control_queue_drops = 0, post_warmup_control_queue_drops = 0, burst_control_queue_drops = 0, malformed_control = 0;
  uint64_t pre_shock_ctrl_bytes = 0, pre_shock_ctrl_packets = 0,
           burst_wire_ctrl_bytes = 0, total_fib_rewrites = 0,
           burst_fib_rewrites = 0, tail_fib_rewrites = 0,
           late_tail_fib_rewrites = 0, data_tx_bytes = 0,
           alerts_emitted = 0,
           switch_equal_hop = 0, switch_longer_hop = 0,
           switch_shorter_hop = 0, switch_on_sample = 0,
           switch_on_rx = 0,
           tail_sw_equal = 0, tail_sw_longer = 0,
           tail_sw_shorter = 0, tail_sw_sample = 0,
           tail_sw_rx = 0;
  std::array<uint64_t, 4> blast_radius_hop_bytes{}, blast_radius_hop_pkts{};
  double last_fib_rewrite_time_s = 0;
  double cpu_time_us = 0, energy_ctrl_mj = 0, energy_tx_mj = 0,
         energy_rx_mj = 0, energy_cpu_mj = 0;
  std::vector<ControlAttempt> attempts;
  std::vector<TxEvent> tx;
  std::vector<FibEvent> fib;
  std::vector<RxEvent> rx;
};
struct Interface {
  uint16_t peer = 0;
  uint32_t index = 0;
  ns3::Ipv4Address local, remote;
  ns3::Ptr<ns3::PointToPointNetDevice> device;
  ns3::Ptr<ns3::QueueDisc> qdisc;
  uint64_t load_window_data_bytes = 0;
};
ns3::Ipv4Address CanonicalIp(uint16_t);
class DistributedRoutingProtocol final : public ns3::Ipv4RoutingProtocol,
                                         public IRouter {
public:
  static ns3::TypeId GetTypeId();
  void Configure(uint16_t, uint16_t, const Config &, ObserverMetadata,
                 std::shared_ptr<ControlBudget>);
  void AddLink(Interface);
  void SetEngine(std::unique_ptr<IRoutingEngine>);
  void SetManagementRoutes(std::map<uint16_t, std::vector<uint16_t>>);
  void Start();
  uint16_t Self() const override { return self_; }
  uint16_t Size() const override { return size_; }
  double NowMs() const override;
  double Stress() const override { return stress_; }
  const std::vector<LocalLink> &Links() const override { return samples_; }
  void SetFib(uint16_t, std::vector<uint16_t>) override;
  void SendNeighbor(uint16_t, const Bytes &) override;
  void SendTo(uint16_t, const Bytes &) override;
  void Cpu(uint64_t) override;
  void Defer(double, std::function<void()>) override;
  void ReportStressSpike(uint16_t dst, double localStress) override;
  void RecordSwitchDiag(int hopDelta, bool onSample) override;
  void SetAlertSink(
      std::function<void(uint16_t, uint16_t, double,
                         const std::vector<std::pair<uint16_t, uint16_t>> &)>
          sink) {
    alertSink_ = std::move(sink);
  }
  double LastSpikeTimeMs() const { return lastSpikeTimeMs_; }
  const Metrics &Stats() const { return stats_; }
  const std::map<uint16_t, std::vector<uint32_t>> &Fib() const { return fib_; }
  const std::vector<Interface> &Interfaces() const { return interfaces_; }
  ns3::Ptr<ns3::Ipv4Route> RouteOutput(ns3::Ptr<ns3::Packet>,
                                       const ns3::Ipv4Header &,
                                       ns3::Ptr<ns3::NetDevice>,
                                       ns3::Socket::SocketErrno &) override;
  bool RouteInput(ns3::Ptr<const ns3::Packet>, const ns3::Ipv4Header &,
                  ns3::Ptr<const ns3::NetDevice>,
                  const UnicastForwardCallback &,
                  const MulticastForwardCallback &,
                  const LocalDeliverCallback &, const ErrorCallback &) override;
  void NotifyInterfaceUp(uint32_t) override;
  void NotifyInterfaceDown(uint32_t) override;
  void NotifyAddAddress(uint32_t, ns3::Ipv4InterfaceAddress) override {}
  void NotifyRemoveAddress(uint32_t, ns3::Ipv4InterfaceAddress) override {}
  void SetIpv4(ns3::Ptr<ns3::Ipv4> ip) override { ipv4_ = ip; }
  void PrintRoutingTable(ns3::Ptr<ns3::OutputStreamWrapper>,
                         ns3::Time::Unit) const override;
  static uint64_t FlowHash(ns3::Ptr<const ns3::Packet>,
                           const ns3::Ipv4Header &);

private:
  uint16_t self_ = 0, size_ = 0;
  Config cfg_;
  ObserverMetadata observer_;
  std::shared_ptr<ControlBudget> budget_;
  double stress_ = 0;
  bool started_ = false;
  ns3::Ptr<ns3::Ipv4> ipv4_;
  ns3::Ptr<ns3::Socket> socket_, txSocket_;
  std::vector<Interface> interfaces_;
  std::vector<LocalLink> samples_;
  std::vector<double> linkHoldMs_;
  std::unique_ptr<IRoutingEngine> engine_;
  ns3::EventId tick_;
  std::map<uint64_t, ns3::EventId> events_;
  uint64_t nextEvent_ = 0;
  std::map<uint16_t, std::vector<uint32_t>> fib_, management_;
  Metrics stats_;
  double lastSpikeTimeMs_ = -1e9;
  std::map<uint16_t, std::vector<double>> recentSpikes_;
  std::map<uint16_t, double> lastAlertMs_;
  std::map<uint16_t, std::map<std::pair<uint16_t, uint16_t>, double>>
      localActiveFlows_;
  std::function<void(uint16_t, uint16_t, double,
                     const std::vector<std::pair<uint16_t, uint16_t>> &)>
      alertSink_;
  void ObserveLocalDataPacket(ns3::Ptr<const ns3::Packet> p, bool hasPpp);
  bool TryEmitLocalAlert(uint16_t dst, double localLinkRho);
  void DoDispose() override;
  void Sample();
  void Read(ns3::Ptr<ns3::Socket>);
  void NotifyLink(uint32_t, bool);
  void Send(ns3::Ipv4Address, const Bytes &);
  bool Local(ns3::Ipv4Address) const;
  ns3::Ptr<ns3::Ipv4Route> Lookup(ns3::Ptr<const ns3::Packet>,
                                  const ns3::Ipv4Header &,
                                  ns3::Ptr<ns3::NetDevice>);
  ns3::Ptr<ns3::Ipv4Route> Via(uint32_t, ns3::Ipv4Address,
                               ns3::Ipv4Address) const;
  void PhysicalTx(std::size_t, ns3::Ptr<const ns3::Packet>);
  void PhysicalRx(std::size_t, ns3::Ptr<const ns3::Packet>);
  double Energy(std::size_t, uint32_t, double) const;
  void QueueDrop(ns3::Ptr<const ns3::Packet>);
  void QueueDiscDrop(ns3::Ptr<const ns3::QueueDiscItem>);
  void IpDrop(const ns3::Ipv4Header &, ns3::Ptr<const ns3::Packet>,
              ns3::Ipv4L3Protocol::DropReason, ns3::Ptr<ns3::Ipv4>, uint32_t);
};
} // namespace neura
