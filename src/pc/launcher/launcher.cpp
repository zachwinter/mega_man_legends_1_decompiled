#include "launcher.h"
#include "../game/settings_registry.h"
#include "../sdl/app_identity.h"
#include "../sdl/pad_defaults.h"

#include "imgui.h"
#include "imgui_impl_sdl3.h"
#include "imgui_impl_sdlrenderer3.h"
#include <SDL3/SDL.h>

#include <algorithm>
#include <climits>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace {
namespace fs = std::filesystem;

enum class Page { Disc = 0, Display, Audio, Controls, Cards, Advanced, Touch, Motion, DisplayAll, AudioAll, System, Count };
constexpr const char *pages[] = {"Disc", "Display", "Audio", "Controls", "Memory cards", "Advanced"};
/* Appended after the six original pages (issue #34): one auto-rendered page per registry section. */
constexpr const char *registry_page_labels[] = {"Touch", "Motion", "Display / Renderer", "Audio options", "Disc / About"};

// A path as the UTF-8 text the config, SDL and ImGui take: on Windows a path's native form is UTF-16 (wchar_t), and string() would
// use the ANSI code page (m7-winwindow1); on POSIX the native form is already the bytes.
std::string utf8(const fs::path &path)
{
#ifdef _WIN32
    return path.u8string();
#else
    return path.string();
#endif
}

bool fits_disc_field(const char *path)
{
    return std::strlen(path) < sizeof(PcUserConfig::disc);
}

bool is_disc(const fs::path &path)
{
    std::string ext = path.extension().string();
    for (char &ch : ext) {
        if (ch >= 'A' && ch <= 'Z')
            ch += 'a' - 'A';
    }
    return ext == ".chd" || ext == ".cue";
}

fs::path browse_directory(const PcUserConfig &config, const char *config_path)
{
    std::error_code ec;
    auto base = config_path && *config_path ? fs::path(config_path).parent_path() : fs::path();
    if (base.empty())
        base = fs::current_path(ec);
    if (config.disc[0]) {
        auto parent = (base / config.disc).parent_path();
        if (fs::is_directory(parent, ec))
            return fs::absolute(parent, ec).lexically_normal();
    }
    if (fs::is_directory(base, ec))
        return fs::absolute(base, ec).lexically_normal();
    auto cwd = fs::current_path(ec);
    return ec ? fs::path("/") : cwd;
}

struct Browser {
    struct Entry {
        fs::path path;
        bool directory;
    };

    fs::path directory;
    std::vector<Entry> entries;
    std::string error;
    bool shown = false;

    void open(const fs::path &path)
    {
        shown = true;
        directory = path;
        entries.clear();
        std::error_code ec;
        for (fs::directory_iterator it(path, ec), end; !ec && it != end; it.increment(ec)) {
            std::error_code stat_error;
            if (it->is_directory(stat_error))
                entries.push_back({it->path(), true});
            else if (is_disc(it->path()) && it->is_regular_file(stat_error))
                entries.push_back({it->path(), false});
        }
        error = ec ? ec.message() : "";
        std::sort(entries.begin(), entries.end(), [](const Entry &a, const Entry &b) {
            if (a.directory != b.directory)
                return a.directory;
            return a.path.filename() < b.path.filename();
        });
    }
};

enum class DialogResult { Waiting, Cancelled, Selected, Unavailable, PathTooLong };

struct Dialog {
    explicit Dialog(const fs::path &directory) : location(directory.string()) {}

    const std::string location;
    char path[sizeof(PcUserConfig::disc)] = {};
    std::atomic<DialogResult> result{DialogResult::Waiting};
};

void SDLCALL receive_dialog(void *userdata, const char *const *files, int)
{
    // SDL owns a reference until its callback, even if the launcher has already closed.
    std::unique_ptr<std::shared_ptr<Dialog>> owner(static_cast<std::shared_ptr<Dialog> *>(userdata));
    auto &dialog = **owner;
    auto result = DialogResult::Unavailable;
    if (files) {
        result = DialogResult::Cancelled;
        if (files[0]) {
            result = DialogResult::PathTooLong;
            if (fits_disc_field(files[0])) {
                std::strcpy(dialog.path, files[0]);
                result = DialogResult::Selected;
            }
        }
    }
    dialog.result.store(result, std::memory_order_release);
}

enum class Target {
    Disc, Display, Audio, Controls, Cards, Advanced, Browse, DiscFile,
    ScaleUp, Fullscreen, Filter, Fit, Monitor, Latency, Volume, Mute,
    Key, Pad, KeyDefault, ResetAll, Card1, Card2, Card2Path, Renderer, Software, Skip,
    Start, Quit, Escape, Close, QuitEvent, ReleaseDialog, CaptureKey, CapturePad,
    TouchPage, MotionPage, DisplayAllPage, AudioAllPage, SystemPage, TouchEnabled, MotionEnabled, ResetAllSettings, Count
};

// Demo scripts drive real ImGui mouse/key input over multiple frames. Widget rectangles are
// collected only to locate controls independently of fonts, DPI and window geometry.
class Script {
public:
    Script()
    {
#ifdef PC_LAUNCHER_TEST
        const char *mode = SDL_getenv("MML_LAUNCHER_TEST");
        if (!mode)
            return;
        if (std::strcmp(mode, "all-pages") == 0)
            steps = {Target::Browse, Target::DiscFile, Target::Display, Target::ScaleUp, Target::Fullscreen,
                     Target::Filter, Target::Fit, Target::Monitor, Target::Audio, Target::Latency, Target::Volume,
                     Target::Mute, Target::Controls, Target::ResetAll, Target::Key, Target::CaptureKey,
                     Target::KeyDefault, Target::Key, Target::CaptureKey, Target::Pad, Target::CapturePad,
                     Target::Cards, Target::Card1, Target::Card2, Target::Card2Path,
                     Target::Advanced, Target::Renderer, Target::Software, Target::Skip, Target::Start};
        else if (std::strcmp(mode, "browse-start") == 0)
            steps = {Target::Browse, Target::DiscFile, Target::Start};
        else if (std::strcmp(mode, "bad-disc") == 0)
            steps = {Target::Start, Target::Quit};
        else if (std::strcmp(mode, "pending-dialog") == 0)
            steps = {Target::Browse, Target::Quit, Target::Escape, Target::Close, Target::ReleaseDialog, Target::Quit};
        else if (std::strcmp(mode, "pending-dialog-quit") == 0)
            steps = {Target::Browse, Target::QuitEvent};
        else if (std::strcmp(mode, "quit") == 0)
            steps = {Target::Quit};
        else if (std::strcmp(mode, "escape") == 0)
            steps = {Target::Escape};
        else if (std::strcmp(mode, "keyboard") == 0 || std::strcmp(mode, "gamepad") == 0) {
            steps = {Target::Display, Target::Start};
            navigation = std::strcmp(mode, "keyboard") == 0 ? ImGuiKey_Tab : ImGuiKey_GamepadDpadDown;
        } else if (std::strcmp(mode, "settings-pages") == 0)
            steps = {Target::TouchPage, Target::MotionPage, Target::DisplayAllPage, Target::AudioAllPage,
                     Target::SystemPage, Target::ResetAllSettings, Target::TouchPage, Target::TouchEnabled,
                     Target::MotionPage, Target::MotionEnabled, Target::Start};
        else
            invalid = true;
#endif
    }

