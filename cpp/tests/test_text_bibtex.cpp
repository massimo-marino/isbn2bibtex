// Unit tests for text cleaning, ASCII folding and BibTeX rendering.
#include "isbn2bibtex.hpp"

#include <gtest/gtest.h>

using namespace i2b;
using namespace std::string_literals;

// ---- ascii_fold --------------------------------------------------------------------
TEST(AsciiFold, PassesAsciiThrough) { EXPECT_EQ(ascii_fold("Hello, World 123"), "Hello, World 123"); }
TEST(AsciiFold, FoldsLatin1AndLatinExtendedA) {
    EXPECT_EQ(ascii_fold("\xC3\x80\xC3\xA9\xC3\x9F"), "Aess");       // A grave, e acute, sharp s
    EXPECT_EQ(ascii_fold("\xC3\x86\xC3\xA6"), "AEae");                // ligatures
    EXPECT_EQ(ascii_fold("\xC5\x81\xC3\xB3" "d\xC5\xBA"), "Lodz");    // "Lodz" with diacritics
    EXPECT_EQ(ascii_fold("\xC5\x92\xC5\x93"), "OEoe");
    EXPECT_EQ(ascii_fold("\xC4\xB2\xC4\xB3"), "IJij");
    EXPECT_EQ(ascii_fold("\xC5\xBF"), "s");                           // U+017F, the last table entry
}
TEST(AsciiFold, TableBoundaries) {
    // U+00C0 is the first table entry, U+017F the last; U+00BF and U+0180 are outside and dropped.
    EXPECT_EQ(ascii_fold("\xC3\x80"), "A");
    EXPECT_EQ(ascii_fold("\xC2\xBF"), "");
    EXPECT_EQ(ascii_fold("\xC5\xBF"), "s");
    EXPECT_EQ(ascii_fold("\xC6\x80"), "");
}
TEST(AsciiFold, EveryTableEntryIsReachableWithoutOutOfBoundsAccess) {
    // Out-of-bounds guard: walk the whole U+00C0..U+017F range; ASan flags any indexing error.
    std::string input;
    for (char32_t cp = 0xC0; cp <= 0x17F; ++cp) append_utf8(input, cp);
    const std::string folded = ascii_fold(input);
    for (char c : folded) EXPECT_LT(static_cast<unsigned char>(c), 0x80);
    EXPECT_GT(folded.size(), 150u);
}
TEST(AsciiFold, SymbolsWithoutDecompositionFoldToNothing) {
    EXPECT_EQ(ascii_fold("\xC3\x97\xC3\xB7"), "");  // multiplication and division signs
}
TEST(AsciiFold, NonLatinAndSupplementaryCharactersAreDropped) {
    EXPECT_EQ(ascii_fold("a\xD0\x96" "b"), "ab");                     // Cyrillic
    EXPECT_EQ(ascii_fold("a\xE4\xB8\xAD" "b"), "ab");                 // CJK (3 bytes)
    EXPECT_EQ(ascii_fold("a\xF0\x9F\x98\x80" "b"), "ab");             // emoji (4 bytes)
}
TEST(AsciiFold, MalformedUtf8NeverReadsPastTheEnd) {
    // Out-of-bounds guard: a lead byte announcing more continuation bytes than remain.
    EXPECT_EQ(ascii_fold("a\xC3"), "a");
    EXPECT_EQ(ascii_fold("a\xE2\x82"), "a");
    EXPECT_EQ(ascii_fold("a\xF0\x9F\x98"), "a");
    EXPECT_EQ(ascii_fold("\xF0"), "");
}
TEST(AsciiFold, StrayContinuationAndInvalidBytesAreSkipped) {
    EXPECT_EQ(ascii_fold("a\x80\xBF" "b"), "ab");
    EXPECT_EQ(ascii_fold("a\xFF\xFE" "b"), "ab");   // 0xFF/0xFE are not valid UTF-8 lead bytes
}
TEST(AsciiFold, EmptyInput) { EXPECT_EQ(ascii_fold(""), ""); }

