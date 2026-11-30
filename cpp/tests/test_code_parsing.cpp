// Unit tests for ISBN / DOI parsing and validation.
#include "isbn2bibtex.hpp"

#include <gtest/gtest.h>

using namespace i2b;
using namespace std::string_literals;

// ---- check digits -------------------------------------------------------------
TEST(CheckDigit, Isbn10ComputesDigitsAndX) {
    EXPECT_EQ(isbn10_check_digit("013110362"), '8');   // 0-13-110362-8
    EXPECT_EQ(isbn10_check_digit("080442957"), 'X');   // 0-8044-2957-X: remainder 10 -> 'X'
    EXPECT_EQ(isbn10_check_digit("000000000"), '0');   // (11 - 0) % 11 == 0, not 11
}
TEST(CheckDigit, Isbn13ComputesDigits) {
    EXPECT_EQ(isbn13_check_digit("978013110362"), '7');
    EXPECT_EQ(isbn13_check_digit("978030640615"), '7');
    EXPECT_EQ(isbn13_check_digit("000000000000"), '0');  // (10 - 0) % 10 == 0, not 10
}

// ---- prefixes -------------------------------------------------------------------
TEST(DoiPrefix, RecognisedForms) {
    EXPECT_EQ(doi_prefix_length("doi:10.1/x"), 4u);
    EXPECT_EQ(doi_prefix_length("DOI :  10.1/x"), 7u);
    EXPECT_EQ(doi_prefix_length("https://doi.org/10.1/x"), 16u);
    EXPECT_EQ(doi_prefix_length("HTTP://DX.DOI.ORG/10.1/x"), 18u);
    EXPECT_EQ(doi_prefix_length("http://doi.org/"), 15u);
}
TEST(DoiPrefix, NotRecognised) {
    EXPECT_EQ(doi_prefix_length(""), 0u);
    EXPECT_EQ(doi_prefix_length("doi"), 0u);              // edge: no colon, ends right after "doi"
    EXPECT_EQ(doi_prefix_length("doi 10.1/x"), 0u);
    EXPECT_EQ(doi_prefix_length("do"), 0u);               // shorter than the literal: must not read past the end
    EXPECT_EQ(doi_prefix_length("http"), 0u);
    EXPECT_EQ(doi_prefix_length("https:/doi.org/"), 0u);
    EXPECT_EQ(doi_prefix_length("https://example.org/"), 0u);
    EXPECT_EQ(doi_prefix_length("https://dx.example.org/"), 0u);
    EXPECT_EQ(doi_prefix_length("ftp://doi.org/"), 0u);
    EXPECT_EQ(doi_prefix_length("10.1000/doi:"), 0u);     // only a prefix at the very start counts
}
TEST(DoiPrefix, HugeWhitespaceRunIsLinearAndDoesNotOverflowTheStack) {
    // Crash guard: the original std::regex "doi\s*:\s*" recursed per blank character.
    const std::string s = "doi" + std::string(500'000, ' ') + ":" + std::string(500'000, ' ') + "10.1000/x";
    EXPECT_EQ(doi_prefix_length(s), s.size() - 9);
}

