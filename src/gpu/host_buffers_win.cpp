// host.rs's host buffers: the real BufferCalls.
#include "larp/gpu/host_buffers.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <d3d12.h>

#include <cstdlib>
#include <format>
#include <string>

#include "larp/core/switch.h"
#include "larp/gpu/host.h"

namespace larp::gpu::host {

namespace {

// std::env::var_os as UTF-8 (lossy; "1" stays "1" and nothing else becomes it).
std::optional<std::string> real_note_env() {
  const wchar_t* name = L"LARP_NOTE_BUFFERS";
  const DWORD need = GetEnvironmentVariableW(name, nullptr, 0);
  if (need == 0) {
    if (GetLastError() == ERROR_ENVVAR_NOT_FOUND) return std::nullopt;
    return std::string();
  }
  std::wstring wide(need, L'\0');
  const DWORD got = GetEnvironmentVariableW(name, wide.data(), need);
  wide.resize(got < need ? got : 0);
  if (wide.empty()) return std::string();
  const int bytes = WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), nullptr, 0, nullptr,
                                        nullptr);
  std::string out(static_cast<usize>(bytes > 0 ? bytes : 0), '\0');
  if (bytes > 0) {
    WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), out.data(), bytes, nullptr, nullptr);
  }
  return out;
}

// larp_core::switch::on("LARP_NAME_OBJECTS"): unset or an off word is off; an on word on; anything else on, with a
// warning (as host_win.cpp's).
bool real_name_objects() {
  const char* name = "LARP_NAME_OBJECTS";
  const char* raw = std::getenv(name);
  if (raw == nullptr) return false;
  std::string said(switches::detail::trimmed(raw));
  for (char& ch : said) {
    if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch + ('a' - 'A'));
  }
  if (said == "1" || said == "on" || said == "true" || said == "yes") return true;
  if (said.empty() || said == "0" || said == "off" || said == "false" || said == "no") return false;
  log_text(Level::Warn, "larp_core::switch",
           std::format("{}: \"{}\" is not a switch word, read as on; use 1 or 0", name, raw));
  return true;
}

ID3D12Device* real_host_device() {
  Host* h = host();
  return h == nullptr ? nullptr : h->device;
}

u64 real_gpu_address(ID3D12Resource* buffer) { return buffer->GetGPUVirtualAddress(); }

void real_texture_desc(ID3D12Resource* texture, D3D12_RESOURCE_DESC* out) { *out = texture->GetDesc(); }

u64 real_allocation_size(ID3D12Device* device, const D3D12_RESOURCE_DESC& desc) {
  return device->GetResourceAllocationInfo(0, 1, &desc).SizeInBytes;
}

void* real_as_object(void* object) {
  void* out = nullptr;
  if (FAILED(static_cast<IUnknown*>(object)->QueryInterface(__uuidof(ID3D12Object), &out))) return nullptr;
  return out;
}

void real_set_name(void* object, std::u16string_view name) {
  const std::wstring text(name.begin(), name.end());
  (void)static_cast<ID3D12Object*>(object)->SetName(text.c_str());
}

ID3D12Resource* real_heaps_buffer(ID3D12Device* device, heaps::Kind kind, hostmem::Pool pool, u64 size, u32 state,
                                  u32 flags, const std::source_location& caller) {
  return heaps::buffer(device, kind, static_cast<heaps::Pool>(pool), size, state, flags, caller);
}

i32 real_map(ID3D12Resource* resource, void** data) { return resource->Map(0, nullptr, data); }

i32 real_create_committed(ID3D12Device* device, const D3D12_HEAP_PROPERTIES& heap, i32 heap_flags,
                          const D3D12_RESOURCE_DESC& desc, u32 state, ID3D12Resource** out) {
  *out = nullptr;
  return device->CreateCommittedResource(&heap, static_cast<D3D12_HEAP_FLAGS>(heap_flags), &desc,
                                         static_cast<D3D12_RESOURCE_STATES>(state), nullptr,
                                         __uuidof(ID3D12Resource), reinterpret_cast<void**>(out));
}

void real_committed(hostmem::Pool pool, const D3D12_HEAP_PROPERTIES& heap, ID3D12Resource* resource) {
  hostmem::committed(pool, heap, resource);
}

void real_set_resource(ID3D12Device* device, ID3D12Resource* resource, residency::Priority priority) {
  residency::set_resource(device, resource, priority);
}

}  // namespace

BufferCalls real_buffer_calls() noexcept {
  BufferCalls c;
  c.note_env = real_note_env;
  c.name_objects = real_name_objects;
  c.host_device = real_host_device;
  c.gpu_address = real_gpu_address;
  c.texture_desc = real_texture_desc;
  c.allocation_size = real_allocation_size;
  c.as_object = real_as_object;
  c.set_name = real_set_name;
  c.heaps_buffer = real_heaps_buffer;
  c.map = real_map;
  c.create_committed = real_create_committed;
  c.committed = real_committed;
  c.set_resource = real_set_resource;
  return c;
}

}  // namespace larp::gpu::host
