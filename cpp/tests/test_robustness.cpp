// Robustness / fuzz-style tests: random and hostile inputs must never crash, hang or trigger undefined
// behaviour. Most value is obtained when the suite is built with -DENABLE_SANITIZERS=ON (ASan + UBSan).
#include "isbn2bibtex.hpp"

#include <gtest/gtest.h>

#include <random>

using namespace i2b;
using namespace std::string_literals;

namespace {

// Deterministic generator so failures are reproducible.
struct Rng {
    std::mt19937_64 gen{0xC0FFEE};
    std::size_t below(std::size_t n) { return std::uniform_int_distribution<std::size_t>(0, n - 1)(gen); }
    std::string bytes(std::size_t max_len) {
        std::string s(below(max_len + 1), '\0');
        for (char& c : s) c = static_cast<char>(below(256));
        return s;
    }
    // Strings built from "interesting" fragments: much more likely to reach deep code paths than raw noise.
    std::string fragments(std::size_t pieces) {
        static const std::string parts[] = {"ISBN", "isbn-13", ":", "=", " ", "-", "978", "0131103628", "10.1000/", "doi:",
                                            "https://doi.org/", "%2F", "%", "%zz", "&amp;", "&#x41;", "&#", "<", ">", "<b>",
                                            "\xC3\xA9", "\xE2\x80\x93", "\xFF", "\x80", std::string(1, '\0'), "{", "}", "\\",
                                            "'", "\"", "1999", "X", "\n", "\t", "#", "_", "^", "~", "$"};
        std::string s;
        for (std::size_t i = 0; i < pieces; ++i) s += parts[below(std::size(parts))];
        return s;
    }
};

int brace_depth_min_and_final(const std::string& out, int& min_depth) {
    int depth = 0;
    min_depth = 0;
    for (char c : out) {
        depth += (c == '{') - (c == '}');
        min_depth = std::min(min_depth, depth);
    }
    return depth;
}

}  // namespace

