#pragma once
#include "wire.h"
#include <algorithm>
#include <cmath>
#include <limits>
#include <map>
#include <queue>
#include <set>
namespace neura {
// Input is exclusively an engine's received LSDB/telemetry database.
using LearnedGraph = std::map<uint16_t, std::vector<LinkRecord>>;
struct SpfResult {
  std::vector<double> dist;
  std::vector<std::vector<uint16_t>> next;
  uint64_t ops = 0;
};
inline SpfResult Dijkstra(const LearnedGraph &graph, uint16_t root,
                          uint16_t nodes, double slack = 0) {
  SpfResult out{
      std::vector<double>(nodes, std::numeric_limits<double>::infinity()),
      std::vector<std::vector<uint16_t>>(nodes), 0};
  using Item = std::pair<double, uint16_t>;
  std::priority_queue<Item, std::vector<Item>, std::greater<Item>> heap;
  out.dist[root] = 0;
  heap.emplace(0, root);
  ++out.ops;
  while (!heap.empty()) {
    auto [du, u] = heap.top();
    heap.pop();
    ++out.ops;
    if (du > out.dist[u] + 1e-9)
      continue;
    auto it = graph.find(u);
    if (it == graph.end())
      continue;
    for (auto l : it->second) {
      ++out.ops;
      if (!(l.flags & 1) || l.neighbor_id >= nodes || l.cost_milli == 0)
        continue;
      auto v = l.neighbor_id;
      double cost = l.cost_milli / 1000.0;
      if (du + cost < out.dist[v] - 1e-9) {
        out.dist[v] = du + cost;
        heap.emplace(out.dist[v], v);
        ++out.ops;
      }
    }
  }
  // Ascending-distance predecessor DAG; positive weights preclude cycles even
  // with slack.
  std::vector<uint16_t> order(nodes);
  for (uint16_t n = 0; n < nodes; ++n)
    order[n] = n;
  std::sort(order.begin(), order.end(), [&](auto a, auto b) {
    return std::pair(out.dist[a], a) < std::pair(out.dist[b], b);
  });
  for (auto u : order) {
    auto it = graph.find(u);
    if (it == graph.end() || !std::isfinite(out.dist[u]))
      continue;
    for (auto l : it->second) {
      ++out.ops;
      auto v = l.neighbor_id;
      if (v >= nodes || !(l.flags & 1) || out.dist[v] <= out.dist[u])
        continue;
      if (out.dist[u] + l.cost_milli / 1000.0 > out.dist[v] + slack + 1e-9)
        continue;
      auto &next = out.next[v];
      if (u == root)
        next.push_back(v);
      else
        next.insert(next.end(), out.next[u].begin(), out.next[u].end());
      std::sort(next.begin(), next.end());
      next.erase(std::unique(next.begin(), next.end()), next.end());
    }
  }
  return out;
}
} // namespace neura
