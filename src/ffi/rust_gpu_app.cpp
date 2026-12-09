// `larp::app::install_gpu` (apps/larp/gpu.h) for a `larp` built with
// LARP_RUST_GPU: the Rust layer behind the runtime's tables. apps/larp/gpu.cpp
// defines the C++ layer's when the option is off.
#include <string_view>

#include "../../apps/larp/neo_switches.h"
#include "larp/core/log.h"
#include "larp/ffi/gpu_rust_runtime.h"
#include "larp/ffi/rust_gpu.h"

namespace larp::app {

const char* install_gpu();
void set_window_title(std::wstring_view title);

const char* install_gpu() {
  // Neo's switches, said and turned into the layer's variables before it reads any (neo_switches.h).
  neo::start_switches();
  log_text(Level::Info, "larp::neo",
           larp_rs_heap() == 1
               ? "the Rust layer's heap: mimalloc, as the regular build's (LARP_SYSTEM_HEAP=1 keeps the system heap)"
               : "the Rust layer's heap: the system heap (LARP_SYSTEM_HEAP=1, or a build without mimalloc)");
  return ffi::rust_gpu::install();
}
void set_window_title(std::wstring_view title) { ffi::rust_gpu::set_window_title(title); }

}  // namespace larp::app
