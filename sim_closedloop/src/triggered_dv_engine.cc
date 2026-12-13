#include "engines.h"
#include <cmath>
namespace neura {
namespace {
class TriggeredDvEngine final : public PathVectorEngine {
public:
  TriggeredDvEngine(IRouter &r, const Config &c) : PathVectorEngine(r, c) {}

private:
  bool TickCandidate(Candidate &c, const LocalLink &l, double) override {
    c.viability = c.adv_quality - l.cost;
    Decay(c);
    return false;
  }
  void Decay(Candidate &c) {
    c.penalty *= std::exp2(-(r_.NowMs() - c.penalty_time) / cfg_.rfdHalfLifeMs);
    if (c.penalty < 1e-6)
      c.penalty = 0.0;
    c.penalty_time = r_.NowMs();
    if (c.suppressed && c.penalty < cfg_.rfdReuseThresh)
      c.suppressed = false;
  }
  bool Eligible(Candidate &c) override {
    Decay(c);
    return !c.suppressed;
  }
  bool CanSwitch(const Candidate &a, const Candidate &b) const override {
    return a.viability >= b.viability + cfg_.hysteresis;
  }
  bool CanAdopt(const Destination &s, const Candidate &c) const override {
    return r_.NowMs() >= s.hold_until || c.viability >= s.hold_quality;
  }
  void OnInvalid(Destination &s, int old) override {
    if (!s.candidates[old].valid) {
      s.hold_until = r_.NowMs() + cfg_.holdDownMs;
      s.hold_quality = s.quality;
    }
  }
  void OnSwitch(Destination &s, int old, int next) override {
    if (old < 0)
      return;
    auto &c = s.candidates[old];
    Decay(c);
    c.penalty += cfg_.rfdPenalty;
    if (c.penalty >= cfg_.rfdSuppressThresh)
      c.suppressed = true;
    if (next < 0 || !c.valid) {
      s.hold_until = r_.NowMs() + cfg_.holdDownMs;
      s.hold_quality = s.quality;
    }
  }
  void Emit(uint16_t d, bool) override {
    if (r_.NowMs() < 1000) {
      Coalesce(d, cfg_.coalesceMs);
      return;
    }
    uint32_t h = (uint32_t(r_.Self()) * 2654435761u) ^
                 (uint32_t(d) * 2246822519u) ^
                 (dest_[d].seq * 3266489917u);
    double factor = 0.75 + 0.25 * (double(h & 0xffffu) / 65535.0);
    Coalesce(d, std::max(cfg_.coalesceMs, cfg_.mraiMs * factor));
  }

  bool NeedsSample(uint16_t d) const override {
    return cfg_.refreshMs > 0 && dest_[d].incumbent >= 0 &&
           r_.NowMs() - dest_[d].last_sent >= cfg_.refreshMs;
  }
  void AfterSample(uint16_t d) override {
    auto &s = dest_[d];
    if (s.incumbent >= 0 &&
        std::abs(s.quality - s.last_sent_quality) >= cfg_.dvDeltaThreshold)
      s.pending = true;
    if (cfg_.refreshMs > 0 && r_.NowMs() - s.last_sent >= cfg_.refreshMs &&
        s.incumbent >= 0)
      s.pending = true;
    if (s.pending)
      Emit(d, false);
  }
};
} // namespace
std::unique_ptr<IRoutingEngine> MakeTriggeredDv(IRouter &r, const Config &c) {
  auto dv = c;
  dv.w_p = 0;
  dv.w_n = 0;
  dv.w_l = 0;
  dv.disableMemory = true;
  return std::make_unique<TriggeredDvEngine>(r, dv);
}
} // namespace neura
