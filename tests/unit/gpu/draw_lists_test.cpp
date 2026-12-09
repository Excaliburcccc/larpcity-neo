// draw.rs's lists of a table's view slots (gpu/draw_lists.h, gpu-draw-6a):
// a list built, found standing, owing work after a count moved, and taken
// again after a staged slot may have moved; read_entry's answers without a
// staged record. Through the templates with a stand-in of what they ask. The
// refdiff mode gpu-draw-lists runs them against the Rust's lines.
#include <array>
#include <format>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "check.h"
#include "larp/gpu/draw_lists.h"

using namespace larp;
namespace dr = larp::gpu::draw;

#define CK(...) CHECK((__VA_ARGS__))

namespace {

struct Fake {
  std::string said;
  std::array<std::array<u64, 4>, 8> records{};
  u32 put_at = 0;
  std::optional<u32> lasts_read;

  u64 writes(u32) { return 0; }
  std::optional<u32> entries(const dr::Described&, std::vector<u32>& out) {
    // Entries 0 and 2 (SRV, UAV) of a table of 3.
    out.push_back(0);
    out.push_back(2 | dr::kTableUav << dr::kTableClassShift);
    return 3;
  }
  std::array<u64, 4> record(u64 h) { return records[h / 32]; }
  std::optional<u32> bytes_word(u64) { return std::nullopt; }
  std::optional<dr::Entry> list_entry(std::optional<u32>, u64 h, dr::ViewKind, bool read,
                                      std::optional<std::pair<dr::Own, u32>>) {
    said += std::format(" e{}{}", h / 32, read ? "r" : "");
    return dr::Entry{static_cast<u32>(0x100 + h / 32), true, dr::Lasts::Counts, dr::Own::None};
  }
  std::optional<dr::Lasts> read_entry(std::optional<u32>, u32 word, u64, dr::ViewKind) {
    said += std::format(" r{:x}", word);
    return dr::Lasts::Counts;
  }
  std::optional<std::pair<usize, u64>> put(std::span<const u32> words) {
    said += std::format(" put{}", words.size());
    put_at += 64;
    return std::pair<usize, u64>{1, put_at};
  }
  void add(u32, u64) {}
};

}  // namespace

TEST(draw_lists_stand) {
  Fake f;
  dr::Built built;
  dr::StandAt s;
  s.part = 1;
  s.list = 2;
  s.live = 3;
  s.heap_key = 4;
  s.table = 0;
  s.described = dr::Described{dr::Described::Kind::Transient, 9};
  s.in_heap = 8;
  s.title_null = 0x3ff;
  const std::array<std::optional<shader::ResourceType>, 1> named{shader::ResourceType::Srv};
  const std::array<u64, 1> bits{1};
  const dr::Reads reads{named, bits, {}};
  // Built: every entry's word taken, the null slot between, put once; both owed.
  CK(dr::stand_by(f, s, reads, built));
  CK(f.said == " e0r e2 put3");
  CK(built.made && built.count == 3 && built.owed == 2);
  CK(built.words == std::vector<u32>{0x100, 0x3ff, 0x102});
  // Standing: the entry the stage reads is worked, the other stays owed.
  f.said.clear();
  CK(dr::stand_by(f, s, reads, built));
  CK(f.said == " r100" && built.owed == 1);
  // A staged slot may have moved: every entry taken again; the words stand, nothing put.
  f.said.clear();
  s.now.moved = 1;
  CK(dr::stand_by(f, s, reads, built));
  CK(f.said == " e0r e2" && built.counts.moved == 1 && built.offset == 64);
  // Another host list: built anew.
  f.said.clear();
  s.list = 5;
  CK(dr::stand_by(f, s, reads, built));
  CK(f.said == " e0r e2 put3" && built.list == 5 && built.offset == 128);
}

namespace {

struct ReadFake {
  std::string said;
  std::optional<int> staged_record(u64) {
    said += " sr";
    return std::nullopt;
  }
  struct Q {
    u32 index;
    bool texture;
  };
  struct T {
    u32 index() const { return 0; }
    int view() const { return 0; }
  };
  std::optional<Q> quick(int) { return std::nullopt; }
  std::optional<usize> numbered(u32) { return std::nullopt; }
  std::optional<T> find(int) { return std::nullopt; }
  std::optional<dr::Steady> readable_taken(const dr::HostList*, dr::ViewKind, const T&) { return std::nullopt; }
  std::optional<int> view(u64 h) {
    said += " vw";
    return h == 0 ? std::nullopt : std::optional<int>(static_cast<int>(h));
  }
  bool is_constant(int v) const { return v == 32; }
  std::optional<dr::Steady> readable(const dr::HostList*, dr::ViewKind, int) {
    said += " rb";
    return dr::Steady{dr::Steady::Kind::Object, false};
  }
};
struct NoSeen {
  struct N {
    bool test(usize) const { return false; }
  } named;
  std::optional<dr::Lasts> ready(const dr::HostList*, usize, dr::ViewKind, bool) { return std::nullopt; }
  void made_ready(const dr::HostList*, usize, dr::Steady) {}
};

}  // namespace

TEST(draw_lists_read_entry) {
  ReadFake a;
  NoSeen seen;
  // Past the heap's end: nothing asked.
  CK(dr::read_entry_by(a, seen, nullptr, std::nullopt, 0, 64, dr::ViewKind::Srv) == dr::Lasts::List);
  CK(a.said.empty());
  // No view, a constant view: stands with the list; a view: readable's answer.
  CK(dr::read_entry_by(a, seen, nullptr, 1u, 0, 0, dr::ViewKind::Srv) == dr::Lasts::List);
  CK(dr::read_entry_by(a, seen, nullptr, 1u, 0, 32, dr::ViewKind::Cbv) == dr::Lasts::List);
  CK(dr::read_entry_by(a, seen, nullptr, 1u, 0, 64, dr::ViewKind::Srv) == dr::Lasts::Opening);
  CK(a.said == " sr vw sr vw sr vw rb");
  CK(dr::entries_to(100, 0) == 4 && dr::entries_to(0, 64) == 0 && dr::entries_to(96, 32) == 2);
}
