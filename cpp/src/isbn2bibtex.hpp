// isbn2bibtex - turn ISBN / DOI codes into BibTeX entries.
//
// Library interface. Everything that used to live in an anonymous namespace
// inside a single .cpp file is now declared here (namespace i2b) so that it can
// be unit tested. The command line entry point is in main.cpp.
//
// Target platform: Ubuntu 24.04+ (g++ >= 13, C++23, libcurl, nlohmann-json).
#pragma once

#include <nlohmann/json.hpp>

#include <cstddef>
#include <cstdint>
#include <fstream>
#include <functional>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace i2b {

using json = nlohmann::json;

inline constexpr std::string_view kProg = "isbn2bibtex";
inline constexpr std::string_view kVersion = "3.1.0";
inline constexpr long kHttpTimeoutSeconds = 20;
inline constexpr const char* kOverrideEnv = "ISBN2BIBTEX_ENDPOINT_OVERRIDE";  // testing hook
inline constexpr double kMaxDelaySeconds = 86400.0;                            // one day
inline constexpr std::size_t kMaxBodyBytes = 16u * 1024u * 1024u;              // response size cap

inline constexpr int kExitOk = 0;
inline constexpr int kExitSomeFailed = 1;
inline constexpr int kExitUsage = 2;
inline constexpr int kExitNoInternet = 3;

extern const std::string kHelpText;

// ---------------------------------------------------------------------------
// Errors
// ---------------------------------------------------------------------------
struct UsageError : std::runtime_error { using std::runtime_error::runtime_error; };
struct CodeError : std::runtime_error { using std::runtime_error::runtime_error; };
struct TransportError : std::runtime_error { using std::runtime_error::runtime_error; };
struct RecordError : std::runtime_error { using std::runtime_error::runtime_error; };
struct FetchError : std::runtime_error {
    FetchError(const std::string& reason, int retries) : std::runtime_error(reason), retries_done(retries) {}
    int retries_done;
};

// ---------------------------------------------------------------------------
// String helpers
// ---------------------------------------------------------------------------
std::string trim(std::string_view s);
std::string to_lower(std::string s);
bool ends_with_icase(const std::string& s, std::string_view suffix);
std::string replace_all(std::string s, std::string_view from, std::string_view to);
std::string strip_quotes(std::string_view in);
void append_utf8(std::string& out, char32_t cp);
std::string percent_decode(std::string_view s);
std::string percent_encode(std::string_view s);

// ---------------------------------------------------------------------------
// ISBN / DOI parsing
// ---------------------------------------------------------------------------
struct Code {
    enum class Kind { Isbn, Doi } kind;
    std::string value;  // canonical ISBN-13 digits, or bare DOI
};

struct IsbnPrefix {
    std::size_t length = 0;  // characters consumed by the prefix
    std::string declared;    // "10", "13" or "" when the prefix does not declare a length
};

char isbn10_check_digit(std::string_view first9);
char isbn13_check_digit(std::string_view first12);
// Length of a leading "doi:" / "https://doi.org/" prefix (0 when absent).
std::size_t doi_prefix_length(std::string_view s);
// Leading "ISBN", "ISBN-13:", "ISBN 10 " ... prefix (nullopt when absent).
std::optional<IsbnPrefix> isbn_prefix(std::string_view s);
// 10.<4-9 digits>/<non-blank, non-control characters>
bool is_bare_doi(std::string_view s);
Code parse_code(const std::string& raw);

// ---------------------------------------------------------------------------
// Text cleaning, ASCII folding and BibTeX rendering
// ---------------------------------------------------------------------------
std::string ascii_fold(std::string_view s);
std::string html_unescape(const std::string& s);
std::string strip_tags(std::string_view s);
std::string clean_text(const json& v);
std::string bib_escape(std::string_view s);
std::string bib_author(const std::string& name);
std::string strip_braces(std::string_view s);
std::string first_year(const std::string& text);
std::string normalize_page_dashes(std::string_view s);

struct Record {
    std::string entry_type = "book";
    std::vector<std::string> authors;  // BibTeX-ready names
    std::string key_name;              // surname used for the cite key
    std::string title, publisher, address, year, url, isbn, doi, issn;
    std::string container;             // journal or book title
    std::string volume, number, pages;
    // A complete entry served by doi.org for `Accept: application/x-bibtex`, already re-formatted in the same
    // layout as every other entry. When set it is used as is (apart from a possible cite key change that keeps
    // keys unique within one run).
    std::string served_bibtex;
};

