#include "topology.h"
#include <algorithm>
#include <cmath>
#include <queue>
#include <random>
#include <set>
#include <stdexcept>
namespace neura {
std::vector<std::vector<uint16_t>> Graph::Adj() const {
  std::vector<std::vector<uint16_t>> a(nodes);
  for (auto [u, v] : edges) {
    if (u >= nodes || v >= nodes || u == v)
      throw std::invalid_argument("invalid edge");
    a[u].push_back(v);
    a[v].push_back(u);
  }
  for (auto &row : a)
    std::sort(row.begin(), row.end());
  return a;
}
std::vector<int> HopDistancesAdj(const std::vector<std::vector<uint16_t>> &a,
                                 uint16_t s, int x, int y) {
  std::vector<int> d(a.size(), -1);
  std::queue<uint16_t> q;
  d.at(s) = 0;
  q.push(s);
  while (!q.empty()) {
    auto u = q.front();
    q.pop();
    for (auto v : a[u]) {
      if ((u == x && v == y) || (u == y && v == x))
        continue;
      if (d[v] < 0) {
        d[v] = d[u] + 1;
        q.push(v);
      }
    }
  }
  return d;
}
std::vector<int> HopDistances(const Graph &g, uint16_t s, int x, int y) {
  return HopDistancesAdj(g.Adj(), s, x, y);
}
std::vector<std::vector<int>> AllHopDistances(const Graph &g) {
  auto a = g.Adj();
  std::vector<std::vector<int>> dists(g.nodes);
  for (uint16_t d = 0; d < g.nodes; ++d)
    dists[d] = HopDistancesAdj(a, d);
  return dists;
}
bool Graph::Connected(int x, int y) const {
  if (!nodes)
    return false;
  auto d = HopDistances(*this, 0, x, y);
  return std::find(d.begin(), d.end(), -1) == d.end();
}
std::vector<uint16_t>
ShortestPathFromDists(const std::vector<std::vector<uint16_t>> &a,
                      const std::vector<int> &d, uint16_t s, uint16_t t) {
  if (d.at(s) < 0)
    return {};
  std::vector<uint16_t> path{s};
  while (s != t) {
    bool stepped = false;
    for (auto v : a[s])
      if (d[v] == d[s] - 1) {
        s = v;
        stepped = true;
        break;
      }
    if (!stepped)
      return {};
    path.push_back(s);
  }
  return path;
}
std::vector<uint16_t> ShortestPath(const Graph &g, uint16_t s, uint16_t t) {
  return ShortestPathFromDists(g.Adj(), HopDistances(g, t), s, t);
}
Centralities Centrality(const Graph &g) {
  Centralities c{std::vector<double>(g.nodes), std::vector<double>(g.nodes)};
  auto a = g.Adj();
  for (uint16_t s = 0; s < g.nodes; ++s) {
    std::vector<int> d(g.nodes, -1);
    std::vector<double> sigma(g.nodes), delta(g.nodes);
    std::vector<std::vector<uint16_t>> pred(g.nodes);
    std::queue<uint16_t> q;
    std::vector<uint16_t> order;
    d[s] = 0;
    sigma[s] = 1;
    q.push(s);
    while (!q.empty()) {
      auto u = q.front();
      q.pop();
      order.push_back(u);
      for (auto v : a[u]) {
        if (d[v] < 0) {
          d[v] = d[u] + 1;
          q.push(v);
        }
        if (d[v] == d[u] + 1) {
          sigma[v] += sigma[u];
          pred[v].push_back(u);
        }
      }
    }
    double sum = 0;
    for (auto x : d)
      if (x > 0)
        sum += x;
    c.closeness[s] = sum ? double(g.nodes - 1) / sum : 0;
    for (auto i = order.rbegin(); i != order.rend(); ++i) {
      auto w = *i;
      for (auto v : pred[w])
        delta[v] += sigma[v] / sigma[w] * (1 + delta[w]);
      if (w != s)
        c.betweenness[w] += delta[w] / 2;
    }
  }
  return c;
}
std::array<double, 3> AltPathSlack(const Graph &g, uint16_t hot) {
  std::array<double, 3> sum{}, count{};
  auto a = g.Adj();
  std::vector<std::vector<int>> allDists(g.nodes);
  for (uint16_t d = 0; d < g.nodes; ++d)
    allDists[d] = HopDistancesAdj(a, d);
  const auto &h = allDists.at(hot);
  for (uint16_t u = 0; u < g.nodes; ++u) {
    if (h[u] <= 0)
      continue;
    std::vector<std::vector<int>> altByNbr(a[u].size());
    for (uint16_t d = 0; d < g.nodes; ++d) {
      if (u == d || allDists[d][u] <= 0)
        continue;
      int nbrIdx = -1;
      for (std::size_t idx = 0; idx < a[u].size(); ++idx)
        if (allDists[d][a[u][idx]] == allDists[d][u] - 1) {
          nbrIdx = int(idx);
          break;
        }
      if (nbrIdx < 0)
        continue;
      if (altByNbr[nbrIdx].empty())
        altByNbr[nbrIdx] = HopDistancesAdj(a, u, u, a[u][nbrIdx]);
      int altDist = altByNbr[nbrIdx][d];
      if (altDist >= 0) {
        auto b = std::min(3, h[u]) - 1;
        sum[b] += altDist - double(allDists[d][u]);
        ++count[b];
      }
    }
  }
  for (unsigned i = 0; i < 3; ++i)
    if (count[i])
      sum[i] /= count[i];
  return sum;
}
Graph MakeTopology(const Config &c) {
  Graph g{static_cast<uint16_t>(c.nodes), {}};
  if (c.topology == "abilene") {
    // SNDlib: ATLAM5, ATLAng, CHINng, DNVRng, HSTNng, IPLSng,
    // KSCYng, LOSAng, NYCMng, SNVAng, STTLng, WASHng.
    g.nodes = 12;
    g.edges = {{0, 1}, {1, 4}, {1, 5}, {1, 11}, {2, 5},
               {2, 8}, {3, 6}, {3, 9}, {3, 10}, {4, 6},
               {4, 7}, {5, 6}, {7, 9}, {8, 11}, {9, 10}};
  } else if (c.topology == "geant") {
    // DRL-OR-S topology/GEA/Topology.txt, blob
    // 60f470e416cb6a77c9cc40780d3046b7e8e8f1f3. Original 1-based node IDs
    // converted to 0-based; rates/delays use CLI settings.
    g.nodes = 23;
    g.edges = {{9, 2},   {21, 19}, {14, 19}, {2, 13},  {6, 18}, {9, 10},
               {4, 7},   {6, 16},  {2, 10},  {12, 18}, {6, 5},  {7, 8},
               {2, 20},  {9, 15},  {1, 6},   {13, 12}, {1, 12}, {0, 2},
               {12, 16}, {5, 18},  {11, 21}, {0, 6},   {1, 3},  {4, 15},
               {0, 15},  {22, 16}, {8, 14},  {19, 16}, {9, 11}, {1, 17},
               {16, 9},  {20, 6},  {17, 20}, {3, 15},  {1, 22}, {15, 8},
               {1, 11}};
  } else if (c.topology == "grid36") {
    g.nodes = 36;
    for (uint16_t u = 0; u < 36; ++u) {
      if (u % 6 < 5)
        g.edges.emplace_back(u, u + 1);
      if (u < 30)
        g.edges.emplace_back(u, u + 6);
    }
  } else if (c.topology == "ba") {
    if (c.baM < 1 || c.baM >= g.nodes)
      throw std::invalid_argument("baM must be in [1,nodes)");
    std::mt19937 rng(c.seed);
    std::vector<uint16_t> urn;
    for (uint16_t u = 0; u <= c.baM; ++u)
      for (uint16_t v = 0; v < u; ++v) {
        g.edges.emplace_back(v, u);
        urn.push_back(v);
        urn.push_back(u);
      }
    for (uint16_t u = c.baM + 1; u < g.nodes; ++u) {
      std::set<uint16_t> peers;
      while (peers.size() < c.baM)
        peers.insert(urn[rng() % urn.size()]);
      for (auto v : peers) {
        g.edges.emplace_back(v, u);
        urn.push_back(v);
        urn.push_back(u);
      }
    }
  } else if (c.topology == "er" || c.topology == "rgg") {
    for (uint32_t attempt = 0; attempt < 10000; ++attempt) {
      std::seed_seq seed{c.seed, attempt};
      std::mt19937 rng(seed);
      auto uniform = [&] { return double(rng()) / 4294967296.0; };
      g.edges.clear();
      std::vector<std::pair<double, double>> pos;
      if (c.topology == "rgg")
        for (uint16_t u = 0; u < g.nodes; ++u) {
          double x = uniform(), y = uniform();
          pos.emplace_back(x, y);
        }
      for (uint16_t u = 0; u < g.nodes; ++u)
        for (uint16_t v = u + 1; v < g.nodes; ++v) {
          bool edge =
              c.topology == "er"
                  ? uniform() < c.erP
                  : std::hypot(pos[u].first - pos[v].first,
                               pos[u].second - pos[v].second) <= c.rggRadius;
          if (edge)
            g.edges.emplace_back(u, v);
        }
      if (g.Connected())
        return g;
    }
    throw std::runtime_error(
        "cannot generate connected topology after 10000 deterministic retries");
  } else
    throw std::invalid_argument("unknown topology: " + c.topology);
  return g;
}
} // namespace neura