TEST(Fuzz, ParseCodeNeverCrashesAndOnlyThrowsCodeError) {
    Rng rng;
    for (int i = 0; i < 20000; ++i) {
        const std::string in = (i % 2) ? rng.bytes(64) : rng.fragments(1 + rng.below(8));
        try {
            const Code c = parse_code(in);
            // Whatever is accepted must be canonical.
            if (c.kind == Code::Kind::Isbn) {
                ASSERT_EQ(c.value.size(), 13u) << in;
                ASSERT_EQ(isbn13_check_digit(c.value), c.value[12]) << in;
            } else {
                ASSERT_TRUE(is_bare_doi(c.value)) << in;
            }
        } catch (const CodeError&) {
        }
    }
}
TEST(Fuzz, AcceptedDoisAreSafeToPutInABibtexEntry) {
    Rng rng;
    for (int i = 0; i < 5000; ++i) {
        const std::string in = "doi:10.1234/" + rng.fragments(1 + rng.below(6));
        try {
            const Code c = parse_code(in);
            Record r;
            r.title = "T";
            r.doi = c.value;
            const std::string out = render_bibtex(r, "k");
            int min_depth = 0;
            ASSERT_EQ(brace_depth_min_and_final(out, min_depth), 0) << out;
            ASSERT_EQ(min_depth, 0) << out;
            ASSERT_EQ(out.find('\0'), std::string::npos);
        } catch (const CodeError&) {
        }
    }
}
TEST(Fuzz, TextHelpersNeverCrashOnArbitraryBytes) {
    Rng rng;
    for (int i = 0; i < 20000; ++i) {
        const std::string in = (i % 2) ? rng.bytes(96) : rng.fragments(1 + rng.below(12));
        (void)ascii_fold(in);
        (void)html_unescape(in);
        (void)strip_tags(in);
        (void)bib_escape(in);
        (void)bib_author(in);
        (void)strip_braces(in);
        (void)first_year(in);
        (void)normalize_page_dashes(in);
        (void)percent_decode(in);
        (void)percent_encode(in);
        (void)strip_quotes(in);
        (void)trim(in);
        (void)to_lower(in);
        (void)doi_prefix_length(in);
        (void)isbn_prefix(in);
        (void)is_bare_doi(in);
        (void)clean_text(json(in));
    }
    SUCCEED();
}
TEST(Fuzz, StripTagsOutputNeverContainsACompleteTagAndIsNeverLongerThanTheInput) {
    Rng rng;
    for (int i = 0; i < 5000; ++i) {
        const std::string in = rng.fragments(1 + rng.below(15));
        const std::string out = strip_tags(in);
        ASSERT_LE(out.size(), in.size());
        const auto lt = out.find('<');
        if (lt != std::string::npos) {
            const auto gt = out.find('>', lt + 1);
            // A remaining '<' is followed either by nothing closing it or immediately by '>' ("<>").
            ASSERT_TRUE(gt == std::string::npos || gt == lt + 1) << in << " -> " << out;
        }
    }
}
TEST(Fuzz, AsciiFoldOutputIsAlwaysAscii) {
    Rng rng;
    for (int i = 0; i < 10000; ++i) {
        const std::string out = ascii_fold(rng.bytes(64));
        for (char c : out) ASSERT_GE(c, 0);
    }
}
TEST(Fuzz, NormalizeDashesMatchesAReferenceImplementationOnSmallInputs) {
    // Differential test against a naive reference of the original regex "\s*(?:-|en|em)+\s*" -> "--".
    auto reference = [](const std::string& s) {
        std::string out;
        std::size_t i = 0;
        auto dash = [&](std::size_t p) -> std::size_t {
            if (p < s.size() && s[p] == '-') return 1;
            if (p < s.size() && (s.compare(p, 3, "\xE2\x80\x93") == 0 || s.compare(p, 3, "\xE2\x80\x94") == 0)) return 3;
            return 0;
        };
        while (i < s.size()) {
            std::size_t p = i;
            while (p < s.size() && std::isspace(static_cast<unsigned char>(s[p]))) ++p;
            if (dash(p)) {
                while (dash(p)) p += dash(p);
                while (p < s.size() && std::isspace(static_cast<unsigned char>(s[p]))) ++p;
                out += "--";
                i = p;
            } else {
                out += s[i++];
            }
        }
        return out;
    };
    Rng rng;
    static const std::string alphabet[] = {"-", " ", "1", "\xE2\x80\x93", "\xE2\x80\x94", "\xE2\x80", "\t", "a"};
    for (int i = 0; i < 20000; ++i) {
        std::string s;
        for (std::size_t k = rng.below(12); k > 0; --k) s += alphabet[rng.below(std::size(alphabet))];
        ASSERT_EQ(normalize_page_dashes(s), reference(s)) << s;
    }
}
TEST(Fuzz, JsonParsersNeverCrashOnRandomDocuments) {
    Rng rng;
    static const std::string frag[] = {"{", "}", "[", "]", ",", ":", "\"title\"", "\"authors\"", "\"items\"", "\"volumeInfo\"",
                                       "\"issued\"", "\"date-parts\"", "\"author\"", "\"message\"", "\"ISBN:1\"", "null", "true",
                                       "0", "-1", "1e999", "\"x\"", "\"\\ud800\"", "18446744073709551615", "[[2020]]", "{}", "[]", "\"authorships\"", "\"biblio\"", "\"primary_location\"", "\"source\"", "@article{k,", "@misc{", "\\\\", "\\{", "}", "{"};
    for (int i = 0; i < 20000; ++i) {
        std::string doc;
        for (std::size_t k = rng.below(25); k > 0; --k) doc += frag[rng.below(std::size(frag))];
        for (auto parser : {Source::Parser::OpenLibrary, Source::Parser::GoogleBooks, Source::Parser::CslJson,
                            Source::Parser::Crossref, Source::Parser::CrossrefIsbn, Source::Parser::OpenAlex,
                            Source::Parser::Bibtex}) {
            try {
                const Record r = parse_response(parser, doc, "1");
                (void)render_bibtex(r, cite_key(r));
            } catch (const RecordError&) {
            }
        }
    }
}
TEST(Fuzz, RandomRecordsAlwaysRenderBalancedBraces) {
    Rng rng;
    for (int i = 0; i < 3000; ++i) {
        Record r;
        r.entry_type = (i % 3 == 0) ? "article" : (i % 3 == 1) ? "incollection" : "book";
        r.title = rng.fragments(6);
        r.publisher = rng.fragments(3);
        r.address = rng.fragments(3);
        r.year = rng.fragments(2);
        r.url = rng.fragments(3);
        r.isbn = rng.fragments(2);
        r.doi = rng.fragments(2);
        r.issn = rng.fragments(2);
        r.volume = rng.fragments(2);
        r.number = rng.fragments(2);
        r.pages = rng.fragments(3);
        r.container = rng.fragments(2);
        r.authors = {rng.fragments(3), "{" + rng.fragments(3) + "}"};
        r.key_name = rng.fragments(2);
        const std::string out = render_bibtex(r, cite_key(r));
        int min_depth = 0;
        ASSERT_EQ(brace_depth_min_and_final(out, min_depth), 0) << out;
        ASSERT_EQ(min_depth, 0) << out;
    }
}

// ---- Deterministic large-input crash guards (each one segfaulted with the original std::regex code) ------------
TEST(StackSafety, CleanTextOnAHugeUnclosedTag) {
    EXPECT_EQ(clean_text(json("<" + std::string(1'000'000, 'a'))).size(), 1'000'001u);
}
TEST(StackSafety, ParseCodeOnAMegabyteOfEveryKindOfCharacter) {
    for (char c : {'a', '1', ' ', '-', '/', '.', ':', '\xFF'}) {
        const std::string s(1'000'000, c);
        EXPECT_THROW(parse_code(s), CodeError) << int(c);
        EXPECT_THROW(parse_code("doi:" + s), CodeError) << int(c);
    }
}
TEST(StackSafety, FirstYearAndDashesOnAMegabyteInputs) {
    EXPECT_EQ(first_year(std::string(1'000'000, ' ') + "2020"), "2020");
    EXPECT_EQ(normalize_page_dashes(std::string(1'000'000, '-')), "--");
}
TEST(StackSafety, RenderBibtexWithAMegabytePagesField) {
    Record r;
    r.title = "T";
    r.pages = std::string(1'000'000, '-');
    EXPECT_NE(render_bibtex(r, "k").find("pages     = {--}"), std::string::npos);
}
