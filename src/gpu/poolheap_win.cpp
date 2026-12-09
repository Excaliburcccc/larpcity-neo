#include "larp/gpu/poolheap.h"

#include <windows.h>
#include <d3d12.h>

#include <algorithm>
#include <atomic>
#include <format>
#include <map>
#include <mutex>
#include <tuple>
#include <unordered_map>

#include "larp/core/log.h"
#include "larp/gpu/cardmem.h"
#include "larp/gpu/hostmem.h"
#include "larp/gpu/resource.h"

namespace larp::gpu::poolheap {
namespace {

using namespace detail;

constexpr std::string_view kModule = "larp_gpu::poolheap";

PoolheapHooks g_hooks;

// A title object at an address of the pool.
struct Member {
  // The object (several may be made at one address; the last is the member).
  usize object = 0;
  // The end of its title memory.
  usize end = 0;
  // Its host copy's description (a buffer's: its bytes on 64 KiB), and the
  // formats a texture's host copy is made castable to.
  D3D12_RESOURCE_DESC desc{};
  std::vector<u32> casts;
};

// Where a member's host copy lies.
struct Place {
  usize heap = 0;
  u64 offset = 0;
  D3D12_RESOURCE_DESC desc{};
};

using Range = std::pair<usize, usize>;

// A reservation's layout.
struct Layout {
  Range range;
  // Which placement of the pool it is of.
  u64 placement = 0;
  std::vector<ID3D12Heap*> heaps;
  std::unordered_map<usize, Place> places;

