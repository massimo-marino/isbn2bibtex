// Unit tests for the JSON response parsers (Open Library, Google Books, CSL-JSON, Crossref).
#include "fake_server.hpp"
#include "isbn2bibtex.hpp"

#include <gtest/gtest.h>

using namespace i2b;
using namespace std::string_literals;

// ---- JSON helpers ------------------------------------------------------------------
TEST(JsonHelpers, MemberReturnsNullForMissingKeysAndNonObjects) {
    const json obj = {{"a", 1}};
    EXPECT_EQ(member(obj, "a"), 1);
    EXPECT_TRUE(member(obj, "b").is_null());
    EXPECT_TRUE(member(json::array({1}), "a").is_null());   // not an object: lookup by key is meaningless
    EXPECT_TRUE(member(json("str"), "a").is_null());
    EXPECT_TRUE(member(json(), "a").is_null());
}
TEST(JsonHelpers, TruthyFollowsPythonLikeRules) {
    EXPECT_FALSE(truthy(json()));
    EXPECT_FALSE(truthy(json(false)));
    EXPECT_TRUE(truthy(json(true)));
    EXPECT_FALSE(truthy(json(0)));
    EXPECT_FALSE(truthy(json(0.0)));
    EXPECT_TRUE(truthy(json(-1)));
    EXPECT_FALSE(truthy(json("")));
    EXPECT_TRUE(truthy(json("x")));
    EXPECT_FALSE(truthy(json::object()));
    EXPECT_TRUE(truthy(json::object({{"a", 1}})));
    EXPECT_FALSE(truthy(json::array()));
    EXPECT_TRUE(truthy(json::array({1})));
    EXPECT_TRUE(truthy(json::binary(std::vector<std::uint8_t>{1, 2})));   // any other JSON type counts as true
}
TEST(JsonHelpers, FirstOfHandlesArraysScalarsAndEmptyArrays) {
    const json arr = {"x", "y"};
    EXPECT_EQ(first_of(arr), "x");
    EXPECT_TRUE(first_of(json::array()).is_null());   // edge: front() on an empty array is UB
    const json scalar = "z";
    EXPECT_EQ(first_of(scalar), "z");
    EXPECT_TRUE(first_of(json()).is_null());
}
TEST(JsonHelpers, LoadJsonParsesAndStripsUtf8Bom) {
    EXPECT_EQ(load_json("{\"a\": 1}")["a"], 1);
    EXPECT_EQ(load_json("\xEF\xBB\xBF{\"a\": 2}")["a"], 2);
}
TEST(JsonHelpers, LoadJsonRejectsInvalidDocumentsWithoutThrowingParseErrors) {
    for (const char* bad : {"", "   ", "{", "{\"a\":", "nope", "{'a': 1}", "[1,]", "\xEF\xBB\xBF", "{\"a\": 1} trailing",
                            "\xFF\xFE"}) {
        EXPECT_THROW(load_json(bad), RecordError) << bad;
    }
}
TEST(JsonHelpers, LoadJsonHandlesVeryDeepNestingWithoutStackOverflow) {
    // Crash guard: a hostile server could send "[[[[...". nlohmann::json's parser is iterative and so
    // is its destructor, so 200k levels must neither crash nor overflow.
    const std::string deep = std::string(200'000, '[') + std::string(200'000, ']');
    json j;
    EXPECT_NO_THROW(j = load_json(deep));
    EXPECT_TRUE(j.is_array());
}
TEST(JsonHelpers, LoadJsonTreatsAnEmbeddedNulAsTheEndOfTheDocument) {
    // Characterisation: nlohmann's lexer treats NUL as end-of-input, so trailing bytes after it are ignored.
    // The point of the test is that a NUL neither crashes nor reads beyond the buffer.
    EXPECT_EQ(load_json("{\"a\":1}\0garbage"s)["a"], 1);
    EXPECT_THROW(load_json("{\"a\":\0 1}"s), RecordError);
}
TEST(JsonHelpers, NamesFromStringsAndObjectsSkippingEmptyAndNonStrings) {
    const json items = json::array({"A", json::object({{"name", " B  b "}}), json::object({{"other", "x"}}), "", 7,
                                    json::array({"nested"}), nullptr, json::object({{"name", ""}})});
    const auto out = names(items, "name");
    EXPECT_EQ((std::vector<std::string>{"A", "B b", "7"}), out);
}
TEST(JsonHelpers, NamesOfNonArraysIsEmpty) {
    EXPECT_TRUE(names(json("x"), "name").empty());
    EXPECT_TRUE(names(json(), "name").empty());
    EXPECT_TRUE(names(json::object(), "name").empty());
}
TEST(JsonHelpers, JoinAndLastWordAndTitleWithSubtitle) {
    EXPECT_EQ(join({}, ", "), "");
    EXPECT_EQ(join({"a"}, ", "), "a");
    EXPECT_EQ(join({"a", "b", "c"}, ", "), "a, b, c");
    EXPECT_EQ(join({"", "b"}, "-"), "b");   // quirk: an empty first element is indistinguishable from "nothing yet"
    EXPECT_EQ(last_word("Brian W. Kernighan"), "Kernighan");
    EXPECT_EQ(last_word("Cher"), "Cher");
    EXPECT_EQ(last_word(""), "");
    EXPECT_EQ(last_word("trailing "), "");
    EXPECT_EQ(title_with_subtitle(json("T"), json("S")), "T: S");
    EXPECT_EQ(title_with_subtitle(json("T"), json()), "T");
    EXPECT_EQ(title_with_subtitle(json(), json("S")), "");
    EXPECT_EQ(title_with_subtitle(json(), json()), "");
}

// ---- Open Library --------------------------------------------------------------------------
TEST(OpenLibrary, ParsesACompleteRecord) {
    const Record r = parse_openlibrary(testutil::kOpenLibraryKr, "9780131103627");
    EXPECT_EQ(r.entry_type, "book");
    EXPECT_EQ(r.title, "The C programming language: ANSI C");
    EXPECT_EQ((std::vector<std::string>{"Brian W. Kernighan", "Dennis M. Ritchie"}), r.authors);
    EXPECT_EQ(r.key_name, "Kernighan");
    EXPECT_EQ(r.publisher, "Prentice Hall");
    EXPECT_EQ(r.address, "Englewood Cliffs, N.J");
    EXPECT_EQ(r.year, "1988");
    EXPECT_EQ(r.url, "https://openlibrary.org/books/OL1M/The_C_programming_language");
    EXPECT_EQ(r.isbn, "9780131103627");
}
TEST(OpenLibrary, MinimalRecordWithoutAuthorsPublishersOrDate) {
    const Record r = parse_openlibrary(R"({"ISBN:9780131103627": {"title": "Only title"}})", "9780131103627");
    EXPECT_EQ(r.title, "Only title");
    EXPECT_TRUE(r.authors.empty());
    EXPECT_EQ(r.key_name, "");
    EXPECT_EQ(r.publisher, "");
    EXPECT_EQ(r.year, "");
}
TEST(OpenLibrary, MultiplePublishersAndPlacesAreJoined) {
    const Record r = parse_openlibrary(
        R"({"ISBN:1": {"title": "T", "publishers": [{"name": "A"}, {"name": "B"}], "publish_places": [{"name": "X"}, {"name": "Y"}]}})",
        "1");
    EXPECT_EQ(r.publisher, "A, B");
    EXPECT_EQ(r.address, "X, Y");
}
TEST(OpenLibrary, EmptyObjectMissingOrFalsyEntriesMeanNoRecord) {
    for (const char* body : {"{}", R"({"ISBN:9780131103627": {}})", R"({"ISBN:9780131103627": null})",
                             R"({"ISBN:9780131103627": []})", R"({"ISBN:9780131103627": false})",
                             R"({"ISBN:9780131103627": 0})", R"({"ISBN:OTHER": {"title": "x"}})", "[]", "\"str\"", "null"}) {
        EXPECT_THROW(parse_openlibrary(body, "9780131103627"), RecordError) << body;
    }
}
TEST(OpenLibrary, EntryWithoutTitleIsRejected) {
    EXPECT_THROW(parse_openlibrary(R"({"ISBN:1": {"subtitle": "only"}})", "1"), RecordError);
    EXPECT_THROW(parse_openlibrary(R"({"ISBN:1": {"title": "  <b></b> "}})", "1"), RecordError);
}
TEST(OpenLibrary, WrongTypesInsideTheRecordDoNotCrash) {
    // Type-confusion guard: every field has the wrong JSON type.
    const Record r = parse_openlibrary(
        R"({"ISBN:1": {"title": "T", "authors": "x", "publishers": {"a": 1}, "publish_places": 5, "publish_date": [1999], "url": {}}})",
        "1");
    EXPECT_EQ(r.title, "T");
    EXPECT_TRUE(r.authors.empty());
    EXPECT_EQ(r.publisher, "");
    EXPECT_EQ(r.year, "");
    EXPECT_EQ(r.url, "");
}
TEST(OpenLibrary, NumericTitleAndHtmlInFields) {
    const Record r = parse_openlibrary(R"({"ISBN:1": {"title": 1984, "publish_date": "c 2001 &amp; 2002"}})", "1");
    EXPECT_EQ(r.title, "1984");
    EXPECT_EQ(r.year, "2001");
}
TEST(OpenLibrary, InvalidJsonIsARecordError) { EXPECT_THROW(parse_openlibrary("<html>", "1"), RecordError); }

// ---- Google Books --------------------------------------------------------------------------
TEST(GoogleBooks, ParsesACompleteRecord) {
    const Record r = parse_googlebooks(testutil::kGoogleBooksKr, "9780131103627");
    EXPECT_EQ(r.title, "The C Programming Language");
    EXPECT_EQ(r.authors.size(), 2u);
    EXPECT_EQ(r.key_name, "Kernighan");
    EXPECT_EQ(r.publisher, "Prentice Hall");
    EXPECT_EQ(r.address, "");
    EXPECT_EQ(r.year, "1988");
    EXPECT_EQ(r.url, "https://books.google.com/books/about/C.html?id=abc");
    EXPECT_EQ(r.isbn, "9780131103627");
}
TEST(GoogleBooks, UrlFallsBackToInfoLinkThenSelfLink) {
    Record r = parse_googlebooks(R"({"items": [{"selfLink": "S", "volumeInfo": {"title": "T", "infoLink": "I"}}]})", "1");
    EXPECT_EQ(r.url, "I");
    r = parse_googlebooks(R"({"items": [{"selfLink": "S", "volumeInfo": {"title": "T"}}]})", "1");
    EXPECT_EQ(r.url, "S");
    r = parse_googlebooks(R"({"items": [{"volumeInfo": {"title": "T"}}]})", "1");
    EXPECT_EQ(r.url, "");
}
TEST(GoogleBooks, SubtitleIsAppended) {
    const Record r = parse_googlebooks(R"({"items": [{"volumeInfo": {"title": "T", "subtitle": "S"}}]})", "1");
    EXPECT_EQ(r.title, "T: S");
}
TEST(GoogleBooks, NoItemsMeansNoRecord) {
    for (const char* body : {"{}", R"({"items": []})", R"({"items": null})", R"({"items": "x"})",
                             R"({"items": {"a": 1}})", R"({"totalItems": 0})", "[]"}) {
        EXPECT_THROW(parse_googlebooks(body, "1"), RecordError) << body;
    }
}
TEST(GoogleBooks, FirstItemWithoutVolumeInfoOrTitleIsRejected) {
    EXPECT_THROW(parse_googlebooks(R"({"items": [{}]})", "1"), RecordError);
    EXPECT_THROW(parse_googlebooks(R"({"items": [null]})", "1"), RecordError);
    EXPECT_THROW(parse_googlebooks(R"({"items": [5]})", "1"), RecordError);
    EXPECT_THROW(parse_googlebooks(R"({"items": [{"volumeInfo": {"subtitle": "x"}}]})", "1"), RecordError);
}
TEST(GoogleBooks, WrongTypesInsideVolumeInfoDoNotCrash) {
    const Record r = parse_googlebooks(
        R"({"items": [{"volumeInfo": {"title": "T", "authors": "A", "publisher": ["x"], "publishedDate": {}}}]})", "1");
    EXPECT_TRUE(r.authors.empty());
    EXPECT_EQ(r.publisher, "");
    EXPECT_EQ(r.year, "");
}
TEST(GoogleBooks, YearOnlyAndPartialDates) {
    EXPECT_EQ(parse_googlebooks(R"({"items": [{"volumeInfo": {"title": "T", "publishedDate": "2003"}}]})", "1").year, "2003");
    EXPECT_EQ(parse_googlebooks(R"({"items": [{"volumeInfo": {"title": "T", "publishedDate": "03/2003"}}]})", "1").year, "2003");
    EXPECT_EQ(parse_googlebooks(R"({"items": [{"volumeInfo": {"title": "T", "publishedDate": "03"}}]})", "1").year, "");
}

// ---- CSL entry type ---------------------------------------------------------------------------
TEST(CslEntryType, MapsKnownTypesAndDefaultsToMisc) {
    EXPECT_EQ(csl_entry_type("book"), "book");
    EXPECT_EQ(csl_entry_type("monograph"), "book");
    EXPECT_EQ(csl_entry_type("edited-book"), "book");
    EXPECT_EQ(csl_entry_type("reference-book"), "book");
    EXPECT_EQ(csl_entry_type("article-journal"), "article");
    EXPECT_EQ(csl_entry_type("journal-article"), "article");
    EXPECT_EQ(csl_entry_type("chapter"), "incollection");
    EXPECT_EQ(csl_entry_type("book-chapter"), "incollection");
    EXPECT_EQ(csl_entry_type("paper-conference"), "inproceedings");
    EXPECT_EQ(csl_entry_type("proceedings-article"), "inproceedings");
    EXPECT_EQ(csl_entry_type("dissertation"), "phdthesis");
    EXPECT_EQ(csl_entry_type("dataset"), "misc");
    EXPECT_EQ(csl_entry_type(""), "misc");
}

// ---- CSL-JSON / Crossref ------------------------------------------------------------------------------
TEST(CslJson, ParsesAnArticle) {
    const Record r = parse_csl_json(testutil::kCslNature, "10.1038/nphys1170");
    EXPECT_EQ(r.entry_type, "article");
    EXPECT_EQ(r.title, "Quantum & entanglement");
    EXPECT_EQ((std::vector<std::string>{"Smith, Jane", "{The Consortium}"}), r.authors);
    EXPECT_EQ(r.key_name, "Smith");
    EXPECT_EQ(r.year, "2009");
    EXPECT_EQ(r.container, "Nature Physics");
    EXPECT_EQ(r.volume, "5");
    EXPECT_EQ(r.number, "3");
    EXPECT_EQ(r.pages, "190-196");
    EXPECT_EQ(r.publisher, "Springer");
    EXPECT_EQ(r.issn, "1745-2473");
    EXPECT_EQ(r.url, "https://doi.org/10.1038/nphys1170");
    EXPECT_EQ(r.doi, "10.1038/nphys1170");
}
TEST(CslJson, ParsesACrossrefMessage) {
    const Record r = parse_crossref(testutil::kCrossrefNature, "10.1038/nphys1170");
    EXPECT_EQ(r.title, "Crossref title");
    EXPECT_EQ(r.entry_type, "article");
    EXPECT_EQ(r.year, "2010");
    EXPECT_EQ(r.authors.size(), 1u);
}
TEST(CslJson, TitleAndSubtitleMayBeArrays) {
    const Record r = parse_csl_json(R"({"title": ["T", "ignored"], "subtitle": ["S"]})", "10.1000/x");
    EXPECT_EQ(r.title, "T: S");
}
TEST(CslJson, AuthorVariants) {
    const Record r = parse_csl_json(R"({"title": "T", "author": [
        {"family": "OnlyFamily"}, {"given": "OnlyGiven"}, {"name": "Org Name"}, {"literal": "Lit"},
        {}, "string", 5, null, {"family": "", "given": "", "literal": ""}]})", "10.1000/x");
    EXPECT_EQ((std::vector<std::string>{"OnlyFamily", "OnlyGiven", "{Org Name}", "{Lit}"}), r.authors);
    EXPECT_EQ(r.key_name, "OnlyFamily");
}
TEST(CslJson, KeyNameFallsBackToGivenThenLiteral) {
    EXPECT_EQ(parse_csl_json(R"({"title": "T", "author": [{"given": "G"}]})", "10.1000/x").key_name, "G");
    EXPECT_EQ(parse_csl_json(R"({"title": "T", "author": [{"literal": "WHO"}]})", "10.1000/x").key_name, "WHO");
    EXPECT_EQ(parse_csl_json(R"({"title": "T", "author": [{}]})", "10.1000/x").key_name, "");
}
TEST(CslJson, AuthorsOfWrongTypeAreIgnored) {
    EXPECT_TRUE(parse_csl_json(R"({"title": "T", "author": "x"})", "10.1000/x").authors.empty());
    EXPECT_TRUE(parse_csl_json(R"({"title": "T", "author": {"family": "F"}})", "10.1000/x").authors.empty());
}
TEST(CslJson, YearFromIssuedThenPublished) {
    EXPECT_EQ(parse_csl_json(R"({"title": "T", "published": {"date-parts": [[2015, 1, 2]]}})", "10.1000/x").year, "2015");
    EXPECT_EQ(parse_csl_json(R"({"title": "T", "issued": {"date-parts": [[2012]]}, "published": {"date-parts": [[2015]]}})",
                             "10.1000/x").year, "2012");
    // "issued" present but empty/falsy -> falls back to "published".
    EXPECT_EQ(parse_csl_json(R"({"title": "T", "issued": {}, "published": {"date-parts": [[2015]]}})", "10.1000/x").year, "2015");
}
TEST(CslJson, YearEdgeCases) {
    auto year = [](const std::string& date_parts) {
        return parse_csl_json(R"({"title": "T", "issued": {"date-parts": )" + date_parts + "}}", "10.1000/x").year;
    };
    EXPECT_EQ(year("[[null]]"), "");                 // CSL uses [[null]] for "unknown"
    EXPECT_EQ(year("[[0]]"), "");
    EXPECT_EQ(year("[[-5]]"), "");
    EXPECT_EQ(year("[[\"2011-05\"]]"), "2011");      // string year
    EXPECT_EQ(year("[[\"n.d.\"]]"), "");
    EXPECT_EQ(year("[[\"1}9}88\"]]"), "");           // junk string can no longer inject braces
    EXPECT_EQ(year("[[2011.5]]"), "");               // float is not an integer
    EXPECT_EQ(year("[]"), "");
    EXPECT_EQ(year("[[]]"), "");
    EXPECT_EQ(year("[null]"), "");
    EXPECT_EQ(year("{}"), "");
    EXPECT_EQ(year("\"2011\""), "");
}
TEST(CslJson, HugeYearsDoNotWrapAround) {
    // Overflow guard: 18446744073709551615 is an *unsigned* JSON integer; the old get<long>() wrapped it to -1,
    // and values just above 2^63 wrapped to negative numbers.
    auto year = [](const std::string& v) {
        return parse_csl_json(R"({"title": "T", "issued": {"date-parts": [[)" + v + "]]}}", "10.1000/x").year;
    };
    EXPECT_EQ(year("18446744073709551615"), "");
    EXPECT_EQ(year("9223372036854777815"), "");   // 2^63 + 2007
    EXPECT_EQ(year("10000"), "");
    EXPECT_EQ(year("9999"), "9999");
    EXPECT_EQ(year("1"), "1");
}
TEST(CslJson, PublisherPlaceFallsBackToLocation) {
    EXPECT_EQ(parse_csl_json(R"({"title": "T", "publisher-place": "Rome", "publisher-location": "X"})", "10.1000/x").address, "Rome");
    EXPECT_EQ(parse_csl_json(R"({"title": "T", "publisher-location": "Turin"})", "10.1000/x").address, "Turin");
}
TEST(CslJson, IsbnIsReducedToDigitsAndUppercaseX) {
    EXPECT_EQ(parse_csl_json(R"({"title": "T", "ISBN": ["http://id.crossref.org/isbn/978-0-8044-2957-3"]})", "10.1000/x").isbn,
              "9780804429573");   // letters and punctuation dropped
    EXPECT_EQ(parse_csl_json(R"({"title": "T", "ISBN": "0-8044-2957-x"})", "10.1000/x").isbn, "080442957X");
    EXPECT_EQ(parse_csl_json(R"({"title": "T", "ISBN": []})", "10.1000/x").isbn, "");
}
TEST(CslJson, MissingOptionalFieldsAreEmpty) {
    const Record r = parse_csl_json(R"({"title": "T"})", "10.1000/x");
    EXPECT_EQ(r.entry_type, "misc");
    EXPECT_EQ(r.container, "");
    EXPECT_EQ(r.volume, "");
    EXPECT_EQ(r.pages, "");
    EXPECT_EQ(r.issn, "");
}
TEST(CslJson, MissingOrEmptyTitleIsRejected) {
    EXPECT_THROW(parse_csl_json("{}", "10.1000/x"), RecordError);
    EXPECT_THROW(parse_csl_json(R"({"title": []})", "10.1000/x"), RecordError);
    EXPECT_THROW(parse_csl_json(R"({"title": ""})", "10.1000/x"), RecordError);
    EXPECT_THROW(parse_csl_json(R"({"title": [null]})", "10.1000/x"), RecordError);
}
TEST(CslJson, NonObjectDocumentsAreRejected) {
    EXPECT_THROW(parse_csl_json("[]", "10.1000/x"), RecordError);
    EXPECT_THROW(parse_csl_json("\"x\"", "10.1000/x"), RecordError);
    EXPECT_THROW(parse_csl_json("1", "10.1000/x"), RecordError);
    EXPECT_THROW(parse_csl_json("garbage", "10.1000/x"), RecordError);
}
TEST(Crossref, MissingOrNonObjectMessageIsRejected) {
    EXPECT_THROW(parse_crossref("{}", "10.1000/x"), RecordError);
    EXPECT_THROW(parse_crossref(R"({"message": []})", "10.1000/x"), RecordError);
    EXPECT_THROW(parse_crossref(R"({"message": "x"})", "10.1000/x"), RecordError);
    EXPECT_THROW(parse_crossref("not json", "10.1000/x"), RecordError);
}

// ---- Crossref by ISBN ---------------------------------------------------------------------------------
TEST(CrossrefIsbn, SkipsChaptersAndUsesTheBook) {
    const Record r = parse_crossref_isbn(testutil::kCrossrefIsbnKr, "9780131103627");
    EXPECT_EQ(r.entry_type, "book");
    EXPECT_EQ(r.title, "The C Programming Language");
    EXPECT_EQ(r.key_name, "Kernighan");
    EXPECT_EQ(r.publisher, "Pearson");
    EXPECT_EQ(r.address, "Upper Saddle River");
    EXPECT_EQ(r.year, "1988");
    EXPECT_EQ(r.isbn, "9780131103627");   // the requested ISBN-13, not the one stored by Crossref
    EXPECT_EQ(r.doi, "10.1000/kr");
    EXPECT_EQ(r.url, "https://doi.org/10.1000/kr");
}
TEST(CrossrefIsbn, OnlyChaptersMeansNoBookRecord) {
    EXPECT_THROW(parse_crossref_isbn(R"({"message": {"items": [{"type": "book-chapter", "title": ["T"]}]}})", "1"), RecordError);
}
TEST(CrossrefIsbn, NoItemsOrWrongStructureMeansNoRecord) {
    for (const char* body : {"{}", R"({"message": {}})", R"({"message": {"items": []}})", R"({"message": {"items": {}}})",
                             R"({"message": []})", "[]", "garbage", "null"})
        EXPECT_THROW(parse_crossref_isbn(body, "1"), RecordError) << body;
}
TEST(CrossrefIsbn, ItemsWithoutTitleOrNotObjectsAreSkipped) {
    const Record r = parse_crossref_isbn(
        R"({"message": {"items": [5, null, {"type": "book"}, {"type": "book", "title": ["Good"]}]}})", "1");
    EXPECT_EQ(r.title, "Good");
    EXPECT_EQ(r.doi, "");     // no DOI in the item: neither a doi nor a url field
    EXPECT_EQ(r.url, "");
}

// ---- OpenAlex ---------------------------------------------------------------------------------------------
TEST(OpenAlex, ParsesACompleteArticle) {
    const Record r = parse_openalex(testutil::kOpenAlexNature, "10.1038/nphys1170");
    EXPECT_EQ(r.entry_type, "article");
    EXPECT_EQ(r.title, "OpenAlex title");
    EXPECT_EQ((std::vector<std::string>{"Jane Q. Public", "John Roe"}), r.authors);
    EXPECT_EQ(r.key_name, "Public");
    EXPECT_EQ(r.year, "2011");
    EXPECT_EQ(r.container, "Nature Physics");
    EXPECT_EQ(r.publisher, "Springer Nature");
    EXPECT_EQ(r.issn, "1745-2473");
    EXPECT_EQ(r.volume, "7");
    EXPECT_EQ(r.number, "2");
    EXPECT_EQ(r.pages, "100-108");
    EXPECT_EQ(r.url, "https://doi.org/10.1038/nphys1170");
    EXPECT_EQ(r.doi, "10.1038/nphys1170");
    EXPECT_EQ(r.isbn, "");
}
TEST(OpenAlex, TypeMapping) {
    const std::pair<const char*, const char*> cases[] = {{"article", "article"}, {"review", "article"}, {"book", "book"},
                                                         {"book-chapter", "incollection"}, {"dissertation", "phdthesis"},
                                                         {"dataset", "misc"}, {"", "misc"}};
    for (const auto& [type, expected] : cases)
        EXPECT_EQ(parse_openalex(std::string(R"({"title": "T", "type": ")") + type + "\"}", "10.1000/x").entry_type, expected) << type;
}
TEST(OpenAlex, BooksDoNotGetAContainerButChaptersDo) {
    const std::string src = R"("primary_location": {"source": {"display_name": "Series"}})";
    EXPECT_EQ(parse_openalex(R"({"title": "T", "type": "book", )" + src + "}", "10.1000/x").container, "");
    EXPECT_EQ(parse_openalex(R"({"title": "T", "type": "book-chapter", )" + src + "}", "10.1000/x").container, "Series");
}
TEST(OpenAlex, TitleFallsBackToDisplayNameAndIsRequired) {
    EXPECT_EQ(parse_openalex(R"({"display_name": "D"})", "10.1000/x").title, "D");
    EXPECT_THROW(parse_openalex("{}", "10.1000/x"), RecordError);
    EXPECT_THROW(parse_openalex(R"({"title": ""})", "10.1000/x"), RecordError);
}
TEST(OpenAlex, YearFallsBackToPublicationDateAndRejectsImplausibleValues) {
    EXPECT_EQ(parse_openalex(R"({"title": "T", "publication_date": "2012-05-01"})", "10.1000/x").year, "2012");
    EXPECT_EQ(parse_openalex(R"({"title": "T", "publication_year": 99999})", "10.1000/x").year, "");
    EXPECT_EQ(parse_openalex(R"({"title": "T", "publication_year": -5})", "10.1000/x").year, "");
}
TEST(OpenAlex, PagesAndIssnVariants) {
    EXPECT_EQ(parse_openalex(R"({"title": "T", "biblio": {"first_page": "5", "last_page": "5"}})", "10.1000/x").pages, "5");
    EXPECT_EQ(parse_openalex(R"({"title": "T", "biblio": {"first_page": "5"}})", "10.1000/x").pages, "5");
    EXPECT_EQ(parse_openalex(R"({"title": "T", "primary_location": {"source": {"issn": ["1111-2222"]}}})", "10.1000/x").issn,
              "1111-2222");
}
TEST(OpenAlex, WrongTypesAndNonObjectDocumentsAreHandled) {
    for (const char* body : {"[]", "\"x\"", "1", "garbage"}) EXPECT_THROW(parse_openalex(body, "10.1000/x"), RecordError) << body;
    const Record r = parse_openalex(
        R"({"title": "T", "authorships": [null, 5, {"author": null}, {"author": {"display_name": ""}}, {"author": {"display_name": "A B"}}],
            "primary_location": 5, "biblio": [], "publication_year": "2000"})", "10.1000/x");
    EXPECT_EQ((std::vector<std::string>{"A B"}), r.authors);
    EXPECT_EQ(r.publisher, "");
}

