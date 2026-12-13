#include "engines.h"
#include "spf.h"
#include <algorithm>
#include <cmath>
#include <map>
#include <set>
#include <tuple>
namespace neura {
namespace {
struct PendingLsa {
  OspfLsaPacket packet;
  double last = 0;
};
class OspfTeEngine final : public IRoutingEngine {
  IRouter &r_;
  Config cfg_;
  bool ecmp_;
  std::map<uint16_t, OspfLsaPacket> lsdb_;
  std::map<uint16_t, double> arrival_;
  std::map<std::pair<uint16_t, uint16_t>, PendingLsa> unacked_;
  double lastOrigin_ = -1e9, spfDue_ = -1, lastChange_ = -1e9, hold_ = 0;
  uint32_t seq_ = 0;
  bool dirty_ = true;
  std::set<uint16_t> discovered_;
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
    for (auto &l : r_.Links())
      if (l.up && discovered_.contains(l.neighbor)) {
        auto it = smoothedCost_.find(l.neighbor);
        double cost = it == smoothedCost_.end() ? l.cost : it->second;
        links.push_back(
            {l.neighbor, uint32_t(std::lround(cost * 1000)), 1});
      }
    return links;
  }
  bool Up(uint16_t n) const {
    for (auto &l : r_.Links())
      if (l.neighbor == n)
        return l.up;
    return false;
  }
  void Send(uint16_t n, const OspfLsaPacket &p) {
    r_.SendNeighbor(n, p.Serialize());
    r_.Cpu(20 + 8 * p.links.size());
  }
  void Flood(const OspfLsaPacket &p, int except = -1) {
    for (auto &l : r_.Links())
      if (l.up && l.neighbor != except) {
        Send(l.neighbor, p);
        unacked_[{l.neighbor, p.adv_router}] = {p, r_.NowMs()};
      }
  }
  void ScheduleSpf() {
    double now = r_.NowMs();
    if (now - lastChange_ > cfg_.spfHoldMs + hold_)
      hold_ = cfg_.spfInitMs;
    else
      hold_ = std::min(cfg_.spfMaxHoldMs, std::max(cfg_.spfHoldMs, hold_ * 2));
    if (spfDue_ < 0) {
      double delay = now < 1000 ? cfg_.spfInitMs : hold_;
      spfDue_ = now + delay;
      r_.Defer(delay, [this] { Spf(); });
    }
    lastChange_ = now;
  }
  void Originate() {
    OspfLsaPacket p;
    p.adv_router = r_.Self();
    p.ls_seq = ++seq_;
    p.links = LocalLinks();
    lsdb_[r_.Self()] = p;
    lastOrigin_ = r_.NowMs();
    dirty_ = false;
    Flood(p);
    ScheduleSpf();
  }
  void Spf() {
    LearnedGraph graph;
    for (auto &[u, p] : lsdb_)
      graph[u] = p.links;
    auto result =
        Dijkstra(graph, r_.Self(), r_.Size(), ecmp_ ? cfg_.ecmpSlack : 0);
    r_.Cpu(result.ops);
    for (uint16_t d = 0; d < r_.Size(); ++d)
      if (d != r_.Self()) {
        auto next = result.next[d];
        if (!ecmp_ && next.size() > 1)
          next.resize(1);
        r_.SetFib(d, std::move(next));
      }
    spfDue_ = -1;
  }

public:
  OspfTeEngine(IRouter &r, const Config &c, bool e)
      : r_(r), cfg_(c), ecmp_(e) {}
  void Start() override {
    OspfLsaPacket p;
    p.msg_type = OspfLsaPacket::HELLO;
    p.adv_router = r_.Self();
    for (auto &l : r_.Links())
      if (l.up)
        Send(l.neighbor, p);
  }
  void Sample() override {
    UpdateSmoothedCosts();
    auto links = LocalLinks();
    auto it = lsdb_.find(r_.Self());
    if (it == lsdb_.end() || links.size() != it->second.links.size())
      dirty_ = true;
    else
      for (std::size_t i = 0; i < links.size(); ++i) {
        auto a = links[i], b = it->second.links[i];
        double delta = std::abs(double(a.cost_milli) - b.cost_milli) / 1000;
        if (a.neighbor_id != b.neighbor_id || a.flags != b.flags ||
            delta >= cfg_.lsaDeltaThreshold ||
            delta / (b.cost_milli / 1000.0) >= cfg_.lsaDeltaThreshold)
          dirty_ = true;
      }
    r_.Cpu(links.size() * 5);
    if ((dirty_ && (r_.NowMs() < 1000 ||
                    r_.NowMs() - lastOrigin_ >= cfg_.minLsIntervalMs)) ||
        r_.NowMs() - lastOrigin_ >= cfg_.lsRefreshMs)
      Originate();
    for (auto itp = unacked_.begin(); itp != unacked_.end();) {
      if (!Up(itp->first.first)) {
        itp = unacked_.erase(itp);
        continue;
      }
      if (r_.NowMs() - itp->second.last >= cfg_.lsaRetransmitMs) {
        Send(itp->first.first, itp->second.packet);
        itp->second.last = r_.NowMs();
      }
      ++itp;
    }
  }
  void Receive(uint16_t n, const Bytes &b) override {
    if (Magic(b) != 0x4f53 || !Up(n))
      return;
    auto p = OspfLsaPacket::Deserialize(b);
    if (p.adv_router >= r_.Size())
      return;
    r_.Cpu(20 + p.links.size() * 3);
    if (p.msg_type == OspfLsaPacket::HELLO) {
      if (discovered_.insert(n).second)
        dirty_ = true;
      return;
    }
    if (p.msg_type == OspfLsaPacket::LSA_ACK) {
      auto it = unacked_.find({n, p.adv_router});
      if (it != unacked_.end() && it->second.packet.ls_seq == p.ls_seq)
        unacked_.erase(it);
      return;
    }
    auto old = lsdb_.find(p.adv_router);
    bool newer = old == lsdb_.end() || p.ls_seq > old->second.ls_seq;
    // Do not ACK a newer LSA rejected by MinLSArrival: reliable retransmission
    // must retry it.
    if (newer && arrival_.contains(p.adv_router) &&
        r_.NowMs() - arrival_[p.adv_router] < cfg_.minLsArrivalMs)
      return;
    OspfLsaPacket ack;
    ack.msg_type = OspfLsaPacket::LSA_ACK;
    ack.adv_router = p.adv_router;
    ack.ls_seq = p.ls_seq;
    Send(n, ack);
    if (!newer || p.adv_router == r_.Self())
      return;
    arrival_[p.adv_router] = r_.NowMs();
    lsdb_[p.adv_router] = p;
    Flood(p, n);
    ScheduleSpf();
  }
  void LinkChange(uint16_t n, bool up) override {
    smoothedCost_.erase(n);
    dirty_ = true;
    if (up) {
      Start();
      return;
    }
    discovered_.erase(n);
    // Only the local incident LSA changes; remote failures arrive by flooding.
    if (r_.NowMs() - lastOrigin_ >= cfg_.minLsIntervalMs)
      Originate();
  }
};
} // namespace
std::unique_ptr<IRoutingEngine> MakeOspf(IRouter &r, const Config &c, bool e) {
  return std::make_unique<OspfTeEngine>(r, c, e);
}
} // namespace neura
