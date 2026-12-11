// Searching, documenting and running the commands of command_catalog.hpp. The built-in entries
// themselves are in command_catalog.cpp.
#include "core/command_catalog.hpp"

#include <algorithm>
#include <cctype>
#include <map>
#include <string>

namespace baccan::core {

namespace {

std::string lower(std::string_view s) {
    std::string out(s);
    std::ranges::transform(out, out.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return out;
}

bool is_word_char(char c) {
    return std::isalnum(static_cast<unsigned char>(c)) != 0;
}

/// 3: `text` starts with `word`; 2: a word of `text` starts with it; 1: found inside; 0: not found.
int find_quality(const std::string& text, const std::string& word) {
    if (word.empty()) {
        return 3;
    }
    std::size_t at = text.find(word);
    if (at == std::string::npos) {
        return 0;
    }
    if (at == 0) {
        return 3;
    }
    for (; at != std::string::npos; at = text.find(word, at + 1)) {
        if (!is_word_char(text[at - 1])) {
            return 2;
        }
    }
    return 1;
}

/// The letters of `word` in order in `text`, each at a word start ("sa" → "Save As").
bool initials_match(const std::string& text, const std::string& word) {
    std::size_t w = 0;
    for (std::size_t i = 0; i < text.size() && w < word.size(); ++i) {
        const bool start = is_word_char(text[i]) && (i == 0 || !is_word_char(text[i - 1]));
        if (start && text[i] == word[w]) {
            ++w;
        }
    }
    return w == word.size() && word.size() >= 2;
}

bool is_stop_word(const std::string& w) {
    // Words of a question ("where is the mixer", "how do I export") that say nothing about the command.
    static constexpr std::string_view kStop[] = {"a", "an", "the", "is", "are", "where", "how", "do", "i", "can",
                                                 "to", "of", "my", "what", "which", "find", "in", "on", "it"};
    for (const std::string_view s : kStop) {
        if (w == s) {
            return true;
        }
    }
    return false;
}

std::vector<std::string> split_words(std::string_view query) {
    std::vector<std::string> words;
    std::string cur;
    for (const char c : lower(query)) {
        if (std::isspace(static_cast<unsigned char>(c)) != 0) {
            if (!cur.empty()) {
                words.push_back(std::move(cur));
                cur.clear();
            }
        } else {
            cur.push_back(c);
        }
    }
    if (!cur.empty()) {
        words.push_back(std::move(cur));
    }
    std::vector<std::string> kept;
    for (std::string& w : words) {
        if (!is_stop_word(w)) {
            kept.push_back(std::move(w));
        }
    }
    return kept.empty() ? words : kept; // a query of stop words alone still searches
}

std::string escape_cell(std::string_view s) {
    std::string out;
    for (const char c : s) {
        if (c == '|') {
            out += "\\|";
        } else {
            out.push_back(c);
        }
    }
    return out;
}

std::string shortcut_cell(const CommandInfo& c) {
    if (c.shortcut.empty()) {
        return {};
    }
    std::string out;
    std::size_t from = 0;
    while (true) {
        const std::size_t sep = c.shortcut.find(" / ", from);
        const std::string_view part = std::string_view(c.shortcut).substr(from, sep == std::string::npos ? std::string::npos : sep - from);
        if (!out.empty()) {
            out += " / ";
        }
        out += "`";
        out += part;
        out += "`";
        if (sep == std::string::npos) {
            break;
        }
        from = sep + 3;
    }
    return out;
}

} // namespace

int command_match_score(const CommandInfo& cmd, std::string_view query) {
    const std::vector<std::string> words = split_words(query);
    if (words.empty()) {
        return 1;
    }
    const std::string title = lower(cmd.title);
    const std::string category = lower(cmd.category);
    const std::string where = lower(cmd.where);
    const std::string shortcut = lower(cmd.shortcut);
    const std::string keywords = lower(cmd.keywords);
    const std::string description = lower(cmd.description);
    const std::string id = lower(cmd.id);

    int score = 0;
    for (const std::string& w : words) {
        int best = 0;
        best = std::max(best, find_quality(title, w) * 30);
        if (initials_match(title, w)) {
            best = std::max(best, 50);
        }
        best = std::max(best, find_quality(category, w) * 10);
        best = std::max(best, find_quality(keywords, w) * 8);
        best = std::max(best, find_quality(where, w) * 6);
        best = std::max(best, find_quality(shortcut, w) * 7);
        best = std::max(best, find_quality(id, w) * 4);
        best = std::max(best, find_quality(description, w) * 2);
        if (best == 0) {
            return 0; // every word must be found
        }
        score += best;
    }
    // The whole query at the start of the title ranks first ("save" → "Save" before "Save As...").
    const std::string whole = lower(query);
    if (title.starts_with(whole)) {
        score += 40 + (title.size() == whole.size() ? 20 : 0);
    }
    return score;
}

std::vector<CommandMatch> search_commands(const std::vector<CommandInfo>& commands, std::string_view query,
                                          std::size_t limit) {
    std::vector<CommandMatch> out;
    for (std::size_t i = 0; i < commands.size(); ++i) {
        const int s = command_match_score(commands[i], query);
        if (s > 0) {
            out.push_back({i, s});
        }
    }
    std::ranges::stable_sort(out, [](const CommandMatch& a, const CommandMatch& b) { return a.score > b.score; });
    if (limit > 0 && out.size() > limit) {
        out.resize(limit);
    }
    return out;
}

std::string markdown_anchor(std::string_view heading) {
    // GitHub: lower case, spaces become '-', other punctuation (and "—") is dropped.
    std::string out;
    for (const char c : lower(heading)) {
        const auto u = static_cast<unsigned char>(c);
        if (u < 0x80 && (std::isalnum(u) != 0 || c == '-' || c == '_')) {
            out.push_back(c);
        } else if (c == ' ') {
            out.push_back('-');
        }
    }
    return out;
}

std::string commands_markdown(const std::vector<CommandInfo>& commands) {
    std::string md;
    md += "# Baccan Studio — command reference\n\n";
    md += "<!-- Generated from src/core/command_catalog.cpp. Do not edit by hand: change the catalogue and run\n"
          "     `BACCAN_UPDATE_DOCS=1 ctest -R \"command reference\"` (docs/HELP_AND_DOCS.md). -->\n\n";
    md += "Every command you can look for in **Help → Search commands** (`Ctrl+Shift+P`), where it lives, its\n"
          "shortcut and what it does. Shortcuts marked *(in the panel)* work while that panel has the keyboard\n"
          "focus (click inside it first). The last column names the MCP tool that does the same for an AI\n"
          "assistant or `tools/baccan_ctl.py`. The [user guide](USER_GUIDE.md) explains each area in depth.\n\n";
    // Categories in order of first appearance.
    std::vector<std::string> order;
    std::map<std::string, std::vector<const CommandInfo*>> by_cat;
    for (const CommandInfo& c : commands) {
        if (!by_cat.contains(c.category)) {
            order.push_back(c.category);
        }
        by_cat[c.category].push_back(&c);
    }
    md += "## Contents\n\n";
    for (const std::string& cat : order) {
        md += "- [" + cat + "](#" + markdown_anchor(cat) + ")\n";
    }
    md += "\n";
    for (const std::string& cat : order) {
        md += "## " + cat + "\n\n";
        md += "| Command | Shortcut | Where | What it does | MCP tool |\n";
        md += "|---------|----------|-------|--------------|----------|\n";
        for (const CommandInfo* c : by_cat[cat]) {
            std::string title = escape_cell(c->title);
            if (!c->guide.empty()) {
                title = "[" + title + "](USER_GUIDE.md#" + c->guide + ")";
            }
            std::string keys = shortcut_cell(*c);
            if (c->scope == ShortcutScope::Panel && !keys.empty()) {
                keys += " *(in the panel)*";
            }
            md += "| " + title + " | " + keys + " | " + escape_cell(c->where) + " | " + escape_cell(c->description) +
                  " | " + (c->mcp_tool.empty() ? std::string() : "`" + c->mcp_tool + "`") + " |\n";
        }
        md += "\n";
    }
    md.pop_back(); // one newline at the end of the file
    return md;
}

// ---- CommandRegistry --------------------------------------------------------------------------

CommandRegistry::CommandRegistry() {
    for (const CommandInfo& info : builtin_commands()) {
        entries_.push_back({info, {}, {}});
    }
}

bool CommandRegistry::add(CommandInfo info, Action run, Enabled enabled) {
    if (info.id.empty()) {
        return false;
    }
    ++revision_;
    for (Entry& e : entries_) {
        if (e.info.id == info.id) {
            e = {std::move(info), std::move(run), std::move(enabled)};
            return true;
        }
    }
    entries_.push_back({std::move(info), std::move(run), std::move(enabled)});
    return true;
}

bool CommandRegistry::bind(std::string_view id, Action run, Enabled enabled) {
    for (Entry& e : entries_) {
        if (e.info.id == id) {
            e.run = std::move(run);
            e.enabled = std::move(enabled);
            ++revision_;
            return true;
        }
    }
    return false;
}

void CommandRegistry::remove_owner(std::string_view owner) {
    const auto removed = std::erase_if(entries_, [&](const Entry& e) { return e.info.owner == owner; });
    if (removed > 0) {
        ++revision_;
    }
}

const CommandRegistry::Entry* CommandRegistry::find(std::string_view id) const {
    for (const Entry& e : entries_) {
        if (e.info.id == id) {
            return &e;
        }
    }
    return nullptr;
}

std::vector<CommandInfo> CommandRegistry::infos() const {
    std::vector<CommandInfo> out;
    out.reserve(entries_.size());
    for (const Entry& e : entries_) {
        out.push_back(e.info);
    }
    return out;
}

bool CommandRegistry::can_run(std::string_view id) const {
    const Entry* e = find(id);
    return e != nullptr && e->run && (!e->enabled || e->enabled());
}

bool CommandRegistry::run(std::string_view id) const {
    const Entry* e = find(id);
    if (e == nullptr || !e->run || (e->enabled && !e->enabled())) {
        return false;
    }
    e->run();
    return true;
}

std::vector<const CommandRegistry::Entry*> CommandRegistry::search(std::string_view query, std::size_t limit) const {
    std::vector<std::pair<const Entry*, int>> scored;
    for (const Entry& e : entries_) {
        const int s = command_match_score(e.info, query);
        if (s > 0) {
            scored.emplace_back(&e, s);
        }
    }
    std::ranges::stable_sort(scored, [](const auto& a, const auto& b) { return a.second > b.second; });
    std::vector<const Entry*> out;
    for (const auto& [e, s] : scored) {
        if (limit > 0 && out.size() >= limit) {
            break;
        }
        out.push_back(e);
    }
    return out;
}

} // namespace baccan::core
