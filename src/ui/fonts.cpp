#include "ui/fonts.hpp"

#include <array>
#include <cstddef>
#include <cstdio>
#include <filesystem>
#include <system_error>

namespace baccan::ui::embedded { // generated from assets/fonts (cmake/embed_file.cmake)
extern const unsigned char inter_regular[];
extern const std::size_t inter_regular_size;
extern const unsigned char inter_semibold[];
extern const std::size_t inter_semibold_size;
extern const unsigned char lucide_icons[];
extern const std::size_t lucide_icons_size;
} // namespace baccan::ui::embedded

namespace baccan::ui::fonts {

namespace {

ImFont* g_regular = nullptr;
ImFont* g_strong = nullptr;

/// A system font merged after Inter and the icons, for scripts Inter does not cover.
const char* fallback_font_path() {
    static constexpr std::array<const char*, 8> kCandidates = {
        "/usr/share/fonts/truetype/noto/NotoSans-Regular.ttf",
        "/usr/share/fonts/noto/NotoSans-Regular.ttf",
        "/usr/share/fonts/google-noto/NotoSans-Regular.ttf",
        "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
        "/usr/share/fonts/TTF/DejaVuSans.ttf",
        "/usr/share/fonts/dejavu-sans-fonts/DejaVuSans.ttf",
        "/usr/share/fonts/truetype/liberation/LiberationSans-Regular.ttf",
        "/usr/share/fonts/liberation-sans/LiberationSans-Regular.ttf",
    };
    for (const char* path : kCandidates) {
        std::error_code ec;
        if (std::filesystem::is_regular_file(path, ec)) {
            return path;
        }
    }
    return nullptr;
}

/// Inter must not answer for the icons' private-use codepoints.
constexpr std::array<ImWchar, 3> kPrivateUse = {0xE000, 0xF8FF, 0};

/// Inter draws "1" much narrower than "4", so a changing value pushed whatever stood beside it.
/// The digits come from a second source of the same font that gives all ten one advance: that of
/// the widest, as a fraction of the font size (from the font's own metrics, rounded up).
constexpr float kRegularDigitAdvance = 0.5340F;
constexpr float kStrongDigitAdvance = 0.5505F;
constexpr std::array<ImWchar, 5> kDigitsAndPrivateUse = {'0', '9', 0xE000, 0xF8FF, 0};

ImFont* add_family(const unsigned char* data, std::size_t size, float base_size_px, float digit_advance,
                   const char* name, const char* fallback) {
    ImGuiIO& io = ImGui::GetIO();
    ImFontConfig text;
    text.FontDataOwnedByAtlas = false; // static data, never freed
    text.GlyphExcludeRanges = kDigitsAndPrivateUse.data();
    text.OversampleH = 2;
    std::snprintf(text.Name, sizeof text.Name, "%s", name);
    // ImGui only reads the data; the API is not const-correct.
    ImFont* font = io.Fonts->AddFontFromMemoryTTF(const_cast<unsigned char*>(data), static_cast<int>(size),
                                                  base_size_px, &text);
    if (font == nullptr) {
        return nullptr;
    }
    ImFontConfig digits = text;
    digits.MergeMode = true;
    digits.GlyphExcludeRanges = kPrivateUse.data(); // all else was found in the first source
    digits.GlyphMinAdvanceX = base_size_px * digit_advance; // narrower digits are centred in it
    std::snprintf(digits.Name, sizeof digits.Name, "%s digits", name);
    io.Fonts->AddFontFromMemoryTTF(const_cast<unsigned char*>(data), static_cast<int>(size), base_size_px,
                                   &digits);
    ImFontConfig icon;
    icon.MergeMode = true;
    icon.FontDataOwnedByAtlas = false;
    icon.GlyphMinAdvanceX = base_size_px * 1.05F; // icons line up in toolbars
    icon.GlyphOffset = ImVec2(0.0F, base_size_px * 0.12F);
    std::snprintf(icon.Name, sizeof icon.Name, "Lucide icons");
    io.Fonts->AddFontFromMemoryTTF(const_cast<unsigned char*>(embedded::lucide_icons),
                                   static_cast<int>(embedded::lucide_icons_size), base_size_px, &icon);
    if (fallback != nullptr) {
        ImFontConfig more;
        more.MergeMode = true;
        io.Fonts->AddFontFromFileTTF(fallback, base_size_px, &more);
    }
    return font;
}

} // namespace

bool load(float base_size_px) {
    const char* fallback = fallback_font_path();
    g_regular = add_family(embedded::inter_regular, embedded::inter_regular_size, base_size_px,
                           kRegularDigitAdvance, "Inter Regular", fallback);
    g_strong = add_family(embedded::inter_semibold, embedded::inter_semibold_size, base_size_px,
                          kStrongDigitAdvance, "Inter SemiBold", fallback);
    if (g_regular == nullptr) {
        ImFontConfig cfg;
        cfg.SizePixels = base_size_px;
        g_regular = ImGui::GetIO().Fonts->AddFontDefault(&cfg);
    }
    ImGui::GetIO().FontDefault = g_regular;
    ImGui::GetStyle().FontSizeBase = base_size_px;
    return g_regular != nullptr;
}

namespace {

/// `font` if it belongs to the current ImGui context (a font of a context destroyed since, as in
/// tests that make several, is never handed out).
bool in_current_context(const ImFont* font) noexcept {
    return font != nullptr && ImGui::GetCurrentContext() != nullptr &&
           ImGui::GetIO().Fonts->Fonts.contains(const_cast<ImFont*>(font));
}

} // namespace

ImFont* regular() noexcept {
    return in_current_context(g_regular) ? g_regular : ImGui::GetFont();
}

ImFont* strong() noexcept {
    return in_current_context(g_strong) ? g_strong : regular();
}

} // namespace baccan::ui::fonts
