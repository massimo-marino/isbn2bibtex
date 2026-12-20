// isbn2bibtex - turn ISBN / DOI codes into BibTeX entries (library part).
//
// C++23 implementation for Ubuntu 24.04+ (g++ >= 13, libcurl, nlohmann-json).
// See README.md for details.
//
// Compared with the original single-file program, std::regex is no longer used:
// libstdc++'s regex executor recurses once per matched character and overflows
// the stack (SIGSEGV) on inputs of roughly 100 000 characters. Every pattern was
// replaced with a small linear-time scanner.

#include "isbn2bibtex.hpp"

#include <curl/curl.h>

#include <signal.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <iostream>
#include <map>
#include <memory>
#include <system_error>
#include <thread>

namespace i2b {

namespace fs = std::filesystem;

const std::string kHelpText = R"(isbn2bibtex @VERSION@ - generate BibTeX entries from ISBN or DOI codes

USAGE
  isbn2bibtex [ --help ] [ --version ] [ --log <log-file> ]
      { <isbn-or-doi> | --read-from-file <isbn-or-doi-file-name> }
      [ --save-to-file <bibtex-file-name> ]
      [ --retry <max-retries> [ --delay <seconds> ] ]

ARGUMENTS
  <isbn-or-doi>
      A single ISBN-10, ISBN-13 or DOI, optionally in single or double quotes.
      Accepted prefixes: "ISBN-13:", "ISBN-10:", "ISBN:", "doi:",
      "https://doi.org/". ISBN check digits are validated and ISBN-10 codes
      are converted to ISBN-13.
  --read-from-file <isbn-or-doi-file-name>
      Read the codes from a text file, one per line. Blank lines, lines that
      start with '#' and any text after a '#' are ignored. No quotes needed.
      Exactly one of <isbn-or-doi> and --read-from-file must be given.
  --save-to-file <bibtex-file-name>
      Append every generated BibTeX entry to this file (created if missing).
      The extension '.bib' is added automatically (with a warning) if absent.
  --log <log-file>
      Log file, created in / appended to in the working directory. The
      extension '.log' is added automatically (with a warning) if absent.
      Default: isbn2bibtex.log, or <isbn-or-doi-file-name> with extension
      '.log' when --read-from-file is used.
  --retry <max-retries>
      Maximum number of retries of a request that failed with HTTP 408 or
      429 (no other error is retried). Default: 0.
  --delay <seconds>
      Seconds (real number between 0 and 86400) to wait before each retry.
      Only used together with --retry. Default: 0.5.
  --help       Print this help text and exit.
  --version    Print the version and exit.

All generated BibTeX entries are also copied to the clipboard (wl-copy,
xclip or xsel is needed on Linux). An internet connection is required.

EXIT STATUS
  0 every code produced a BibTeX entry      1 at least one code failed
  2 usage error                             3 no internet connection

EXAMPLES
  isbn2bibtex 978-0-13-110362-7
  isbn2bibtex "ISBN-13: 978-0-306-40615-7" --save-to-file refs
  isbn2bibtex doi:10.1038/nphys1170 --retry 3 --delay 2
  isbn2bibtex --read-from-file codes.txt --save-to-file refs.bib --log run.log
)";