std::string cite_key(const Record& rec);
// True when `entry` (after trimming) is exactly one BibTeX entry "@type{key, ... }" with balanced braces.
bool looks_like_bibtex_entry(std::string_view entry);
// The cite key of such an entry; empty when `entry` is not a single well-formed entry.
std::string bibtex_entry_key(std::string_view entry);
// `entry` with its cite key replaced; unchanged when `entry` is not a single well-formed entry.
std::string with_bibtex_key(std::string_view entry, std::string_view key);
// The BibTeX text of `rec`: the entry served by doi.org, or one rendered from the fields. Its cite key is made
// unique against `used_keys` (a numeric suffix is appended) and recorded there.
std::string entry_for(const Record& rec, std::set<std::string>& used_keys);
// One BibTeX field; `value` keeps its delimiters ("{...}") or is a bare token such as a month name.
struct BibField {
    std::string name, value;
};
// The one layout used for every entry: "@type{key,", then one "  name      = value," line per field (names
// padded to 9 columns), then "}". Fields are put in a fixed order (author, title, journal/booktitle/howpublished,
// publisher, address, year, month, volume, number, pages, url, isbn, issn, doi, then any others as given).
// Fields with an empty value are left out.
std::string format_entry(std::string_view type, std::string_view key, std::vector<BibField> fields);
std::string render_bibtex(const Record& rec, const std::string& key);

// ---------------------------------------------------------------------------
// Response parsers: one per web service
// ---------------------------------------------------------------------------
const json& member(const json& j, const char* key);
bool truthy(const json& j);
const json& first_of(const json& j);
json load_json(const std::string& body);
std::vector<std::string> names(const json& items, const char* key);
std::string join(const std::vector<std::string>& v, std::string_view sep);
std::string title_with_subtitle(const json& title, const json& subtitle);
std::string last_word(const std::string& s);
Record parse_openlibrary(const std::string& body, const std::string& isbn13);
Record parse_googlebooks(const std::string& body, const std::string& isbn13);
std::string csl_entry_type(const std::string& type);
Record record_from_csl(const json& csl, const std::string& doi);
Record parse_csl_json(const std::string& body, const std::string& doi);
Record parse_crossref(const std::string& body, const std::string& doi);
// Crossref `works?filter=isbn:` answer: the first book-like item (chapters sharing the ISBN are skipped).
Record parse_crossref_isbn(const std::string& body, const std::string& isbn13);
// OpenAlex `works/doi:<doi>` answer.
Record parse_openalex(const std::string& body, const std::string& doi);
// doi.org answer to `Accept: application/x-bibtex`: a ready-made BibTeX entry, no JSON involved.
Record parse_bibtex_entry(const std::string& body, const std::string& doi);

// ---------------------------------------------------------------------------
// HTTP (libcurl)
// ---------------------------------------------------------------------------
struct CurlGlobal {
    CurlGlobal();
    ~CurlGlobal();
    CurlGlobal(const CurlGlobal&) = delete;
    CurlGlobal& operator=(const CurlGlobal&) = delete;
};

struct HttpResponse {
    long status = 0;
    std::string body;
};

// libcurl write callback; refuses (returns 0) data beyond kMaxBodyBytes.
std::size_t write_body(char* data, std::size_t size, std::size_t n, void* user);
HttpResponse http_get(const std::string& url, const std::string& accept, bool head_only = false);
std::string status_text(long code);
std::string apply_override(const std::string& url);
bool internet_available();

// ---------------------------------------------------------------------------
// Sources and retry logic
// ---------------------------------------------------------------------------
struct Source {
    enum class Parser { OpenLibrary, GoogleBooks, CslJson, Crossref, CrossrefIsbn, OpenAlex, Bibtex } parser;
    std::string url;
    std::string accept;
    std::string label;  // the request as it is logged
};

std::vector<Source> sources_for(const Code& code);
using RetryCallback = std::function<void(const Source&, int, const std::string&)>;
// Maps NaN / negative to 0 and huge values to kMaxDelaySeconds.
double clamp_delay(double seconds);
std::pair<std::string, int> fetch(const Source& src, int max_retries, double delay, const RetryCallback& on_retry);
Record parse_response(Source::Parser parser, const std::string& body, const std::string& value);
std::pair<Record, std::string> resolve(const Code& code, int max_retries, double delay,
                                       const RetryCallback& on_retry);

// ---------------------------------------------------------------------------
// Clipboard (wl-copy, xclip or xsel)
// ---------------------------------------------------------------------------
bool pipe_to(const char* command, const std::string& text);
bool copy_to_clipboard(const std::string& text);

// ---------------------------------------------------------------------------
// Command line
// ---------------------------------------------------------------------------
struct Options {
    std::optional<std::string> code, input_file, bib_file, log_file;
    std::optional<long> retry;
    std::optional<double> delay;
    bool help = false, version = false;
};

void warn(const std::string& text);
Options parse_args(const std::vector<std::string>& args);
std::vector<std::string> read_code_file(const std::string& path);
std::string ensure_extension(const std::string& name, std::string_view ext, std::string_view what);
bool same_file(const std::string& a, const std::string& b);

// Writes a line to the log file and to the terminal.
class Reporter {
public:
    explicit Reporter(const std::string& path);
    void line(const std::string& text, bool error = false);

private:
    std::ofstream file_;
};

int run(const std::vector<std::string>& argv);
// argv[1..argc) as a vector; safe for argc <= 0 and a null argv.
std::vector<std::string> args_from_argv(int argc, char** argv);
// Runs `runner` and converts every exception into an exit status.
int guarded_run(const std::vector<std::string>& args,
                const std::function<int(const std::vector<std::string>&)>& runner);

}  // namespace i2b