  Layout() = default;
  Layout(Layout&& other) noexcept = default;
  Layout& operator=(Layout&& other) noexcept {
    if (this != &other) {
      release();
      range = other.range;
      placement = other.placement;
      heaps = std::move(other.heaps);
      places = std::move(other.places);
      other.heaps.clear();
    }
    return *this;
  }
  ~Layout() { release(); }
  void release() noexcept {
    for (ID3D12Heap* heap : heaps) heap->Release();
    heaps.clear();
  }
};

struct State {
  // By address.
  std::map<usize, Member> members;
  std::vector<Layout> layouts;
  // Reservations (with their placement) no heap could be made for: not
  // tried again.
  std::vector<std::tuple<usize, usize, u64>> refused;
};

// Taken under a texture's own lock; under it only the reservations' lock is
// taken, and the runtime's table of pages is asked without waiting for it.
std::mutex g_mu;
std::optional<State> g_state;

std::atomic<u64> g_count[kCounts];
std::atomic<u64> g_last[3];

std::optional<Range> pool_range_of(usize address) {
  Range r;
  if (g_hooks.regions_pool_range_of == nullptr || !g_hooks.regions_pool_range_of(address, &r.first, &r.second))
    return std::nullopt;
  return r;
}

bool same(const D3D12_RESOURCE_DESC& a, const D3D12_RESOURCE_DESC& b) noexcept {
  return a.Dimension == b.Dimension && a.Width == b.Width && a.Height == b.Height &&
         a.DepthOrArraySize == b.DepthOrArraySize && a.MipLevels == b.MipLevels && a.Format == b.Format &&
         a.SampleDesc.Count == b.SampleDesc.Count && a.SampleDesc.Quality == b.SampleDesc.Quality && a.Flags == b.Flags;
}

enum class Why : u8 { Busy, NoHeap };

// Which heap a resource of `desc` goes in on a host whose heaps hold one
// kind: targets, other textures, buffers.
usize kind(const D3D12_RESOURCE_DESC& desc) noexcept {
  if (desc.Dimension == D3D12_RESOURCE_DIMENSION_BUFFER) return 2;
  if ((desc.Flags & (D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET | D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL)) != 0) return 0;
  return 1;
}

constexpr u64 next_multiple_of(u64 v, u64 of) noexcept { return (v + of - 1) / of * of; }

// The size and alignment of a texture of `desc` made castable to `casts`,
// where there are any and the host has the call that says.
std::optional<std::pair<u64, u64>> castable_info(ID3D12Device* host, const D3D12_RESOURCE_DESC& desc,
                                                 const std::vector<u32>& casts) {
#ifdef __ID3D12Device12_INTERFACE_DEFINED__
  if (casts.empty()) return std::nullopt;
  ID3D12Device12* device = nullptr;
  if (FAILED(host->QueryInterface(__uuidof(ID3D12Device12), reinterpret_cast<void**>(&device))) || device == nullptr)
    return std::nullopt;
  D3D12_RESOURCE_DESC1 desc1{};
  desc1.Dimension = desc.Dimension;
  desc1.Alignment = desc.Alignment;
  desc1.Width = desc.Width;
  desc1.Height = desc.Height;
  desc1.DepthOrArraySize = desc.DepthOrArraySize;
  desc1.MipLevels = desc.MipLevels;
  desc1.Format = desc.Format;
  desc1.SampleDesc = desc.SampleDesc;
  desc1.Layout = desc.Layout;
  desc1.Flags = desc.Flags;
  std::vector<DXGI_FORMAT> formats;
  formats.reserve(casts.size());
  for (const u32 f : casts) formats.push_back(static_cast<DXGI_FORMAT>(f));
  const UINT32 count = static_cast<UINT32>(formats.size());
  const DXGI_FORMAT* const list = formats.data();
  // One description, its one list of `count` formats.
  const D3D12_RESOURCE_ALLOCATION_INFO info = device->GetResourceAllocationInfo3(0, 1, &desc1, &count, &list, nullptr);
  device->Release();
  if (info.SizeInBytes == UINT64_MAX || info.Alignment == 0) return std::nullopt;
  return std::pair(info.SizeInBytes, info.Alignment);
#else
  (void)host;
  (void)desc;
  (void)casts;
  return std::nullopt;
#endif
}

// The layout of reservation `range`, the pool's `placement`th, for
// `members` (the header's comment).
std::optional<Why> lay_out(const std::map<usize, Member>& members, Range range, u64 placement, Layout* out) {
  ID3D12Device* const host = g_hooks.host_device != nullptr ? g_hooks.host_device() : nullptr;
  if (host == nullptr) return Why::NoHeap;
  std::vector<Page> pages;
  if (g_hooks.regions_pool_pages == nullptr || !g_hooks.regions_pool_pages(range.first, range.second, &pages))
    return Why::Busy;
  D3D12_FEATURE_DATA_D3D12_OPTIONS options{};
  const bool one_heap = SUCCEEDED(host->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS, &options, sizeof options)) &&
                        options.ResourceHeapTier >= D3D12_RESOURCE_HEAP_TIER_2;
  std::vector<Span> spans;
  std::vector<const Member*> of;
  const auto first = members.lower_bound(range.first), last = members.lower_bound(range.second);
  for (auto it = first; it != last; ++it) {
    spans.push_back(Span{it->first, it->second.end});
    of.push_back(&it->second);
  }
  const usize heaps_n = one_heap ? 1 : 3;
  const Packing packing = pack(spans, pages, heaps_n, [&](usize index) -> std::optional<Size> {
    const Member& m = *of[index];
    const usize heap = one_heap ? 0 : kind(m.desc);
    if (m.desc.Dimension == D3D12_RESOURCE_DIMENSION_BUFFER) return Size{next_multiple_of(m.desc.Width, kPage), kPage, heap};
    const D3D12_RESOURCE_ALLOCATION_INFO info = host->GetResourceAllocationInfo(0, 1, &m.desc);
    if (info.SizeInBytes == UINT64_MAX || info.Alignment == 0) return std::nullopt;
    // What it takes made castable, where the host says: no less than that.
    const auto castable = castable_info(host, m.desc, m.casts);
    return Size{std::max(info.SizeInBytes, castable ? castable->first : 0),
                std::max({info.Alignment, castable ? castable->second : 0, u64{kPage}}), heap};
  });
  static constexpr D3D12_HEAP_FLAGS kFlags[3] = {D3D12_HEAP_FLAG_ALLOW_ONLY_RT_DS_TEXTURES,
                                                 D3D12_HEAP_FLAG_ALLOW_ONLY_NON_RT_DS_TEXTURES,
                                                 D3D12_HEAP_FLAG_ALLOW_ONLY_BUFFERS};
  Layout layout;
  layout.range = range;
  layout.placement = placement;
  u64 held = 0;
  for (usize n = 0; n < packing.heaps.size(); ++n) {
    D3D12_HEAP_DESC desc{};
    desc.SizeInBytes = packing.heaps[n].first;
    desc.Properties.Type = D3D12_HEAP_TYPE_DEFAULT;
    desc.Alignment = packing.heaps[n].second;
    desc.Flags = one_heap ? D3D12_HEAP_FLAG_NONE : kFlags[n];
    ID3D12Heap* heap = nullptr;
    const HRESULT made = host->CreateHeap(&desc, __uuidof(ID3D12Heap), reinterpret_cast<void**>(&heap));
    if (FAILED(made) || heap == nullptr) {
      log_text(Level::Warn, kModule,
               std::format("alias pool: no heap for its host copies: each gets memory of its own error={:#010x} "
                           "bytes={}",
                           static_cast<u32>(made), desc.SizeInBytes));
      return Why::NoHeap;
    }
    hostmem::heap(hostmem::Pool::AliasPool, heap);
    if (g_hooks.host_name != nullptr)
      g_hooks.host_name(heap, std::format("the alias pool {:#x}+{:#x}, heap {}", range.first, range.second - range.first, n));
    held += desc.SizeInBytes;
    layout.heaps.push_back(heap);
  }
  u64 own = 0;
  for (const One& o : packing.ones) own += o.size;
  g_count[kLaidOut].fetch_add(1, std::memory_order_relaxed);
  g_last[0].store(packing.ones.size(), std::memory_order_relaxed);
  g_last[1].store(own, std::memory_order_relaxed);
  g_last[2].store(held, std::memory_order_relaxed);
  if (log_cap() >= Level::Debug)
    log_text(Level::Debug, kModule,
             std::format("alias pool: {:#x}+{:#x} laid out on the host: {} members of {} with pages under them, {} MB "
                         "with memory of its own each, {} MB in {} heap(s), members overlapping only where the title "
                         "has them share a page",
                         range.first, range.second - range.first, packing.ones.size(), spans.size(), own >> 20,
                         held >> 20, layout.heaps.size()));
  for (const One& o : packing.ones) layout.places[spans[o.index].address] = Place{o.heap, o.offset, of[o.index]->desc};
  *out = std::move(layout);
  return std::nullopt;
}

std::optional<Placed> place(usize address, const D3D12_RESOURCE_DESC& desc) {
  const std::optional<Range> range = pool_range_of(address);
  if (!range) return std::nullopt;
  if (!cardmem::share_pool()) return std::nullopt;
  const u64 placement = g_hooks.regions_pool_placements != nullptr ? g_hooks.regions_pool_placements() : 0;
  const std::lock_guard guard(g_mu);
  if (!g_state) return std::nullopt;
  State& s = *g_state;
  const auto is = [&](const Layout& l) { return l.range == *range && l.placement == placement; };
  if (std::none_of(s.layouts.begin(), s.layouts.end(), is)) {
    // The layouts of placements before this one go, and of reservations the
    // title freed: their heaps stay with what is still placed in them.
    const std::vector<Range> live = g_hooks.regions_pool_ranges != nullptr ? g_hooks.regions_pool_ranges() : std::vector<Range>{};
    const auto lives = [&](Range r) { return std::find(live.begin(), live.end(), r) != live.end(); };
    std::erase_if(s.layouts, [&](const Layout& l) { return !(l.placement == placement && lives(l.range)); });
    std::erase_if(s.refused, [&](const auto& r) {
      return !(std::get<2>(r) == placement && lives(Range{std::get<0>(r), std::get<1>(r)}));
    });
    const std::tuple<usize, usize, u64> key{range->first, range->second, placement};
    if (std::find(s.refused.begin(), s.refused.end(), key) != s.refused.end()) return std::nullopt;
    Layout layout;
    if (const std::optional<Why> why = lay_out(s.members, *range, placement, &layout)) {
      if (*why == Why::Busy) {
        g_count[kBusy].fetch_add(1, std::memory_order_relaxed);
      } else {
        g_count[kNoHeap].fetch_add(1, std::memory_order_relaxed);
        s.refused.push_back(key);
      }
      return std::nullopt;
    }
    s.layouts.push_back(std::move(layout));
  }
  const auto layout = std::find_if(s.layouts.begin(), s.layouts.end(), is);
  if (layout == s.layouts.end()) return std::nullopt;
  const auto found = layout->places.find(address);
  if (found == layout->places.end()) {
    g_count[kLate].fetch_add(1, std::memory_order_relaxed);
    return std::nullopt;
  }
  if (!same(found->second.desc, desc)) {
    g_count[kUnlike].fetch_add(1, std::memory_order_relaxed);
    return std::nullopt;
  }
  ID3D12Heap* const heap = layout->heaps[found->second.heap];
  heap->AddRef();
  return Placed{heap, found->second.offset};
}

}  // namespace

