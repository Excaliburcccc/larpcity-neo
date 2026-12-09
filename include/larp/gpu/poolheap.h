// The title's alias pool on the host: its resources' host copies share
// memory where the title has them share physical pages (poolheap.rs).
//
// The title's render targets, the other textures its passes write and its
// pass-lifetime buffers lie in one reservation, the alias pool, whose
// address pages show few physical pages: resources whose passes do not
// overlap are given the same pages. A host copy of memory of its own for
// each resource holds what the addresses come to, not what the pages do.
//
// Here the pool's resources are placed in one heap, and two of them overlap
// in it only if the title has them share a physical page. That restriction
// is what makes the title's own records enough: the title takes a resource
// into use by a barrier from the undefined layout, and at that barrier puts
// every resource that shares a page with it back to undefined, which is what
// D3D12 asks of resources that share memory. The title's pages cannot be
// followed page by page (it gives a resource pages that are not next to each
// other, and a placed resource is one range of its heap), so the layer packs
// them itself under the restriction.
//
// The members are the title's objects at addresses in the pool (member, gone
// at their end). The layout of a reservation is made at the first host copy
// asked for in it (texture, buffer): each member's size and alignment from
// the device, the physical pages under it from the runtime, the members
// packed largest first at the lowest offset where everything they would
// overlap shares a page with them, and a heap of what that comes to. A host
// whose heaps hold one kind of resource gets a heap for targets, one for
// other textures and one for buffers. A member made after the layout, or
// whose description is not the one laid out, gets memory of its own
// (counted).
//
// A placed resource holds its heap (private data), so a layout whose
// reservation the title freed is dropped here and its heap goes with the
// last resource in it.
//
// Sharing is for a card that has no room for a host copy each
// (cardmem::share_pool); with room, nothing here is used.
#pragma once

#include <array>
#include <optional>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

#include "larp/core/base.h"

struct D3D12_RESOURCE_DESC;
struct ID3D12Device;
struct ID3D12Heap;
struct ID3D12Object;
struct ID3D12Resource;

