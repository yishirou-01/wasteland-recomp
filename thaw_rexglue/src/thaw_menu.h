#pragma once

#include <filesystem>
#include <memory>
#include <string>

namespace rex::ui {
class ImGuiDrawer;
class Window;
class WindowedAppContext;
}  // namespace rex::ui

namespace rex::system {
class IAudioSystem;
class IInputSystem;
}  // namespace rex::system

namespace thaw_menu {

void SetAudioSystem(rex::system::IAudioSystem* audio_system);
void SetInputSystem(rex::system::IInputSystem* input_system);

void Attach(rex::ui::ImGuiDrawer* drawer, rex::ui::Window* window,
            rex::ui::WindowedAppContext* context,
            const std::filesystem::path& config_path);

void Detach();

void Toggle();

void SetVisible(bool visible);

bool IsVisible();

}  // namespace thaw_menu