// ---- html_unescape ------------------------------------------------------------------------
TEST(HtmlUnescape, NamedEntities) {
    EXPECT_EQ(html_unescape("a &amp; b &lt;c&gt; &quot;d&quot; &apos;e&apos;&nbsp;f"), "a & b <c> \"d\" 'e' f");
    EXPECT_EQ(html_unescape("&ndash;&mdash;&hellip;&rsquo;&lsquo;&ldquo;&rdquo;"),
              "\xE2\x80\x93\xE2\x80\x94\xE2\x80\xA6\xE2\x80\x99\xE2\x80\x98\xE2\x80\x9C\xE2\x80\x9D");
}
TEST(HtmlUnescape, NumericEntitiesDecimalAndHex) {
    EXPECT_EQ(html_unescape("&#65;&#x42;&#X43;"), "ABC");
    EXPECT_EQ(html_unescape("&#233;&#x20AC;&#128512;"), "\xC3\xA9\xE2\x82\xAC\xF0\x9F\x98\x80");
}
TEST(HtmlUnescape, UnknownOrMalformedEntitiesAreKeptVerbatim) {
    EXPECT_EQ(html_unescape("&unknown; &; & &amp"), "&unknown; &; & &amp");
    EXPECT_EQ(html_unescape("&#;"), "&#;");           // name == "#": size() > 1 guard
    EXPECT_EQ(html_unescape("&#x;"), "&#x;");         // empty hex digits
    EXPECT_EQ(html_unescape("&#12a;"), "&#12a;");     // trailing junk: ptr != end
    EXPECT_EQ(html_unescape("&#-5;"), "&#-5;");       // sign is not accepted
    EXPECT_EQ(html_unescape("&#+5;"), "&#+5;");
}
TEST(HtmlUnescape, OutOfRangeCodePointsAreKept) {
    // Overflow / UB guard: from_chars must report out-of-range instead of wrapping.
    EXPECT_EQ(html_unescape("&#0;"), "&#0;");                           // NUL is refused
    EXPECT_EQ(html_unescape("&#1114112;"), "&#1114112;");               // U+110000
    EXPECT_EQ(html_unescape("&#99999999999;"), "&#99999999999;");
    EXPECT_EQ(html_unescape("&#xFFFFFFFFFF;"), "&#xFFFFFFFFFF;");
}
TEST(HtmlUnescape, SurrogateCodePointsAreKeptBecauseUtf8CannotEncodeThem) {
    // Defect fixed: &#xD800; used to produce the invalid byte sequence ED A0 80 ("CESU-8") in the output.
    EXPECT_EQ(html_unescape("&#xD800;"), "&#xD800;");
    EXPECT_EQ(html_unescape("&#57343;"), "&#57343;");   // U+DFFF
    EXPECT_EQ(html_unescape("&#xD7FF;"), "\xED\x9F\xBF");  // last code point before the surrogates
    EXPECT_EQ(html_unescape("&#xE000;"), "\xEE\x80\x80");   // first after
}
TEST(HtmlUnescape, EntityNameLongerThanTenCharactersIsNotLookedUp) {
    EXPECT_EQ(html_unescape("&aaaaaaaaaaaaaaaaaa;"), "&aaaaaaaaaaaaaaaaaa;");
}
TEST(HtmlUnescape, SemicolonFarAwayAndAmpersandAtEnd) {
    EXPECT_EQ(html_unescape("a &"), "a &");
    EXPECT_EQ(html_unescape("&"), "&");
    EXPECT_EQ(html_unescape("&b" + std::string(50, 'x') + ";"), "&b" + std::string(50, 'x') + ";");
}
TEST(HtmlUnescape, IsSinglePassSoDoubleEscapedEntitiesStayEscaped) {
    EXPECT_EQ(html_unescape("&amp;lt;"), "&lt;");
    EXPECT_EQ(html_unescape("&amp;#65;"), "&#65;");
}
TEST(HtmlUnescape, ManyAmpersandsAreLinear) {
    EXPECT_EQ(html_unescape(std::string(200'000, '&')), std::string(200'000, '&'));
}

// ---- strip_tags ---------------------------------------------------------------------------------
TEST(StripTags, RemovesTags) {
    EXPECT_EQ(strip_tags("a <i>b</i> <br/>c"), "a b c");
    EXPECT_EQ(strip_tags("<a href=\"x>y\">z"), "y\">z");  // first '>' ends the tag (same as the old regex)
}
TEST(StripTags, EmptyAngleBracketsAreNotTags) {
    EXPECT_EQ(strip_tags("<>"), "<>");
    EXPECT_EQ(strip_tags("a<>b<i>c"), "a<>bc");
}
TEST(StripTags, UnclosedLessThanIsKept) {
    EXPECT_EQ(strip_tags("a < b"), "a < b");
    EXPECT_EQ(strip_tags("<"), "<");
    EXPECT_EQ(strip_tags("<<"), "<<");
}
TEST(StripTags, SpansLineBreaksAndNestedLessThan) {
    EXPECT_EQ(strip_tags("a<b\nc>d"), "ad");   // [^>] also matches newlines
    EXPECT_EQ(strip_tags("a<<b>c"), "ac");
}
TEST(StripTags, KnownLimitationMathComparisonIsTreatedAsATag) {
    // Characterisation test of inherited behaviour: "x < y and y > z" looks like a tag.
    EXPECT_EQ(strip_tags("x < y and y > z"), "x  z");
}
TEST(StripTags, EmptyInput) { EXPECT_EQ(strip_tags(""), ""); }
TEST(StripTags, HugeInputsDoNotOverflowTheStack) {
    // Crash guard: the original std::regex "<[^>]+>" crashed (SIGSEGV) on '<' + ~100k characters.
    EXPECT_EQ(strip_tags("<" + std::string(3'000'000, 'a')), "<" + std::string(3'000'000, 'a'));
    EXPECT_EQ(strip_tags("<" + std::string(3'000'000, 'a') + ">z"), "z");
    EXPECT_EQ(strip_tags(std::string(300'000, '<')), std::string(300'000, '<'));  // linear, not quadratic
}

// ---- clean_text -------------------------------------------------------------------------------------
TEST(CleanText, StripsMarkupDecodesEntitiesAndSqueezesSpaces) {
    EXPECT_EQ(clean_text(json("  Hello\t<b>big</b>\n\n&amp;  world  ")), "Hello big & world");
}
TEST(CleanText, NumbersAndBooleansAreStringified) {
    EXPECT_EQ(clean_text(json(42)), "42");
    EXPECT_EQ(clean_text(json(1.5)), "1.5");
    EXPECT_EQ(clean_text(json(true)), "true");
}
TEST(CleanText, NullArrayAndObjectGiveEmpty) {
    EXPECT_EQ(clean_text(json()), "");
    EXPECT_EQ(clean_text(json::array({"a"})), "");
    EXPECT_EQ(clean_text(json::object({{"a", "b"}})), "");
}
TEST(CleanText, EmptyAndWhitespaceOnly) {
    EXPECT_EQ(clean_text(json("")), "");
    EXPECT_EQ(clean_text(json(" \t\n ")), "");
}
TEST(CleanText, EscapedTagsSurviveBecauseEntitiesAreDecodedAfterTagRemoval) {
    EXPECT_EQ(clean_text(json("&lt;b&gt;x&lt;/b&gt;")), "<b>x</b>");
}
TEST(CleanText, NonAsciiBytesAreNotTreatedAsWhitespaceUB) {
    // UB guard: isspace(negative char). 0xA0 (NBSP in Latin-1) and 0x85 must be kept as-is.
    EXPECT_EQ(clean_text(json("a\xC2\xA0" "b")), "a\xC2\xA0" "b");
}

// ---- bib_escape / bib_author / strip_braces ----------------------------------------------------------
TEST(BibEscape, EscapesSpecialCharacters) {
    EXPECT_EQ(bib_escape("a & b % c $ d # e _ f"), R"(a \& b \% c \$ d \# e \_ f)");
    EXPECT_EQ(bib_escape("~^\\"), R"(\textasciitilde{}\textasciicircum{}\textbackslash{})");
}
TEST(BibEscape, BracesAreRemovedSoTheEntryStaysBalanced) {
    EXPECT_EQ(bib_escape("a{b}c}}{"), "abc");
}
TEST(BibEscape, EmptyAndUtf8PassThrough) {
    EXPECT_EQ(bib_escape(""), "");
    EXPECT_EQ(bib_escape("caf\xC3\xA9"), "caf\xC3\xA9");
}
TEST(BibAuthor, PlainNameIsEscaped) { EXPECT_EQ(bib_author("Smith, J. & Co"), R"(Smith, J. \& Co)"); }
TEST(BibAuthor, BracedCorporateNameStaysBraced) {
    EXPECT_EQ(bib_author("{Smith & Sons}"), R"({Smith \& Sons})");
    EXPECT_EQ(bib_author("{{A}{B}}"), "{AB}");   // inner braces are removed, outer pair kept
}
TEST(BibAuthor, EdgeShortNames) {
    EXPECT_EQ(bib_author("{"), "");       // single brace: size() > 1 guard, then escaped away
    EXPECT_EQ(bib_author("{}"), "{}");    // empty corporate name; substr(1, 0)
    EXPECT_EQ(bib_author(""), "");
}
TEST(StripBraces, RemovesOnlyBraces) {
    EXPECT_EQ(strip_braces("a{b}%_#\\c"), "ab%_#\\c");
    EXPECT_EQ(strip_braces(""), "");
}

// ---- first_year ----------------------------------------------------------------------------------------
TEST(FirstYear, FindsTheFirstStandaloneFourDigitNumber) {
    EXPECT_EQ(first_year("March 22, 1988"), "1988");
    EXPECT_EQ(first_year("1988-04"), "1988");
    EXPECT_EQ(first_year("(c) 2001, reprint 2005"), "2001");
    EXPECT_EQ(first_year("2020"), "2020");
}
TEST(FirstYear, RejectsNumbersThatAreTooShortOrTooLongOrInsideWords) {
    EXPECT_EQ(first_year(""), "");
    EXPECT_EQ(first_year("199"), "");
    EXPECT_EQ(first_year("12345"), "");
    EXPECT_EQ(first_year("c1999"), "");
    EXPECT_EQ(first_year("1999x"), "");
    EXPECT_EQ(first_year("1999_"), "");
    EXPECT_EQ(first_year("123 4567 89"), "4567");
    EXPECT_EQ(first_year("12345 6789"), "6789");
}
TEST(FirstYear, NearEndOfStringHasNoOutOfBoundsRead) {
    EXPECT_EQ(first_year("a123"), "");       // i + 4 > size: loop bound
    EXPECT_EQ(first_year(" 1234"), "1234");  // match flush with the end
}
TEST(FirstYear, HugeDigitStringIsLinear) {
    EXPECT_EQ(first_year(std::string(2'000'000, '7')), "");
}

// ---- normalize_page_dashes -------------------------------------------------------------------------------
TEST(PageDashes, HyphenEnDashEmDashBecomeDoubleHyphen) {
    EXPECT_EQ(normalize_page_dashes("190-196"), "190--196");
    EXPECT_EQ(normalize_page_dashes("190\xE2\x80\x93" "196"), "190--196");
    EXPECT_EQ(normalize_page_dashes("190\xE2\x80\x94" "196"), "190--196");
}
TEST(PageDashes, SurroundingBlanksAreAbsorbedAndRunsCollapse) {
    EXPECT_EQ(normalize_page_dashes("190 - 196"), "190--196");
    EXPECT_EQ(normalize_page_dashes("190 --- 196"), "190--196");
    EXPECT_EQ(normalize_page_dashes("1 -\xE2\x80\x93- 2"), "1--2");
    EXPECT_EQ(normalize_page_dashes("1- -2"), "1----2");   // blanks between dashes split the run (as the old regex did)
}
TEST(PageDashes, LeadingAndTrailingDashes) {
    EXPECT_EQ(normalize_page_dashes("-5"), "--5");
    EXPECT_EQ(normalize_page_dashes("5-"), "5--");
    EXPECT_EQ(normalize_page_dashes(" - "), "--");
}
TEST(PageDashes, BlanksNotFollowedByDashAreKept) {
    EXPECT_EQ(normalize_page_dashes("e123 and e124"), "e123 and e124");
    EXPECT_EQ(normalize_page_dashes("  "), "  ");
    EXPECT_EQ(normalize_page_dashes(""), "");
}
TEST(PageDashes, TruncatedOrOtherThreeByteSequencesAreNotDashes) {
    // Out-of-bounds guard: a lone 0xE2 or "E2 80" at the end must not be read as a full en dash.
    EXPECT_EQ(normalize_page_dashes("1\xE2"), "1\xE2");
    EXPECT_EQ(normalize_page_dashes("1\xE2\x80"), "1\xE2\x80");
    EXPECT_EQ(normalize_page_dashes("1\xE2\x80\xA6" "2"), "1\xE2\x80\xA6" "2");   // ellipsis
}
TEST(PageDashes, HugeRunsAreLinearAndDoNotOverflowTheStack) {
    // Crash guard: the old regex "\s*(?:-|en|em)+\s*" segfaulted on ~100k dashes.
    EXPECT_EQ(normalize_page_dashes("1" + std::string(2'000'000, '-') + "2"), "1--2");
    EXPECT_EQ(normalize_page_dashes(std::string(2'000'000, ' ')), std::string(2'000'000, ' '));  // not quadratic
}

// ---- cite_key --------------------------------------------------------------------------------------------
TEST(CiteKey, SurnamePlusYearPlusFirstSignificantTitleWord) {
    Record r;
    r.key_name = "Kernighan";
    r.year = "1988";
    r.title = "The C programming language";
    EXPECT_EQ(cite_key(r), "kernighan1988programming");  // "The" is a stop word, "C" is one letter
}
TEST(CiteKey, StopWordsAndOneLetterWordsAreSkipped) {
    Record r;
    r.key_name = "Doe";
    r.year = "2000";
    r.title = "A study of the 3 x Quantum things";
    EXPECT_EQ(cite_key(r), "doe2000study");
}
TEST(CiteKey, AccentedSurnamesAndTitlesAreFolded) {
    Record r;
    r.key_name = "M\xC3\xBCller-\xC5\x81ukasiewicz";
    r.year = "1999";
    r.title = "\xC3\x89tude sur Caf\xC3\xA9";
    EXPECT_EQ(cite_key(r), "mullerlukasiewicz1999etude");
}
TEST(CiteKey, EmptyOrNonLatinSurnameFallsBackToAnon) {
    Record r;
    r.year = "2000";
    r.title = "Title";
    EXPECT_EQ(cite_key(r), "anon2000title");
    r.key_name = "\xD0\x98\xD0\xB2\xD0\xB0\xD0\xBD";  // Cyrillic: folds to nothing
    EXPECT_EQ(cite_key(r), "anon2000title");
    r.key_name = "123 !!";
    EXPECT_EQ(cite_key(r), "anon2000title");
}
TEST(CiteKey, MissingYearTitleOrWordIsHandled) {
    Record r;
    r.key_name = "Doe";
    EXPECT_EQ(cite_key(r), "doe");
    r.title = "A of the";   // only stop words
    EXPECT_EQ(cite_key(r), "doe");
    r.title = "x";          // only a one-letter word
    EXPECT_EQ(cite_key(r), "doe");
}
TEST(CiteKey, TitleWordIsFoundEvenWhenTheTitleEndsWithoutASeparator) {
    // The code appends a space sentinel so that the last word is flushed.
    Record r;
    r.key_name = "Doe";
    r.title = "Algorithms";
    EXPECT_EQ(cite_key(r), "doealgorithms");
}
TEST(CiteKey, JunkInTheYearFieldNeverReachesTheKey) {
    // Found by the fuzz test: a year such as "10.1000/{" used to be copied into the key verbatim, giving
    // an unbalanced brace and a slash in "@article{anon10.1000/{zz,".
    Record r;
    r.key_name = "Doe";
    r.year = "{19/88,}";
    r.title = "Title";
    EXPECT_EQ(cite_key(r), "doe1988title");
}
TEST(CiteKey, KeyContainsOnlySafeCharacters) {
    Record r;
    r.key_name = "O'Brien, {J.}";
    r.year = "2001";
    r.title = "R&D: <b>costs</b>";
    const std::string key = cite_key(r);
    for (char c : key) EXPECT_TRUE(std::isalnum(static_cast<unsigned char>(c))) << key;
}

// ---- render_bibtex -----------------------------------------------------------------------------------------
namespace {
Record sample_book() {
    Record r;
    r.authors = {"Brian W. Kernighan", "Dennis M. Ritchie"};
    r.title = "The C programming language";
    r.publisher = "Prentice Hall";
    r.address = "Englewood Cliffs";
    r.year = "1988";
    r.url = "https://example.org/x";
    r.isbn = "9780131103627";
    return r;
}
}  // namespace

TEST(RenderBibtex, BookLayoutAndFieldOrder) {
    const std::string out = render_bibtex(sample_book(), "kernighan1988c");
    EXPECT_EQ(out,
              "@book{kernighan1988c,\n"
              "  author    = {Brian W. Kernighan and Dennis M. Ritchie},\n"
              "  title     = {The C programming language},\n"
              "  publisher = {Prentice Hall},\n"
              "  address   = {Englewood Cliffs},\n"
              "  year      = {1988},\n"
              "  url       = {https://example.org/x},\n"
              "  isbn      = {9780131103627},\n"
              "}");
}
TEST(RenderBibtex, MissingOrEmptyFieldsAreOmitted) {
    Record r;
    r.title = "T";
    EXPECT_EQ(render_bibtex(r, "k"), "@book{k,\n  title     = {T},\n}");
    r.title.clear();
    EXPECT_EQ(render_bibtex(r, "k"), "@book{k,\n}");
}
TEST(RenderBibtex, EveryFieldIsWrittenWhenPresentInTheDocumentedOrder) {
    Record r;
    r.entry_type = "article";
    r.authors = {"Doe, Jane"};
    r.title = "T";
    r.container = "J";
    r.publisher = "P";
    r.address = "A";
    r.year = "2001";
    r.volume = "1";
    r.number = "2";
    r.pages = "3-4";
    r.url = "https://x.org";
    r.isbn = "9780131103627";
    r.issn = "1234-5678";
    r.doi = "10.1000/x";
    EXPECT_EQ(render_bibtex(r, "k"),
              "@article{k,\n  author    = {Doe, Jane},\n  title     = {T},\n  journal   = {J},\n  publisher = {P},\n"
              "  address   = {A},\n  year      = {2001},\n  volume    = {1},\n  number    = {2},\n  pages     = {3--4},\n"
              "  url       = {https://x.org},\n  isbn      = {9780131103627},\n  issn      = {1234-5678},\n"
              "  doi       = {10.1000/x},\n}");
}
TEST(FormatEntry, SortsKnownFieldsDropsEmptyOnesAndKeepsUnknownOnesLast) {
    EXPECT_EQ(format_entry("misc", "k", {{"zzz", "{z}"}, {"doi", "{d}"}, {"title", "{}"}, {"aaa", "{a}"}, {"author", "{x}"},
                                         {"month", "mar"}, {"year", ""}}),
              "@misc{k,\n  author    = {x},\n  month     = mar,\n  doi       = {d},\n  zzz       = {z},\n  aaa       = {a},\n}");
}
TEST(RenderBibtex, ArticleUsesJournalAndOptionalFields) {
    Record r = sample_book();
    r.entry_type = "article";
    r.container = "Nature Physics";
    r.volume = "5";
    r.number = "3";
    r.pages = "190 - 196";
    r.issn = "1745-2473";
    r.doi = "10.1038/nphys1170";
    const std::string out = render_bibtex(r, "k");
    EXPECT_EQ(out.rfind("@article{k,\n", 0), 0u);
    EXPECT_NE(out.find("journal   = {Nature Physics}"), std::string::npos);
    EXPECT_NE(out.find("volume    = {5}"), std::string::npos);
    EXPECT_NE(out.find("number    = {3}"), std::string::npos);
    EXPECT_NE(out.find("pages     = {190--196}"), std::string::npos);
    EXPECT_NE(out.find("issn      = {1745-2473}"), std::string::npos);
    EXPECT_NE(out.find("doi       = {10.1038/nphys1170}"), std::string::npos);
}
TEST(RenderBibtex, ContainerFieldNameDependsOnEntryType) {
    Record r = sample_book();
    r.container = "C";
    for (auto [type, field] : {std::pair{"incollection", "booktitle"}, std::pair{"inproceedings", "booktitle"},
                               std::pair{"misc", "howpublished"}, std::pair{"book", "howpublished"},
                               std::pair{"phdthesis", "howpublished"}}) {
        r.entry_type = type;
        EXPECT_NE(render_bibtex(r, "k").find(std::string(field) + " = {C}"), std::string::npos) << type;
    }
}
TEST(RenderBibtex, SpecialCharactersAreEscapedInTextFields) {
    Record r = sample_book();
    r.title = "R&D 50% off_$#";
    r.publisher = "A & B";
    r.authors = {"{Corp & Co}"};
    const std::string out = render_bibtex(r, "k");
    EXPECT_NE(out.find(R"(title     = {R\&D 50\% off\_\$\#})"), std::string::npos);
    EXPECT_NE(out.find(R"(publisher = {A \& B})"), std::string::npos);
    EXPECT_NE(out.find(R"(author    = {{Corp \& Co}})"), std::string::npos);
}
TEST(RenderBibtex, BracesInVerbatimFieldsAreStripped) {
    // Defect fixed: url/doi/year/isbn/issn/pages were copied verbatim, so one '{' in a DOI or URL produced
    // an unbalanced, uncompilable BibTeX entry.
    Record r = sample_book();
    r.doi = "10.1000/a{b";
    r.url = "https://x/{y}}";
    r.year = "19}88";
    r.isbn = "{978}";
    r.issn = "}1";
    r.pages = "1-{2}";
    const std::string out = render_bibtex(r, "k");
    int depth = 0;
    for (char c : out) {
        depth += (c == '{') - (c == '}');
        ASSERT_GE(depth, 0) << out;
    }
    EXPECT_EQ(depth, 0) << out;
    EXPECT_NE(out.find("doi       = {10.1000/ab}"), std::string::npos);
    EXPECT_NE(out.find("pages     = {1--2}"), std::string::npos);
}
TEST(RenderBibtex, EmptyAuthorListAndManyAuthors) {
    Record r = sample_book();
    r.authors.clear();
    EXPECT_EQ(render_bibtex(r, "k").find("author"), std::string::npos);
    r.authors.assign(1000, "A B");
    const std::string out = render_bibtex(r, "k");
    EXPECT_NE(out.find(" and A B"), std::string::npos);
}
TEST(RenderBibtex, KeyIsInsertedVerbatimAndFormatSpecifiersInDataAreHarmless) {
    // Format-string guard: user data goes through std::format *arguments*, never the format string.
    Record r = sample_book();
    r.title = "{} {0} {:>5} %s %n";
    const std::string out = render_bibtex(r, "k{}");
    EXPECT_NE(out.find("@book{k{},"), std::string::npos);
    EXPECT_NE(out.find(R"(\%s \%n)"), std::string::npos);   // braces dropped, % escaped, nothing interpreted
}
TEST(RenderBibtex, HugeFieldsAreRendered) {
    Record r = sample_book();
    r.title = std::string(2'000'000, 'x');
    EXPECT_GT(render_bibtex(r, "k").size(), 2'000'000u);
}