namespace larp::gpu::poolheap {

// The title made `object`, of host description `desc`, at [address, end) (a
// buffer's: its bytes on 64 KiB): a member, if the address is in the pool.
// `casts`: the formats a texture's host copy is made castable to.
void member(usize object, usize address, usize end, const D3D12_RESOURCE_DESC& desc, std::span<const u32> casts);
// `object` at `address` ended.
void gone(usize object, usize address);

// Where a host copy is placed: the heap (a reference of the caller's) and
// the offset in it.
struct Placed {
  ID3D12Heap* heap = nullptr;
  u64 offset = 0;
};
// Where the host copy of the texture at `address`, of host description
// `desc`, is placed. None: it is made with memory of its own.
[[nodiscard]] std::optional<Placed> texture(usize address, const D3D12_RESOURCE_DESC& desc);
// As texture, for the host copy of the buffer at `address` of `size` bytes
// (on 64 KiB).
[[nodiscard]] std::optional<Placed> buffer(usize address, u64 size);
// A placement the host refused: the caller made the copy on its own.
void refused() noexcept;
// `resource`, placed in `heap`, holds it until the host destroys it. False
// where it cannot be made to (said once): the caller lets the resource go
// and makes the copy on its own.
[[nodiscard]] bool hold(ID3D12Resource* resource, ID3D12Heap* heap);
// The description of a host buffer of `size` bytes, as the host's
// unordered-access buffers are made.
void buffer_desc(u64 size, D3D12_RESOURCE_DESC* out) noexcept;

// A 64 KiB page of title memory that shows a physical page: its address and
// that page as two numbers, the same for one physical page at every address
// it is mapped at.
struct Page {
  usize at = 0;
  std::array<usize, 2> page{};
};

struct PoolheapHooks {
  // host::host()'s device, borrowed (null: no host).
  ID3D12Device* (*host_device)() = nullptr;
  // host::name(object, what).
  void (*host_name)(ID3D12Object* object, std::string_view what) = nullptr;
  // regions::pool_range_of(address): the alias pool's reservation that holds
  // it (false: none).
  bool (*regions_pool_range_of)(usize address, usize* start, usize* end) = nullptr;
  // regions::pool_placements(): how many times the title has reserved its
  // alias pool.
  u64 (*regions_pool_placements)() = nullptr;
  // regions::pool_ranges(): the alias pool's reservations now.
  std::vector<std::pair<usize, usize>> (*regions_pool_ranges)() = nullptr;
  // regions::pool_pages(from, to): the pages there that show a physical
  // page, in address order; false where the runtime cannot say without
  // waiting.
  bool (*regions_pool_pages)(usize from, usize to, std::vector<Page>* out) = nullptr;
};
void set_poolheap_hooks(const PoolheapHooks& hooks) noexcept;
[[nodiscard]] const PoolheapHooks& poolheap_hooks() noexcept;

// Fills the hooks of the modules that call into this one: ResourceHooks'
// poolheap_texture, _hold, _refused, _gone and _member.
void install();

namespace detail {

inline constexpr usize kPage = usize{64} << 10;

// A member to lay out: its title memory.
struct Span {
  usize address = 0;
  usize end = 0;
};
// What the device says a member's host copy takes, and which heap it goes
// in.
struct Size {
  u64 size = 0;
  u64 alignment = 0;
  usize heap = 0;
};
// A member laid out: its index among those asked, what it takes, and its
// offset in its heap.
struct One {
  usize index = 0;
  u64 size = 0;
  u64 alignment = 0;
  usize heap = 0;
  u64 offset = 0;
};
struct Packing {
  std::vector<One> ones;
  // Each heap's bytes and alignment.
  std::vector<std::pair<u64, u64>> heaps;
};

// The layout's arithmetic: of `members` (in address order) those with a page
// of `pages` (in address order) under them whose size `size_of(index)` gives
// (none: the device has none for it, and it is left out), packed largest
// first in `heaps_n` heaps, each at the lowest offset (0, or the end of one
// placed) where everything placed that it would overlap shares a page with
// it.
template <class SizeOf>
[[nodiscard]] Packing pack(std::span<const Span> members, std::span<const Page> pages, usize heaps_n, SizeOf&& size_of);

// pack's two halves: the members with pages under them and which of them
// share one (`shares[i * n + j]`), and their offsets.
struct Sharing {
  std::vector<One> ones;
  std::vector<bool> shares;
};
[[nodiscard]] Packing place_all(Sharing sharing, usize heaps_n);
// The indices into `pages` of the pages under [from, to).
[[nodiscard]] std::pair<usize, usize> under(std::span<const Page> pages, usize from, usize to) noexcept;
[[nodiscard]] std::vector<bool> shares_of(const std::vector<std::vector<std::array<usize, 2>>>& pages_of);

template <class SizeOf>
Packing pack(std::span<const Span> members, std::span<const Page> pages, usize heaps_n, SizeOf&& size_of) {
  Sharing sharing;
  // The pages under each one laid out.
  std::vector<std::vector<std::array<usize, 2>>> pages_of;
  for (usize index = 0; index < members.size(); ++index) {
    // One the title gave no pages has no memory of the pool's.
    const auto [first, last] = under(pages, members[index].address, members[index].end);
    if (first == last) continue;
    const std::optional<Size> size = size_of(index);
    if (!size) continue;
    sharing.ones.push_back(One{index, size->size, size->alignment, size->heap, 0});
    std::vector<std::array<usize, 2>>& mine = pages_of.emplace_back();
    for (usize p = first; p < last; ++p) mine.push_back(pages[p].page);
  }
  sharing.shares = shares_of(pages_of);
  return place_all(std::move(sharing), heaps_n);
}

// Since the start: layouts made, textures and buffers placed, host copies
// asked for that the layout does not have (made after it) and whose
// description is not the one laid out, layouts put off as the pages could
// not be asked without waiting, heaps refused, placements refused.
inline constexpr usize kLaidOut = 0, kPlacedTextures = 1, kPlacedBuffers = 2, kLate = 3, kUnlike = 4, kBusy = 5,
                       kNoHeap = 6, kRefused = 7, kCounts = 8;
[[nodiscard]] std::array<u64, kCounts> counts() noexcept;
// Of the layout made last: members, the bytes of a host copy each, the
// heaps' bytes.
[[nodiscard]] std::array<u64, 3> last() noexcept;
// No members, no layouts (tests).
void reset();

}  // namespace detail

}  // namespace larp::gpu::poolheap
