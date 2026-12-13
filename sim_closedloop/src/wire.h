#pragma once
#include <cstdint>
#include <span>
#include <vector>

namespace neura {
using Bytes = std::vector<uint8_t>;
constexpr uint16_t kControlPort = 49000;
constexpr std::size_t kMaxPath = 64;
struct PvUpdatePacket {
  enum Type : uint8_t { UPDATE = 1, WITHDRAW = 2, HELLO = 3 };
  uint8_t msg_type = UPDATE, flags = 0;
  uint16_t src_id = 0, dst_id = 0;
  uint32_t seq = 0;
  int32_t metric_milli = 0;
  uint16_t stress_milli = 0;
  uint8_t reserved = 0;
  std::vector<uint16_t> path;
  Bytes Serialize() const;
  static PvUpdatePacket Deserialize(std::span<const uint8_t> bytes);
  bool operator==(const PvUpdatePacket &) const = default;
};
struct PvBatchPacket {
  static constexpr uint16_t kMagic = 0x4e57;
  static constexpr uint8_t kMsgType = 4;
  static constexpr std::size_t kHeaderBytes = 10;
  uint8_t flags = 0;
  uint16_t src_id = 0;
  uint16_t stress_milli = 0;
  std::vector<PvUpdatePacket> entries;
  static std::size_t EntryBytes(const PvUpdatePacket &e) {
    return 13 + 2 * e.path.size();
  }
  Bytes Serialize() const;
  static PvBatchPacket Deserialize(std::span<const uint8_t> bytes);
};
struct LinkRecord {
  uint16_t neighbor_id = 0;
  uint32_t cost_milli = 1000;
  uint16_t flags = 1;
  bool operator==(const LinkRecord &) const = default;
};
struct OspfLsaPacket {
  enum Type : uint8_t { LSA = 1, LSA_ACK = 2, HELLO = 3 };
  uint8_t msg_type = LSA, flags = 0;
  uint16_t adv_router = 0;
  uint32_t ls_seq = 0;
  uint16_t age_ms = 0, checksum = 0;
  uint32_t reserved = 0;
  std::vector<LinkRecord> links;
  Bytes Serialize() const;
  static OspfLsaPacket Deserialize(std::span<const uint8_t> bytes);
  bool operator==(const OspfLsaPacket &) const = default;
};
struct FlowRecord {
  uint16_t dst_id = 0, next_hop_id = 0, flags = 1;
  bool operator==(const FlowRecord &) const = default;
};
struct SdnControlPacket {
  enum Type : uint8_t {
    TELEMETRY = 1, FLOW_MOD = 2, FLOW_ACK = 3, TELEMETRY_ACK = 4
  };
  uint8_t msg_type = TELEMETRY, flags = 0;
  uint16_t node_id = 0;
  uint32_t seq = 0, reserved = 0;
  std::vector<LinkRecord> links;
  std::vector<FlowRecord> flows;
  Bytes Serialize() const;
  static SdnControlPacket Deserialize(std::span<const uint8_t> bytes);
  bool operator==(const SdnControlPacket &) const = default;
};
uint16_t Magic(std::span<const uint8_t> bytes);
} // namespace neura