// ---- BibTeX entry served by doi.org (Accept: application/x-bibtex) -----------------------------------
TEST(BibtexEntry, PrettyPrintsTheOneLineEntryServedByDoiOrg) {
    const Record r = parse_bibtex_entry(testutil::kBibtexNature, "10.1038/nphys1170");
    EXPECT_EQ(r.served_bibtex, testutil::kBibtexNaturePretty);
    EXPECT_NE(r.served_bibtex.find("title     = {Quantum {\\&} entanglement}"), std::string::npos);   // nested braces kept
    EXPECT_NE(r.served_bibtex.find("pages     = {190--196}"), std::string::npos);     // en dash -> "--"
    EXPECT_NE(r.served_bibtex.find("month     = mar,"), std::string::npos);           // bare token kept bare
    EXPECT_NE(r.served_bibtex.find("issn      = {"), std::string::npos);              // ISSN -> issn
    EXPECT_EQ(r.entry_type, "article");
    EXPECT_EQ(r.doi, "10.1038/nphys1170");
    EXPECT_EQ(r.url, "https://doi.org/10.1038/nphys1170");
}
TEST(BibtexEntry, SurroundingWhitespaceAndBomAreRemoved) {
    EXPECT_EQ(parse_bibtex_entry("\xEF\xBB\xBF  \r\n@Book{k,\n  title = {T}\n}\r\n\r\n", "10.1000/x").served_bibtex,
              "@book{k,\n  title     = {T},\n}");                                      // type lower-cased
    EXPECT_EQ(parse_bibtex_entry("@Book{k, title = {T}}", "10.1000/x").entry_type, "book");
}
TEST(BibtexEntry, AlreadyMultiLineEntriesAreRewrittenInTheSameLayout) {
    EXPECT_EQ(parse_bibtex_entry("@article{k,\r\n  year={2000},\r\n  title={T}\r\n}", "10.1000/x").served_bibtex,
              "@article{k,\n  title     = {T},\n  year      = {2000},\n}");
}
TEST(BibtexEntry, FieldValuesAreNormalised) {
    const auto pp = [](const char* entry) { return parse_bibtex_entry(entry, "10.1000/x").served_bibtex; };
    EXPECT_EQ(pp("@misc{k, title = \"Quoted  title\", year = 1999, note = {a\n   b}}"),
              "@misc{k,\n  title     = {Quoted title},\n  year      = {1999},\n  note      = {a b},\n}");   // quotes -> braces, digits -> braced, spaces collapsed
    EXPECT_EQ(pp("@misc{k, month = mar, title = {a} # {b}}"), "@misc{k,\n  title     = {a} # {b},\n  month     = mar,\n}");   // concatenation stays as served
    EXPECT_EQ(pp("@misc{k, pages={1\xE2\x80\x94" "5}, DOI = {10.1/x}, ISSN = {1111-2222}}"),
              "@misc{k,\n  pages     = {1--5},\n  issn      = {1111-2222},\n  doi       = {10.1/x},\n}");
}
TEST(BibtexEntry, EmptyAndDuplicateFieldsAreDropped) {
    const auto pp = [](const char* entry) { return parse_bibtex_entry(entry, "10.1000/x").served_bibtex; };
    EXPECT_EQ(pp("@misc{k, title = {T}, publisher = {}, address = { }, issn = \"\", year = , isbn = {  }}"),
              "@misc{k,\n  title     = {T},\n}");
    EXPECT_EQ(pp("@misc{k, title = {first}, title = {second}, month = a, month = b}"), "@misc{k,\n  title     = {first},\n  month     = a,\n}");
    EXPECT_EQ(pp("@misc{k,}"), "@misc{k,\n}");
}
TEST(BibtexEntry, CommasEqualsAndEscapesInsideValuesAreNotSeparators) {
    EXPECT_EQ(parse_bibtex_entry(R"(@misc{k, author = {Smith, Jane and Doe, John}, title = "a, b = \"c\"", note = {x \} y}})", "10.1000/x").served_bibtex,
              "@misc{k,\n  author    = {Smith, Jane and Doe, John},\n  title     = {a, b = \\\"c\\\"},\n  note      = {x \\} y},\n}");
}
TEST(BibtexEntry, MalformedFieldsAreRejectedSoTheJsonSourcesTakeOver) {
    for (const char* bad : {"@misc{k, title}", "@misc{k, = {x}}", "@misc{k, bad name = {x}}", "@misc{k, t = {x}, u}",
                            "@misc{k, t = \"unterminated}", "@misc{k, t = x}y}"})
        EXPECT_THROW(parse_bibtex_entry(bad, "10.1000/x"), RecordError) << bad;
}
TEST(BibtexEntry, EscapedBracesDoNotCountAndNestedBracesDo) {
    EXPECT_TRUE(looks_like_bibtex_entry(R"(@misc{k, note={a \{ b}})"));       // "\{" is a literal brace
    EXPECT_TRUE(looks_like_bibtex_entry(R"(@misc{k, note={a \} b}})"));
    EXPECT_TRUE(looks_like_bibtex_entry(R"(@misc{k, title={{Deep {nest}} ed}})"));
    EXPECT_TRUE(looks_like_bibtex_entry(R"(@misc{k, note={back\\slash}})"));
    EXPECT_FALSE(looks_like_bibtex_entry(R"(@misc{k, note={a \{ b})"));        // missing closing brace
}
TEST(BibtexEntry, AnythingThatIsNotExactlyOneEntryIsRejected) {
    const char* bad[] = {"", "   ", "<html>Not Acceptable</html>", R"({"title": "T"})", "plain text",
                         "@", "@{k,}", "@article", "@article{", "@article{k", "@article{k,", "@article{k, title={T}",
                         "@article k, title={T}}", "@article{, title={T}}", "@article{two words, x={1}}",
                         "@article{k x={1}}", "@article{k}", "@123{k, x={1}}", "@article[k, x={1}]",
                         "@article{k, x={1}} trailing", "leading @article{k, x={1}}",
                         "@article{a, x={1}}@article{b, x={2}}", "@article{a, x={1}}\n@article{b, x={2}}",
                         "@article{k, x={1}}}", "@article{k, x={1}", "@article{k, x={{1}}"};
    for (const char* body : bad) {
        EXPECT_FALSE(looks_like_bibtex_entry(body)) << body;
        EXPECT_THROW(parse_bibtex_entry(body, "10.1000/x"), RecordError) << body;
    }
}
TEST(BibtexEntry, RejectionMessageSaysWhy) {
    try {
        parse_bibtex_entry("<html>", "10.1000/x");
        FAIL();
    } catch (const RecordError& e) {
        EXPECT_STREQ(e.what(), "response is not a single BibTeX entry");
    }
}
TEST(BibtexEntry, MinimalEntryIsAccepted) {
    EXPECT_TRUE(looks_like_bibtex_entry("@misc{k,}"));
    EXPECT_TRUE(looks_like_bibtex_entry("  @misc{k,}\n"));
}
TEST(BibtexEntry, KeyExtractionAndReplacement) {
    EXPECT_EQ(bibtex_entry_key(testutil::kBibtexNature), "Smith_2009");
    EXPECT_EQ(bibtex_entry_key("@book{a:b-1/2,\n x={1}}"), "a:b-1/2");
    EXPECT_EQ(bibtex_entry_key("not an entry"), "");
    EXPECT_EQ(with_bibtex_key("@book{old, x={old}}", "new"), "@book{new, x={old}}");   // only the key changes
    EXPECT_EQ(with_bibtex_key("  @book{old, x={1}}\n", "n2"), "@book{n2, x={1}}");
    EXPECT_EQ(with_bibtex_key("garbage", "k"), "garbage");
}
TEST(EntryFor, ServedEntryIsEmittedPrettyPrinted) {
    std::set<std::string> used;
    const Record r = parse_bibtex_entry(testutil::kBibtexNature, "10.1038/nphys1170");
    EXPECT_EQ(entry_for(r, used), testutil::kBibtexNaturePretty);
    EXPECT_EQ(used, std::set<std::string>{"Smith_2009"});
}
TEST(EntryFor, DuplicateKeysGetANumericSuffix) {
    std::set<std::string> used;
    const Record r = parse_bibtex_entry("@article{k, title={T}}", "10.1000/x");
    EXPECT_EQ(entry_for(r, used), "@article{k,\n  title     = {T},\n}");
    EXPECT_EQ(entry_for(r, used), "@article{k2,\n  title     = {T},\n}");
    EXPECT_EQ(entry_for(r, used), "@article{k3,\n  title     = {T},\n}");
    EXPECT_EQ(used, (std::set<std::string>{"k", "k2", "k3"}));
}
TEST(EntryFor, KeysAreUniqueAcrossServedAndRenderedEntries) {
    std::set<std::string> used;
    Record generated;
    generated.title = "Title";
    generated.year = "2000";
    generated.key_name = "Doe";
    EXPECT_EQ(cite_key(generated), "doe2000title");
    const Record served = parse_bibtex_entry("@misc{doe2000title, x={1}}", "10.1000/x");
    EXPECT_NE(entry_for(generated, used).find("@book{doe2000title,"), std::string::npos);
    EXPECT_EQ(entry_for(served, used), "@misc{doe2000title2,\n  x         = {1},\n}");
    EXPECT_NE(entry_for(generated, used).find("@book{doe2000title3,"), std::string::npos);
}
TEST(EntryFor, RecordsWithoutServedEntryAreRenderedFromTheirFields) {
    std::set<std::string> used;
    Record r;
    r.title = "T";
    r.year = "1999";
    r.key_name = "Roe";
    EXPECT_EQ(entry_for(r, used), render_bibtex(r, "roe1999"));
    EXPECT_EQ(entry_for(r, used), render_bibtex(r, "roe19992"));
}
TEST(EntryFor, MalformedServedTextIsPassedThroughAndConsumesNoKey) {
    std::set<std::string> used;
    Record r;
    r.served_bibtex = "not an entry";
    EXPECT_EQ(entry_for(r, used), "not an entry");
    EXPECT_TRUE(used.empty());
}