    ~Script()
    {
        if (joystick)
            SDL_CloseJoystick(joystick);
        if (joystick_id)
            SDL_DetachVirtualJoystick(joystick_id);
    }

    bool attach_gamepad()
    {
        if (navigation != ImGuiKey_GamepadDpadDown)
            return true;
        SDL_VirtualJoystickDesc desc;
        SDL_INIT_INTERFACE(&desc);
        desc.type = SDL_JOYSTICK_TYPE_GAMEPAD;
        desc.naxes = SDL_GAMEPAD_AXIS_COUNT;
        desc.nbuttons = SDL_GAMEPAD_BUTTON_COUNT;
        desc.name = "Launcher test gamepad";
        joystick_id = SDL_AttachVirtualJoystick(&desc);
        if (!joystick_id)
            return false;
        joystick = SDL_OpenJoystick(joystick_id);
        return joystick != nullptr;
    }

    bool has_virtual_gamepad() const { return joystick != nullptr; }

    void send_sdl(SDL_Window *window, Target target)
    {
        SDL_Event event{};
        if (target == Target::CaptureKey) {
            event.type = SDL_EVENT_KEY_DOWN;
            event.key.windowID = SDL_GetWindowID(window);
            event.key.scancode = SDL_SCANCODE_K;
            event.key.key = SDLK_K;
        } else if (target == Target::Close) {
            event.type = SDL_EVENT_WINDOW_CLOSE_REQUESTED;
            event.window.windowID = SDL_GetWindowID(window);
        } else if (target == Target::QuitEvent) {
            event.type = SDL_EVENT_QUIT;
        } else {
            event.type = SDL_EVENT_GAMEPAD_BUTTON_DOWN;
            event.gbutton.button = SDL_GAMEPAD_BUTTON_NORTH;
        }
        SDL_PushEvent(&event);
    }

    bool begin_frame(ImGuiIO &io, SDL_Window *window, const std::shared_ptr<Dialog> &dialog)
    {
        if (steps.empty())
            return true;
        ++frames;
        if (step < steps.size()) {
            const Target target = steps[step];
            const auto &point = points[static_cast<size_t>(target)];
            if (target == Target::Escape) {
                io.AddKeyEvent(ImGuiKey_Escape, true);
                ++step;
            } else if (target == Target::QuitEvent) {
                if (dialog && dialog->result == DialogResult::Waiting) {
                    send_sdl(window, target);
                    ++step;
                }
            } else if (target == Target::ReleaseDialog) {
                if (dialog && dialog->result == DialogResult::Waiting) {
                    dialog->result = DialogResult::Cancelled;
#ifdef PC_LAUNCHER_TEST
                    SDL_SetEnvironmentVariable(SDL_GetEnvironment(), "MML_LAUNCHER_TEST_DIALOG_RELEASED", "1", true);
#endif
                    ++step;
                }
            } else if (target == Target::CaptureKey || target == Target::CapturePad || target == Target::Close) {
                send_sdl(window, target);
                ++step;
            } else if (navigation != ImGuiKey_None) {
                if (held != ImGuiKey_None) {
                    if (!set_navigation_key(io, held, false))
                        return false;
                    held = ImGuiKey_None;
                    if (activating) {
                        activating = false;
                        ++step;
                    }
                } else {
                    if (point.focused) {
                        activating = true;
                        held = navigation == ImGuiKey_Tab ? ImGuiKey_Enter : ImGuiKey_GamepadFaceDown;
                    } else {
                        held = navigation;
                        if (navigation == ImGuiKey_GamepadDpadDown && target == Target::Start && frames % 12 >= 8)
                            held = ImGuiKey_GamepadDpadRight;
                    }
                    if (!set_navigation_key(io, held, true))
                        return false;
                }
            } else if (phase == 0 && point.valid) {
                click = point.position;
                io.AddMousePosEvent(click.x, click.y);
                ++phase;
            } else if (phase == 1) {
                io.AddMousePosEvent(click.x, click.y);
                io.AddMouseButtonEvent(0, true);
                ++phase;
            } else if (phase == 2) {
                io.AddMousePosEvent(click.x, click.y);
                io.AddMouseButtonEvent(0, false);
                if (target == Target::Card1 || target == Target::Card2Path) {
                    io.AddInputCharactersUTF8(target == Target::Card1 ? "first.mcd" : "second.mcd");
                }
                phase = 0;
                ++step;
            }
        }
        points.fill({});
        return true;
    }

    void track(Target target)
    {
        if (steps.empty() || !ImGui::IsItemVisible())
            return;
        const auto min = ImGui::GetItemRectMin();
        const auto max = ImGui::GetItemRectMax();
        points[static_cast<size_t>(target)] = {{(min.x + max.x) / 2, (min.y + max.y) / 2}, true, ImGui::IsItemFocused()};
    }

    bool expired() const { return frames >= 240; }
    bool active() const { return !steps.empty(); }
    bool invalid = false;

private:
    bool set_navigation_key(ImGuiIO &io, ImGuiKey key, bool down)
    {
        switch (key) {
        case ImGuiKey_GamepadDpadDown:
            return SDL_SetJoystickVirtualButton(joystick, SDL_GAMEPAD_BUTTON_DPAD_DOWN, down);
        case ImGuiKey_GamepadDpadRight:
            return SDL_SetJoystickVirtualButton(joystick, SDL_GAMEPAD_BUTTON_DPAD_RIGHT, down);
        case ImGuiKey_GamepadFaceDown:
            return SDL_SetJoystickVirtualButton(joystick, SDL_GAMEPAD_BUTTON_SOUTH, down);
        default:
            io.AddKeyEvent(key, down);
            return true;
        }
    }

    struct Point {
        ImVec2 position;
        bool valid;
        bool focused;
    };

    std::array<Point, static_cast<size_t>(Target::Count)> points{};
    std::vector<Target> steps;
    size_t step = 0;
    int phase = 0;
    int frames = 0;
    ImVec2 click{};
    ImGuiKey navigation = ImGuiKey_None, held = ImGuiKey_None;
    bool activating = false;
    SDL_JoystickID joystick_id = 0;
    SDL_Joystick *joystick = nullptr;
};

void text_wrapped(const char *text)
{
    ImGui::PushTextWrapPos();
    ImGui::TextUnformatted(text);
    ImGui::PopTextWrapPos();
}

class Shell {
public:
    Shell(PcUserConfig &config, const char *config_path) : config(config), config_path(config_path)
    {
        check_disc();
    }

    // The banner replaces the text heading; null keeps the heading.
    void set_banner(SDL_Texture *texture, int width, int height)
    {
        banner = texture;
        banner_size = ImVec2(static_cast<float>(width), static_cast<float>(height));
    }

    bool closing_allowed() const { return !dialog; }
    const std::shared_ptr<Dialog> &pending_dialog() const { return dialog; }

