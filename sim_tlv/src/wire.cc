#include "wire.h"
#include <bit>
#include <stdexcept>

namespace neura {
namespace {
void Check(bool ok) {
  if (!ok)
    throw std::invalid_argument("malformed control packet");
}
struct Writer {
  Bytes b;
  void U8(uint8_t x) { b.push_back(x); }
  void U16(uint16_t x) {
    U8(x >> 8);
    U8(x & 255);
  }
  void U32(uint32_t x) {
    U16(x >> 16);
    U16(x & 65535);
  }
  void Link(const LinkRecord &l) {
    U16(l.neighbor_id);
    U32(l.cost_milli);
    U16(l.flags);
  }
};
struct Reader {
  std::span<const uint8_t> b;
  std::size_t p = 0;
  uint8_t U8() {
    Check(p < b.size());
    return b[p++];
  }
  uint16_t U16() {
    auto a = U8();
    return uint16_t(a) * 256 + U8();
  }
  uint32_t U32() {
    auto a = U16();
    return uint32_t(a) * 65536 + U16();
  }
  LinkRecord Link() {
    LinkRecord l;
    l.neighbor_id = U16();
    l.cost_milli = U32();
    l.flags = U16();
    return l;
  }
  void End() { Check(p == b.size()); }
};
void PvCheck(const PvUpdatePacket &p) {
  Check(p.msg_type >= 1 && p.msg_type <= 3 && p.stress_milli <= 1000 &&
        p.path.size() <= kMaxPath);
  Check(p.msg_type == PvUpdatePacket::UPDATE
            ? (!p.path.empty() && p.path.front() == p.src_id &&
               p.path.back() == p.dst_id)
            : p.path.empty());
}
} // namespace
uint16_t Magic(std::span<const uint8_t> b) {
  Check(b.size() >= 2);
  return uint16_t(b[0]) * 256 + b[1];
}
Bytes PvUpdatePacket::Serialize() const {
  PvCheck(*this);
  Writer w;
  w.U16(0x4e56);
  w.U8(msg_type);
  w.U8(flags);
  w.U16(src_id);
  w.U16(dst_id);
  w.U32(seq);
  w.U32(std::bit_cast<uint32_t>(metric_milli));
  w.U16(stress_milli);
  w.U8(path.size());
  w.U8(reserved);
  for (auto n : path)
    w.U16(n);
  return w.b;
}
PvUpdatePacket PvUpdatePacket::Deserialize(std::span<const uint8_t> b) {
  Reader r{b};
  Check(r.U16() == 0x4e56);
  PvUpdatePacket p;
  p.msg_type = r.U8();
  p.flags = r.U8();
  p.src_id = r.U16();
  p.dst_id = r.U16();
  p.seq = r.U32();
  p.metric_milli = std::bit_cast<int32_t>(r.U32());
  p.stress_milli = r.U16();
  auto n = r.U8();
  p.reserved = r.U8();
  for (unsigned i = 0; i < n; ++i)
    p.path.push_back(r.U16());
  r.End();
  PvCheck(p);
  return p;
}
Bytes PvBatchPacket::Serialize() const {
  Check(stress_milli <= 1000 && !entries.empty() && entries.size() <= 65535);
  Writer w;
  w.U16(kMagic);
  w.U8(kMsgType);
  w.U8(flags);
  w.U16(src_id);
  w.U16(stress_milli);
  w.U16(uint16_t(entries.size()));
  for (const auto &e : entries) {
    Check(e.msg_type == PvUpdatePacket::UPDATE ||
          e.msg_type == PvUpdatePacket::WITHDRAW);
    PvCheck(e);
    std::size_t val_len = 11 + 2 * e.path.size();
    Check(val_len <= 255);
    w.U8(e.msg_type);
    w.U8(uint8_t(val_len));
    w.U16(e.dst_id);
    w.U32(e.seq);
    w.U32(std::bit_cast<uint32_t>(e.metric_milli));
    w.U8(uint8_t(e.path.size()));
    for (auto n : e.path)
      w.U16(n);
  }
  return w.b;
}
PvBatchPacket PvBatchPacket::Deserialize(std::span<const uint8_t> b) {
  Reader r{b};
  Check(r.U16() == kMagic);
  Check(r.U8() == kMsgType);
  PvBatchPacket batch;
  batch.flags = r.U8();
  batch.src_id = r.U16();
  batch.stress_milli = r.U16();
  Check(batch.stress_milli <= 1000);
  auto count = r.U16();
  Check(count > 0);
  batch.entries.reserve(count);
  for (unsigned i = 0; i < count; ++i) {
    PvUpdatePacket p;
    p.msg_type = r.U8();
    auto val_len = r.U8();
    Check(p.msg_type == PvUpdatePacket::UPDATE ||
          p.msg_type == PvUpdatePacket::WITHDRAW);
    p.src_id = batch.src_id;
    p.stress_milli = batch.stress_milli;
    p.dst_id = r.U16();
    p.seq = r.U32();
    p.metric_milli = std::bit_cast<int32_t>(r.U32());
    auto plen = r.U8();
    Check(val_len == 11 + 2 * plen);
    for (unsigned j = 0; j < plen; ++j)
      p.path.push_back(r.U16());
    PvCheck(p);
    batch.entries.push_back(std::move(p));
  }
  r.End();
  return batch;
}
Bytes OspfLsaPacket::Serialize() const {
  Check(msg_type >= 1 && msg_type <= 3 && links.size() <= 65535 &&
        (msg_type == LSA || links.empty()));
  Writer w;
  w.U16(0x4f53);
  w.U8(msg_type);
  w.U8(flags);
  w.U16(adv_router);
  w.U32(ls_seq);
  w.U16(age_ms);
  w.U16(links.size());
  w.U16(checksum);
  w.U32(reserved);
  for (auto l : links)
    w.Link(l);
  return w.b;
}
OspfLsaPacket OspfLsaPacket::Deserialize(std::span<const uint8_t> b) {
  Reader r{b};
  Check(r.U16() == 0x4f53);
  OspfLsaPacket p;
  p.msg_type = r.U8();
  p.flags = r.U8();
  p.adv_router = r.U16();
  p.ls_seq = r.U32();
  p.age_ms = r.U16();
  auto n = r.U16();
  p.checksum = r.U16();
  p.reserved = r.U32();
  for (unsigned i = 0; i < n; ++i)
    p.links.push_back(r.Link());
  r.End();
  Check(p.msg_type >= 1 && p.msg_type <= 3 &&
        (p.msg_type == LSA || p.links.empty()));
  return p;
}
Bytes SdnControlPacket::Serialize() const {
  Check((msg_type == TELEMETRY && flows.empty()) ||
        (msg_type == FLOW_MOD && links.empty()) ||
        ((msg_type == FLOW_ACK || msg_type == TELEMETRY_ACK) &&
         links.empty() && flows.empty()));
  auto n = msg_type == TELEMETRY ? links.size() : flows.size();
  Check(n <= 65535);
  Writer w;
  w.U16(0x5344);
  w.U8(msg_type);
  w.U8(flags);
  w.U16(node_id);
  w.U32(seq);
  w.U16(n);
  w.U32(reserved);
  for (auto l : links)
    w.Link(l);
  for (auto f : flows) {
    w.U16(f.dst_id);
    w.U16(f.next_hop_id);
    w.U16(f.flags);
  }
  return w.b;
}
SdnControlPacket SdnControlPacket::Deserialize(std::span<const uint8_t> b) {
  Reader r{b};
  Check(r.U16() == 0x5344);
  SdnControlPacket p;
  p.msg_type = r.U8();
  p.flags = r.U8();
  p.node_id = r.U16();
  p.seq = r.U32();
  auto n = r.U16();
  p.reserved = r.U32();
  Check(p.msg_type >= TELEMETRY && p.msg_type <= TELEMETRY_ACK);
  Check(p.msg_type <= FLOW_MOD || n == 0);
  for (unsigned i = 0; i < n; ++i) {
    if (p.msg_type == TELEMETRY)
      p.links.push_back(r.Link());
    else {
      FlowRecord f;
      f.dst_id = r.U16();
      f.next_hop_id = r.U16();
      f.flags = r.U16();
      p.flows.push_back(f);
    }
  }
  r.End();
  return p;
}
} // namespace neura