// ---------------------------------------------------------------------------
// String helpers
// ---------------------------------------------------------------------------
namespace {

bool is_space(char c) { return std::isspace(static_cast<unsigned char>(c)) != 0; }
bool is_digit(char c) { return c >= '0' && c <= '9'; }
bool is_word(char c) { return is_digit(c) || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_'; }

std::size_t skip_spaces(std::string_view s, std::size_t pos) {
    while (pos < s.size() && is_space(s[pos])) ++pos;
    return pos;
}

// Case-insensitive "does `s` contain `lit` at `pos`?" (`lit` must be lower case).
bool starts_with_at(std::string_view s, std::size_t pos, std::string_view lit) {
    if (pos > s.size() || s.size() - pos < lit.size()) return false;
    for (std::size_t i = 0; i < lit.size(); ++i)
        if (std::tolower(static_cast<unsigned char>(s[pos + i])) != lit[i]) return false;
    return true;
}

int hex_value(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

}  // namespace

std::string trim(std::string_view s) {
    constexpr std::string_view ws = " \t\r\n\f\v";
    const auto b = s.find_first_not_of(ws);
    if (b == std::string_view::npos) return {};
    const auto e = s.find_last_not_of(ws);
    return std::string(s.substr(b, e - b + 1));
}

std::string to_lower(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

bool ends_with_icase(const std::string& s, std::string_view suffix) {
    return s.size() >= suffix.size() && to_lower(s.substr(s.size() - suffix.size())) == suffix;
}

std::string replace_all(std::string s, std::string_view from, std::string_view to) {
    if (from.empty()) return s;  // an empty needle would loop forever
    for (std::size_t pos = 0; (pos = s.find(from, pos)) != std::string::npos; pos += to.size())
        s.replace(pos, from.size(), to);
    return s;
}

std::string strip_quotes(std::string_view in) {
    std::string t = trim(in);
    while (t.size() >= 2 && t.front() == t.back() && (t.front() == '\'' || t.front() == '"'))
        t = trim(std::string_view(t).substr(1, t.size() - 2));
    return t;
}

void append_utf8(std::string& out, char32_t cp) {
    if (cp < 0x80) {
        out += static_cast<char>(cp);
    } else if (cp < 0x800) {
        out += static_cast<char>(0xC0 | (cp >> 6));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    } else if (cp < 0x10000) {
        out += static_cast<char>(0xE0 | (cp >> 12));
        out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    } else {
        out += static_cast<char>(0xF0 | (cp >> 18));
        out += static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
        out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    }
}

std::string percent_decode(std::string_view s) {
    std::string out;
    for (std::size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '%' && i + 2 < s.size() && hex_value(s[i + 1]) >= 0 && hex_value(s[i + 2]) >= 0) {
            out += static_cast<char>(hex_value(s[i + 1]) * 16 + hex_value(s[i + 2]));
            i += 2;
        } else {
            out += s[i];
        }
    }
    return out;
}

// Percent-encode everything except unreserved characters and "/()<>;:".
std::string percent_encode(std::string_view s) {
    static constexpr std::string_view safe = "/()<>;:-._~";
    std::string out;
    for (unsigned char c : s) {
        if (std::isalnum(c) || safe.find(static_cast<char>(c)) != std::string_view::npos)
            out += static_cast<char>(c);
        else
            out += std::format("%{:02X}", c);
    }
    return out;
}

// ---------------------------------------------------------------------------
// ISBN / DOI parsing
// ---------------------------------------------------------------------------
char isbn10_check_digit(std::string_view first9) {
    int total = 0;
    for (int i = 0; i < 9; ++i) total += (10 - i) * (first9[static_cast<std::size_t>(i)] - '0');
    const int v = (11 - total % 11) % 11;
    return v == 10 ? 'X' : static_cast<char>('0' + v);
}

char isbn13_check_digit(std::string_view first12) {
    int total = 0;
    for (int i = 0; i < 12; ++i) total += (first12[static_cast<std::size_t>(i)] - '0') * (i % 2 ? 3 : 1);
    return static_cast<char>('0' + (10 - total % 10) % 10);
}

std::size_t doi_prefix_length(std::string_view s) {
    if (starts_with_at(s, 0, "doi")) {
        const std::size_t p = skip_spaces(s, 3);
        if (p < s.size() && s[p] == ':') return skip_spaces(s, p + 1);
        return 0;
    }
    if (starts_with_at(s, 0, "http")) {
        std::size_t p = 4;
        if (starts_with_at(s, p, "s")) ++p;
        if (!starts_with_at(s, p, "://")) return 0;
        p += 3;
        if (starts_with_at(s, p, "dx.")) p += 3;
        if (starts_with_at(s, p, "doi.org/")) return p + 8;
    }
    return 0;
}

std::optional<IsbnPrefix> isbn_prefix(std::string_view s) {
    if (!starts_with_at(s, 0, "isbn")) return std::nullopt;
    IsbnPrefix result;
    std::size_t pos = 4;

    // Optional "-10", " 13", "13" ... The two digits only declare a length when they are not the
    // start of a longer digit run: "ISBN 1338299190" is an ISBN-10, not "ISBN-13" + "38299190".
    std::size_t q = pos;
    if (q < s.size() && (s[q] == '-' || is_space(s[q]))) ++q;
    if ((starts_with_at(s, q, "10") || starts_with_at(s, q, "13")) && (q + 2 >= s.size() || !is_digit(s[q + 2]))) {
        result.declared = std::string(s.substr(q, 2));
        pos = q + 2;
    }
    pos = skip_spaces(s, pos);
    if (pos < s.size() && (s[pos] == ':' || s[pos] == '=')) ++pos;
    result.length = skip_spaces(s, pos);
    return result;
}

bool is_bare_doi(std::string_view s) {
    if (!s.starts_with("10.")) return false;
    std::size_t p = 3;
    while (p < s.size() && is_digit(s[p])) ++p;
    const std::size_t registrant_digits = p - 3;
    if (registrant_digits < 4 || registrant_digits > 9) return false;
    if (p >= s.size() || s[p] != '/') return false;
    ++p;
    if (p >= s.size()) return false;  // empty suffix
    for (; p < s.size(); ++p) {
        const auto c = static_cast<unsigned char>(s[p]);
        if (std::isspace(c) || std::iscntrl(c)) return false;
    }
    return true;
}

namespace {

bool all_digits(std::string_view s) {
    return std::ranges::all_of(s, [](char c) { return is_digit(c); });
}

}  // namespace

Code parse_code(const std::string& raw) {
    std::string text = strip_quotes(raw);
    if (text.empty()) throw CodeError("empty ISBN/DOI");

    if (const std::size_t n = doi_prefix_length(text); n > 0) {
        const std::string doi = trim(percent_decode(std::string_view(text).substr(n)));
        if (!is_bare_doi(doi))
            throw CodeError(std::format("malformed DOI '{}' (expected 10.<registrant>/<suffix>)", doi));
        return {Code::Kind::Doi, doi};
    }

    std::string declared;
    const auto prefix = isbn_prefix(text);
    if (prefix) {
        declared = prefix->declared;
        text = text.substr(prefix->length);
    }
    if (!prefix && is_bare_doi(text)) return {Code::Kind::Doi, text};

    std::string digits;
    for (char c : text)
        if (!is_space(c) && c != '-') digits += c;

    if (digits.size() == 10 && all_digits(std::string_view(digits).substr(0, 9)) &&
        (is_digit(digits[9]) || digits[9] == 'X' || digits[9] == 'x')) {
        if (declared == "13") throw CodeError("declared ISBN-13 but the code has 10 characters");
        digits[9] = static_cast<char>(std::toupper(static_cast<unsigned char>(digits[9])));
        const char expected = isbn10_check_digit(digits);
        if (digits[9] != expected)
            throw CodeError(std::format("invalid ISBN-10 check digit '{}' (expected '{}')", digits[9], expected));
        std::string core = "978" + digits.substr(0, 9);
        core += isbn13_check_digit(core);
        return {Code::Kind::Isbn, core};
    }
    if (digits.size() == 13 && all_digits(digits)) {
        if (declared == "10") throw CodeError("declared ISBN-10 but the code has 13 digits");
        if (digits.compare(0, 3, "978") != 0 && digits.compare(0, 3, "979") != 0)
            throw CodeError("invalid ISBN-13 prefix (must be 978 or 979)");
        const char expected = isbn13_check_digit(digits);
        if (digits[12] != expected)
            throw CodeError(std::format("invalid ISBN-13 check digit '{}' (expected '{}')", digits[12], expected));
        return {Code::Kind::Isbn, digits};
    }
    throw CodeError("not a valid ISBN-10, ISBN-13 or DOI");
}

// ---------------------------------------------------------------------------
// Text cleaning, ASCII folding and BibTeX rendering
// ---------------------------------------------------------------------------
namespace {

// ASCII replacement for U+00C0 .. U+017F (generated from Unicode NFKD).
constexpr std::array<const char*, 192> kFold = {{
    "A", "A", "A", "A", "A", "A", "AE", "C",
    "E", "E", "E", "E", "I", "I", "I", "I",
    "D", "N", "O", "O", "O", "O", "O", "",
    "O", "U", "U", "U", "U", "Y", "Th", "ss",
    "a", "a", "a", "a", "a", "a", "ae", "c",
    "e", "e", "e", "e", "i", "i", "i", "i",
    "d", "n", "o", "o", "o", "o", "o", "",
    "o", "u", "u", "u", "u", "y", "th", "y",
    "A", "a", "A", "a", "A", "a", "C", "c",
    "C", "c", "C", "c", "C", "c", "D", "d",
    "D", "d", "E", "e", "E", "e", "E", "e",
    "E", "e", "E", "e", "G", "g", "G", "g",
    "G", "g", "G", "g", "H", "h", "", "",
    "I", "i", "I", "i", "I", "i", "I", "i",
    "I", "i", "IJ", "ij", "J", "j", "K", "k",
    "", "L", "l", "L", "l", "L", "l", "L",
    "l", "L", "l", "N", "n", "N", "n", "N",
    "n", "n", "", "", "O", "o", "O", "o",
    "O", "o", "OE", "oe", "R", "r", "R", "r",
    "R", "r", "S", "s", "S", "s", "S", "s",
    "S", "s", "T", "t", "T", "t", "", "",
    "U", "u", "U", "u", "U", "u", "U", "u",
    "U", "u", "U", "u", "W", "w", "Y", "y",
    "Y", "Z", "z", "Z", "z", "Z", "z", "s"
}};

}  // namespace

std::string ascii_fold(std::string_view s) {
    std::string out;
    for (std::size_t i = 0; i < s.size();) {
        const auto c = static_cast<unsigned char>(s[i]);
        if (c < 0x80) { out += static_cast<char>(c); ++i; continue; }
        const std::size_t len = c >= 0xF0 ? 4 : c >= 0xE0 ? 3 : c >= 0xC0 ? 2 : 1;
        if (len == 1 || i + len > s.size()) { ++i; continue; }  // stray byte / truncated sequence
        char32_t cp = c & (0xFFu >> (len + 1));
        for (std::size_t k = 1; k < len; ++k) cp = (cp << 6) | (static_cast<unsigned char>(s[i + k]) & 0x3Fu);
        i += len;
        if (cp >= 0xC0 && cp < 0xC0 + kFold.size()) out += kFold[cp - 0xC0];
    }
    return out;
}

std::string html_unescape(const std::string& s) {
    static const std::map<std::string, std::string> named = {
        {"amp", "&"}, {"lt", "<"}, {"gt", ">"}, {"quot", "\""}, {"apos", "'"}, {"nbsp", " "},
        {"ndash", "\xE2\x80\x93"}, {"mdash", "\xE2\x80\x94"}, {"hellip", "\xE2\x80\xA6"},
        {"rsquo", "\xE2\x80\x99"}, {"lsquo", "\xE2\x80\x98"}, {"ldquo", "\xE2\x80\x9C"},
        {"rdquo", "\xE2\x80\x9D"}};
    std::string out;
    for (std::size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '&') {
            const auto semi = s.find(';', i);
            if (semi != std::string::npos && semi - i <= 10) {
                const std::string name = s.substr(i + 1, semi - i - 1);
                if (auto it = named.find(name); it != named.end()) {
                    out += it->second;
                    i = semi;
                    continue;
                }
                if (name.size() > 1 && name[0] == '#') {
                    const bool hex = name[1] == 'x' || name[1] == 'X';
                    unsigned long cp = 0;
                    const char* b = name.data() + (hex ? 2 : 1);
                    const char* e = name.data() + name.size();
                    auto [ptr, ec] = std::from_chars(b, e, cp, hex ? 16 : 10);
                    const bool surrogate = cp >= 0xD800 && cp <= 0xDFFF;  // not encodable in UTF-8
                    if (ec == std::errc() && ptr == e && cp > 0 && cp < 0x110000 && !surrogate) {
                        append_utf8(out, static_cast<char32_t>(cp));
                        i = semi;
                        continue;
                    }
                }
            }
        }
        out += s[i];
    }
    return out;
}

// Removes "<...>" sequences: '<', at least one character that is not '>', then '>'.
// (Equivalent to std::regex_replace(s, "<[^>]+>", "") but linear time and stack safe.)
std::string strip_tags(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    std::size_t i = 0;
    while (i < s.size()) {
        if (s[i] != '<') { out += s[i++]; continue; }
        const auto close = s.find('>', i + 1);
        if (close == std::string_view::npos) {  // no '>' anywhere after this point
            out.append(s.substr(i));
            break;
        }
        if (close == i + 1) { out += s[i++]; continue; }  // "<>" is not a tag
        i = close + 1;
    }
    return out;
}

// Plain text from a JSON value: strip markup/entities, squeeze spaces.
std::string clean_text(const json& v) {
    std::string raw;
    if (v.is_string()) raw = v.get<std::string>();
    else if (v.is_number() || v.is_boolean()) raw = v.dump();
    else return {};
    raw = html_unescape(strip_tags(raw));
    std::string out;
    bool pending_space = false;
    for (char c : raw) {
        if (is_space(c)) {
            pending_space = !out.empty();
        } else {
            if (pending_space) out += ' ';
            pending_space = false;
            out += c;
        }
    }
    return out;
}

std::string bib_escape(std::string_view s) {
    std::string out;
    for (char c : s) {
        switch (c) {
            case '{': case '}': break;  // would unbalance the entry
            case '\\': out += R"(\textbackslash{})"; break;
            case '&': out += R"(\&)"; break;
            case '%': out += R"(\%)"; break;
            case '$': out += R"(\$)"; break;
            case '#': out += R"(\#)"; break;
            case '_': out += R"(\_)"; break;
            case '~': out += R"(\textasciitilde{})"; break;
            case '^': out += R"(\textasciicircum{})"; break;
            default: out += c;
        }
    }
    return out;
}

// A name wrapped in braces (corporate author) stays wrapped.
std::string bib_author(const std::string& name) {
    if (name.size() > 1 && name.front() == '{' && name.back() == '}')
        return "{" + bib_escape(std::string_view(name).substr(1, name.size() - 2)) + "}";
    return bib_escape(name);
}

// For verbatim fields (url, doi, isbn ...): only braces would break the entry.
std::string strip_braces(std::string_view s) {
    std::string out;
    for (char c : s)
        if (c != '{' && c != '}') out += c;
    return out;
}

// First run of exactly four digits that is not part of a longer word ("\b\d{4}\b").
std::string first_year(const std::string& text) {
    for (std::size_t i = 0; i + 4 <= text.size(); ++i) {
        if (!is_digit(text[i])) continue;
        if (i > 0 && is_word(text[i - 1])) continue;
        if (!all_digits(std::string_view(text).substr(i, 4))) continue;
        if (i + 4 < text.size() && is_word(text[i + 4])) continue;
        return text.substr(i, 4);
    }
    return {};
}

// Each run of "-", en dash or em dash (with surrounding blanks) becomes "--".
std::string normalize_page_dashes(std::string_view s) {
    auto dash_length = [&](std::size_t pos) -> std::size_t {
        if (pos < s.size() && s[pos] == '-') return 1;
        if (s.substr(pos).starts_with("\xE2\x80\x93") || s.substr(pos).starts_with("\xE2\x80\x94")) return 3;
        return 0;
    };
    std::string out;
    std::size_t i = 0;
    while (i < s.size()) {
        const std::size_t after_blanks = skip_spaces(s, i);
        if (const std::size_t d = dash_length(after_blanks); d > 0) {
            std::size_t p = after_blanks;
            for (std::size_t len = d; len > 0; len = dash_length(p)) p += len;
            out += "--";
            i = skip_spaces(s, p);
        } else if (after_blanks > i) {
            out.append(s.substr(i, after_blanks - i));  // blanks not followed by a dash
            i = after_blanks;
        } else {
            out += s[i++];
        }
    }
    return out;
}

std::string cite_key(const Record& rec) {
    std::string surname;
    for (char c : to_lower(ascii_fold(rec.key_name)))
        if (c >= 'a' && c <= 'z') surname += c;
    if (surname.empty()) surname = "anon";

    static const std::set<std::string> stop = {"a", "an", "the", "on", "of", "in", "and", "for", "to"};
    std::string word;
    std::string cur;
    const std::string folded = ascii_fold(rec.title) + " ";
    for (char c : folded) {
        if (std::isalnum(static_cast<unsigned char>(c))) {
            cur += c;
        } else if (!cur.empty()) {
            const std::string lc = to_lower(cur);
            if (word.empty() && cur.size() > 1 && !stop.contains(lc)) word = lc;
            cur.clear();
        }
    }
    std::string year;  // keep keys free of braces, commas, slashes ... whatever the caller put in the year
    for (char c : rec.year)
        if (std::isalnum(static_cast<unsigned char>(c))) year += c;
    return surname + year + word;
}

namespace {

// [begin, end) of the cite key when `e` is exactly one entry "@type{key, ... }" (nullopt otherwise).
std::optional<std::pair<std::size_t, std::size_t>> entry_key_span(std::string_view e) {
    if (e.size() < 5 || e.front() != '@' || e.back() != '}') return std::nullopt;
    std::size_t open = 1;
    while (open < e.size() && std::isalpha(static_cast<unsigned char>(e[open]))) ++open;
    if (open == 1 || open >= e.size() || e[open] != '{') return std::nullopt;
    const std::size_t key_begin = open + 1;
    std::size_t key_end = key_begin;
    while (key_end < e.size() && e[key_end] != ',' && e[key_end] != '{' && e[key_end] != '}' && !is_space(e[key_end]))
        ++key_end;
    if (key_end == key_begin || key_end >= e.size() || e[key_end] != ',') return std::nullopt;

    // The braces must balance and the entry must close exactly at its last character (one entry only).
    int depth = 0;
    for (std::size_t i = open; i < e.size(); ++i) {
        if (e[i] == '\\') { ++i; continue; }  // escaped character: \{ \} \\ ...
        if (e[i] == '{') {
            ++depth;
        } else if (e[i] == '}') {
            --depth;
            if (depth < 0 || (depth == 0 && i + 1 != e.size())) return std::nullopt;
        }
    }
    if (depth != 0) return std::nullopt;
    return std::make_pair(key_begin, key_end);
}

std::string unique_key(const std::string& base, std::set<std::string>& used_keys) {
    std::string key = base;
    for (int n = 2; used_keys.contains(key); ++n) key = base + std::to_string(n);
    used_keys.insert(key);
    return key;
}

}  // namespace

bool looks_like_bibtex_entry(std::string_view entry) { return entry_key_span(trim(entry)).has_value(); }

std::string bibtex_entry_key(std::string_view entry) {
    const std::string e = trim(entry);
    const auto span = entry_key_span(e);
    return span ? e.substr(span->first, span->second - span->first) : std::string{};
}

std::string with_bibtex_key(std::string_view entry, std::string_view key) {
    std::string e = trim(entry);
    const auto span = entry_key_span(e);
    if (!span) return e;
    e.replace(span->first, span->second - span->first, key);
    return e;
}

std::string entry_for(const Record& rec, std::set<std::string>& used_keys) {
    if (rec.served_bibtex.empty()) return render_bibtex(rec, unique_key(cite_key(rec), used_keys));
    const std::string key = bibtex_entry_key(rec.served_bibtex);
    if (key.empty()) return rec.served_bibtex;  // not a well-formed single entry: passed through untouched
    return with_bibtex_key(rec.served_bibtex, unique_key(key, used_keys));
}

std::string format_entry(std::string_view type, std::string_view key, std::vector<BibField> fields) {
    static const std::vector<std::string_view> order = {
        "author", "title",  "journal", "booktitle", "howpublished", "publisher", "address", "year",
        "month",  "volume", "number",  "pages",     "url",          "isbn",      "issn",    "doi"};
    const auto rank = [&](const BibField& f) {
        const auto it = std::ranges::find(order, std::string_view{f.name});
        return static_cast<std::size_t>(it - order.begin());  // unknown names sort after the known ones
    };
    std::ranges::stable_sort(fields, [&](const BibField& a, const BibField& b) { return rank(a) < rank(b); });
    std::string out = std::format("@{}{{{},\n", type, key);
    for (const auto& f : fields) {
        if (f.value.empty() || f.value == "{}") continue;
        out += std::format("  {:<9} = {},\n", f.name, f.value);
    }
    out += "}";
    return out;
}

std::string render_bibtex(const Record& rec, const std::string& key) {
    std::vector<BibField> fields;
    const auto add = [&](const char* name, const std::string& value) {
        if (!value.empty()) fields.push_back({name, "{" + value + "}"});
    };

    std::string authors;
    for (const auto& a : rec.authors) authors += (authors.empty() ? "" : " and ") + bib_author(a);
    add("author", authors);
    add("title", bib_escape(rec.title));
    if (!rec.container.empty()) {
        const char* name = rec.entry_type == "article" ? "journal"
                         : (rec.entry_type == "incollection" || rec.entry_type == "inproceedings") ? "booktitle"
                                                                                                    : "howpublished";
        add(name, bib_escape(rec.container));
    }
    add("publisher", bib_escape(rec.publisher));
    add("address", bib_escape(rec.address));
    add("year", strip_braces(rec.year));
    add("volume", bib_escape(rec.volume));
    add("number", bib_escape(rec.number));
    add("pages", strip_braces(normalize_page_dashes(rec.pages)));
    add("url", strip_braces(rec.url));
    add("isbn", strip_braces(rec.isbn));
    add("issn", strip_braces(rec.issn));
    add("doi", strip_braces(rec.doi));
    return format_entry(rec.entry_type, key, std::move(fields));
}

// ---------------------------------------------------------------------------
// Response parsers: one per web service
// ---------------------------------------------------------------------------
const json& member(const json& j, const char* key) {
    static const json null;
    if (j.is_object()) {
        if (auto it = j.find(key); it != j.end()) return *it;
    }
    return null;
}

bool truthy(const json& j) {
    if (j.is_null()) return false;
    if (j.is_boolean()) return j.get<bool>();
    if (j.is_number()) return j.get<double>() != 0;
    if (j.is_string()) return !j.get_ref<const std::string&>().empty();
    if (j.is_object() || j.is_array()) return !j.empty();
    return true;
}

const json& first_of(const json& j) {
    static const json null;
    if (j.is_array()) return j.empty() ? null : j.front();
    return j;
}

json load_json(const std::string& body) {
    std::string_view v = body;
    if (v.starts_with("\xEF\xBB\xBF")) v.remove_prefix(3);
    json j = json::parse(v.begin(), v.end(), nullptr, false);
    if (j.is_discarded()) throw RecordError("response is not valid JSON");
    return j;
}

// Names from an array whose items are strings or objects holding `key`.
std::vector<std::string> names(const json& items, const char* key) {
    std::vector<std::string> out;
    if (!items.is_array()) return out;
    for (const auto& it : items) {
        std::string n = it.is_object() ? clean_text(member(it, key)) : clean_text(it);
        if (!n.empty()) out.push_back(std::move(n));
    }
    return out;
}

std::string join(const std::vector<std::string>& v, std::string_view sep) {
    std::string out;
    for (const auto& s : v) out += (out.empty() ? "" : std::string(sep)) + s;
    return out;
}

std::string title_with_subtitle(const json& title, const json& subtitle) {
    const std::string t = clean_text(title), s = clean_text(subtitle);
    return (!t.empty() && !s.empty()) ? t + ": " + s : t;
}

std::string last_word(const std::string& s) {
    const auto p = s.find_last_of(' ');
    return p == std::string::npos ? s : s.substr(p + 1);
}

Record parse_openlibrary(const std::string& body, const std::string& isbn13) {
    const json data = load_json(body);
    const json& entry = member(data, ("ISBN:" + isbn13).c_str());
    if (!truthy(entry)) throw RecordError("no record found");
    Record r;
    r.title = title_with_subtitle(member(entry, "title"), member(entry, "subtitle"));
    if (r.title.empty()) throw RecordError("record has no title");
    r.authors = names(member(entry, "authors"), "name");
    r.key_name = r.authors.empty() ? "" : last_word(r.authors.front());
    r.publisher = join(names(member(entry, "publishers"), "name"), ", ");
    r.address = join(names(member(entry, "publish_places"), "name"), ", ");
    r.year = first_year(clean_text(member(entry, "publish_date")));
    r.url = clean_text(member(entry, "url"));
    r.isbn = isbn13;
    return r;
}

Record parse_googlebooks(const std::string& body, const std::string& isbn13) {
    const json data = load_json(body);
    const json& items = member(data, "items");
    if (!truthy(items) || !items.is_array()) throw RecordError("no record found");
    const json& item = items.front();
    const json& info = member(item, "volumeInfo");
    Record r;
    r.title = title_with_subtitle(member(info, "title"), member(info, "subtitle"));
    if (r.title.empty()) throw RecordError("record has no title");
    r.authors = names(member(info, "authors"), "");
    r.key_name = r.authors.empty() ? "" : last_word(r.authors.front());
    r.publisher = clean_text(member(info, "publisher"));
    // Google Books does not provide the place of publication.
    r.year = first_year(clean_text(member(info, "publishedDate")));
    r.url = clean_text(member(info, "canonicalVolumeLink"));
    if (r.url.empty()) r.url = clean_text(member(info, "infoLink"));
    if (r.url.empty()) r.url = clean_text(member(item, "selfLink"));
    r.isbn = isbn13;
    return r;
}

std::string csl_entry_type(const std::string& type) {
    static const std::map<std::string, std::string> types = {
        {"book", "book"}, {"monograph", "book"}, {"edited-book", "book"}, {"reference-book", "book"},
        {"article-journal", "article"}, {"journal-article", "article"}, {"chapter", "incollection"},
        {"book-chapter", "incollection"}, {"paper-conference", "inproceedings"},
        {"proceedings-article", "inproceedings"}, {"dissertation", "phdthesis"}};
    auto it = types.find(type);
    return it == types.end() ? "misc" : it->second;
}

// Builds a Record from CSL-JSON (doi.org) or from a Crossref `message` / item (`doi` may be empty).
Record record_from_csl(const json& csl, const std::string& doi) {
    Record r;
    r.title = title_with_subtitle(first_of(member(csl, "title")), first_of(member(csl, "subtitle")));
    if (r.title.empty()) throw RecordError("record has no title");

    const json& author_list = member(csl, "author");
    if (author_list.is_array()) {
        for (const auto& a : author_list) {
            if (!a.is_object()) continue;
            const std::string family = clean_text(member(a, "family")), given = clean_text(member(a, "given"));
            std::string literal = clean_text(member(a, "literal"));
            if (literal.empty()) literal = clean_text(member(a, "name"));
            if (!family.empty() && !given.empty()) r.authors.push_back(family + ", " + given);
            else if (!family.empty() || !given.empty()) r.authors.push_back(family.empty() ? given : family);
            else if (!literal.empty()) r.authors.push_back("{" + literal + "}");
            else continue;
            if (r.key_name.empty()) r.key_name = !family.empty() ? family : !given.empty() ? given : literal;
        }
    }

    json issued = member(csl, "issued");
    if (!truthy(issued)) issued = member(csl, "published");
    const json& parts = member(issued, "date-parts");
    if (parts.is_array() && !parts.empty() && parts.front().is_array() && !parts.front().empty()) {
        const json& y = parts.front().front();
        if (y.is_number_integer()) {
            // Values above INT64_MAX wrap to negative and are rejected like any other implausible year.
            const auto v = y.get<std::int64_t>();
            if (v > 0 && v <= 9999) r.year = std::to_string(v);
        } else if (y.is_string()) {
            r.year = first_year(y.get<std::string>());
        }
    }

    r.entry_type = csl_entry_type(clean_text(member(csl, "type")));
    r.publisher = clean_text(member(csl, "publisher"));
    r.address = clean_text(member(csl, "publisher-place"));
    if (r.address.empty()) r.address = clean_text(member(csl, "publisher-location"));
    if (!doi.empty()) {
        r.url = "https://doi.org/" + doi;
        r.doi = doi;
    }
    for (char c : clean_text(first_of(member(csl, "ISBN"))))
        if (is_digit(c) || c == 'X' || c == 'x')
            r.isbn += static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    r.issn = clean_text(first_of(member(csl, "ISSN")));
    r.container = clean_text(first_of(member(csl, "container-title")));
    r.volume = clean_text(member(csl, "volume"));
    r.number = clean_text(member(csl, "issue"));
    r.pages = clean_text(member(csl, "page"));
    return r;
}

Record parse_csl_json(const std::string& body, const std::string& doi) {
    const json data = load_json(body);
    if (!data.is_object()) throw RecordError("unexpected JSON structure");
    return record_from_csl(data, doi);
}

Record parse_crossref(const std::string& body, const std::string& doi) {
    const json data = load_json(body);
    const json& message = member(data, "message");
    if (!message.is_object()) throw RecordError("unexpected JSON structure");
    return record_from_csl(message, doi);
}

Record parse_crossref_isbn(const std::string& body, const std::string& isbn13) {
    const json data = load_json(body);
    const json& items = member(member(data, "message"), "items");
    if (!items.is_array() || items.empty()) throw RecordError("no record found");
    for (const json& item : items) {
        // The ISBN of a book is shared by its chapters, so only book-like items are accepted.
        if (!item.is_object() || csl_entry_type(clean_text(member(item, "type"))) != "book") continue;
        try {
            Record r = record_from_csl(item, clean_text(member(item, "DOI")));
            r.isbn = isbn13;
            return r;
        } catch (const RecordError&) {
        }
    }
    throw RecordError("no book record found");
}

Record parse_openalex(const std::string& body, const std::string& doi) {
    const json data = load_json(body);
    if (!data.is_object()) throw RecordError("unexpected JSON structure");
    Record r;
    r.title = clean_text(member(data, "title"));
    if (r.title.empty()) r.title = clean_text(member(data, "display_name"));
    if (r.title.empty()) throw RecordError("record has no title");

    const json& authorships = member(data, "authorships");
    if (authorships.is_array()) {
        for (const auto& a : authorships) {
            std::string name = clean_text(member(member(a, "author"), "display_name"));
            if (!name.empty()) r.authors.push_back(std::move(name));
        }
    }
    r.key_name = r.authors.empty() ? "" : last_word(r.authors.front());

    const json& py = member(data, "publication_year");
    if (py.is_number_integer() && py.get<std::int64_t>() > 0 && py.get<std::int64_t>() <= 9999)
        r.year = std::to_string(py.get<std::int64_t>());
    else
        r.year = first_year(clean_text(member(data, "publication_date")));

    static const std::map<std::string, std::string> types = {{"article", "article"},
                                                             {"review", "article"},
                                                             {"book", "book"},
                                                             {"book-chapter", "incollection"},
                                                             {"dissertation", "phdthesis"}};
    const auto t = types.find(clean_text(member(data, "type")));
    r.entry_type = t == types.end() ? "misc" : t->second;

    const json& source = member(member(data, "primary_location"), "source");
    r.publisher = clean_text(member(source, "host_organization_name"));
    r.issn = clean_text(member(source, "issn_l"));
    if (r.issn.empty()) r.issn = clean_text(first_of(member(source, "issn")));
    if (r.entry_type == "article" || r.entry_type == "incollection") r.container = clean_text(member(source, "display_name"));

    const json& biblio = member(data, "biblio");
    r.volume = clean_text(member(biblio, "volume"));
    r.number = clean_text(member(biblio, "issue"));
    const std::string first_page = clean_text(member(biblio, "first_page"));
    const std::string last_page = clean_text(member(biblio, "last_page"));
    r.pages = (last_page.empty() || last_page == first_page) ? first_page : first_page + "-" + last_page;

    r.url = "https://doi.org/" + doi;
    r.doi = doi;
    return r;
}

namespace {

// Splits the inside of one well-formed entry (the part after "@type{key") into fields. Returns nullopt when a field
// is malformed (no name, no '=', unbalanced braces or quotes).
std::optional<std::vector<BibField>> split_bibtex_fields(std::string_view rest) {
    std::vector<BibField> fields;
    std::size_t i = 0;
    const auto skip = [&] {
        while (i < rest.size() && (std::isspace(static_cast<unsigned char>(rest[i])) || rest[i] == ',')) ++i;
    };
    const auto collapse = [](std::string_view s) {
        std::string out;
        bool space = false;
        for (const char c : s) {
            if (std::isspace(static_cast<unsigned char>(c))) { space = !out.empty(); continue; }
            if (space) out += ' ';
            space = false;
            out += c;
        }
        return out;
    };
    for (skip(); i < rest.size(); skip()) {
        const std::size_t eq = rest.find('=', i);
        if (eq == std::string_view::npos) return std::nullopt;
        const std::string name = to_lower(trim(rest.substr(i, eq - i)));
        if (name.empty() || !std::ranges::all_of(name, [](unsigned char c) { return std::isalnum(c) || c == '_' || c == '-' || c == ':'; }))
            return std::nullopt;
        i = eq + 1;
        const std::size_t begin = i;
        int depth = 0;
        bool quoted = false;
        for (; i < rest.size(); ++i) {
            const char c = rest[i];
            if (c == '\\') { ++i; continue; }
            if (quoted) { if (c == '"') quoted = false; continue; }
            if (c == '{') ++depth;
            else if (c == '}') { if (--depth < 0) return std::nullopt; }
            else if (c == '"' && depth == 0) quoted = true;
            else if (c == ',' && depth == 0) break;
        }
        if (depth != 0 || quoted) return std::nullopt;
        const std::string raw = trim(rest.substr(begin, std::min(i, rest.size()) - begin));
        if (raw.empty()) continue;

        // A value that is one braced or quoted group is unwrapped; anything else (month=mar, a # concatenation) stays bare.
        bool group = false;
        if (raw.front() == '{' || raw.front() == '"') {
            int d = 0;
            std::size_t closing = std::string::npos;
            for (std::size_t k = 0; k < raw.size() && closing == std::string::npos; ++k) {
                const char c = raw[k];
                if (c == '\\') { ++k; continue; }
                if (raw.front() == '"') { if (c == '"' && k > 0) closing = k; continue; }
                if (c == '{') ++d;
                else if (c == '}' && --d == 0) closing = k;
            }
            group = closing == raw.size() - 1;
        }
        std::string value;
        if (group) value = collapse(std::string_view{raw}.substr(1, raw.size() - 2));
        else if (std::ranges::all_of(raw, [](unsigned char c) { return std::isdigit(c); })) value = raw;
        else { if (!std::ranges::any_of(fields, [&](const BibField& f) { return f.name == name; })) fields.push_back({name, raw}); continue; }
        if (value.empty()) continue;
        if (name == "pages") value = normalize_page_dashes(value);
        if (!std::ranges::any_of(fields, [&](const BibField& f) { return f.name == name; }))
            fields.push_back({name, "{" + value + "}"});
    }
    return fields;
}

}  // namespace

Record parse_bibtex_entry(const std::string& body, const std::string& doi) {
    std::string_view v = body;
    if (v.starts_with("\xEF\xBB\xBF")) v.remove_prefix(3);
    const std::string entry = trim(v);
    const auto span = entry_key_span(entry);
    if (!span) throw RecordError("response is not a single BibTeX entry");
    // entry_key_span() guarantees the form "@type{key ... }": the fields lie between the key and the last '}'.
    const std::string_view rest = std::string_view{entry}.substr(span->second, entry.size() - 1 - span->second);
    auto fields = split_bibtex_fields(rest);
    if (!fields) throw RecordError("response is not a single BibTeX entry");
    Record r;
    r.entry_type = to_lower(entry.substr(1, entry.find('{') - 1));
    r.served_bibtex = format_entry(r.entry_type, entry.substr(span->first, span->second - span->first), std::move(*fields));
    r.doi = doi;
    r.url = "https://doi.org/" + doi;
    return r;
}

// ---------------------------------------------------------------------------
// HTTP (libcurl)
// ---------------------------------------------------------------------------
CurlGlobal::CurlGlobal() { curl_global_init(CURL_GLOBAL_DEFAULT); }
CurlGlobal::~CurlGlobal() { curl_global_cleanup(); }

std::size_t write_body(char* data, std::size_t size, std::size_t n, void* user) {
    if (n != 0 && size > SIZE_MAX / n) return 0;  // size * n would overflow
    const std::size_t total = size * n;
    auto* body = static_cast<std::string*>(user);
    if (total > kMaxBodyBytes || body->size() > kMaxBodyBytes - total) return 0;  // abort the transfer
    body->append(data, total);
    return total;
}

HttpResponse http_get(const std::string& url, const std::string& accept, bool head_only) {
    std::unique_ptr<CURL, decltype(&curl_easy_cleanup)> curl(curl_easy_init(), &curl_easy_cleanup);
    if (!curl) throw TransportError("cannot initialise libcurl");

    const std::string user_agent = std::format("{}/{}", kProg, kVersion);
    const std::string accept_header = "Accept: " + accept;
    std::unique_ptr<curl_slist, decltype(&curl_slist_free_all)> headers(
        curl_slist_append(nullptr, accept_header.c_str()), &curl_slist_free_all);

    HttpResponse response;
    char error[CURL_ERROR_SIZE] = {};
    curl_easy_setopt(curl.get(), CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl.get(), CURLOPT_HTTPHEADER, headers.get());
    curl_easy_setopt(curl.get(), CURLOPT_USERAGENT, user_agent.c_str());
    curl_easy_setopt(curl.get(), CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(curl.get(), CURLOPT_MAXREDIRS, 10L);
    curl_easy_setopt(curl.get(), CURLOPT_TIMEOUT, kHttpTimeoutSeconds);
    curl_easy_setopt(curl.get(), CURLOPT_CONNECTTIMEOUT, 10L);
    curl_easy_setopt(curl.get(), CURLOPT_ACCEPT_ENCODING, "");
    curl_easy_setopt(curl.get(), CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl.get(), CURLOPT_ERRORBUFFER, error);
    curl_easy_setopt(curl.get(), CURLOPT_WRITEFUNCTION, write_body);
    curl_easy_setopt(curl.get(), CURLOPT_WRITEDATA, &response.body);
    if (head_only) curl_easy_setopt(curl.get(), CURLOPT_NOBODY, 1L);

    const CURLcode rc = curl_easy_perform(curl.get());
    if (rc != CURLE_OK) throw TransportError(error[0] ? error : curl_easy_strerror(rc));
    curl_easy_getinfo(curl.get(), CURLINFO_RESPONSE_CODE, &response.status);
    return response;
}

std::string status_text(long code) {
    static const std::map<long, const char*> table = {
        {100, "Continue"}, {101, "Switching Protocols"}, {200, "OK"}, {201, "Created"},
        {202, "Accepted"}, {204, "No Content"}, {206, "Partial Content"},
        {300, "Multiple Choices"}, {301, "Moved Permanently"}, {302, "Found"}, {303, "See Other"},
        {304, "Not Modified"}, {307, "Temporary Redirect"}, {308, "Permanent Redirect"},
        {400, "Bad Request"}, {401, "Unauthorized"}, {402, "Payment Required"}, {403, "Forbidden"},
        {404, "Not Found"}, {405, "Method Not Allowed"}, {406, "Not Acceptable"},
        {407, "Proxy Authentication Required"}, {408, "Request Timeout"}, {409, "Conflict"},
        {410, "Gone"}, {411, "Length Required"}, {412, "Precondition Failed"},
        {413, "Content Too Large"}, {414, "URI Too Long"}, {415, "Unsupported Media Type"},
        {416, "Range Not Satisfiable"}, {417, "Expectation Failed"}, {418, "I'm a Teapot"},
        {421, "Misdirected Request"}, {422, "Unprocessable Content"}, {423, "Locked"},
        {424, "Failed Dependency"}, {425, "Too Early"}, {426, "Upgrade Required"},
        {428, "Precondition Required"}, {429, "Too Many Requests"},
        {431, "Request Header Fields Too Large"}, {451, "Unavailable For Legal Reasons"},
        {500, "Internal Server Error"}, {501, "Not Implemented"}, {502, "Bad Gateway"},
        {503, "Service Unavailable"}, {504, "Gateway Timeout"}, {505, "HTTP Version Not Supported"},
        {506, "Variant Also Negotiates"}, {507, "Insufficient Storage"}, {508, "Loop Detected"},
        {510, "Not Extended"}, {511, "Network Authentication Required"}};
    auto it = table.find(code);
    return it == table.end() ? "Unknown Status" : it->second;
}

std::string apply_override(const std::string& url) {
    const char* env = std::getenv(kOverrideEnv);
    if (!env || !*env) return url;
    const std::string base_full = env;
    auto base_end = [](const std::string& u) {
        const auto scheme = u.find("://");
        const auto from = scheme == std::string::npos ? 0 : scheme + 3;
        return u.find('/', from);
    };
    const auto be = base_end(base_full);
    const std::string base = be == std::string::npos ? base_full : base_full.substr(0, be);
    const auto ue = base_end(url);
    return base + (ue == std::string::npos ? std::string{} : url.substr(ue));
}

bool internet_available() {
    for (const char* url : {"https://openlibrary.org/", "https://doi.org/", "https://www.googleapis.com/",
                            "https://api.crossref.org/"}) {
        try {
            http_get(apply_override(url), "*/*", true);
            return true;  // any HTTP answer proves connectivity
        } catch (const TransportError&) {
        }
    }
    return false;
}

// ---------------------------------------------------------------------------
// Sources and retry logic
// ---------------------------------------------------------------------------
std::vector<Source> sources_for(const Code& code) {
    const std::string json_accept = "application/json";
    if (code.kind == Code::Kind::Isbn) {
        const auto ol = apply_override("https://openlibrary.org/api/books?bibkeys=ISBN:" + code.value +
                                       "&format=json&jscmd=data");
        const auto gb = apply_override("https://www.googleapis.com/books/v1/volumes?q=isbn:" + code.value);
        const auto cr = apply_override("https://api.crossref.org/works?filter=isbn:" + code.value + "&rows=20");
        return {{Source::Parser::OpenLibrary, ol, json_accept, "GET " + ol},
                {Source::Parser::GoogleBooks, gb, json_accept, "GET " + gb},
                {Source::Parser::CrossrefIsbn, cr, json_accept, "GET " + cr}};
    }
    const std::string quoted = percent_encode(code.value);
    const std::string csl = "application/vnd.citationstyles.csl+json";
    const std::string bibtex = "application/x-bibtex";
    const auto dx = apply_override("https://doi.org/" + quoted);
    const auto cr = apply_override("https://api.crossref.org/works/" + quoted);
    const auto oa = apply_override("https://api.openalex.org/works/doi:" + quoted);
    // doi.org content negotiation: the first request returns a ready-made BibTeX entry (no JSON parsing); the
    // remaining sources only run when it fails.
    return {{Source::Parser::Bibtex, dx, bibtex, std::format("GET {} [Accept: {}]", dx, bibtex)},
            {Source::Parser::CslJson, dx, csl, std::format("GET {} [Accept: {}]", dx, csl)},
            {Source::Parser::Crossref, cr, json_accept, "GET " + cr},
            {Source::Parser::OpenAlex, oa, json_accept, "GET " + oa}};
}

double clamp_delay(double seconds) {
    if (!(seconds > 0)) return 0;  // also catches NaN
    return seconds > kMaxDelaySeconds ? kMaxDelaySeconds : seconds;
}

// GET src.url; retry on HTTP 408/429 only. Returns the body and retries used.
std::pair<std::string, int> fetch(const Source& src, int max_retries, double delay, const RetryCallback& on_retry) {
    int retries = 0;
    for (;;) {
        HttpResponse resp;
        try {
            resp = http_get(src.url, src.accept);
        } catch (const TransportError& e) {
            throw FetchError(std::string("network error: ") + e.what(), retries);
        }
        if (resp.status >= 200 && resp.status < 300) return {std::move(resp.body), retries};
        const std::string reason = std::format("HTTP {} {}", resp.status, status_text(resp.status));
        if ((resp.status == 408 || resp.status == 429) && retries < max_retries) {
            ++retries;
            on_retry(src, retries, reason);
            std::this_thread::sleep_for(std::chrono::duration<double>(clamp_delay(delay)));
            continue;
        }
        throw FetchError(reason, retries);
    }
}

Record parse_response(Source::Parser parser, const std::string& body, const std::string& value) {
    switch (parser) {
        case Source::Parser::OpenLibrary: return parse_openlibrary(body, value);
        case Source::Parser::GoogleBooks: return parse_googlebooks(body, value);
        case Source::Parser::CslJson: return parse_csl_json(body, value);
        case Source::Parser::Crossref: return parse_crossref(body, value);
        case Source::Parser::CrossrefIsbn: return parse_crossref_isbn(body, value);
        case Source::Parser::OpenAlex: return parse_openalex(body, value);
        case Source::Parser::Bibtex: return parse_bibtex_entry(body, value);
    }
    throw RecordError("internal error");
}

// Try every source in turn; return the record and the request that succeeded.
std::pair<Record, std::string> resolve(const Code& code, int max_retries, double delay,
                                       const RetryCallback& on_retry) {
    std::string failures;
    auto add_failure = [&](const std::string& text) { failures += (failures.empty() ? "" : "; ") + text; };
    for (const Source& src : sources_for(code)) {
        std::string body;
        int retries = 0;
        try {
            std::tie(body, retries) = fetch(src, max_retries, delay, on_retry);
        } catch (const FetchError& e) {
            std::string note;
            if (e.retries_done)
                note = std::format(" (after {} retr{})", e.retries_done, e.retries_done == 1 ? "y" : "ies");
            add_failure(std::format("{} -> {}{}", src.label, e.what(), note));
            continue;
        }
        try {
            Record rec = parse_response(src.parser, body, code.value);
            std::string label = src.label;
            if (retries) label += std::format(" (succeeded on retry attempt {} of {})", retries, max_retries);
            return {std::move(rec), std::move(label)};
        } catch (const RecordError& e) {
            add_failure(std::format("{} -> {}", src.label, e.what()));
        }
    }
    throw FetchError(failures, 0);
}

// ---------------------------------------------------------------------------
// Clipboard (wl-copy, xclip or xsel)
// ---------------------------------------------------------------------------
bool pipe_to(const char* command, const std::string& text) {
    signal(SIGPIPE, SIG_IGN);  // a command that exits without reading its input must not kill us
    FILE* p = popen(command, "w");
    if (!p) return false;
    std::fwrite(text.data(), 1, text.size(), p);
    return pclose(p) == 0;
}

bool copy_to_clipboard(const std::string& text) {
    signal(SIGPIPE, SIG_IGN);  // a missing tool must not kill us
    constexpr const char* wl = "wl-copy >/dev/null 2>&1";
    constexpr const char* xc = "xclip -selection clipboard >/dev/null 2>&1";
    constexpr const char* xs = "xsel --clipboard --input >/dev/null 2>&1";
    const std::vector<const char*> commands =
        std::getenv("WAYLAND_DISPLAY") ? std::vector<const char*>{wl, xc, xs} : std::vector<const char*>{xc, xs, wl};
    return std::ranges::any_of(commands, [&](const char* c) { return pipe_to(c, text); });
}

// ---------------------------------------------------------------------------
// Command line
// ---------------------------------------------------------------------------
void warn(const std::string& text) { std::cerr << "WARNING: " << text << std::endl; }

Options parse_args(const std::vector<std::string>& args) {
    Options o;
    auto set_once = [](std::optional<std::string>& slot, const std::string& name, const std::string& value) {
        if (slot) throw UsageError(name + " given more than once");
        slot = value;
    };
    for (std::size_t i = 0; i < args.size(); ++i) {
        std::string arg = args[i];
        if (!arg.starts_with("-") || arg == "-") {
            if (o.code) throw UsageError("only one <isbn-or-doi> can be given; use --read-from-file for many");
            o.code = arg;
            continue;
        }
        if (!arg.starts_with("--")) throw UsageError("unknown option '" + arg + "' (try --help)");
        std::optional<std::string> inline_value;
        if (const auto eq = arg.find('='); eq != std::string::npos) {
            inline_value = arg.substr(eq + 1);
            arg.resize(eq);
        }
        auto value = [&]() -> std::string {
            if (inline_value) return *inline_value;
            if (i + 1 >= args.size()) throw UsageError(arg + " requires a value");
            return args[++i];
        };
        if (arg == "--help" || arg == "--version") {
            if (inline_value) throw UsageError(arg + " does not take a value");
            (arg == "--help" ? o.help : o.version) = true;
        } else if (arg == "--read-from-file") set_once(o.input_file, arg, value());
        else if (arg == "--save-to-file") set_once(o.bib_file, arg, value());
        else if (arg == "--log") set_once(o.log_file, arg, value());
        else if (arg == "--retry") {
            const std::string v = value();
            long n = 0;
            const auto [ptr, ec] = std::from_chars(v.data(), v.data() + v.size(), n);
            if (ec != std::errc() || ptr != v.data() + v.size() || n < 0)
                throw UsageError("--retry must be an integer >= 0");
            o.retry = n;
        } else if (arg == "--delay") {
            const std::string v = value();
            char* end = nullptr;
            const double d = std::strtod(v.c_str(), &end);
            if (v.empty() || *end != '\0' || !std::isfinite(d) || d < 0 || d > kMaxDelaySeconds)
                throw UsageError("--delay must be a real number between 0 and 86400");
            o.delay = d;
        } else {
            throw UsageError("unknown option '" + arg + "' (try --help)");
        }
    }
    return o;
}

std::vector<std::string> read_code_file(const std::string& path) {
    std::ifstream in(path);
    if (!in) throw UsageError(std::format("cannot read '{}'", path));
    std::vector<std::string> codes;
    std::string line;
    bool first = true;
    while (std::getline(in, line)) {
        if (first && line.starts_with("\xEF\xBB\xBF")) line.erase(0, 3);
        first = false;
        line = trim(line.substr(0, line.find('#')));
        if (!line.empty()) codes.push_back(line);
    }
    return codes;
}

std::string ensure_extension(const std::string& name, std::string_view ext, std::string_view what) {
    if (ends_with_icase(name, ext)) return name;
    const std::string fixed = name + std::string(ext);
    warn(std::format("{} '{}' does not have extension '{}'; using '{}' instead", what, name, ext, fixed));
    return fixed;
}

bool same_file(const std::string& a, const std::string& b) {
    // weakly_canonical() of a *relative* path that does not exist yet stays relative in libstdc++
    // ("new.txt" != "./new.txt"), so both paths are made absolute first. The error_code overloads keep
    // this function from throwing when the working directory has been deleted.
    std::error_code e1, e2, e3, e4;
    const auto abs_a = fs::absolute(a, e1), abs_b = fs::absolute(b, e2);
    if (!e1 && !e2) {
        const auto pa = fs::weakly_canonical(abs_a, e3), pb = fs::weakly_canonical(abs_b, e4);
        if (!e3 && !e4) return pa == pb;
        return abs_a.lexically_normal() == abs_b.lexically_normal();  // e.g. a path component is a regular file
    }
    return a == b;  // no usable working directory: plain string comparison
}

Reporter::Reporter(const std::string& path) : file_(path, std::ios::app) {
    if (!file_) throw UsageError(std::format("cannot open log file '{}'", path));
}

void Reporter::line(const std::string& text, bool error) {
    file_ << text << std::endl;
    (error ? std::cerr : std::cout) << text << std::endl;
}

int run(const std::vector<std::string>& argv) {
    const Options opt = parse_args(argv);
    if (opt.help) {
        std::cout << replace_all(kHelpText, "@VERSION@", kVersion);
        return kExitOk;
    }
    if (opt.version) {
        std::cout << kProg << ' ' << kVersion << '\n';
        return kExitOk;
    }

    // ---- usage validation ------------------------------------------------
    if (opt.code && opt.input_file) throw UsageError("give either <isbn-or-doi> or --read-from-file, not both");
    if (!opt.code && !opt.input_file) throw UsageError("missing <isbn-or-doi> or --read-from-file (try --help)");
    const int max_retries = opt.retry ? static_cast<int>(std::min<long>(*opt.retry, 1'000'000)) : 0;
    if (opt.delay && !opt.retry) warn("--delay is ignored because --retry was not provided");
    const double delay = opt.delay.value_or(0.5);

    // ---- file names ------------------------------------------------------------
    std::string log_path;
    if (opt.log_file) {
        log_path = ensure_extension(*opt.log_file, ".log", "log file");
    } else if (opt.input_file) {
        std::string stem = fs::path(*opt.input_file).stem().string();
        log_path = (stem.empty() ? std::string(kProg) : stem) + ".log";
    } else {
        log_path = std::string(kProg) + ".log";
    }
    std::optional<std::string> bib_path;
    if (opt.bib_file) bib_path = ensure_extension(*opt.bib_file, ".bib", "BibTeX file");

    std::vector<std::pair<std::string, std::string>> named = {{"log", log_path}};
    if (bib_path) named.emplace_back(".bib", *bib_path);
    if (opt.input_file) named.emplace_back("input", *opt.input_file);
    for (std::size_t i = 0; i < named.size(); ++i)
        for (std::size_t j = i + 1; j < named.size(); ++j)
            if (same_file(named[i].second, named[j].second))
                throw UsageError(std::format("the {} file and the {} file must be different files (both are '{}')",
                                             named[i].first, named[j].first, named[i].second));

    const std::vector<std::string> raw_codes = opt.input_file ? read_code_file(*opt.input_file)
                                                              : std::vector<std::string>{*opt.code};
    if (raw_codes.empty()) throw UsageError(std::format("no ISBN/DOI codes found in '{}'", *opt.input_file));

    Reporter reporter(log_path);
    std::ofstream bib;
    if (bib_path) {
        bib.open(*bib_path, std::ios::app);
        if (!bib) throw UsageError(std::format("cannot open output file '{}'", *bib_path));
    }

    // ---- internet ---------------------------------------------------------------
    if (!internet_available()) {
        reporter.line("ERROR: no internet connection available; cannot fetch bibliographic data", true);
        return kExitNoInternet;
    }

    // ---- main loop ---------------------------------------------------------------
    std::vector<std::string> entries;
    std::set<std::string> used_keys;
    int failed = 0;
    for (const std::string& raw : raw_codes) {
        std::string shown = strip_quotes(raw);
        Code code;
        try {
            code = parse_code(raw);
        } catch (const CodeError& e) {
            reporter.line(std::format("{}: FAILED: {}", shown, e.what()), true);
            ++failed;
            continue;
        }
        shown = code.value;

        const RetryCallback on_retry = [&](const Source& src, int attempt, const std::string& reason) {
            reporter.line(std::format("{}: retry attempt {} of {} after {}, waiting {:g}s: {}", shown, attempt,
                                      max_retries, reason, delay, src.label));
        };

        Record record;
        std::string request;
        try {
            std::tie(record, request) = resolve(code, max_retries, delay, on_retry);
        } catch (const FetchError& e) {
            reporter.line(std::format("{}: FAILED: {}", shown, e.what()), true);
            ++failed;
            continue;
        }

        const std::string bibtex = entry_for(record, used_keys);
        entries.push_back(bibtex);
        if (bib) bib << bibtex << "\n\n" << std::flush;
        reporter.line(std::format("{}: BibTeX generated with request: {}", shown, request));
    }

    // ---- clipboard -----------------------------------------------------------------
    if (!entries.empty()) {
        std::string text;
        for (const auto& e : entries) text += (text.empty() ? "" : "\n\n") + e;
        text += "\n";
        if (copy_to_clipboard(text)) {
            std::cout << std::format("{} BibTeX entr{} copied to the clipboard\n", entries.size(),
                                     entries.size() == 1 ? "y" : "ies");
        } else {
            warn("could not copy to the clipboard (install wl-copy, xclip or xsel); the BibTeX code follows:");
            std::cout << text << std::endl;
        }
    }
    return failed ? kExitSomeFailed : kExitOk;
}

std::vector<std::string> args_from_argv(int argc, char** argv) {
    if (argc <= 1 || argv == nullptr) return {};  // argv + 1 would be past the end for argc == 0
    return std::vector<std::string>(argv + 1, argv + argc);
}

int guarded_run(const std::vector<std::string>& args,
                const std::function<int(const std::vector<std::string>&)>& runner) {
    try {
        return runner(args);
    } catch (const UsageError& e) {
        std::cerr << kProg << ": error: " << e.what() << std::endl;
        return kExitUsage;
    } catch (const std::exception& e) {
        std::cerr << kProg << ": unexpected error: " << e.what() << std::endl;
        return kExitSomeFailed;
    } catch (...) {
        std::cerr << kProg << ": unexpected error: unknown exception" << std::endl;
        return kExitSomeFailed;
    }
}

}  // namespace i2b