TEST(IsbnPrefix, NotAnIsbnPrefix) {
    EXPECT_FALSE(isbn_prefix("").has_value());
    EXPECT_FALSE(isbn_prefix("isb").has_value());
    EXPECT_FALSE(isbn_prefix("9780131103627").has_value());
    EXPECT_FALSE(isbn_prefix(" ISBN").has_value());  // callers trim first
}
TEST(IsbnPrefix, PlainForms) {
    auto p = isbn_prefix("ISBN");
    ASSERT_TRUE(p);
    EXPECT_EQ(p->length, 4u);
    EXPECT_EQ(p->declared, "");
    p = isbn_prefix("isbn: 123");
    ASSERT_TRUE(p);
    EXPECT_EQ(p->length, 6u);
    p = isbn_prefix("ISBN=123");
    ASSERT_TRUE(p);
    EXPECT_EQ(p->length, 5u);
}
TEST(IsbnPrefix, DeclaredLengths) {
    auto p = isbn_prefix("ISBN-13: 978");
    ASSERT_TRUE(p);
    EXPECT_EQ(p->declared, "13");
    EXPECT_EQ(p->length, 9u);
    p = isbn_prefix("isbn 10 0131103628");
    ASSERT_TRUE(p);
    EXPECT_EQ(p->declared, "10");
    p = isbn_prefix("ISBN13");   // edge: declaration touches the end of the string
    ASSERT_TRUE(p);
    EXPECT_EQ(p->declared, "13");
    EXPECT_EQ(p->length, 6u);
}
TEST(IsbnPrefix, TwoDigitsInsideALongerNumberAreNotADeclaration) {
    // Logic bug found by the tests: with the original regex "ISBN 1338299190" was split into the
    // declaration "13" + "38299190" and rejected. The digits are now only a declaration when no
    // digit follows them.
    auto p = isbn_prefix("ISBN 1338299190");
    ASSERT_TRUE(p);
    EXPECT_EQ(p->declared, "");
    p = isbn_prefix("ISBN-1013456789");
    ASSERT_TRUE(p);
    EXPECT_EQ(p->declared, "");
}

// ---- bare DOI ------------------------------------------------------------------------
TEST(BareDoi, Accepts) {
    EXPECT_TRUE(is_bare_doi("10.1038/nphys1170"));
    EXPECT_TRUE(is_bare_doi("10.1000/a"));
    EXPECT_TRUE(is_bare_doi("10.123456789/x"));              // 9 registrant digits: upper bound
    EXPECT_TRUE(is_bare_doi("10.1002/(SICI)1097-4571(199806)49:8<693::AID-ASI4>3.0.CO;2-O"));
}
TEST(BareDoi, Rejects) {
    EXPECT_FALSE(is_bare_doi(""));
    EXPECT_FALSE(is_bare_doi("10."));
    EXPECT_FALSE(is_bare_doi("10.123/x"));                   // 3 digits: lower bound - 1
    EXPECT_FALSE(is_bare_doi("10.1234567890/x"));            // 10 digits: upper bound + 1
    EXPECT_FALSE(is_bare_doi("10.1000"));                    // no slash, ends after digits
    EXPECT_FALSE(is_bare_doi("10.1000/"));                   // empty suffix
    EXPECT_FALSE(is_bare_doi("10.1000x/abc"));
    EXPECT_FALSE(is_bare_doi("11.1000/abc"));
    EXPECT_FALSE(is_bare_doi("10.1000/a b"));                // blank inside
    EXPECT_FALSE(is_bare_doi("10.1000/ab\n"));               // trailing newline
    EXPECT_FALSE(is_bare_doi("10.1000/a\tb"));
}
TEST(BareDoi, RejectsControlCharactersIncludingNul) {
    // Robustness: a NUL / control character would be written verbatim into the .bib file.
    EXPECT_FALSE(is_bare_doi("10.1000/a\0b"s));
    EXPECT_FALSE(is_bare_doi("10.1000/a\x01"s));
    EXPECT_FALSE(is_bare_doi("10.1000/a\x7F"s));
}
TEST(BareDoi, AcceptsNonAsciiBytesWithoutSignedCharUB) {
    // UB guard: std::isspace/iscntrl take unsigned char values; negative chars are UB.
    EXPECT_TRUE(is_bare_doi("10.1000/caf\xC3\xA9"));
    EXPECT_TRUE(is_bare_doi("10.1000/\xFF"));
}
TEST(BareDoi, HugeSuffixDoesNotOverflowTheStack) {
    // Crash guard: std::regex_match("^10\.\d{4,9}/\S+$") segfaulted at ~100k characters.
    EXPECT_TRUE(is_bare_doi("10.1000/" + std::string(2'000'000, 'a')));
    EXPECT_FALSE(is_bare_doi("10.1000/" + std::string(2'000'000, 'a') + " "));
}

