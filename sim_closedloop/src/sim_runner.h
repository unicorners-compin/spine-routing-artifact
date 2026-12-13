#pragma once
#include "routing_protocol.h"
#include "topology.h"
#include <functional>
#include <map>
#include <ns3/node-container.h>
#include <string>
namespace neura {
struct Audit {
  uint64_t pairs = 0, loops = 0, reachable = 0;
};
class SimNetwork {
public:
  SimNetwork(const Config &, const Graph &, bool recordEvents = false,
             double failureTime = 3);
  ~SimNetwork();
  const Config cfg;
  const Graph graph;
  ns3::NodeContainer nodes;
  std::vector<ns3::Ptr<DistributedRoutingProtocol>> routers;
  uint16_t hotspot = 0, controller = 0;
  std::vector<uint16_t> hotspots;
  std::shared_ptr<ControlBudget> budget;
  void Start();
  void RefreshManagementRoutes(int excludeU = -1, int excludeV = -1);
  void Fail(uint16_t u, uint16_t v, bool down = true);
  void Degrade(uint16_t u, double fraction);
  Audit Observe() const;
  uint16_t Peer(uint16_t u, uint32_t interface) const;
};
struct RunOptions {
  Graph graph;
  std::vector<std::pair<uint16_t, uint16_t>> flows;
  double trafficStart = 1, failureTime = 3;
  std::pair<int, int> failureEdge{-1, -1};
  bool applyScenario = true, recordEvents = false;
  std::function<void(SimNetwork &)> setup;
};
struct RunResult {
  Config config;
  uint16_t nodes = 0;
  std::size_t edges = 0;
  std::map<std::string, double> values;
  std::array<uint64_t, 4> blastBytes{}, blastPackets{};
  std::array<double, 3> slack{};
  std::vector<ControlAttempt> controlAttempts;
  std::vector<TxEvent> transmissions;
  std::vector<RxEvent> receptions;
  std::vector<FibEvent> rewrites;
  std::string timeline;
  std::string Json(bool includeWall = true) const;
};
RunResult RunSimulation(Config cfg, const RunOptions &options = {});
Config ParseCommandLine(int argc, char **argv);
} // namespace neura
