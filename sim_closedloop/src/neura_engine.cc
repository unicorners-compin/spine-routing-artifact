#include "engines.h"
#include <algorithm>
#include <cmath>
#include <limits>
#include <set>
namespace neura {
PathVectorEngine::PathVectorEngine(IRouter &r, const Config &c)
    : r_(r), cfg_(c), dest_(r.Size()), lastHelloReply_(r.Size(), -1e9) {
  for (auto &d : dest_)
    d.candidates.resize(r.Size());
}
const LocalLink *PathVectorEngine::Link(uint16_t n) const {
  for (auto &l : r_.Links())
    if (l.neighbor == n)
      return &l;
  return nullptr;
}
void PathVectorEngine::Start() {
  PvUpdatePacket hello;
  hello.msg_type = PvUpdatePacket::HELLO;
  hello.src_id = r_.Self();
  hello.dst_id = r_.Self();
  for (auto &l : r_.Links())
    if (l.up)
      r_.SendNeighbor(l.neighbor, hello.Serialize());
  if (cfg_.bootJitterMs > 0) {
    double jitter =
        double((uint32_t(r_.Self()) * 2654435761u) % 1000) / 1000.0 *
        cfg_.bootJitterMs;
    r_.Defer(jitter, [this] { Advertise(r_.Self()); });
  } else {
    Advertise(r_.Self());
  }
}
PvUpdatePacket PathVectorEngine::BuildPacket(uint16_t d) {
  auto &s = dest_[d];
  PvUpdatePacket p;
  p.src_id = r_.Self();
  p.dst_id = d;
  p.seq = ++s.seq;
  p.stress_milli = std::lround(std::clamp(r_.Stress(), 0.0, 1.0) * 1000);
  if (d == r_.Self()) {
    p.path = {r_.Self()};
    p.metric_milli = 0;
  } else if (s.incumbent < 0)
    p.msg_type = PvUpdatePacket::WITHDRAW;
  else {
    p.path = s.path;
    p.metric_milli = std::lround(s.quality * 1000);
  }
  return p;
}
Bytes PathVectorEngine::Advertisement(uint16_t d) {
  return BuildPacket(d).Serialize();
}
void PathVectorEngine::SendBatch(int targetNeighbor,
                                 const std::vector<PvUpdatePacket> &entries) {
  if (entries.empty())
    return;
  const std::size_t maxPayload =
      std::max<std::size_t>(64, cfg_.tlvMaxPayload);
  std::size_t idx = 0;
  while (idx < entries.size()) {
    PvBatchPacket batch;
    batch.src_id = r_.Self();
    batch.stress_milli =
        std::lround(std::clamp(r_.Stress(), 0.0, 1.0) * 1000);
    std::size_t curBytes = PvBatchPacket::kHeaderBytes;
    while (idx < entries.size()) {
      std::size_t ebytes = PvBatchPacket::EntryBytes(entries[idx]);
      if (!batch.entries.empty() && curBytes + ebytes > maxPayload)
        break;
      curBytes += ebytes;
      batch.entries.push_back(entries[idx]);
      ++idx;
    }
    auto bytes = batch.Serialize();
    if (targetNeighbor >= 0) {
      r_.SendNeighbor(uint16_t(targetNeighbor), bytes);
      r_.Cpu(10 + bytes.size());
    } else {
      for (auto &l : r_.Links())
        if (l.up)
          r_.SendNeighbor(l.neighbor, bytes);
      r_.Cpu(10 + bytes.size() + r_.Links().size());
    }
  }
}
void PathVectorEngine::FlushBatch(double intervalMs) {
  batchFlushScheduled_ = false;
  if (batchPending_.empty())
    return;
  std::vector<PvUpdatePacket> pkts;
  pkts.reserve(batchPending_.size());
  double now = r_.NowMs();
  for (auto d : batchPending_) {
    auto &s = dest_[d];
    if (!s.pending)
      continue;
    pkts.push_back(BuildPacket(d));
    s.pending = false;
    s.last_sent = now;
    s.last_sent_quality = s.quality;
    s.last_sent_path = s.path;
  }
  batchPending_.clear();
  if (!pkts.empty()) {
    SendBatch(-1, pkts);
    lastBatchSent_ = now;
  }
  static_cast<void>(intervalMs);
}
void PathVectorEngine::Advertise(uint16_t d) {
  auto &s = dest_[d];
  auto bytes = Advertisement(d);
  for (auto &l : r_.Links())
    if (l.up)
      r_.SendNeighbor(l.neighbor, bytes);
  s.pending = false;
  s.last_sent = r_.NowMs();
  s.last_sent_quality = s.quality;
  s.last_sent_path = s.path;
  r_.Cpu(10 + bytes.size() + r_.Links().size());
}
void PathVectorEngine::ProcessUpdate(uint16_t n, const PvUpdatePacket &p) {
  auto link = Link(n);
  if (!link || !link->up || p.src_id != n || p.dst_id >= r_.Size())
    return;
  if (p.dst_id == r_.Self())
    return;
  auto &c = dest_[p.dst_id].candidates[n];
  if (c.seen && p.seq <= c.seq)
    return;
  bool first = !c.seen;
  c.seen = true;
  c.seq = p.seq;
  c.adv_quality = p.metric_milli / 1000.0;
  c.nbr_stress = p.stress_milli / 1000.0;
  c.path = p.path;
  std::set<uint16_t> distinct(p.path.begin(), p.path.end());
  c.valid =
      p.msg_type == PvUpdatePacket::UPDATE && p.path.size() < kMaxPath &&
      distinct.size() == p.path.size() &&
      std::find(p.path.begin(), p.path.end(), r_.Self()) == p.path.end() &&
      std::all_of(p.path.begin(), p.path.end(),
                  [&](uint16_t x) { return x < r_.Size(); });
  if (first)
    c.last_ext_viability = c.adv_quality - link->cost - cfg_.w_p * r_.Stress() -
                           cfg_.w_n * c.nbr_stress;
  dest_[p.dst_id].active = true;
  r_.Cpu(12 + p.path.size());
  Evaluate(p.dst_id, false);
}
void PathVectorEngine::Receive(uint16_t n, const Bytes &bytes) {
  uint16_t magic = Magic(bytes);
  if (magic == PvBatchPacket::kMagic) {
    auto batch = PvBatchPacket::Deserialize(bytes);
    auto link = Link(n);
    if (!link || !link->up || batch.src_id != n)
      return;
    for (const auto &p : batch.entries)
      ProcessUpdate(n, p);
    return;
  }
  if (magic != 0x4e56)
    return;
  auto p = PvUpdatePacket::Deserialize(bytes);
  auto link = Link(n);
  if (!link || !link->up || p.src_id != n || p.dst_id >= r_.Size())
    return;
  if (p.msg_type == PvUpdatePacket::HELLO) {
    if (r_.NowMs() - lastHelloReply_[n] < 500)
      return;
    lastHelloReply_[n] = r_.NowMs();
    if (cfg_.tlvBatch) {
      std::vector<PvUpdatePacket> ready;
      for (uint16_t d = 0; d < r_.Size(); ++d)
        if (d == r_.Self() || dest_[d].incumbent >= 0)
          ready.push_back(BuildPacket(d));
      SendBatch(n, ready);
      return;
    }
    // Unicast discovery does not reset broadcast pacing or pending updates.
    if (r_.Size() <= 20) {
      for (uint16_t d = 0; d < r_.Size(); ++d)
        if (d == r_.Self() || dest_[d].incumbent >= 0) {
          auto reply = Advertisement(d);
          r_.SendNeighbor(n, reply);
          r_.Cpu(11 + reply.size());
        }
      return;
    }
    std::vector<uint16_t> ready;
    for (uint16_t d = 0; d < r_.Size(); ++d)
      if (d == r_.Self() || dest_[d].incumbent >= 0)
        ready.push_back(d);
    constexpr std::size_t kBatch = 8;
    for (std::size_t off = 0, batch = 0; off < ready.size();
         off += kBatch, ++batch) {
      std::vector<uint16_t> chunk(
          ready.begin() + off,
          ready.begin() + std::min(ready.size(), off + kBatch));
      auto sendChunk = [this, n, chunk = std::move(chunk)]() {
        auto lnk = Link(n);
        if (!lnk || !lnk->up)
          return;
        for (auto d : chunk)
          if (d == r_.Self() || dest_[d].incumbent >= 0) {
            auto reply = Advertisement(d);
            r_.SendNeighbor(n, reply);
            r_.Cpu(11 + reply.size());
          }
      };
      if (batch == 0)
        sendChunk();
      else
        r_.Defer(batch * 10.0, std::move(sendChunk));
    }
    return;
  }
  ProcessUpdate(n, p);
}
void PathVectorEngine::LinkChange(uint16_t n, bool up) {
  if (up) {
    PvUpdatePacket hello;
    hello.msg_type = PvUpdatePacket::HELLO;
    hello.src_id = hello.dst_id = r_.Self();
    r_.SendNeighbor(n, hello.Serialize());
    return;
  }
  for (uint16_t d = 0; d < r_.Size(); ++d)
    if (d != r_.Self()) {
      dest_[d].candidates[n].valid = false;
      dest_[d].active = true;
      Evaluate(d, false);
    }
}
void PathVectorEngine::Sample() {
  const auto &links = r_.Links();
  r_.Cpu(links.size() * 5);
  bool localActive = r_.Stress() > 1e-6 ||
                     lastSampleCost_.size() != links.size();
  lastSampleCost_.resize(links.size());
  lastSampleUp_.resize(links.size());
  for (std::size_t i = 0; i < links.size(); ++i) {
    if (std::abs(links[i].cost - lastSampleCost_[i]) > 1e-9 ||
        links[i].up != lastSampleUp_[i])
      localActive = true;
    lastSampleCost_[i] = links[i].cost;
    lastSampleUp_[i] = links[i].up;
  }
  for (uint16_t d = 0; d < r_.Size(); ++d)
    if (d != r_.Self()) {
      auto &s = dest_[d];
      if (!(localActive || s.active || s.pending ||
            r_.NowMs() < s.hold_until || NeedsSample(d)))
        continue;
      Evaluate(d, true);
      AfterSample(d);
      s.active = s.pending || r_.NowMs() < s.hold_until ||
                 std::any_of(s.candidates.begin(), s.candidates.end(),
                             [](const Candidate &c) {
                               return c.valid &&
                                      (c.memory > 1e-6 || c.accum > 1e-6 ||
                                       c.penalty > 1e-6 || c.suppressed);
                             });
    }
}
void PathVectorEngine::Evaluate(uint16_t d, bool sample) {
  auto &s = dest_[d];
  int best = -1, bestAny = -1;
  bool pending = false;
  for (auto &l : r_.Links()) {
    auto &c = s.candidates[l.neighbor];
    if (!l.up)
      c.valid = false;
    if (!c.valid)
      continue;
    if (sample) {
      bool fired = TickCandidate(c, l, r_.Stress());
      if (fired)
        r_.ReportStressSpike(d, l.rho);
      pending = fired || pending;
    } else
      c.viability = c.adv_quality - l.cost - cfg_.w_p * r_.Stress() -
                    cfg_.w_n * c.nbr_stress -
                    (cfg_.disableMemory ? 0 : cfg_.w_l * c.memory);
    r_.Cpu(20);
    if (bestAny < 0 || c.viability > s.candidates[bestAny].viability + 1e-9)
      bestAny = l.neighbor;
    if (!Eligible(c))
      continue;
    if (best < 0 || c.viability > s.candidates[best].viability + 1e-9)
      best = l.neighbor;
  }
  int old = s.incumbent;
  bool physInvalid = old >= 0 && !s.candidates[old].valid;
  bool dampedOut = old >= 0 && s.candidates[old].valid &&
                   !Eligible(s.candidates[old]) && best >= 0;
  if (physInvalid)
    OnInvalid(s, old);
  if (old < 0 || physInvalid || dampedOut) {
    int pick = best >= 0 ? best : bestAny;
    s.incumbent = (pick >= 0 && CanAdopt(s, s.candidates[pick])) ? pick : -1;
  } else if (best >= 0 && best != old &&
             CanSwitch(s.candidates[best], s.candidates[old]) &&
             CanAdopt(s, s.candidates[best]))
    s.incumbent = best;
  if (old != s.incumbent) {
    if (old >= 0 && s.incumbent >= 0 && s.candidates[old].valid &&
        s.candidates[s.incumbent].valid) {
      int dh = int(s.candidates[s.incumbent].path.size()) -
               int(s.candidates[old].path.size());
      r_.RecordSwitchDiag(dh, sample);
    }
    OnSwitch(s, old, s.incumbent);
  }
  auto oldPath = s.path;
  s.path.clear();
  if (s.incumbent >= 0) {
    auto &c = s.candidates[s.incumbent];
    s.quality =
        c.adv_quality - Link(s.incumbent)->cost - cfg_.w_p * r_.Stress();
    s.path.push_back(r_.Self());
    s.path.insert(s.path.end(), c.path.begin(), c.path.end());
  } else
    s.quality = -1e6;
  bool changed = old != s.incumbent || oldPath != s.path;
  if (old != s.incumbent)
    r_.SetFib(d, s.incumbent < 0
                     ? std::vector<uint16_t>{}
                     : std::vector<uint16_t>{uint16_t(s.incumbent)});
  if (changed || pending) {
    s.pending = true;
    Emit(d, changed);
  }
}
void PathVectorEngine::Coalesce(uint16_t d, double intervalMs) {
  auto &s = dest_[d];
  if (cfg_.tlvBatch) {
    bool alreadyQueued =
        std::find(batchPending_.begin(), batchPending_.end(), d) !=
        batchPending_.end();
    s.pending = true;
    if (!alreadyQueued)
      batchPending_.push_back(d);
    if (!batchFlushScheduled_) {
      batchFlushScheduled_ = true;
      bool bigBoot = r_.Size() > 50 && r_.NowMs() < 1500.0;
      double eff = intervalMs;
      if (bigBoot) {
        uint32_t h = uint32_t(r_.Self()) * 2654435761u;
        eff = std::max(intervalMs, 40.0 + double(h % 60u));
      }
      double elapsed = r_.NowMs() - lastBatchSent_;
      double delay = (elapsed >= eff) ? intervalMs : std::max(1e-6, eff - elapsed);
      r_.Defer(delay, [this, intervalMs] { FlushBatch(intervalMs); });
    }
    return;
  }
  s.pending = true;
  bool bigBoot = r_.Size() > 50 && r_.NowMs() < 1500.0;
  double eff = intervalMs;
  if (bigBoot) {
    uint32_t h =
        (uint32_t(r_.Self()) * 2654435761u) ^ (uint32_t(d) * 2246822519u);
    eff = std::max(intervalMs, 40.0 + double(h % 120u));
    if (s.last_sent < 0)
      s.last_sent = r_.NowMs() - eff + (1.0 + double((h >> 8) % 60u));
  }
  if (r_.NowMs() - s.last_sent >= eff) {
    Advertise(d);
  } else if (!s.flushScheduled) {
    s.flushScheduled = true;
    // Roundoff near an ns-3 deadline must not schedule an endless zero-delay
    // flush.
    r_.Defer(std::max(1e-6, s.last_sent + eff - r_.NowMs()),
             [this, d, intervalMs] {
               auto &state = dest_[d];
               state.flushScheduled = false;
               if (state.pending)
                 Coalesce(d, intervalMs);
             });
  }
}
namespace {
class NeuraEngine final : public PathVectorEngine {
public:
  using PathVectorEngine::PathVectorEngine;

private:
  bool TickCandidate(Candidate &c, const LocalLink &l, double p) override {
    c.memory = cfg_.disableMemory
                   ? 0
                   : cfg_.memoryDecay * c.memory + (1 - cfg_.memoryDecay) * p;
    if (p <= 1e-6 && c.memory < 1e-6)
      c.memory = 0.0;
    double ext =
        c.adv_quality - l.cost - cfg_.w_p * p - cfg_.w_n * c.nbr_stress;
    double delta = std::max(0.0, c.last_ext_viability - ext);
    c.last_ext_viability = ext;
    c.viability = ext - (cfg_.disableMemory ? 0 : cfg_.w_l * c.memory);
    c.accum = cfg_.disableAccum
                  ? (delta > 0.05 ? cfg_.threshold : 0)
                  : std::max(0.0, c.accum - cfg_.leak + delta + cfg_.w_p * p);
    if (c.accum < 1e-6)
      c.accum = 0.0;
    if (c.accum >= cfg_.threshold &&
        (cfg_.disableRefractory || r_.NowMs() >= c.refractory_until)) {
      c.refractory_until = r_.NowMs() + cfg_.refractoryMs;
      c.accum = 0;
      return true;
    }
    return false;
  }
  bool CanSwitch(const Candidate &a, const Candidate &b) const override {
    return cfg_.disableGuard ||
           a.viability >=
               b.viability + cfg_.switchGuard +
                   cfg_.guardSlope *
                       (r_.Stress() + (cfg_.disableMemory ? 0 : b.memory));
  }
  void OnSwitch(Destination &s, int old, int) override {
    if (old >= 0 && !cfg_.disableMemory)
      s.candidates[old].memory += cfg_.deselBoost;
  }
  void Emit(uint16_t d, bool) override { Coalesce(d, cfg_.coalesceMs); }
};
} // namespace
std::unique_ptr<IRoutingEngine> MakeNeura(IRouter &r, const Config &c) {
  return std::make_unique<NeuraEngine>(r, c);
}
} // namespace neura