namespace detail {

std::pair<usize, usize> under(std::span<const Page> pages, usize from, usize to) noexcept {
  const usize floor = from & ~(kPage - 1);
  const usize first = static_cast<usize>(
      std::partition_point(pages.begin(), pages.end(), [&](const Page& p) { return p.at < floor; }) - pages.begin());
  usize last = first;
  while (last < pages.size() && pages[last].at < to) ++last;
  return {first, last};
}

std::vector<bool> shares_of(const std::vector<std::vector<std::array<usize, 2>>>& pages_of) {
  const usize n = pages_of.size();
  std::map<std::array<usize, 2>, std::vector<usize>> by_page;
  for (usize i = 0; i < n; ++i)
    for (const auto& page : pages_of[i]) by_page[page].push_back(i);
  std::vector<bool> shares(n * n, false);
  for (const auto& [page, there] : by_page)
    for (const usize i : there)
      for (const usize j : there) shares[i * n + j] = i != j;
  return shares;
}

Packing place_all(Sharing sharing, usize heaps_n) {
  std::vector<One>& ones = sharing.ones;
  const usize n = ones.size();
  // Largest first, each at the lowest offset (0, or the end of one placed)
  // where everything placed that it would overlap shares a page with it.
  std::vector<usize> order(n);
  for (usize i = 0; i < n; ++i) order[i] = i;
  // (The ones are in address order: equal sizes stay so.)
  std::stable_sort(order.begin(), order.end(), [&](usize a, usize b) { return ones[a].size > ones[b].size; });
  struct Taken {
    u64 from, to;
    usize one;
  };
  std::vector<std::vector<Taken>> placed(heaps_n);
  std::vector<std::vector<u64>> ends(heaps_n, std::vector<u64>{0});
  for (const usize i : order) {
    One& one = ones[i];
    std::vector<Taken>& there = placed[one.heap];
    u64 at = 0;
    for (const u64 end : ends[one.heap]) {
      const u64 candidate = next_multiple_of(end, one.alignment);
      if (std::all_of(there.begin(), there.end(), [&](const Taken& t) {
            return t.to <= candidate || t.from >= candidate + one.size || sharing.shares[i * n + t.one];
          })) {
        at = candidate;
        break;
      }
    }
    one.offset = at;
    there.push_back(Taken{at, at + one.size, i});
    const u64 end = at + one.size;
    std::vector<u64>& sorted = ends[one.heap];
    const auto spot = std::lower_bound(sorted.begin(), sorted.end(), end);
    if (spot == sorted.end() || *spot != end) sorted.insert(spot, end);
  }
  Packing out;
  for (const std::vector<Taken>& there : placed) {
    u64 top = 0, alignment = 0;
    for (const Taken& t : there) {
      top = std::max(top, t.to);
      alignment = std::max(alignment, ones[t.one].alignment);
    }
    if (there.empty()) alignment = kPage;
    top = next_multiple_of(std::max<u64>(top, kPage), kPage);
    out.heaps.emplace_back(next_multiple_of(top, alignment), alignment);
  }
  out.ones = std::move(ones);
  return out;
}

std::array<u64, kCounts> counts() noexcept {
  std::array<u64, kCounts> c{};
  for (usize i = 0; i < kCounts; ++i) c[i] = g_count[i].load(std::memory_order_relaxed);
  return c;
}

std::array<u64, 3> last() noexcept {
  return {g_last[0].load(std::memory_order_relaxed), g_last[1].load(std::memory_order_relaxed),
          g_last[2].load(std::memory_order_relaxed)};
}

void reset() {
  const std::lock_guard guard(g_mu);
  g_state.reset();
  for (auto& c : g_count) c.store(0, std::memory_order_relaxed);
  for (auto& c : g_last) c.store(0, std::memory_order_relaxed);
}

}  // namespace detail