    // Consume captured input before the ImGui backend can use it for navigation.
    bool capture_event(const SDL_Event &event)
    {
        if (capture < 0)
            return false;
        const char *name = nullptr;
        if (event.type == SDL_EVENT_KEY_DOWN && event.key.scancode == SDL_SCANCODE_ESCAPE) {
            capture = -1;
            return true;
        }
        if (!capture_pad && event.type == SDL_EVENT_KEY_DOWN && !event.key.repeat)
            name = SDL_GetScancodeName(event.key.scancode);
        if (capture_pad && event.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN)
            name = SDL_GetGamepadStringForButton(static_cast<SDL_GamepadButton>(event.gbutton.button));
        if (capture_pad && event.type == SDL_EVENT_GAMEPAD_AXIS_MOTION && event.gaxis.value >= (SDL_JOYSTICK_AXIS_MAX / 2 + 1)) {
            if (event.gaxis.axis == SDL_GAMEPAD_AXIS_LEFT_TRIGGER) name = "left_trigger";
            if (event.gaxis.axis == SDL_GAMEPAD_AXIS_RIGHT_TRIGGER) name = "right_trigger";
        }
        if (name && *name && std::strlen(name) < PC_USER_BINDING_MAX) {
            std::strcpy(capture_pad ? config.gamepad[capture] : config.keyboard[capture], name);
            capture = -1;
            return true;
        }
        return false;
    }

    int draw(SDL_Window *window, Script &script)
    {
        if (dialog) {
            const auto result = dialog->result.load(std::memory_order_acquire);
            if (result == DialogResult::Selected)
                set_disc(dialog->path);
            else if (result == DialogResult::Unavailable)
                browser.open(browse_directory(config, config_path));
            else if (result == DialogResult::PathTooLong)
                message = "The selected path is too long.";
            if (result != DialogResult::Waiting)
                dialog.reset();
        }

        const auto *viewport = ImGui::GetMainViewport();
        ImGui::SetNextWindowPos(viewport->WorkPos);
        ImGui::SetNextWindowSize(viewport->WorkSize);
        ImGui::Begin("Launcher", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoSavedSettings);
        draw_heading();
        ImGui::Spacing();
        ImGui::Separator();
        ImGui::Spacing();

        const float unit = ImGui::GetFontSize();
        const auto footer = ImGui::GetFrameHeightWithSpacing() +
                            (save_error.empty() ? 2 : 5) * ImGui::GetStyle().ItemSpacing.y;
        const float height = std::max(unit, ImGui::GetContentRegionAvail().y - footer);
        ImGui::BeginChild("Pages", ImVec2(unit * 10, height), ImGuiChildFlags_NavFlattened);
        const float nav_height = unit * 1.22f;   /* 11 sections fit the original 800x660 window */
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(ImGui::GetStyle().ItemSpacing.x, 2.0f));
        for (size_t i = 0; i < std::size(pages); ++i) {
            if (ImGui::Selectable(pages[i], page == static_cast<Page>(i), 0, ImVec2(0, nav_height))) {
                page = static_cast<Page>(i);
                capture = -1;
            }
            script.track(static_cast<Target>(i));
        }
        constexpr Target registry_targets[] = {Target::TouchPage, Target::MotionPage, Target::DisplayAllPage,
                                               Target::AudioAllPage, Target::SystemPage};
        for (size_t i = 0; i < std::size(registry_page_labels); ++i) {
            const int section = static_cast<int>(i);
            const PcSettingSectionDescriptor *desc = pc_settings_section(section);
            const char *label = desc != nullptr ? desc->title : registry_page_labels[i];
            const Page target = static_cast<Page>(static_cast<int>(Page::Touch) + static_cast<int>(i));
            ImGui::PushID(static_cast<int>(Page::Touch) + static_cast<int>(i));
            if (ImGui::Selectable(label, page == target, 0, ImVec2(0, nav_height))) {
                page = target;
                capture = -1;
            }
            script.track(registry_targets[i]);
            ImGui::PopID();
        }
        ImGui::PopStyleVar();
        ImGui::EndChild();
        ImGui::SameLine();
        ImGui::BeginChild("Settings", ImVec2(0, height), ImGuiChildFlags_Borders | ImGuiChildFlags_NavFlattened);
        switch (page) {
        case Page::Disc: draw_disc(window, script); break;
        case Page::Display: draw_display(script); break;
        case Page::Audio: draw_audio(script); break;
        case Page::Controls: draw_controls(script); break;
        case Page::Cards: draw_cards(script); break;
        case Page::Advanced: draw_advanced(script); break;
        case Page::Touch: draw_registry_section(PC_SETTING_SECTION_TOUCH, script); break;
        case Page::Motion: draw_registry_section(PC_SETTING_SECTION_MOTION, script); break;
        case Page::DisplayAll: draw_registry_section(PC_SETTING_SECTION_DISPLAY, script); break;
        case Page::AudioAll: draw_registry_section(PC_SETTING_SECTION_AUDIO, script); break;
        case Page::System: draw_registry_section(PC_SETTING_SECTION_SYSTEM, script); break;
        case Page::Count: break;
        }
#ifdef PC_LAUNCHER_TEST
        // the most any page has overflowed its area so far, in pixels (0: every page fits without scrolling)
        overflow = std::max(overflow, static_cast<int>(ImGui::GetScrollMaxY() + 0.5f));
        SDL_SetEnvironmentVariable(SDL_GetEnvironment(), "MML_LAUNCHER_TEST_OVERFLOW", std::to_string(overflow).c_str(), true);
#endif
        ImGui::EndChild();

        ImGui::Separator();
        if (!save_error.empty())
            text_wrapped(save_error.c_str());
        const float button_width = unit * 5;
        const float buttons_width = 2 * button_width + ImGui::GetStyle().ItemSpacing.x;
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::max(0.0f, ImGui::GetContentRegionAvail().x - buttons_width));
        ImGui::BeginDisabled(dialog != nullptr || !disc_valid || capture >= 0);
        const bool start = ImGui::Button("Start", ImVec2(button_width, 0));
        script.track(Target::Start);
        ImGui::EndDisabled();
        ImGui::SameLine();
        ImGui::BeginDisabled(dialog != nullptr);
        const bool quit = ImGui::Button("Quit", ImVec2(button_width, 0));
        script.track(Target::Quit);
        ImGui::EndDisabled();
        ImGui::End();
        if (quit || (!dialog && capture < 0 && ImGui::IsKeyPressed(ImGuiKey_Escape, false)))
            return PC_LAUNCHER_QUIT;
        if (start) {
            // A selected image can be replaced after validation while the launcher is open.
            check_disc();
            if (disc_valid) {
                PcUserConfig saved = config;
                pc_user_config_add_recent(&saved, saved.disc);
                char error[512];
                if (config_path &&
                    ((config.card1[0] && pc_user_disc_path(config_path, config.card1, saved.card1, sizeof(saved.card1)) != 0) ||
                     (config.card2_path[0] && pc_user_disc_path(config_path, config.card2_path, saved.card2_path, sizeof(saved.card2_path)) != 0))) {
                    save_error = "A memory card path is too long or cannot be resolved.";
                    page = Page::Cards;
                    return running;
                }
                if (!config_path || pc_user_config_save(config_path, &saved, error, sizeof(error)) == 0) {
                    config = saved;
                    return PC_LAUNCHER_START;
                }
                save_error = error;
            } else {
                save_error = disc_status;
                page = Page::Disc;
            }
        }
        return running;
    }

    static constexpr int running = 2;