// ---- parse_response dispatch ------------------------------------------------------------------------
TEST(ParseResponse, DispatchesToTheRightParser) {
    EXPECT_EQ(parse_response(Source::Parser::OpenLibrary, testutil::kOpenLibraryKr, "9780131103627").publisher, "Prentice Hall");
    EXPECT_EQ(parse_response(Source::Parser::GoogleBooks, testutil::kGoogleBooksKr, "9780131103627").year, "1988");
    EXPECT_EQ(parse_response(Source::Parser::CslJson, testutil::kCslNature, "10.1038/nphys1170").volume, "5");
    EXPECT_EQ(parse_response(Source::Parser::Crossref, testutil::kCrossrefNature, "10.1038/nphys1170").year, "2010");
    EXPECT_EQ(parse_response(Source::Parser::CrossrefIsbn, testutil::kCrossrefIsbnKr, "9780131103627").publisher, "Pearson");
    EXPECT_EQ(parse_response(Source::Parser::OpenAlex, testutil::kOpenAlexNature, "10.1038/nphys1170").volume, "7");
    EXPECT_EQ(parse_response(Source::Parser::Bibtex, testutil::kBibtexNature, "10.1038/nphys1170").entry_type, "article");
}
TEST(ParseResponse, InvalidEnumValueThrowsInsteadOfFallingOffTheEnd) {
    // UB guard: a switch over an enum without a return after it is UB when the value is out of range.
    EXPECT_THROW(parse_response(static_cast<Source::Parser>(99), "{}", "x"), RecordError);
}