// ---- parse_code: ISBN -----------------------------------------------------------------------
TEST(ParseCode, Isbn13WithHyphensAndPrefixes) {
    for (const char* in : {"978-0-13-110362-7", "9780131103627", "ISBN 978-0-13-110362-7", "isbn:9780131103627",
                           "ISBN-13: 978-0-13-110362-7", "\"978-0-13-110362-7\"", "'ISBN-13: 9780131103627'",
                           "  978 0 13 110362 7  ", "ISBN13 9780131103627"}) {
        const Code c = parse_code(in);
        EXPECT_EQ(c.kind, Code::Kind::Isbn) << in;
        EXPECT_EQ(c.value, "9780131103627") << in;
    }
}
TEST(ParseCode, Isbn10IsConvertedToIsbn13) {
    EXPECT_EQ(parse_code("0-13-110362-8").value, "9780131103627");
    EXPECT_EQ(parse_code("ISBN-10: 0131103628").value, "9780131103627");
}
TEST(ParseCode, Isbn10WithXCheckDigitAnyCase) {
    const std::string expected = [] {
        std::string core = "978080442957";
        core += isbn13_check_digit(core);
        return core;
    }();
    EXPECT_EQ(parse_code("0-8044-2957-X").value, expected);
    EXPECT_EQ(parse_code("080442957x").value, expected);  // lower-case x is normalised
}
TEST(ParseCode, Isbn979Prefix) {
    std::string core = "979109063607";
    core += isbn13_check_digit(core);
    EXPECT_EQ(parse_code(core).value, core);
    EXPECT_EQ(parse_code("979-10-90636-07-" + std::string(1, core[12])).value, core);
}
TEST(ParseCode, Isbn10StartingWith13Or10AfterPrefixIsStillAnIsbn10) {
    // Regression for the prefix ambiguity (see IsbnPrefix test): 1338299190 is a valid ISBN-10 that
    // starts with "13"; it used to be read as "ISBN-13" + "38299190" and rejected.
    EXPECT_EQ(parse_code("ISBN 1338299190").kind, Code::Kind::Isbn);
    // With a wrong check digit the error must be about the ISBN-10 check digit, not "not a valid ISBN".
    try {
        parse_code("ISBN 1338299191");
        FAIL() << "expected CodeError";
    } catch (const CodeError& e) {
        EXPECT_NE(std::string(e.what()).find("ISBN-10 check digit"), std::string::npos) << e.what();
    }
    for (const char* first9 : {"100000000", "133333333"}) {
        const std::string isbn10 = std::string(first9) + isbn10_check_digit(first9);
        const Code c = parse_code("ISBN " + isbn10);
        EXPECT_EQ(c.kind, Code::Kind::Isbn) << isbn10;
        EXPECT_EQ(c.value.substr(0, 3), "978");
    }
}
TEST(ParseCode, BadIsbn10CheckDigit) {
    try {
        parse_code("0-13-110362-9");
        FAIL();
    } catch (const CodeError& e) {
        EXPECT_STREQ(e.what(), "invalid ISBN-10 check digit '9' (expected '8')");
    }
}
TEST(ParseCode, BadIsbn13CheckDigitAndPrefix) {
    try {
        parse_code("9780131103620");
        FAIL();
    } catch (const CodeError& e) {
        EXPECT_STREQ(e.what(), "invalid ISBN-13 check digit '0' (expected '7')");
    }
    try {
        parse_code("9770131103627");
        FAIL();
    } catch (const CodeError& e) {
        EXPECT_STREQ(e.what(), "invalid ISBN-13 prefix (must be 978 or 979)");
    }
}
TEST(ParseCode, DeclaredLengthMustMatchTheCode) {
    EXPECT_THROW(parse_code("ISBN-13: 0131103628"), CodeError);
    EXPECT_THROW(parse_code("ISBN-10: 9780131103627"), CodeError);
}
TEST(ParseCode, EmptyAndGarbageAreRejected) {
    EXPECT_THROW(parse_code(""), CodeError);
    EXPECT_THROW(parse_code("   "), CodeError);
    EXPECT_THROW(parse_code("\"\""), CodeError);   // empty after quote stripping
    EXPECT_THROW(parse_code("ISBN"), CodeError);   // prefix only
    EXPECT_THROW(parse_code("hello"), CodeError);
    EXPECT_THROW(parse_code("12345"), CodeError);
    EXPECT_THROW(parse_code("978013110362"), CodeError);    // 12 digits
    EXPECT_THROW(parse_code("97801311036270"), CodeError);  // 14 digits
}
TEST(ParseCode, XOnlyAllowedAsLastIsbn10Character) {
    EXPECT_THROW(parse_code("01311X3628"), CodeError);
    EXPECT_THROW(parse_code("978013110362X"), CodeError);  // X is not valid in an ISBN-13
}
TEST(ParseCode, NonAsciiAndControlBytesAreRejectedWithoutUB) {
    // UB guard: isspace()/isdigit()-style calls on negative chars.
    EXPECT_THROW(parse_code("\xFF\xFE\xFD"), CodeError);
    EXPECT_THROW(parse_code("978\xC3\xA9" "0131103627"), CodeError);
    EXPECT_THROW(parse_code("\x01\x02"s), CodeError);
    EXPECT_THROW(parse_code("9780131103627\0"s), CodeError);  // trailing NUL is not whitespace
}
TEST(ParseCode, ThirteenDigitStringWithUnicodeDigitsIsRejected) {
    // Arabic-Indic digits must not be accepted as ISBN digits.
    EXPECT_THROW(parse_code("\xD9\xA9\xD9\xA7\xD9\xA8"), CodeError);
}
TEST(ParseCode, HugeInputsAreRejectedQuicklyWithoutCrashing) {
    EXPECT_THROW(parse_code(std::string(3'000'000, '9')), CodeError);
    EXPECT_THROW(parse_code("ISBN" + std::string(500'000, ' ') + "x"), CodeError);
    EXPECT_THROW(parse_code(std::string(500'000, '-')), CodeError);
}

// ---- parse_code: DOI ----------------------------------------------------------------------------
TEST(ParseCode, BareAndPrefixedDois) {
    for (const char* in : {"10.1038/nphys1170", "doi:10.1038/nphys1170", "DOI: 10.1038/nphys1170",
                           "https://doi.org/10.1038/nphys1170", "http://dx.doi.org/10.1038/nphys1170",
                           "\"doi:10.1038/nphys1170\"", "doi:10.1038%2Fnphys1170"}) {
        const Code c = parse_code(in);
        EXPECT_EQ(c.kind, Code::Kind::Doi) << in;
        EXPECT_EQ(c.value, "10.1038/nphys1170") << in;
    }
}
TEST(ParseCode, DoiPrefixOnlyOrMalformed) {
    EXPECT_THROW(parse_code("doi:"), CodeError);
    EXPECT_THROW(parse_code("https://doi.org/"), CodeError);
    EXPECT_THROW(parse_code("doi:11.1000/abc"), CodeError);
    EXPECT_THROW(parse_code("doi:10.12/abc"), CodeError);
    try {
        parse_code("doi:nonsense");
        FAIL();
    } catch (const CodeError& e) {
        EXPECT_NE(std::string(e.what()).find("malformed DOI 'nonsense'"), std::string::npos);
    }
}
TEST(ParseCode, DoiWithEncodedControlCharactersIsRejected) {
    // Robustness: "%00" decodes to NUL and "%0A" to a newline; both would corrupt the output.
    EXPECT_THROW(parse_code("doi:10.1000/a%00b"), CodeError);
    EXPECT_THROW(parse_code("doi:10.1000/a%0Ab"), CodeError);
    EXPECT_THROW(parse_code("doi:10.1000/a%20b"), CodeError);  // encoded blank
}
TEST(ParseCode, DoiWithBracesIsParsedAndLaterSanitisedWhenRendered) {
    EXPECT_EQ(parse_code("10.1000/a{b").value, "10.1000/a{b");  // see RenderBibtex.BracesInVerbatimFieldsAreStripped
}
TEST(ParseCode, HugeDoiDoesNotOverflowTheStack) {
    const std::string suffix(1'000'000, 'a');
    EXPECT_EQ(parse_code("doi:10.1000/" + suffix).value, "10.1000/" + suffix);
    EXPECT_EQ(parse_code("10.1000/" + suffix).value, "10.1000/" + suffix);
}