private:
    void check_disc()
    {
        disc_valid = false;
        if (!config.disc[0]) {
            disc_status = "Select a CHD or CUE image.";
            return;
        }
#ifdef PC_LAUNCHER_TEST
        // The scripted UI tests use a one-byte, invented disc fixture. Wrong-disc tests
        // still run the real checker, and the separate CD test verifies the fingerprint.
        if (const char *fixture = SDL_getenv("MML_LAUNCHER_TEST_DISC"); fixture && std::strcmp(fixture, config.disc) == 0) {
            disc_valid = true;
            disc_status = "Mega Man Legends (USA) disc verified.";
            return;
        }
#endif
        char error[512];
        disc_valid = pc_user_disc_check(config.disc, error, sizeof(error)) == 0;
        disc_status = disc_valid ? "Mega Man Legends (USA) disc verified." : error;
    }

    void set_disc(const char *path)
    {
        if (!fits_disc_field(path)) {
            message = "The selected path is too long.";
            return;
        }
        if (!is_disc(path)) {
            message = "Select a CHD or CUE file.";
            return;
        }
        std::strcpy(config.disc, path);
        check_disc();
        save_error.clear();
        message.clear();
        browser.shown = false;
    }

    void draw_disc(SDL_Window *window, Script &script)
    {
        ImGui::TextUnformatted("Disc image");
        if (config.disc[0])
            text_wrapped(config.disc);
        text_wrapped(disc_status.c_str());
#ifdef PC_LAUNCHER_TEST
        if (script.active() && SDL_getenv("MML_LAUNCHER_TEST_EXPECT_BAD") && !disc_valid &&
            disc_status.find("not a CHD or CUE") != std::string::npos)
            SDL_SetEnvironmentVariable(SDL_GetEnvironment(), "MML_LAUNCHER_TEST_SAW_BAD", "1", true);
#endif
        ImGui::BeginDisabled(dialog != nullptr);
        if (ImGui::Button("Browse")) {
            message.clear();
            const auto directory = browse_directory(config, config_path);
#ifdef PC_LAUNCHER_TEST
            const char *fallback = SDL_getenv("MML_LAUNCHER_FALLBACK");
#else
            const char *fallback = nullptr;
#endif
            if (fallback && std::strcmp(fallback, "1") == 0) {
                browser.open(directory);
            } else {
                static constexpr SDL_DialogFileFilter filters[] = {{"Disc images", "chd;cue"}, {"CHD", "chd"}, {"CUE", "cue"}};
                dialog = std::make_shared<Dialog>(directory);
#ifdef PC_LAUNCHER_TEST
                const char *mode = SDL_getenv("MML_LAUNCHER_TEST");
                if (!mode || (std::strcmp(mode, "pending-dialog") != 0 &&
                              std::strcmp(mode, "pending-dialog-quit") != 0))
#endif
                SDL_ShowOpenFileDialog(receive_dialog, new std::shared_ptr<Dialog>(dialog), window,
                                       filters, static_cast<int>(std::size(filters)), dialog->location.c_str(), false);
            }
        }
        script.track(Target::Browse);
        if (!browser.shown && config.recent[0][0]) {
            if (ImGui::BeginCombo("Recent discs", "Choose a recent image")) {
                for (const auto &recent : config.recent) {
                    if (!recent[0])
                        break;
                    // User paths may contain the label delimiter ##.
                    ImGui::PushID(recent);
                    if (ImGui::Selectable("##recent"))
                        set_disc(recent);
                    ImGui::GetWindowDrawList()->AddText(ImGui::GetItemRectMin(), ImGui::GetColorU32(ImGuiCol_Text), recent);
                    ImGui::PopID();
                }
                ImGui::EndCombo();
            }
        }
        ImGui::EndDisabled();
        if (dialog)
            ImGui::TextUnformatted("Waiting for the system file picker...");
        if (!message.empty())
            text_wrapped(message.c_str());
        if (browser.shown)
            draw_browser(script);
    }

    void draw_browser(Script &script)
    {
        ImGui::Separator();
        text_wrapped(utf8(browser.directory).c_str());
        const auto parent = browser.directory.parent_path();
        ImGui::BeginDisabled(parent.empty() || parent == browser.directory);
        if (ImGui::Button("Up"))
            browser.open(parent);
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (ImGui::Button("Close")) {
            browser.shown = false;
            return;
        }

        if (!browser.error.empty())
            text_wrapped(browser.error.c_str());
        else if (browser.entries.empty())
            ImGui::TextUnformatted("No folders or disc images here.");

        Browser::Entry selected{};
        ImGui::BeginChild("Files", ImVec2(0, 0), ImGuiChildFlags_Borders);
        for (const auto &entry : browser.entries) {
            const auto name = utf8(entry.path.filename()) + (entry.directory ? "/" : "");
            ImGui::PushID(utf8(entry.path).c_str());
            const auto pos = ImGui::GetCursorScreenPos();
            if (ImGui::Selectable("##file", false, 0, ImVec2(0, ImGui::GetTextLineHeight())))
                selected = entry;
            ImGui::GetWindowDrawList()->AddText(pos, ImGui::GetColorU32(ImGuiCol_Text), name.c_str());
            if (!entry.directory)
                script.track(Target::DiscFile);
            ImGui::PopID();
        }
        ImGui::EndChild();
        if (selected.directory)
            browser.open(selected.path);
        else if (!selected.path.empty())
            set_disc(utf8(selected.path).c_str());
    }

    void draw_display(Script &script)
    {
        ImGui::TextUnformatted("Window scale");
        ImGui::BeginDisabled(config.scale <= 1);
        if (ImGui::Button("-"))
            --config.scale;
        ImGui::EndDisabled();
        ImGui::SameLine();
        ImGui::Text("%dx", config.scale);
        ImGui::SameLine();
        ImGui::BeginDisabled(config.scale >= 8);
        if (ImGui::Button("+"))
            ++config.scale;
        script.track(Target::ScaleUp);
        ImGui::EndDisabled();
        bool fullscreen = config.fullscreen != 0;
        if (ImGui::Checkbox("Fullscreen", &fullscreen))
            config.fullscreen = fullscreen;
        script.track(Target::Fullscreen);
        const char *items[] = {"Nearest", "Linear"};
        for (int i = 0; i < 2; ++i) {
            ImGui::PushID(i);
            if (ImGui::RadioButton(items[i], config.filter == i))
                config.filter = static_cast<PcUserFilter>(i);
            if (i == 1) script.track(Target::Filter);
            ImGui::PopID();
            if (i == 0) ImGui::SameLine();
        }
        const char *fits[] = {"Fit 4:3", "Integer scale", "Stretch"};
        for (int i = 0; i < 3; ++i) {
            if (ImGui::RadioButton(fits[i], config.fit == i))
                config.fit = static_cast<PcUserFit>(i);
            if (i == 1) script.track(Target::Fit);
            if (i != 2) ImGui::SameLine();
        }
        int displays = 0;
        SDL_free(SDL_GetDisplays(&displays));
        number("Monitor", config.monitor, std::max(displays, config.monitor), script, Target::Monitor);
        ImGui::TextUnformatted("0 uses the primary monitor.");
    }

    static void checkbox(const char *label, int &value)
    {
        bool enabled = value != 0;
        if (ImGui::Checkbox(label, &enabled))
            value = enabled;
    }

    static void number(const char *label, int &value, int max, Script &script, Target target, int minimum = 1)
    {
        ImGui::PushID(label);
        ImGui::Text("%s: %d", label, value);
        if (ImGui::Button("-") && value > 0)
            value = value == minimum ? 0 : value - 1;
        ImGui::SameLine();
        if (ImGui::Button("+") && value < max)
            value = value == 0 ? minimum : value + 1;
        script.track(target);
        ImGui::PopID();
    }

    // The banner across the whole window width, flush with its top and side edges (outside the window
    // padding), aspect kept and never cropped: 800 px wide is 267 px tall (1600x533). It follows the
    // width on resize and never shrinks below it; a short window scrolls the page area instead. The
    // text heading without it.
    void draw_heading()
    {
        [[maybe_unused]] ImVec2 drawn(0, 0);
        if (banner) {
            const ImVec2 origin = ImGui::GetWindowPos();
            const float width = ImGui::GetWindowWidth();
            const ImVec2 size(width, width * banner_size.y / banner_size.x);
            // The window clips half its padding; the banner goes to the edges.
            ImGui::PushClipRect(origin, ImVec2(origin.x + size.x, origin.y + size.y), false);
            ImGui::SetCursorScreenPos(origin);
            ImGui::Image(ImTextureRef(static_cast<ImTextureID>(reinterpret_cast<intptr_t>(banner))), size);
            drawn = ImGui::GetItemRectSize();
            ImGui::PopClipRect();
            ImGui::Dummy(ImVec2(0, ImGui::GetStyle().WindowPadding.y - ImGui::GetStyle().ItemSpacing.y));
        } else {
            ImGui::PushFont(nullptr, 22.0f);
            ImGui::TextUnformatted(PC_APP_NAME);
            ImGui::PopFont();
        }
#ifdef PC_LAUNCHER_TEST
        // "banner WxH drawn DWxDH window WW" (the image's size, the drawn size, the window width) or "text"
        const std::string heading =
            banner ? "banner " + std::to_string(static_cast<int>(banner_size.x)) + "x" +
                         std::to_string(static_cast<int>(banner_size.y)) + " drawn " +
                         std::to_string(static_cast<int>(drawn.x)) + "x" + std::to_string(static_cast<int>(drawn.y)) +
                         " window " + std::to_string(static_cast<int>(ImGui::GetWindowWidth()))
                   : "text";
        SDL_SetEnvironmentVariable(SDL_GetEnvironment(), "MML_LAUNCHER_TEST_HEADING", heading.c_str(), true);
#endif
    }

    static bool setting_bool(const char *text) {
        return text != nullptr && (std::strcmp(text, "1") == 0 || std::strcmp(text, "true") == 0);
    }

    void setting_error(const PcSettingDescriptor &d, const char *value) {
        save_error = std::string("Could not apply ") + d.ini_section + "." + d.key + " = " + value;
    }

    void draw_registry_setting(const PcSettingDescriptor &d, Script &script) {
        char value[256] = "";
        (void)script;
        ImGui::PushID(d.key);
        if (d.kind == PC_SETTING_KIND_ACTION) {
            ImGui::TextUnformatted(d.group);
            if (ImGui::Button(d.label, ImVec2(std::max(ImGui::CalcTextSize(d.label).x + 24.0f, 140.0f), 0))) {
                if (d.action == PC_SETTING_ACTION_RECENTER_MOTION) {
                    message = "Motion recenter is available on iPhone/iPad while the motion sensor is active.";
                } else if (d.action == PC_SETTING_ACTION_REPLACE_DISC) {
                    page = Page::Disc;
                    message = "Choose or import the disc image on the Disc page.";
                }
            }
            text_wrapped(d.help);
            ImGui::Spacing();
            ImGui::PopID();
            return;
        }
        if (pc_settings_get(&config, static_cast<int>(&d - pc_settings_at(0)), value, sizeof(value)) != 0)
            std::snprintf(value, sizeof(value), "%s", d.default_value ? d.default_value : "");
        ImGui::PushID(d.label);
        if (d.kind == PC_SETTING_KIND_BOOL) {
            bool on = setting_bool(value);
            if (ImGui::Checkbox(d.label, &on)) {
                const char *next = on ? "1" : "0";
                if (pc_settings_set(&config, static_cast<int>(&d - pc_settings_at(0)), next) != 0)
                    setting_error(d, next);
            }
            if (d.section == PC_SETTING_SECTION_TOUCH && std::strcmp(d.key, "enabled") == 0)
                script.track(Target::TouchEnabled);
            if (d.section == PC_SETTING_SECTION_MOTION && std::strcmp(d.key, "enabled") == 0)
                script.track(Target::MotionEnabled);
            if (d.apply == PC_SETTING_APPLY_RESTART)
                ImGui::SameLine(), ImGui::TextDisabled("(restart)");
        } else if (d.kind == PC_SETTING_KIND_ENUM) {
            int current = 0;
            for (int i = 0; i < d.choice_count; ++i)
                if (std::strcmp(d.choices[i], value) == 0) current = i;
            std::vector<const char *> labels;
            labels.reserve(static_cast<size_t>(d.choice_count));
            for (int i = 0; i < d.choice_count; ++i) labels.push_back(d.choices[i]);
            ImGui::SetNextItemWidth(std::max(180.0f, ImGui::GetContentRegionAvail().x - 120.0f));
            if (d.choice_count > 0 && ImGui::Combo(d.label, &current, labels.data(), d.choice_count)) {
                if (pc_settings_set(&config, static_cast<int>(&d - pc_settings_at(0)), d.choices[current]) != 0)
                    setting_error(d, d.choices[current]);
            }
            if (d.apply == PC_SETTING_APPLY_RESTART)
                ImGui::SameLine(), ImGui::TextDisabled("(restart)");
        } else if (d.kind == PC_SETTING_KIND_INT || d.kind == PC_SETTING_KIND_FLOAT) {
            ImGui::PushID("value");
            if (d.kind == PC_SETTING_KIND_INT) {
                int current = std::atoi(value);
                char format[64];
                std::snprintf(format, sizeof(format), "%%d%s%s", d.unit && d.unit[0] ? " " : "", d.unit ? d.unit : "");
                bool changed = false;
                if (d.min < d.max) {
                    ImGui::SetNextItemWidth(std::max(180.0f, ImGui::GetContentRegionAvail().x - 40.0f));
                    changed = ImGui::SliderInt(d.label, &current, d.min, d.max, format, ImGuiSliderFlags_AlwaysClamp);
                    if (changed && d.step > 1) {
                        int base = d.min >= 0 ? d.min : 0;
                        current = base + ((current - base + d.step / 2) / d.step) * d.step;
                        if (current < d.min) current = d.min;
                        if (current > d.max) current = d.max;
                    }
                } else {
                    ImGui::SetNextItemWidth(180.0f);
                    changed = ImGui::InputInt(d.label, &current);
                    if (current < d.min) current = d.min;
                    if (current > d.max) current = d.max;
                }
                if (changed) {
                    char next[32];
                    std::snprintf(next, sizeof(next), "%d", current);
                    if (pc_settings_set(&config, static_cast<int>(&d - pc_settings_at(0)), next) != 0)
                        setting_error(d, next);
                }
                if (d.apply == PC_SETTING_APPLY_RESTART)
                    ImGui::SameLine(), ImGui::TextDisabled("(restart)");
            } else {
                float current = static_cast<float>(std::atof(value));
                const float lo = d.min == 0 && d.max == 0 ? 0.0f : static_cast<float>(d.min);
                const float hi = d.min == 0 && d.max == 0 ? 1.0f : static_cast<float>(d.max);
                ImGui::SetNextItemWidth(std::max(180.0f, ImGui::GetContentRegionAvail().x - 40.0f));
                if (ImGui::SliderFloat(d.label, &current, lo, hi)) {
                    char next[64];
                    std::snprintf(next, sizeof(next), "%.6g", static_cast<double>(current));
                    if (pc_settings_set(&config, static_cast<int>(&d - pc_settings_at(0)), next) != 0)
                        setting_error(d, next);
                }
                if (d.apply == PC_SETTING_APPLY_RESTART)
                    ImGui::SameLine(), ImGui::TextDisabled("(restart)");
            }
            ImGui::PopID();
        } else {
            char buffer[256];
            std::snprintf(buffer, sizeof(buffer), "%s", value);
            ImGui::SetNextItemWidth(std::max(180.0f, ImGui::GetContentRegionAvail().x - 40.0f));
            if (ImGui::InputText(d.label, buffer, sizeof(buffer), ImGuiInputTextFlags_EnterReturnsTrue)) {
                if (pc_settings_set(&config, static_cast<int>(&d - pc_settings_at(0)), buffer) != 0)
                    setting_error(d, buffer);
            }
        }
        if (d.help && *d.help) {
            ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
            text_wrapped(d.help);
            ImGui::PopStyleColor();
        }
        ImGui::Spacing();
        ImGui::PopID();
        ImGui::PopID();
    }

    void draw_registry_section(int section, Script &script) {
        const PcSettingSectionDescriptor *desc = pc_settings_section(section);
        if (desc == nullptr) return;
        ImGui::PushFont(nullptr, 20.0f);
        ImGui::TextUnformatted(desc->title);
        ImGui::PopFont();
        text_wrapped(desc->subtitle);
        ImGui::Spacing();
        if (ImGui::Button("Reset section")) {
            if (pc_settings_reset_section(&config, section) != 0)
                save_error = "Could not reset this section to defaults.";
        }
        if (section == PC_SETTING_SECTION_SYSTEM) {
            ImGui::SameLine();
            if (ImGui::Button("Reset all settings")) {
                pc_settings_reset_all(&config);
                capture = -1;
            }
            script.track(Target::ResetAllSettings);
        }
        ImGui::SameLine();
        ImGui::TextDisabled("Changes save when you press Start.");
        ImGui::Spacing();
        ImGui::Separator();
        const char *group = nullptr;
        for (int i = 0; i < pc_settings_count(); ++i) {
            const PcSettingDescriptor *d = pc_settings_at(i);
            if (d == nullptr || d->section != section) continue;
            if (d->group != nullptr && d->group[0] && (group == nullptr || std::strcmp(group, d->group) != 0)) {
                group = d->group;
                ImGui::Spacing();
                ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.55f, 0.72f, 0.98f, 1.0f));
                ImGui::TextUnformatted(group);
                ImGui::PopStyleColor();
                ImGui::Separator();
            }
            draw_registry_setting(*d, script);
        }
        (void)script;
    }

    void draw_audio(Script &script)
    {
        ImGui::TextUnformatted("Leave latency at 0 to use the audio backend default.");
        number("Latency (ms)", config.audio_latency, 180, script, Target::Latency, 20);
        number("Volume (%)", config.volume, 100, script, Target::Volume);
        checkbox("Mute", config.mute);
        script.track(Target::Mute);
    }

    void binding(int row, bool pad, Script &script)
    {
        auto &name = pad ? config.gamepad[row] : config.keyboard[row];
        std::string label = capture == row && capture_pad == pad ? "Press input..." : pc_launcher_binding_label(&config, row, pad);
        ImGui::PushID(pad);
        const float reset_width = ImGui::CalcTextSize("Reset").x + 2 * ImGui::GetStyle().FramePadding.x;
        const float width = std::max(ImGui::GetFontSize() * 2,
                                     ImGui::GetContentRegionAvail().x - reset_width - ImGui::GetStyle().ItemSpacing.x);
        if (ImGui::Button((label + "###binding").c_str(), ImVec2(width, 0))) {
            capture = row;
            capture_pad = pad;
        }
        if (row == 0)
            script.track(pad ? Target::Pad : Target::Key);
        ImGui::SameLine();
        if (ImGui::SmallButton("Reset"))
            name[0] = 0;
        if (row == 0 && !pad)
            script.track(Target::KeyDefault);
        ImGui::PopID();
    }

    void draw_controls(Script &script)
    {
        ImGui::TextUnformatted(capture >= 0 ? "Press a new input or Esc to cancel." : "Select a binding to capture an input.");
        if (ImGui::Button("Reset all bindings")) {
            std::memset(config.keyboard, 0, sizeof(config.keyboard));
            std::memset(config.gamepad, 0, sizeof(config.gamepad));
            capture = -1;
        }
        script.track(Target::ResetAll);
        if (ImGui::BeginTable("Bindings", 3, ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_ScrollY, ImVec2(0, 0))) {
            ImGui::TableSetupColumn("Button", ImGuiTableColumnFlags_WidthFixed);
            ImGui::TableSetupColumn("Keyboard");
            ImGui::TableSetupColumn("Gamepad");
            ImGui::TableSetupScrollFreeze(0, 1);
            ImGui::TableHeadersRow();
            for (int row = 0; row < PC_USER_BUTTONS; ++row) {
                ImGui::PushID(row);
                ImGui::TableNextRow();
                ImGui::TableNextColumn();
                ImGui::TextUnformatted(pc_user_button_name(row));
                ImGui::TableNextColumn();
                binding(row, false, script);
                ImGui::TableNextColumn();
                binding(row, true, script);
                ImGui::PopID();
            }
            ImGui::EndTable();
        }
    }

    void draw_cards(Script &script)
    {
        ImGui::InputTextWithHint("Card 1", "Default player card", config.card1, sizeof(config.card1));
        script.track(Target::Card1);
        checkbox("Enable card 2", config.card2);
        script.track(Target::Card2);
        ImGui::BeginDisabled(!config.card2);
        ImGui::InputTextWithHint("Card 2", "Default player card", config.card2_path, sizeof(config.card2_path));
        script.track(Target::Card2Path);
        ImGui::EndDisabled();
    }

    void draw_advanced(Script &script)
    {
        const bool open = ImGui::BeginCombo("Renderer", config.renderer);
        if (!open) script.track(Target::Renderer);
        if (open) {
            if (ImGui::Selectable("auto", std::strcmp(config.renderer, "auto") == 0))
                std::strcpy(config.renderer, "auto");
            for (int i = 0; i < SDL_GetNumRenderDrivers(); ++i) {
                const char *name = SDL_GetRenderDriver(i);
                if (name && std::strlen(name) < sizeof(config.renderer) && pc_user_renderer_available(name)) {
                    if (ImGui::Selectable(name, std::strcmp(config.renderer, name) == 0))
                        std::strcpy(config.renderer, name);
                    if (std::strcmp(name, "software") == 0)
                        script.track(Target::Software);
                }
            }
            ImGui::EndCombo();
        }
        checkbox("Skip launcher on startup", config.skip);
        script.track(Target::Skip);
    }

    PcUserConfig &config;
    const char *config_path;
    Page page = Page::Disc;
    Browser browser;
    std::string message, disc_status, save_error;
    bool disc_valid = false, capture_pad = false;
    int capture = -1;
    std::shared_ptr<Dialog> dialog;
    SDL_Texture *banner = nullptr;
    ImVec2 banner_size;
