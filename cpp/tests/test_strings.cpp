// Unit tests for the low-level string helpers.
#include "isbn2bibtex.hpp"

#include <gtest/gtest.h>

using namespace i2b;

// ---- trim ------------------------------------------------------------------
TEST(Trim, RemovesAllAsciiWhitespaceFromBothEnds) {
    EXPECT_EQ(trim(" \t\r\n\f\vabc \t\r\n\f\v"), "abc");
}
TEST(Trim, EdgeEmptyAndAllWhitespaceGiveEmpty) {
    // Edge case: find_first_not_of() returns npos; must not index with it (UB / out_of_range).
    EXPECT_EQ(trim(""), "");
    EXPECT_EQ(trim(" \t\n"), "");
}
TEST(Trim, KeepsInnerWhitespaceAndEmbeddedNul) {
    using namespace std::string_literals;
    EXPECT_EQ(trim("  a b  "), "a b");
    EXPECT_EQ(trim(" a\0b "s), "a\0b"s);  // NUL bytes are ordinary characters for string_view
}

// ---- to_lower / ends_with_icase ---------------------------------------------
TEST(ToLower, LowersAsciiOnly) { EXPECT_EQ(to_lower("AbC-123_XYZ"), "abc-123_xyz"); }
TEST(ToLower, HighBitBytesAreNotPassedAsNegativeInts) {
    // UB guard: std::tolower(int) is undefined for negative values other than EOF. The code casts to
    // unsigned char first; with UBSan/ASan this test fails if that cast is removed.
    const std::string utf8 = "\xC3\x84\xFF\x80";
    EXPECT_EQ(to_lower(utf8), utf8);
}
TEST(EndsWithIcase, MatchesIgnoringCase) {
    EXPECT_TRUE(ends_with_icase("refs.BIB", ".bib"));
    EXPECT_TRUE(ends_with_icase(".log", ".log"));
}
TEST(EndsWithIcase, EdgeShorterThanSuffixAndEmpty) {
    // Edge: s.size() < suffix.size() would underflow s.size() - suffix.size() without the guard.
    EXPECT_FALSE(ends_with_icase("b", ".bib"));
    EXPECT_FALSE(ends_with_icase("", ".bib"));
    EXPECT_TRUE(ends_with_icase("anything", ""));
}
TEST(EndsWithIcase, NoMatch) { EXPECT_FALSE(ends_with_icase("refs.bibx", ".bib")); }

// ---- replace_all --------------------------------------------------------------
TEST(ReplaceAll, ReplacesEveryOccurrence) { EXPECT_EQ(replace_all("a-b-c", "-", "+"), "a+b+c"); }
TEST(ReplaceAll, ReplacementContainingNeedleDoesNotLoopForever) {
    // Edge: the search position advances past the inserted text, so "a"->"aa" terminates.
    EXPECT_EQ(replace_all("aaa", "a", "aa"), "aaaaaa");
}
TEST(ReplaceAll, EmptyNeedleReturnsInputUnchanged) {
    // Edge / hang: find("") always matches at pos, and with an empty `to` the original code looped forever.
    EXPECT_EQ(replace_all("abc", "", "X"), "abc");
    EXPECT_EQ(replace_all("abc", "", ""), "abc");
}
TEST(ReplaceAll, NoMatchAndEmptyReplacement) {
    EXPECT_EQ(replace_all("abc", "z", "X"), "abc");
    EXPECT_EQ(replace_all("abcabc", "b", ""), "acac");
    EXPECT_EQ(replace_all("", "a", "b"), "");
}

// ---- strip_quotes ----------------------------------------------------------------
TEST(StripQuotes, RemovesMatchingSingleAndDoubleQuotes) {
    EXPECT_EQ(strip_quotes("\"abc\""), "abc");
    EXPECT_EQ(strip_quotes("'abc'"), "abc");
    EXPECT_EQ(strip_quotes("  ' abc '  "), "abc");
}
TEST(StripQuotes, NestedQuotesAreAllRemoved) { EXPECT_EQ(strip_quotes("\"'abc'\""), "abc"); }
TEST(StripQuotes, MismatchedOrLoneQuotesAreKept) {
    EXPECT_EQ(strip_quotes("\"abc'"), "\"abc'");
    EXPECT_EQ(strip_quotes("\""), "\"");  // edge: size 1, substr(1, size-2) would underflow
    EXPECT_EQ(strip_quotes("'"), "'");
}
TEST(StripQuotes, EmptyAndOnlyQuotes) {
    EXPECT_EQ(strip_quotes(""), "");
    EXPECT_EQ(strip_quotes("\"\""), "");  // edge: size 2 -> substr(1, 0)
    EXPECT_EQ(strip_quotes("\"\"\"\""), "");
}

