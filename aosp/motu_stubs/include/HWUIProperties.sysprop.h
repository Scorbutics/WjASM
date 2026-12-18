// motu wasm build: what Soong generates from libs/hwui/HWUIProperties.sysprop. Off-device, unset.
#pragma once
#include <cstdint>
#include <optional>
namespace android::uirenderer {
inline std::optional<bool> use_vulkan() { return std::nullopt; }
inline std::optional<std::int32_t> render_ahead() { return std::nullopt; }
}  // namespace android::uirenderer