#ifdef PC_LAUNCHER_TEST
    int overflow = 0;
#endif
};

struct Session {
    SDL_Window *window = nullptr;
    SDL_Renderer *renderer = nullptr;
    ImGuiContext *context = nullptr;
    ImGuiContext *previous = nullptr;
    bool sdl = false;
    bool platform = false;
    bool graphics = false;
    SDL_Texture *banner = nullptr;

    ~Session()
    {
        if (banner)
            SDL_DestroyTexture(banner);
        if (graphics)
            ImGui_ImplSDLRenderer3_Shutdown();
        if (platform)
            ImGui_ImplSDL3_Shutdown();
        if (context) {
            ImGui::DestroyContext(context);
            ImGui::SetCurrentContext(previous);
        }
        SDL_DestroyRenderer(renderer);
        SDL_DestroyWindow(window);
        if (sdl)
            SDL_QuitSubSystem(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD);
    }
};

// The size from a JPEG's start-of-frame segment (SOF0..SOF15 without DHT, JPG and DAC), which
// SDL_ConvertPixels needs before it decodes. False for a stream that reaches its scan without one.
bool jpeg_size(const Uint8 *data, size_t size, int &width, int &height)
{
    size_t at = 2;
    while (at + 4 <= size) {
        if (data[at] != 0xFF)
            return false;
        const Uint8 marker = data[at + 1];
        if (marker == 0xFF) {
            ++at;
            continue;
        }
        if (marker == 0x01 || (marker >= 0xD0 && marker <= 0xD7)) {
            at += 2;
            continue;
        }
        if (marker == 0xD9 || marker == 0xDA)
            return false;
        const size_t length = static_cast<size_t>(data[at + 2]) << 8 | data[at + 3];
        if (length < 2 || at + 2 + length > size)
            return false;
        if (marker >= 0xC0 && marker <= 0xCF && marker != 0xC4 && marker != 0xC8 && marker != 0xCC) {
            if (length < 7)
                return false;
            height = data[at + 5] << 8 | data[at + 6];
            width = data[at + 7] << 8 | data[at + 8];
            return true;
        }
        at += 2 + length;
    }
    return false;
}

