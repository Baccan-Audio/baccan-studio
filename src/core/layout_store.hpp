#pragma once

#include "core/app_settings.hpp"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace baccan::core {

/// A saved arrangement of the panels (docs/UI_WINDOWING.md, "Layouts"): the dock tree with its
/// sizes and the windows in it (Dear ImGui's own settings text), which panels are shown and the
/// place of the ones in their own windows. One file per layout under `<config>/layouts/`.
struct SavedLayout {
    std::string name;  ///< as the person typed it (trimmed)
    std::string file;  ///< file name in the layouts folder ("mixing.json"); set by the store
    std::int64_t saved_at = 0; ///< Unix seconds
    /// The main window's size when it was saved (window coordinates). Information only: loading
    /// a layout does not resize the window.
    int window_width = 0;
    int window_height = 0;
    /// The room the dock tree was measured in (the main window's work area, pixels): its sizes are
    /// scaled from this to the room there is when it is loaded.
    float work_width = 0.0F;
    float work_height = 0.0F;
    std::map<std::string, PanelState> panels;
    std::string imgui_ini; ///< the [Window] and [Docking] sections of Dear ImGui's settings

    bool operator==(const SavedLayout&) const = default;
};

/// A file in the layouts folder that could not be read, and why.
struct UnreadableLayout {
    std::string file;
    std::string reason;
};

struct LayoutListing {
    std::vector<SavedLayout> layouts; ///< by name, ignoring case
    std::vector<UnreadableLayout> unreadable;
};

inline constexpr std::size_t kMaxLayoutNameLength = 64; ///< characters
inline constexpr std::size_t kMaxLayouts = 50;
inline constexpr int kLayoutFormatVersion = 1;

/// The name as it is kept (surrounding spaces removed), or nothing with the reason in `why`:
/// empty, longer than kMaxLayoutNameLength characters, not UTF-8, a control character, or a
/// path separator (/ or \).
[[nodiscard]] std::optional<std::string> clean_layout_name(std::string_view raw, std::string* why = nullptr);

/// Two names are the same layout when they differ only in the case of A-Z.
[[nodiscard]] bool same_layout_name(std::string_view a, std::string_view b) noexcept;

/// The file name (without ".json") a name is stored under: lower-case ASCII letters, digits and
/// dashes, at most 40 characters; "layout" when nothing of the name is left.
[[nodiscard]] std::string layout_file_stem(std::string_view name);

[[nodiscard]] std::string layout_to_json(const SavedLayout& layout);
/// Reads a layout file's text; nothing (with the reason) when it is not one.
[[nodiscard]] std::optional<SavedLayout> layout_from_json(std::string_view text, std::string* why = nullptr);

/// The named layouts in one folder. Every write goes through a temporary file and a rename
/// (core/atomic_file.hpp); a damaged file is listed as unreadable and never stops the others.
class LayoutStore {
public:
    explicit LayoutStore(std::filesystem::path dir);

    [[nodiscard]] const std::filesystem::path& dir() const noexcept { return dir_; }

    [[nodiscard]] LayoutListing list() const;
    /// The layout with this name (ignoring case); nothing with the reason otherwise.
    [[nodiscard]] std::optional<SavedLayout> find(std::string_view name, std::string* why = nullptr) const;
    /// Saves `layout` under its name. A layout of that name is replaced only when `replace`;
    /// otherwise the reply says it exists. `saved` receives what was written (clean name, file).
    bool save(const SavedLayout& layout, bool replace, std::string* why = nullptr, SavedLayout* saved = nullptr);
    /// Gives a layout another name (also one that differs only in case).
    bool rename(std::string_view from, std::string_view to, std::string* why = nullptr, SavedLayout* renamed = nullptr);
    /// Deletes a layout's file.
    bool remove(std::string_view name, std::string* why = nullptr);

private:
    [[nodiscard]] std::string free_file_name(std::string_view name, const LayoutListing& listing,
                                             std::string_view keep = {}) const;
    std::filesystem::path dir_;
};

} // namespace baccan::core
