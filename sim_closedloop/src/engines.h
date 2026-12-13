#pragma once
#include "config.h"
#include "wire.h"
#include <functional>
#include <memory>
#include <vector>
namespace neura {
struct LocalLink {
  uint16_t neighbor = 0;
  bool up = true;
  double cost = 1, rho = 0;
};
// The entire engine capability surface: no nodes, NetDevices, topology or peer
// FIBs.
class IRouter {
public:
  virtual ~IRouter() = default;
  virtual uint16_t Self() const = 0;
  virtual uint16_t Size() const = 0;
  virtual double NowMs() const = 0;
  virtual const std::vector<LocalLink> &Links() const = 0;
  virtual double Stress() const = 0;
  virtual void SetFib(uint16_t dst, std::vector<uint16_t> neighbors) = 0;
  virtual void SendNeighbor(uint16_t neighbor, const Bytes &bytes) = 0;
  virtual void SendTo(uint16_t destination, const Bytes &bytes) = 0;
  virtual void Cpu(uint64_t ops) = 0;
  virtual void Defer(double delayMs, std::function<void()> callback) = 0;
  virtual void ReportStressSpike(uint16_t, double) {}
  virtual void RecordSwitchDiag(int /*hopDelta*/, bool /*onSample*/) {}
};
class IRoutingEngine {
public:
  virtual ~IRoutingEngine() = default;
  virtual void Start() = 0;
  virtual void Sample() = 0;
  virtual void Receive(uint16_t sender, const Bytes &bytes) = 0;
  virtual void LinkChange(uint16_t neighbor, bool up) = 0;
};
std::unique_ptr<IRoutingEngine> MakeNeura(IRouter &, const Config &);
std::unique_ptr<IRoutingEngine> MakeTriggeredDv(IRouter &, const Config &);
std::unique_ptr<IRoutingEngine> MakeOspf(IRouter &, const Config &, bool ecmp);
std::unique_ptr<IRoutingEngine> MakeSdn(IRouter &, const Config &,
                                        uint16_t controller);
// Path-vector mechanics shared by NEURA and DV, with policy in separate files.
struct Candidate {
  bool valid = false, seen = false, suppressed = false;
  double adv_quality = 0, nbr_stress = 0, viability = 0, last_ext_viability = 0,
         accum = 0, memory = 0, refractory_until = 0;
  double penalty = 0, penalty_time = 0;
  uint32_t seq = 0;
  std::vector<uint16_t> path;
};
struct Destination {
  std::vector<Candidate> candidates;
  int incumbent = -1;
  double quality = 0, last_sent_quality = 0, last_sent = -1e9, hold_until = 0,
         hold_quality = -1e9;
  uint32_t seq = 0;
  bool pending = false, flushScheduled = false, active = true;
  std::vector<uint16_t> path, last_sent_path;
};
class PathVectorEngine : public IRoutingEngine {
public:
  PathVectorEngine(IRouter &, const Config &);
  void Start() override;
  void Sample() override;
  void Receive(uint16_t, const Bytes &) override;
  void LinkChange(uint16_t, bool) override;

protected:
  IRouter &r_;
  const Config cfg_;
  std::vector<Destination> dest_;
  virtual bool TickCandidate(Candidate &, const LocalLink &, double) = 0;
  virtual bool Eligible(Candidate &) { return true; }
  virtual bool CanSwitch(const Candidate &, const Candidate &) const = 0;
  virtual bool CanAdopt(const Destination &, const Candidate &) const {
    return true;
  }
  virtual void OnSwitch(Destination &, int, int) = 0;
  virtual void OnInvalid(Destination &, int) {}
  virtual void Emit(uint16_t, bool) = 0;
  virtual void AfterSample(uint16_t) {}
  virtual bool NeedsSample(uint16_t) const { return false; }
  void Evaluate(uint16_t d, bool sample);
  void Advertise(uint16_t d);
  PvUpdatePacket BuildPacket(uint16_t d);
  Bytes Advertisement(uint16_t d);
  void SendBatch(int targetNeighbor, const std::vector<PvUpdatePacket> &entries);
  void FlushBatch(double intervalMs);
  void ProcessUpdate(uint16_t n, const PvUpdatePacket &p);
  void Coalesce(uint16_t d, double intervalMs);
  bool batchFlushScheduled_ = false;
  double lastBatchSent_ = -1e9;
  std::vector<uint16_t> batchPending_;
  std::vector<double> lastHelloReply_;
  std::vector<double> lastSampleCost_;
  std::vector<bool> lastSampleUp_;
  const LocalLink *Link(uint16_t n) const;
};
} // namespace neura
