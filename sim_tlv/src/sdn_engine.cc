#include "engines.h"
#include "spf.h"
#include <cmath>
#include <map>
namespace neura {
namespace {
class SdnTeEngine final : public IRoutingEngine {
  IRouter &r_;
  Config cfg_;
  uint16_t controller_;
  uint32_t seq_ = 0, minCleanSeq_ = 0, flowSeq_ = 0, lastFlowSeq_ = 0;
  double lastReport_ = -1e9, lastCompute_ = -1e9;
  bool dirty_ = true, graphDirty_ = false, telemetryAcked_ = false;
  std::vector<LinkRecord> reported_;
  LearnedGraph observedGraph_;
  std::map<uint16_t, uint32_t> reportSeq_;
  std::map<uint16_t, std::vector<int>> desired_, acked_, lastPushed_;
  std::map<uint16_t, std::vector<uint32_t>> sentSeq_;
  std::map<uint16_t, uint32_t> ackedSeq_;
  std::map<uint16_t, double> lastPush_;
  std::map<uint16_t,
           std::map<uint32_t, std::vector<std::pair<uint16_t, int>>>>
      inFlight_;
  std::map<uint16_t, double> smoothedCost_;
  void UpdateSmoothedCosts() {
    for (auto &l : r_.Links()) {
      auto it = smoothedCost_.find(l.neighbor);
      if (!l.up || it == smoothedCost_.end())
        smoothedCost_[l.neighbor] = l.cost;
      else
        it->second = 0.25 * l.cost + 0.75 * it->second;
    }
  }
  std::vector<LinkRecord> LocalLinks() const {
    std::vector<LinkRecord> links;
    for (auto &l : r_.Links()) {
      auto it = smoothedCost_.find(l.neighbor);
      double cost = (!l.up || it == smoothedCost_.end()) ? l.cost : it->second;
      links.push_back(
          {l.neighbor, uint32_t(std::lround(cost * 1000)), uint16_t(l.up)});
    }
    return links;
  }
  void Report(bool stateChanged) {
    SdnControlPacket p;
    p.node_id = r_.Self();
    p.seq = ++seq_;
    if (stateChanged) {
      reported_ = LocalLinks();
      minCleanSeq_ = seq_;
      dirty_ = false;
    }
    // Retries carry the same state; an ACK for any of them can clean it.
    p.links = reported_;
    lastReport_ = r_.NowMs();
    telemetryAcked_ = false;
    r_.SendTo(controller_, p.Serialize());
    r_.Cpu(16 + p.links.size() * 8);
  }
  bool NeedPush(uint16_t u) {
    const auto &next = desired_.at(u);
    auto &acked = acked_[u];
    if (acked.empty())
      acked.assign(r_.Size(), -1);
    auto &sSeq = sentSeq_[u];
    if (sSeq.empty())
      sSeq.assign(r_.Size(), 0);
    uint32_t aSeq = ackedSeq_[u];
    for (uint16_t d = 0; d < r_.Size(); ++d)
      if (d != u && (next[d] != acked[d] || sSeq[d] > aSeq))
        return true;
    return false;
  }
  void PushDiff(uint16_t u) {
    if (!NeedPush(u))
      return;
    const auto &next = desired_.at(u);
    const auto &acked = acked_[u];
    auto &sSeq = sentSeq_[u];
    uint32_t aSeq = ackedSeq_[u];
    std::vector<std::pair<uint16_t, int>> dirty;
    for (uint16_t d = 0; d < r_.Size(); ++d)
      if (d != u && (next[d] != acked[d] || sSeq[d] > aSeq))
        dirty.emplace_back(d, next[d]);
    if (dirty.empty())
      return;
    constexpr std::size_t kMaxFlowsPerPkt = 200;
    auto &pending = inFlight_[u];
    for (std::size_t off = 0; off < dirty.size(); off += kMaxFlowsPerPkt) {
      std::size_t end = std::min(dirty.size(), off + kMaxFlowsPerPkt);
      SdnControlPacket p;
      p.msg_type = SdnControlPacket::FLOW_MOD;
      p.node_id = u;
      p.seq = ++flowSeq_;
      std::vector<std::pair<uint16_t, int>> sentChunk;
      sentChunk.reserve(end - off);
      for (std::size_t i = off; i < end; ++i) {
        auto [d, n] = dirty[i];
        p.flows.push_back({d, uint16_t(n < 0 ? 65535 : n), uint16_t(n >= 0)});
        sSeq[d] = p.seq;
        sentChunk.emplace_back(d, n);
      }
      pending[p.seq] = std::move(sentChunk);
      // Bound memory even while a switch is unreachable. Expired ACKs are
      // harmless; the latest desired state continues to be retransmitted.
      while (pending.size() > 64)
        pending.erase(pending.begin());
      r_.SendTo(u, p.Serialize());
      r_.Cpu(12 + p.flows.size() * 6);
    }
    lastPushed_[u] = next;
    lastPush_[u] = r_.NowMs();
  }
  void Compute() {
    for (uint16_t u = 0; u < r_.Size(); ++u) {
      auto spf = Dijkstra(observedGraph_, u, r_.Size());
      r_.Cpu(spf.ops);
      auto &next = desired_[u];
      next.assign(r_.Size(), -1);
      for (uint16_t d = 0; d < r_.Size(); ++d)
        if (d != u && !spf.next[d].empty())
          next[d] = spf.next[d].front();
      auto itLast = lastPushed_.find(u);
      bool changedSincePush = (itLast == lastPushed_.end() || itLast->second != next);
      if (changedSincePush || r_.NowMs() - lastPush_[u] >= cfg_.sdnRetransmitMs)
        PushDiff(u);
    }
    graphDirty_ = false;
    lastCompute_ = r_.NowMs();
  }

public:
  SdnTeEngine(IRouter &r, const Config &c, uint16_t controller)
      : r_(r), cfg_(c), controller_(controller) {}
  void Start() override {
    if (cfg_.bootJitterMs > 0) {
      double jitter =
          double((uint32_t(r_.Self()) * 2654435761u) % 1000) / 1000.0 *
          cfg_.bootJitterMs;
      r_.Defer(jitter, [this] { Report(true); });
    } else {
      Report(true);
    }
  }
  void Sample() override {
    UpdateSmoothedCosts();
    auto links = LocalLinks();
    if (links.size() != reported_.size())
      dirty_ = true;
    else
      for (std::size_t i = 0; i < links.size(); ++i)
        if (links[i].flags != reported_[i].flags ||
            std::abs(double(links[i].cost_milli) - reported_[i].cost_milli) /
                    1000 >=
                cfg_.sdnDeltaThreshold)
          dirty_ = true;
    r_.Cpu(links.size() * 5);
    if (dirty_ && r_.NowMs() - lastReport_ >= cfg_.sdnReportIntervalMs)
      Report(true);
    else if ((!telemetryAcked_ &&
              r_.NowMs() - lastReport_ >= cfg_.sdnRetransmitMs) ||
             r_.NowMs() - lastReport_ >= cfg_.sdnHeartbeatMs)
      Report(false);
    if (r_.Self() == controller_) {
      if (graphDirty_ &&
          r_.NowMs() - lastCompute_ >= cfg_.sdnComputeIntervalMs)
        Compute();
      for (const auto &[u, _] : desired_)
        if (NeedPush(u) && r_.NowMs() - lastPush_[u] >= cfg_.sdnRetransmitMs)
          PushDiff(u);
    }
  }
  void Receive(uint16_t sender, const Bytes &b) override {
    if (Magic(b) != 0x5344)
      return;
    auto p = SdnControlPacket::Deserialize(b);
    r_.Cpu(16 + 8 * p.links.size() + 6 * p.flows.size());
    if (p.msg_type == SdnControlPacket::TELEMETRY && r_.Self() == controller_ &&
        sender == p.node_id && p.node_id < r_.Size()) {
      SdnControlPacket ack;
      ack.msg_type = SdnControlPacket::TELEMETRY_ACK;
      ack.node_id = p.node_id;
      ack.seq = p.seq;
      r_.SendTo(sender, ack.Serialize());
      r_.Cpu(8);
      if (p.seq > reportSeq_[p.node_id]) {
        reportSeq_[p.node_id] = p.seq;
        observedGraph_[p.node_id] = p.links;
        graphDirty_ = true;
      }
    } else if (p.msg_type == SdnControlPacket::TELEMETRY_ACK &&
               sender == controller_ && p.node_id == r_.Self() &&
               p.seq >= minCleanSeq_) {
      telemetryAcked_ = true;
    } else if (p.msg_type == SdnControlPacket::FLOW_MOD &&
               sender == controller_ && p.node_id == r_.Self()) {
      if (p.seq > lastFlowSeq_) {
        lastFlowSeq_ = p.seq;
        for (auto f : p.flows)
          if (f.dst_id < r_.Size())
            r_.SetFib(f.dst_id, (f.flags & 1)
                                    ? std::vector<uint16_t>{f.next_hop_id}
                                    : std::vector<uint16_t>{});
      }
      if (p.seq >= lastFlowSeq_) {
        SdnControlPacket ack;
        ack.msg_type = SdnControlPacket::FLOW_ACK;
        ack.node_id = r_.Self();
        ack.seq = p.seq;
        r_.SendTo(controller_, ack.Serialize());
        r_.Cpu(8);
      }
    } else if (p.msg_type == SdnControlPacket::FLOW_ACK &&
               r_.Self() == controller_ && sender == p.node_id &&
               p.node_id < r_.Size()) {
      auto &pending = inFlight_[p.node_id];
      auto it = pending.find(p.seq);
      if (it != pending.end()) {
        auto &ack = acked_[p.node_id];
        if (ack.empty())
          ack.assign(r_.Size(), -1);
        for (auto old = pending.begin(); old != it; ++old)
          for (const auto &entry : old->second)
            ack[entry.first] = -2;
        for (const auto &entry : it->second)
          ack[entry.first] = entry.second;
        ackedSeq_[p.node_id] = std::max(ackedSeq_[p.node_id], p.seq);
        pending.erase(pending.begin(), std::next(it));
      }
    }
  }
  void LinkChange(uint16_t n, bool) override {
    smoothedCost_.erase(n);
    dirty_ = true;
    if (r_.NowMs() - lastReport_ >= cfg_.sdnReportIntervalMs)
      Report(true);
  }
};
} // namespace
std::unique_ptr<IRoutingEngine> MakeSdn(IRouter &r, const Config &c,
                                        uint16_t controller) {
  return std::make_unique<SdnTeEngine>(r, c, controller);
}
} // namespace neura
