#pragma once

#include <span>
#include <string_view>

#include "app/feature.hpp"
#include "core/string.hpp"
#include "platform/fs.hpp"

namespace gz::features {

// Object order: what the scene's objects are, in every order we compare. See docs/FINDINGS.md
// (the OORD v7 log format) and object_order_read.py.
//
// One start/stop records the scene's actors, Havok bodies, owners, shapes, mesh summaries and
// StaticCompoundBodyMgr tiles to sd:/sloperinaGZ/object-order/<map>_<date>_<time>.bin. The menu is
// debug > advanced logs; the separate trajectory physics logger is not ported yet.
class ObjectOrderFeature final : public app::Feature {
 public:
  constexpr ObjectOrderFeature() noexcept = default;

  std::string_view name() const noexcept override { return "object_order"; }
  void on_init() noexcept override;
  void on_frame(bool menu_open) noexcept override;
  void on_menu(app::MenuBuilder& root) noexcept override;
  std::span<const app::FeatureVerb> remote_verbs() const noexcept override;
  bool remote_advanced_logs(std::string_view args, StringSink& out) noexcept;

  bool recording() const noexcept;
  void start(std::string_view label = {}) noexcept;
  // Used by tests with a FakeFileSystem; start() uses platform::sd_fs().
  bool start_into(platform::IFileSystem& fs, std::string_view label = {}) noexcept;
  void stop() noexcept;
  void toggle() noexcept;
  bool want_object_order() const noexcept;
  bool set_want_object_order(bool on) noexcept;
  void status_text(StringSink& out) const noexcept;
};

extern constinit ObjectOrderFeature g_objectorder;
inline ObjectOrderFeature& objectorder_feature() noexcept { return g_objectorder; }

}  // namespace gz::features
