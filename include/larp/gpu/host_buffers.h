// host.rs's host buffers, part one (gpu-host-6a): the notes of host objects of 1 MiB or more (notes_on,
// note_buffer, note_texture: host.rs 1315-1358), the names given host objects (aftermath_wanted, names_on, name:
// 4091-4113), a host list's count (Counted: 4115-4144), and Host::read_back_buffer and upload_buffer (14258-14394,
// declared on the Host in host.h, defined in host_buffers.cpp). Every D3D12 call and every call into a module
// outside this file goes through `BufferCalls` (host_buffers_win.cpp fills the real ones), so that the decisions run
// on stand-ins in tests and the refdiff. Lines go through host_device.h's DeviceCalls::log, releases through its
// DeviceCalls::release; Gone::attach is host_retire.h's GoneHooks::attach (unset: nothing, until host-20c).
#pragma once

#include <atomic>
#include <mutex>
#include <optional>
#include <source_location>
#include <string>
#include <string_view>
#include <utility>

#include "larp/core/base.h"
#include "larp/gpu/heaps.h"
#include "larp/gpu/hostmem.h"
#include "larp/gpu/residency.h"

struct ID3D12Device;
struct ID3D12Resource;
struct D3D12_HEAP_PROPERTIES;
struct D3D12_RESOURCE_DESC;

namespace larp::gpu::host {

// D3D12 values the host buffers use.
inline constexpr i32 kHeapTypeUpload = 2;
inline constexpr i32 kHeapTypeReadBack = 3;
inline constexpr u32 kStateCopyDest = 0x400;
inline constexpr u32 kStateGenericRead = 0xAC3;
// A host object of this size or more is noted.
inline constexpr u64 kNoteFloor = u64{1} << 20;

// HRESULTs are i32 (< 0: failed; the windows crate's Error then takes the thread's error info).
struct BufferCalls {
  // LARP_NOTE_BUFFERS as UTF-8 (nullopt: unset). Unset entry: the environment's.
  std::optional<std::string> (*note_env)() = nullptr;
  // larp_core::switch::on("LARP_NAME_OBJECTS"). Unset: the environment's.
  bool (*name_objects)() = nullptr;
  // host()'s device (null: no host). Unset: host().
  ID3D12Device* (*host_device)() = nullptr;
  // GetGPUVirtualAddress.
  u64 (*gpu_address)(ID3D12Resource* buffer) = nullptr;
  // GetDesc, and the device's GetResourceAllocationInfo(0, [desc]).SizeInBytes.
  void (*texture_desc)(ID3D12Resource* texture, D3D12_RESOURCE_DESC* out) = nullptr;
  u64 (*allocation_size)(ID3D12Device* device, const D3D12_RESOURCE_DESC& desc) = nullptr;
  // cast::<ID3D12Object> (null: the object has no such interface); SetName (its result not looked at).
  void* (*as_object)(void* object) = nullptr;
  void (*set_name)(void* object, std::u16string_view name) = nullptr;
  // heaps::buffer (unset: heaps.h's).
  ID3D12Resource* (*heaps_buffer)(ID3D12Device* device, heaps::Kind kind, hostmem::Pool pool, u64 size, u32 state,
                                  u32 flags, const std::source_location& caller) = nullptr;
  // Map(0, None, &data) of the whole resource.
  i32 (*map)(ID3D12Resource* resource, void** data) = nullptr;
  // CreateCommittedResource(heap, heap_flags, desc, state, no clear value): its HRESULT; `*out` the buffer, if any.
  i32 (*create_committed)(ID3D12Device* device, const D3D12_HEAP_PROPERTIES& heap, i32 heap_flags,
                          const D3D12_RESOURCE_DESC& desc, u32 state, ID3D12Resource** out) = nullptr;
  // hostmem::committed, residency::set_resource (unset: theirs).
  void (*committed)(hostmem::Pool pool, const D3D12_HEAP_PROPERTIES& heap, ID3D12Resource* resource) = nullptr;
  void (*set_resource)(ID3D12Device* device, ID3D12Resource* resource, residency::Priority priority) = nullptr;
  // larp_gpu::made::at(what, bytes) for `caller` (unset: nothing until made.rs is ported).
  void (*made_at)(const char* what, u64 bytes, const std::source_location& caller) = nullptr;
};
// The calls in use (unset entries: the real ones on Windows).
[[nodiscard]] const BufferCalls& buffer_calls() noexcept;
// Sets the calls (tests, refdiff); set entries replace the real ones.
void set_buffer_calls(const BufferCalls& calls) noexcept;
// The real calls (host_buffers_win.cpp).
[[nodiscard]] BufferCalls real_buffer_calls() noexcept;

// ---- notes ----

// LARP_NOTE_BUFFERS=1: host objects of 1 MiB or more are logged as they are made and as they go. Read once.
[[nodiscard]] bool notes_on();
// LARP_NOTE_BUFFERS=1: a debug line for a host buffer of 1 MiB or more as it is made (what it is for, its size, its
// address on the card), and Gone::attach's line when the host destroys it. `what` is a plain literal.
void note_buffer(const char* what, ID3D12Resource* buffer, u64 size);
// As note_buffer, for a host texture of 1 MiB or more by the host's allocation size: its line gives the image's
// size, levels, format and flags (a texture has no address on the card).
void note_texture(const char* what, ID3D12Resource* texture);

// ---- names ----

// Whether host objects are named: with device-removed data on (CreateCalls::dred_on), with NVIDIA's Aftermath
// wanted (the Rust's feature "aftermath", off in every build) or with LARP_NAME_OBJECTS on. Read once.
[[nodiscard]] bool names_on();
namespace detail {
// The object as ID3D12Object where names are on and it has the interface (the caller's reference); else null.
[[nodiscard]] void* nameable(void* object);
// SetName(text as UTF-16) on `nameable`'s object, then lets go of it.
void set_name(void* object, std::string_view text);
}  // namespace detail
// Names a host object for a fault report (names_on); `text()` (giving a std::string, UTF-8) is asked only then.
template <class Text>
void name(void* object, Text&& text) {
  if (void* named = detail::nameable(object)) {
    const std::string said = std::forward<Text>(text)();
    detail::set_name(named, said);
  }
}

// ---- a host list's count ----

// One in ALIVE[0] while it lives (a host list), and one in LISTS[3] until it is first reset. A moved-from Counted
// counts nothing (the Rust moves without a drop).
class Counted {
 public:
  Counted() noexcept;
  Counted(Counted&& other) noexcept;
  Counted& operator=(Counted&&) = delete;
  Counted(const Counted&) = delete;
  Counted& operator=(const Counted&) = delete;
  ~Counted();
  // The list is reset: it is in use.
  void used() noexcept;

 private:
  // Not reset since it was made.
  std::atomic<bool> fresh_{true};
  bool live_ = true;
};

namespace detail {
// Forgets notes_on's and names_on's answers (tests, refdiff: the Rust's OnceLocks are read once per process).
void reset_buffer_switches() noexcept;
}  // namespace detail

}  // namespace larp::gpu::host