void set_poolheap_hooks(const PoolheapHooks& hooks) noexcept { g_hooks = hooks; }
const PoolheapHooks& poolheap_hooks() noexcept { return g_hooks; }

void member(usize object, usize address, usize end, const D3D12_RESOURCE_DESC& desc, std::span<const u32> casts) {
  if (!pool_range_of(address)) return;
  const std::lock_guard guard(g_mu);
  if (!g_state) g_state.emplace();
  g_state->members.insert_or_assign(address, Member{object, end, desc, std::vector<u32>(casts.begin(), casts.end())});
}

void gone(usize object, usize address) {
  const std::lock_guard guard(g_mu);
  if (!g_state) return;
  const auto it = g_state->members.find(address);
  if (it != g_state->members.end() && it->second.object == object) g_state->members.erase(it);
}

std::optional<Placed> texture(usize address, const D3D12_RESOURCE_DESC& desc) {
  const std::optional<Placed> found = place(address, desc);
  if (found) g_count[kPlacedTextures].fetch_add(1, std::memory_order_relaxed);
  return found;
}

std::optional<Placed> buffer(usize address, u64 size) {
  D3D12_RESOURCE_DESC desc;
  buffer_desc(size, &desc);
  const std::optional<Placed> found = place(address, desc);
  if (found) g_count[kPlacedBuffers].fetch_add(1, std::memory_order_relaxed);
  return found;
}

