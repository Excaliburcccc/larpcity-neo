// larp-hle settings.h: the `exposure` option goes to the layer where the
// layer has the part (settings.rs at 06c7b857, `planes::ask_exposure`), and
// is named as without effect where it has not. The first test is
// larpcity-neo#8's.
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>

#include <fcntl.h>
#include <io.h>
#include <windows.h>

#include "check.h"
#include "larp/game/settings.h"
#include "larp/hle/settings.h"

using namespace larp;
namespace settings = larp::hle::settings;
namespace gs = larp::game::settings;

namespace {

struct Dir {
  std::filesystem::path path;
  explicit Dir(const char* name)
      : path(std::filesystem::temp_directory_path() / (std::string(name) + std::to_string(GetCurrentProcessId()))) {
    std::filesystem::create_directories(path);
  }
  ~Dir() {
    std::error_code ec;
    std::filesystem::remove_all(path, ec);
  }
};

void write(const std::filesystem::path& path, std::string_view text) {
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  out.write(text.data(), static_cast<std::streamsize>(text.size()));
}

void clear_settings_env() {
  for (const gs::Setting& s : gs::SETTINGS)
    if (s.env) _putenv_s(std::string(*s.env).c_str(), "");
  _putenv_s("LARP_NATIVE_OUTPUT", "");
  _putenv_s("LARP_NATIVE_SIZE", "");
}

// What `load` of the file at `path` says on stdout.
std::string said_at_load(const std::filesystem::path& path, const std::filesystem::path& to) {
  std::fflush(stdout);
  const int saved = _dup(_fileno(stdout));
  FILE* file = nullptr;
  if (saved < 0 || _wfreopen_s(&file, to.c_str(), L"wb", stdout) != 0) return "(stdout not captured)";
  settings::load(path);
  std::fflush(stdout);
  _dup2(saved, _fileno(stdout));
  _close(saved);
  _setmode(_fileno(stdout), _O_TEXT);
  std::ifstream in(to, std::ios::binary);
  return std::string{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

double exposure_seen = 99.0;

}  // namespace

TEST(release_settings_exposure_reaches_layer_and_environment_wins) {
  clear_settings_env();
  settings::detail::reset_for_test();
  const Dir dir("larp_exposure_");
  const auto path = dir.path / "settings.ini";
  exposure_seen = 99.0;
  settings::set_layer({.exposure_ask = [](double ev) { exposure_seen = ev; }});
  write(path, "[picture]\nexposure = +0.5\n");
  settings::load(path);
  CHECK(exposure_seen == 0.5);
  _putenv_s("LARP_EXPOSURE", "-1.0");
  settings::load(path);
  CHECK(exposure_seen == -1.0);
  _putenv_s("LARP_EXPOSURE", "");
  write(path, "[picture]\nexposure = default\n");
  settings::load(path);
  CHECK(exposure_seen == 0.0);
  settings::set_layer({});
  settings::detail::reset_for_test();
  clear_settings_env();
}

// A layer without the part (the bridge built from the pinned source, and the
// unit tests' none): `exposure` is read, kept, and named as without effect.
// With the part it is not named.
TEST(release_settings_exposure_without_the_layers_part_is_named) {
  clear_settings_env();
  settings::detail::reset_for_test();
  const Dir dir("larp_exposure_notice_");
  const auto path = dir.path / "settings.ini";
  write(path, "[picture]\nexposure = +0.5\n");

  settings::set_layer({});
  std::string said = said_at_load(path, dir.path / "said.txt");
  CHECK(said.find("exposure=+0.5") != std::string::npos);
  CHECK(said.find("not in this build (read, without effect): exposure=+0.5") != std::string::npos);

  settings::detail::reset_for_test();
  exposure_seen = 99.0;
  settings::set_layer({.exposure_ask = [](double ev) { exposure_seen = ev; }});
  said = said_at_load(path, dir.path / "said.txt");
  CHECK(exposure_seen == 0.5);
  CHECK(said.find("exposure=+0.5") != std::string::npos);
  CHECK(said.find("without effect") == std::string::npos);

  // At its default there is nothing to name either way.
  settings::detail::reset_for_test();
  settings::set_layer({});
  write(path, "[picture]\nexposure = default\n");
  said = said_at_load(path, dir.path / "said.txt");
  CHECK(said.find("without effect") == std::string::npos);

  settings::set_layer({});
  settings::detail::reset_for_test();
  clear_settings_env();
}
