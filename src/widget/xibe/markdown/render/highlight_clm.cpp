// highlight_clm.cpp — the tokenizer for CLM (github.com/1ay1/clm).
//
// Its own, not a row in highlight.cpp's tables, for what a table can't say:
// strings hold expressions in braces, which hold strings; `"""` text is raw;
// `Map.set` is one name though `set` is a keyword; and most words (`type`,
// `test`, `when`, `line`) are keywords only where nothing else can stand.
// Follows compiler/syntax/lexer.clm and token.clm there.

#include <algorithm>
#include <cctype>
#include <initializer_list>
#include <string_view>
#include <vector>

#include "maya/widget/xibe/markdown/highlight.hpp"

namespace maya::syntax {
namespace {

bool any_of(std::string_view word, std::initializer_list<std::string_view> list) {
    return std::ranges::find(list, word) != list.end();
}
bool is_digit(char c) { return std::isdigit(static_cast<unsigned char>(c)) != 0; }
bool is_upper(char c) { return std::isupper(static_cast<unsigned char>(c)) != 0; }
bool is_word(char c)  { return std::isalnum(static_cast<unsigned char>(c)) || c == '_'; }
bool is_op(char c)    { return std::string_view{"+-*/%=<>|!?"}.contains(c); }
bool is_punct(char c) { return std::string_view{"(){}[],:."}.contains(c); }

struct ClmLexer {
    std::string_view   s;
    std::vector<Span>& out;
    std::size_t        i = 0;
    int                depth = 0;     // open braces
    std::vector<int>   holes;         // the depth at each string waiting for its `}`

    void push(std::size_t start, std::size_t end, Capture cap) {
        if (end > start)
            out.push_back({static_cast<std::uint32_t>(start),
                           static_cast<std::uint32_t>(end - start), cap});
    }
    [[nodiscard]] char at(std::size_t k) const { return k < s.size() ? s[k] : '\0'; }
    [[nodiscard]] bool triple(std::size_t k) const { return s.substr(k, 3) == "\"\"\""; }

    void run() {
        while (i < s.size()) {
            const char c = s[i];
            if (c == '\n') {
                // A string ends on its line; code cut off inside one must not
                // colour what follows.
                holes.clear();
                ++i;
            }
            else if (c == '#') {
                const std::size_t start = i;
                i = std::min(s.find('\n', i), s.size());
                push(start, i, Capture::Comment);
            }
            else if (triple(i))      raw_text();
            else if (c == '"')       text(i, i + 1);
            else if (c == '\'')      character();
            else if (is_digit(c))    number();
            else if (is_word(c))     word();
            else if (c == '}' && !holes.empty() && holes.back() == depth) {
                holes.pop_back();
                push(i, i + 1, Capture::Punctuation);
                text(i + 1, i + 1);
            }
            else if (c == '.' && at(i + 1) == '.') {
                const std::size_t start = i;
                i += at(i + 2) == '<' ? 3 : 2;
                push(start, i, Capture::Operator);
            }
            else if (is_op(c)) {
                const std::size_t start = i;
                while (is_op(at(i))) ++i;
                push(start, i, Capture::Operator);
            }
            else {
                if (c == '{') ++depth;
                if (c == '}') --depth;
                if (is_punct(c)) push(i, i + 1, Capture::Punctuation);
                ++i;
            }
        }
    }

    // `"""` to `"""`, where \ and { are nothing special. A fourth quote
    // belongs to the text.
    void raw_text() {
        const std::size_t start = i;
        for (i += 3; i < s.size(); ++i)
            if (triple(i) && at(i + 3) != '"') { i += 3; break; }
        push(start, i, Capture::String);
    }

    // A string from `start`, its text read from `from`: up to its end, or to
    // the `{` of an expression in it.
    void text(std::size_t start, std::size_t from) {
        for (i = from; i < s.size() && s[i] != '\n'; ++i) {
            if (s[i] == '\\' && i + 1 < s.size() && s[i + 1] != '\n') {
                i += s.substr(i, 3) == "\\u{" ? 2 : 1;      // \u{1B} is no expression
                continue;
            }
            if (s[i] == '"') { ++i; break; }
            if (s[i] == '{') {
                push(start, i, Capture::String);
                push(i, i + 1, Capture::Punctuation);
                ++i;
                holes.push_back(depth);
                return;
            }
        }
        push(start, i, Capture::String);
    }