// The banner as a texture, or null (one stderr line) to keep the text heading.
SDL_Texture *load_banner(SDL_Renderer *renderer, int &width, int &height)
{
    const void *data = pc_launcher_banner_jpg;
    size_t size = pc_launcher_banner_jpg_size;
    void *file = nullptr;
#ifdef PC_LAUNCHER_TEST
    const char *path = SDL_getenv("MML_LAUNCHER_TEST_BANNER");
    if (path && *path) {
        file = SDL_LoadFile(path, &size);
        data = file;
    }
#endif
    SDL_Surface *image = data ? pc_launcher_image_decode(data, size) : nullptr;
    SDL_free(file);
    SDL_Texture *texture = image ? SDL_CreateTextureFromSurface(renderer, image) : nullptr;
    if (image) {
        width = image->w;
        height = image->h;
        SDL_DestroySurface(image);
    }
    if (!texture)
        std::fprintf(stderr, "pc_game: launcher banner: %s; showing the text heading\n", SDL_GetError());
    return texture;
}

void style_for_scale(float scale)
{
    auto &style = ImGui::GetStyle();
    style = ImGuiStyle();
    ImGui::StyleColorsDark();
    style.FontSizeBase = 17;
    style.FontScaleDpi = scale;
    style.WindowPadding = ImVec2(18, 14);
    style.FramePadding = ImVec2(10, 5);
    style.ItemSpacing = ImVec2(10, 7);
    style.FrameRounding = 5;
    style.ChildRounding = 6;
    style.Colors[ImGuiCol_WindowBg] = ImVec4(0.065f, 0.08f, 0.115f, 1);
    style.Colors[ImGuiCol_ChildBg] = ImVec4(0.10f, 0.12f, 0.16f, 1);
    style.ScaleAllSizes(scale);
}
} // namespace