void refused() noexcept { g_count[kRefused].fetch_add(1, std::memory_order_relaxed); }

bool hold(ID3D12Resource* resource, ID3D12Heap* heap) {
  // {8E0B2F64-6C1D-4E57-9A33-51D0C7A4E2B9}
  static constexpr GUID kKey = {0x8e0b2f64, 0x6c1d, 0x4e57, {0x9a, 0x33, 0x51, 0xd0, 0xc7, 0xa4, 0xe2, 0xb9}};
  // The host takes a reference of its own to the heap and releases it when
  // it destroys the resource.
  const HRESULT hr = resource->SetPrivateDataInterface(kKey, heap);
  if (SUCCEEDED(hr)) return true;
  static std::once_flag said;
  std::call_once(said, [hr] {
    log_text(Level::Warn, kModule,
             std::format("alias pool: a resource placed in its heap could not be made to hold the heap: made on its "
                         "own (said once) error={:#010x}",
                         static_cast<u32>(hr)));
  });
  return false;
}

void buffer_desc(u64 size, D3D12_RESOURCE_DESC* out) noexcept {
  D3D12_RESOURCE_DESC d{};
  d.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
  d.Width = size > 1 ? size : 1;
  d.Height = 1;
  d.DepthOrArraySize = 1;
  d.MipLevels = 1;
  d.SampleDesc.Count = 1;
  d.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
  d.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
  *out = d;
}

void install() {
  static_assert(sizeof(resource::ResourceDesc) == sizeof(D3D12_RESOURCE_DESC));
  resource::ResourceHooks r = resource::resource_hooks();
  r.poolheap_texture = [](usize address, const resource::ResourceDesc* desc, ID3D12Heap** heap, u64* offset) {
    const auto placed = texture(address, *reinterpret_cast<const D3D12_RESOURCE_DESC*>(desc));
    if (!placed) return false;
    *heap = placed->heap;
    *offset = placed->offset;
    return true;
  };
  r.poolheap_hold = [](ID3D12Resource* resource_, ID3D12Heap* heap) { return hold(resource_, heap); };
  r.poolheap_refused = [] { refused(); };
  r.poolheap_gone = [](usize object, usize address) { gone(object, address); };
  r.poolheap_member = [](usize object, usize address, usize end, const resource::ResourceDesc* desc, u64 buffer_size,
                         std::span<const u32> casts) {
    D3D12_RESOURCE_DESC d;
    if (desc != nullptr)
      d = *reinterpret_cast<const D3D12_RESOURCE_DESC*>(desc);
    else
      buffer_desc(buffer_size, &d);
    member(object, address, end, d, casts);
  };
  resource::set_resource_hooks(r);
}

}  // namespace larp::gpu::poolheap