    void character() {
        const std::size_t start = i++;
        while (i < s.size() && s[i] != '\n') {
            if (s[i] == '\\' && i + 1 < s.size() && s[i + 1] != '\n') { i += 2; continue; }
            if (s[i++] == '\'') break;
        }
        push(start, i, Capture::String);
    }

    // 1_000, 0xFF, 2.5, 1.0e-3, and times: 500ms, 2s, 5min, 1h.
    void number() {
        const std::size_t start = i;
        auto digits = [&] { while (is_digit(at(i)) || at(i) == '_') ++i; };
        digits();
        if (at(i) == '.' && is_digit(at(i + 1))) { ++i; digits(); }
        if (at(i) == 'e' && (at(i + 1) == '-' || at(i + 1) == '+')) { i += 2; digits(); }
        while (is_word(at(i))) ++i;      // 0xFF, 1e9, and the unit of a time
        push(start, i, Capture::Number);
    }

    void word() {
        const std::size_t start = i;
        while (is_word(at(i))) ++i;
        const auto w = s.substr(start, i - start);
        // `Map.set`, `r.body`: a name's last part is never a keyword.
        const bool part = start > 0 && s[start - 1] == '.'
                       && !(start > 1 && s[start - 2] == '.');
        if (!part) {
            if (any_of(w, {"true", "false"})) { push(start, i, Capture::Constant); return; }
            if (any_of(w, {"if", "else", "for", "match", "become"})) {
                push(start, i, Capture::KeywordCtrl);
                return;
            }
            if (keyword(w, start)) { push(start, i, Capture::Keyword); return; }
        }
        if (is_upper(w[0])) push(start, i, Capture::Type);
        else if (at(i) == '(' || (!part && event(w, start))) push(start, i, Capture::Function);
    }

    [[nodiscard]] bool keyword(std::string_view w, std::size_t start) const {
        if (any_of(w, {"and", "do", "embed", "fn", "in", "let", "model", "not", "or", "set"}))
            return true;
        const std::size_t line = start == 0 ? 0 : s.rfind('\n', start - 1) + 1;   // npos + 1 is 0
        if (start == line)
            return any_of(w, {"app", "const", "effect", "example", "hidden", "loop", "main",
                              "on", "test", "type", "use", "view"});
        // The rest are names like any other, unless what follows begins
        // something: `line + 1` and `key: 2` use a name, `line "x"` does not.
        if (at(i) != ' ' && at(i) != '(') return false;
        const auto before = s.substr(line, start - line);
        if (any_of(w, {"each", "latest"})) return before.ends_with("do ");
        if (at(i) != ' ' || std::string_view{":=,)]}+-*/%<>|.?!\n"}.contains(at(i + 1))
            || i + 1 >= s.size())
            return false;
        if (any_of(w, {"uses", "when"})) return true;
        const auto last = before.find_last_not_of(" \t");
        if (w == "kept")       // a field or model value that is saved
            return std::islower(static_cast<unsigned char>(at(i + 1)))
                && (last == std::string_view::npos || before[last] == '{' || before[last] == ',');
        return last == std::string_view::npos     // the steps of a test
            && any_of(w, {"answer", "click", "end", "enter", "expect", "input", "key", "line",
                          "message", "paste", "resize", "visit", "wait"});
    }

    // `on start`, `on key k`: what an app hears.
    [[nodiscard]] bool event(std::string_view w, std::size_t start) const {
        if (start < 3 || s.substr(start - 3, 3) != "on " || (start > 3 && s[start - 4] != '\n'))
            return false;
        return any_of(w, {"click", "end", "every", "input", "key", "line", "message", "paste",
                          "resize", "start", "visit"});
    }
};

} // namespace

void clm_highlight(std::string_view src, std::vector<Span>& out) {
    ClmLexer{.s = src, .out = out}.run();
}

} // namespace maya::syntax