SDL_Surface *pc_launcher_image_decode(const void *data, size_t size)
{
    static const Uint8 png[] = {0x89, 'P', 'N', 'G'};
    const auto *bytes = static_cast<const Uint8 *>(data);
    if (!data || size < 4 || size > static_cast<size_t>(INT_MAX)) {
        SDL_SetError("the image is empty or too large");
        return nullptr;
    }
    if (std::memcmp(bytes, png, sizeof(png)) == 0) {
        SDL_Surface *loaded = SDL_LoadPNG_IO(SDL_IOFromConstMem(data, size), true);
        if (!loaded)
            return nullptr;
        if (loaded->w > 8192 || loaded->h > 8192) {
            SDL_DestroySurface(loaded);
            SDL_SetError("the image is over 8192 pixels on a side");
            return nullptr;
        }
        SDL_Surface *rgba = SDL_ConvertSurface(loaded, SDL_PIXELFORMAT_RGBA32);
        SDL_DestroySurface(loaded);
        return rgba;
    }
    int width = 0, height = 0;
    if (bytes[0] != 0xFF || bytes[1] != 0xD8 || !jpeg_size(bytes, size, width, height)) {
        SDL_SetError("the image is neither PNG nor JPEG");
        return nullptr;
    }
    if (width < 1 || height < 1 || width > 8192 || height > 8192) {
        SDL_SetError("the JPEG is %dx%d, not 1..8192 pixels on a side", width, height);
        return nullptr;
    }
    SDL_Surface *rgba = SDL_CreateSurface(width, height, SDL_PIXELFORMAT_RGBA32);
    if (rgba && !SDL_ConvertPixels(width, height, SDL_PIXELFORMAT_MJPG, data, static_cast<int>(size),
                                   SDL_PIXELFORMAT_RGBA32, rgba->pixels, rgba->pitch)) {
        SDL_DestroySurface(rgba);
        return nullptr;
    }
    return rgba;
}

