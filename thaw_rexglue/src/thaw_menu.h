#pragma once

#include <filesystem>
#include <memory>
#include <string>

namespace rex::ui {
class ImGuiDrawer;
class Window;
class WindowedAppContext;
}  // namespace rex::ui

namespace thaw_menu {

void Attach(rex::ui::ImGuiDrawer* drawer, rex::ui::Window* window,
            rex::ui::WindowedAppContext* context,
            const std::filesystem::path& config_path);

void Detach();

void Toggle();

void SetVisible(bool visible);

bool IsVisible();

}  // namespace thaw_menu
