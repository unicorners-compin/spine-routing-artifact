#pragma once
#include "config.h"
#include <array>
#include <utility>
#include <vector>
namespace neura {
struct Graph {
  uint16_t nodes = 0;
  std::vector<std::pair<uint16_t, uint16_t>> edges;
  std::vector<std::vector<uint16_t>> Adj() const;
  bool Connected(int skipU = -1, int skipV = -1) const;
};
Graph MakeTopology(const Config &);
std::vector<int> HopDistancesAdj(const std::vector<std::vector<uint16_t>> &,
                                 uint16_t, int skipU = -1, int skipV = -1);
std::vector<int> HopDistances(const Graph &, uint16_t, int skipU = -1,
                              int skipV = -1);
std::vector<std::vector<int>> AllHopDistances(const Graph &);
std::vector<uint16_t>
ShortestPathFromDists(const std::vector<std::vector<uint16_t>> &,
                      const std::vector<int> &, uint16_t, uint16_t);
std::vector<uint16_t> ShortestPath(const Graph &, uint16_t, uint16_t);
struct Centralities {
  std::vector<double> betweenness, closeness;
};
Centralities Centrality(const Graph &);
std::array<double, 3> AltPathSlack(const Graph &, uint16_t);
} // namespace neura