const char *pc_launcher_binding_label(const PcUserConfig *config, int row, int gamepad)
{
    const char *saved = gamepad ? config->gamepad[row] : config->keyboard[row];
    if (saved[0])
        return saved;
    // An empty slot keeps the default binding (pc_main binds only saved names): show that input.
    const char *name = pc_pad_sdl_default_name(gamepad, 1u << row);
    return name && name[0] ? name : "None";
}

int pc_launcher_should_open(PcLauncherRequest request, int has_disc_argument, int skip, int shift)
{
    return request == PC_LAUNCHER_FORCE ||
           (request == PC_LAUNCHER_AUTO && (shift || (!has_disc_argument && !skip)));
}

int pc_launcher_shift_held(void)
{
    if (!SDL_InitSubSystem(SDL_INIT_VIDEO))
        return false;
    SDL_PumpEvents();
    const bool held = (SDL_GetModState() & SDL_KMOD_SHIFT) != 0;
    SDL_QuitSubSystem(SDL_INIT_VIDEO);
    return held;
}

int pc_launcher_run(PcUserConfig *config, const char *config_path, char *err, size_t size)
{
    auto fail = [err, size](const char *what, const char *detail) {
        if (err && size)
            std::snprintf(err, size, "%s%s%s", what, detail ? ": " : "", detail ? detail : "");
        return -1;
    };
    if (err && size)
        *err = '\0';
    if (!config)
        return fail("Launcher needs a configuration", nullptr);

    Session session;
    Script script;
    if (script.invalid)
        return fail("Unknown MML_LAUNCHER_TEST script", nullptr);

    constexpr auto flags = SDL_INIT_VIDEO | SDL_INIT_GAMEPAD;
    pc_app_identity_init();
    session.sdl = SDL_InitSubSystem(flags);
    if (!session.sdl)
        return fail("SDL_Init", SDL_GetError());
    if (!script.attach_gamepad())
        return fail("Attach launcher test gamepad", SDL_GetError());
    // 800x660: the tallest page needs 634 px under the 267 px banner at scale 1 (pc-launcher-test checks
    // no page scrolls); with a 32 px top bar and a title bar it fits a 1366x768 screen's usable height.
    session.window = SDL_CreateWindow(PC_APP_NAME, 800, 660, SDL_WINDOW_HIGH_PIXEL_DENSITY | SDL_WINDOW_RESIZABLE);
    if (!session.window)
        return fail("Create launcher window", SDL_GetError());
    pc_app_icon_set(session.window);
    SDL_SetWindowMinimumSize(session.window, 560, 390);
    // A null renderer name lets SDL use SDL_HINT_RENDER_DRIVER, as in the game's video path.
    session.renderer = SDL_CreateRenderer(session.window, nullptr);
    if (!session.renderer)
        session.renderer = SDL_CreateRenderer(session.window, "software");
    if (!session.renderer)
        return fail("Create launcher renderer", SDL_GetError());
    const bool vsync = !script.active() && SDL_SetRenderVSync(session.renderer, 1);
    int banner_width = 0, banner_height = 0;
    session.banner = load_banner(session.renderer, banner_width, banner_height);

    IMGUI_CHECKVERSION();
    session.previous = ImGui::GetCurrentContext();
    session.context = ImGui::CreateContext();
    ImGui::SetCurrentContext(session.context);
    ImGuiIO &io = ImGui::GetIO();
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad;
    io.IniFilename = nullptr;
    io.LogFilename = nullptr;
    session.platform = ImGui_ImplSDL3_InitForSDLRenderer(session.window, session.renderer);
    if (!session.platform)
        return fail("Initialize ImGui SDL platform backend", nullptr);
    if (script.has_virtual_gamepad())
        ImGui_ImplSDL3_SetGamepadMode(ImGui_ImplSDL3_GamepadMode_AutoAll);
    session.graphics = ImGui_ImplSDLRenderer3_Init(session.renderer);
    if (!session.graphics)
        return fail("Initialize ImGui SDL renderer backend", nullptr);

    Shell shell(*config, config_path);
    shell.set_banner(session.banner, banner_width, banner_height);
    float scale = 0;
#ifdef PC_LAUNCHER_TEST
    const char *screenshot = SDL_getenv("MML_LAUNCHER_SCREENSHOT");
#else
    const char *screenshot = nullptr;
#endif
    for (;;) {
        SDL_Event event;
        while (SDL_PollEvent(&event)) {
            if (shell.capture_event(event))
                continue;
            ImGui_ImplSDL3_ProcessEvent(&event);
            if (event.type == SDL_EVENT_QUIT ||
                (event.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED && shell.closing_allowed() &&
                 event.window.windowID == SDL_GetWindowID(session.window)))
                return PC_LAUNCHER_QUIT;
        }
        const float new_scale = std::max(1.0f, SDL_GetWindowDisplayScale(session.window) /
                                                std::max(1.0f, SDL_GetWindowPixelDensity(session.window)));
        if (std::abs(new_scale - scale) > 0.01f) {
            scale = new_scale;
            style_for_scale(scale);
        }

        ImGui_ImplSDLRenderer3_NewFrame();
        if (!script.begin_frame(io, session.window, shell.pending_dialog()))
            return fail("Set launcher test gamepad button", SDL_GetError());
        // Publish virtual button changes before the ImGui backend polls for this frame.
        if (script.has_virtual_gamepad())
            SDL_UpdateJoysticks();
        ImGui_ImplSDL3_NewFrame();
        ImGui::NewFrame();
        const int result = shell.draw(session.window, script);
        ImGui::Render();

        SDL_SetRenderDrawColor(session.renderer, 17, 20, 29, 255);
        if (!SDL_RenderClear(session.renderer))
            return fail("Clear launcher view", SDL_GetError());
        ImGui_ImplSDLRenderer3_RenderDrawData(ImGui::GetDrawData(), session.renderer);
        if (screenshot && *screenshot) {
            SDL_Surface *pixels = SDL_RenderReadPixels(session.renderer, nullptr);
            if (!pixels)
                return fail("Capture launcher view", SDL_GetError());
            const bool saved = SDL_SaveBMP(pixels, screenshot);
            SDL_DestroySurface(pixels);
            if (!saved)
                return fail("Save launcher screenshot", SDL_GetError());
            return PC_LAUNCHER_QUIT;
        }
        if (!SDL_RenderPresent(session.renderer))
            return fail("Present launcher view", SDL_GetError());

        if (result != Shell::running)
            return result;
        if (script.expired())
            return fail("Launcher test script reached its frame limit", nullptr);
        if (!vsync && !script.active())
            SDL_Delay(16);
    }
}