// ---- append_utf8 -------------------------------------------------------------------
TEST(AppendUtf8, EncodesOneToFourByteSequences) {
    std::string s;
    append_utf8(s, U'A');
    append_utf8(s, 0xE9);      // e acute (2 bytes)
    append_utf8(s, 0x20AC);    // euro (3 bytes)
    append_utf8(s, 0x1F600);   // emoji (4 bytes)
    EXPECT_EQ(s, "A\xC3\xA9\xE2\x82\xAC\xF0\x9F\x98\x80");
}
TEST(AppendUtf8, BoundaryCodePoints) {
    std::string s;
    append_utf8(s, 0x7F);
    append_utf8(s, 0x80);
    append_utf8(s, 0x7FF);
    append_utf8(s, 0x800);
    append_utf8(s, 0xFFFF);
    append_utf8(s, 0x10000);
    append_utf8(s, 0x10FFFF);
    EXPECT_EQ(s, "\x7F\xC2\x80\xDF\xBF\xE0\xA0\x80\xEF\xBF\xBF\xF0\x90\x80\x80\xF4\x8F\xBF\xBF");
}

// ---- percent_decode / percent_encode ----------------------------------------------------
TEST(PercentDecode, DecodesUpperAndLowerCaseHex) {
    EXPECT_EQ(percent_decode("10.1000%2Fabc%2fdef"), "10.1000/abc/def");
}
TEST(PercentDecode, TruncatedEscapeAtEndIsKept) {
    // Edge / out-of-bounds: "%4" and "%" at the end must not read s[i+1], s[i+2] past the end.
    EXPECT_EQ(percent_decode("abc%"), "abc%");
    EXPECT_EQ(percent_decode("abc%4"), "abc%4");
    EXPECT_EQ(percent_decode("%"), "%");
    EXPECT_EQ(percent_decode(""), "");
}
TEST(PercentDecode, ExactlyTwoHexDigitsAtEndIsDecoded) { EXPECT_EQ(percent_decode("a%41"), "aA"); }
TEST(PercentDecode, InvalidHexDigitsAreKept) {
    EXPECT_EQ(percent_decode("%zz"), "%zz");
    EXPECT_EQ(percent_decode("%4g"), "%4g");
    EXPECT_EQ(percent_decode("%g4x"), "%g4x");
}
TEST(PercentDecode, DecodedHighByteAndNulAreHandled) {
    using namespace std::string_literals;
    EXPECT_EQ(percent_decode("%FF%00x"), "\xFF\0x"s);  // must not sign-extend or truncate at NUL
}
TEST(PercentDecode, PercentPercent) { EXPECT_EQ(percent_decode("%%41"), "%A"); }

TEST(PercentEncode, KeepsUnreservedAndSlash) {
    EXPECT_EQ(percent_encode("10.1000/abc-def_ghi~(1)<2>;3:4"), "10.1000/abc-def_ghi~(1)<2>;3:4");
}
TEST(PercentEncode, EncodesSpecialAndNonAsciiBytes) {
    EXPECT_EQ(percent_encode("a b#?&%\"{}"), "a%20b%23%3F%26%25%22%7B%7D");
    // UB guard: bytes >= 0x80 are negative as plain char; the code iterates as unsigned char.
    EXPECT_EQ(percent_encode("\xC3\xA9\xFF"), "%C3%A9%FF");
}
TEST(PercentEncode, EmptyAndNul) {
    using namespace std::string_literals;
    EXPECT_EQ(percent_encode(""), "");
    EXPECT_EQ(percent_encode("a\0b"s), "a%00b");
}
TEST(Percent, EncodeDecodeRoundTripForEveryByte) {
    std::string all;
    for (int c = 1; c < 256; ++c) all += static_cast<char>(c);
    EXPECT_EQ(percent_decode(percent_encode(all)), all);
}
