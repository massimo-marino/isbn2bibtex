// Unit tests for the HTTP layer: libcurl wrapper, endpoint override, retry logic and source resolution.
// A real libcurl talks to an in-process fake server on 127.0.0.1 (no external network is ever used).
#include "fake_server.hpp"
#include "isbn2bibtex.hpp"

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <limits>

using namespace i2b;
using namespace testutil;

namespace {
const Code kIsbn{Code::Kind::Isbn, "9780131103627"};
const Code kDoi{Code::Kind::Doi, "10.1038/nphys1170"};
RetryCallback no_retry_log() { return [](const Source&, int, const std::string&) {}; }
Source source_for(const FakeServer& server, const std::string& path = "/a") {
    return Source{Source::Parser::OpenLibrary, server.base() + path, "application/json", "label"};
}
}  // namespace

// ---- status_text ---------------------------------------------------------------------
TEST(StatusText, KnownAndUnknownCodes) {
    EXPECT_EQ(status_text(200), "OK");
    EXPECT_EQ(status_text(404), "Not Found");
    EXPECT_EQ(status_text(408), "Request Timeout");
    EXPECT_EQ(status_text(429), "Too Many Requests");
    EXPECT_EQ(status_text(503), "Service Unavailable");
    EXPECT_EQ(status_text(299), "Unknown Status");
    EXPECT_EQ(status_text(0), "Unknown Status");
    EXPECT_EQ(status_text(-1), "Unknown Status");
    EXPECT_EQ(status_text(999999), "Unknown Status");
}
TEST(StatusText, EveryTabulatedCodeHasAText) {
    for (long code : {100, 101, 200, 201, 202, 204, 206, 300, 301, 302, 303, 304, 307, 308, 400, 401, 402, 403, 404, 405,
                      406, 407, 408, 409, 410, 411, 412, 413, 414, 415, 416, 417, 418, 421, 422, 423, 424, 425, 426, 428,
                      429, 431, 451, 500, 501, 502, 503, 504, 505, 506, 507, 508, 510, 511})
        EXPECT_NE(status_text(code), "Unknown Status") << code;
}

// ---- apply_override ----------------------------------------------------------------------
TEST(ApplyOverride, WithoutOrWithEmptyVariableTheUrlIsUnchanged) {
    {
        EnvGuard env(kOverrideEnv, std::nullopt);
        EXPECT_EQ(apply_override("https://doi.org/10.1/x"), "https://doi.org/10.1/x");
    }
    {
        EnvGuard env(kOverrideEnv, "");
        EXPECT_EQ(apply_override("https://doi.org/10.1/x"), "https://doi.org/10.1/x");
    }
}
TEST(ApplyOverride, ReplacesSchemeAndHostKeepingPathAndQuery) {
    EnvGuard env(kOverrideEnv, "http://127.0.0.1:8080");
    EXPECT_EQ(apply_override("https://doi.org/10.1/x?a=b"), "http://127.0.0.1:8080/10.1/x?a=b");
    EXPECT_EQ(apply_override("https://openlibrary.org/"), "http://127.0.0.1:8080/");
}
TEST(ApplyOverride, PathOfTheOverrideIsDiscardedAndSlashIsOptional) {
    {
        EnvGuard env(kOverrideEnv, "http://h:1/ignored/prefix");
        EXPECT_EQ(apply_override("https://a.org/p"), "http://h:1/p");
    }
    {
        EnvGuard env(kOverrideEnv, "http://h:1/");
        EXPECT_EQ(apply_override("https://a.org/p"), "http://h:1/p");
    }
}
TEST(ApplyOverride, UrlWithoutPathYieldsJustTheBase) {
    EnvGuard env(kOverrideEnv, "http://h:1");
    EXPECT_EQ(apply_override("https://a.org"), "http://h:1");
}
TEST(ApplyOverride, SchemelessOverrideAndSchemelessUrl) {
    EnvGuard env(kOverrideEnv, "localhost:9/extra");
    EXPECT_EQ(apply_override("a.org/p/q"), "localhost:9/p/q");   // base_end() searches from 0 without "://"
    EXPECT_EQ(apply_override("a.org"), "localhost:9");
    EXPECT_EQ(apply_override(""), "localhost:9");
}

// ---- write_body ----------------------------------------------------------------------------
TEST(WriteBody, AppendsAndReportsTheNumberOfBytesConsumed) {
    std::string body = "ab";
    char data[] = "cdef";
    EXPECT_EQ(write_body(data, 1, 4, &body), 4u);
    EXPECT_EQ(body, "abcdef");
}
TEST(WriteBody, ZeroLengthChunkIsAccepted) {
    std::string body;
    EXPECT_EQ(write_body(nullptr, 1, 0, &body), 0u);   // nothing may be dereferenced when n == 0
    EXPECT_TRUE(body.empty());
}
TEST(WriteBody, RefusesMultiplicationOverflow) {
    // Integer-overflow guard: size * n wraps around in size_t; returning 0 aborts the transfer.
    std::string body;
    char c = 'x';
    EXPECT_EQ(write_body(&c, SIZE_MAX, 2, &body), 0u);
    EXPECT_EQ(write_body(&c, SIZE_MAX / 2 + 1, 2, &body), 0u);
    EXPECT_TRUE(body.empty());
}
TEST(WriteBody, RefusesToGrowBeyondTheBodyLimit) {
    // Memory-exhaustion guard: a hostile server must not be able to make us allocate without limit.
    std::string body(kMaxBodyBytes - 1, 'a');
    char two[] = "bb";
    EXPECT_EQ(write_body(two, 1, 2, &body), 0u);
    EXPECT_EQ(body.size(), kMaxBodyBytes - 1);
    char one[] = "b";
    EXPECT_EQ(write_body(one, 1, 1, &body), 1u);    // exactly at the limit is fine
    EXPECT_EQ(body.size(), kMaxBodyBytes);
    EXPECT_EQ(write_body(one, 1, 1, &body), 0u);
}
TEST(WriteBody, SingleChunkLargerThanTheLimitIsRefusedWithoutOverflowingTheComparison) {
    std::string body;
    char c = 'x';
    EXPECT_EQ(write_body(&c, 1, kMaxBodyBytes + 1, &body), 0u);   // refused before reading any byte
    EXPECT_TRUE(body.empty());
}

// ---- http_get ----------------------------------------------------------------------------------
TEST(HttpGet, ReturnsStatusAndBodyAndSendsAcceptHeader) {
    FakeServer server([](const Request&) { return Reply(200, "hello"); });
    const HttpResponse r = http_get(server.base() + "/x?y=1", "text/plain");
    EXPECT_EQ(r.status, 200);
    EXPECT_EQ(r.body, "hello");
    const auto reqs = server.requests();
    ASSERT_EQ(reqs.size(), 1u);
    EXPECT_EQ(reqs[0].method, "GET");
    EXPECT_EQ(reqs[0].target, "/x?y=1");
    EXPECT_EQ(reqs[0].accept, "text/plain");
}
TEST(HttpGet, HeadOnlyIssuesAHeadRequestWithoutBody) {
    FakeServer server([](const Request&) { return Reply(200, "ignored body"); });
    const HttpResponse r = http_get(server.base() + "/", "*/*", true);
    EXPECT_EQ(r.status, 200);
    EXPECT_TRUE(r.body.empty());
    EXPECT_EQ(server.requests().at(0).method, "HEAD");
}
TEST(HttpGet, NonSuccessStatusIsReturnedNotThrown) {
    FakeServer server([](const Request&) { return Reply(404, "nope"); });
    const HttpResponse r = http_get(server.base() + "/", "*/*");
    EXPECT_EQ(r.status, 404);
    EXPECT_EQ(r.body, "nope");
}
TEST(HttpGet, FollowsRedirects) {
    FakeServer server([](const Request& req) -> Reply {
        if (req.target == "/old") return Reply(302, "", "text/plain", "/new");
        return Reply(200, "final");
    });
    const HttpResponse r = http_get(server.base() + "/old", "*/*");
    EXPECT_EQ(r.status, 200);
    EXPECT_EQ(r.body, "final");
}
TEST(HttpGet, RedirectLoopStopsAfterTheLimitInsteadOfLoopingForever) {
    // Hang guard: CURLOPT_MAXREDIRS bounds a hostile redirect loop.
    FakeServer server([](const Request&) { return Reply(302, "", "text/plain", "/again"); });
    EXPECT_THROW(http_get(server.base() + "/again", "*/*"), TransportError);
    EXPECT_LE(server.requests().size(), 12u);
}
TEST(HttpGet, ConnectionRefusedIsATransportError) {
    EXPECT_THROW(http_get("http://127.0.0.1:1/", "*/*"), TransportError);   // port 1 on loopback is closed
}
TEST(HttpGet, ServerHangingUpIsATransportError) {
    FakeServer server([](const Request&) { return Reply::HangUp(); });
    EXPECT_THROW(http_get(server.base() + "/", "*/*"), TransportError);
}
TEST(HttpGet, MalformedUrlsAreTransportErrorsNotCrashes) {
    EXPECT_THROW(http_get("", "*/*"), TransportError);
    EXPECT_THROW(http_get("not a url", "*/*"), TransportError);
    EXPECT_THROW(http_get("http://", "*/*"), TransportError);
    EXPECT_THROW(http_get("gopher://127.0.0.1:1/", "*/*"), TransportError);
    EXPECT_THROW(http_get("http://[::1", "*/*"), TransportError);
}
TEST(HttpGet, ErrorMessageComesFromLibcurl) {
    try {
        http_get("http://127.0.0.1:1/", "*/*");
        FAIL();
    } catch (const TransportError& e) {
        EXPECT_FALSE(std::string(e.what()).empty());
    }
}
TEST(HttpGet, BodyLargerThanTheLimitAbortsTheTransfer) {
    FakeServer server([](const Request&) { return Reply(200, std::string(kMaxBodyBytes + 1024, 'z')); });
    EXPECT_THROW(http_get(server.base() + "/", "*/*"), TransportError);
}
TEST(HttpGet, BodyExactlyAtTheLimitIsAccepted) {
    FakeServer server([](const Request&) { return Reply(200, std::string(kMaxBodyBytes, 'z')); });
    EXPECT_EQ(http_get(server.base() + "/", "*/*").body.size(), kMaxBodyBytes);
}
TEST(HttpGet, BinaryBodyWithNulIsPreserved) {
    using namespace std::string_literals;
    FakeServer server([](const Request&) { return Reply(200, "a\0b\xFF"s); });
    EXPECT_EQ(http_get(server.base() + "/", "*/*").body, "a\0b\xFF"s);
}
TEST(HttpGet, EmptyBody) {
    FakeServer server([](const Request&) { return Reply(204, ""); });
    const auto r = http_get(server.base() + "/", "*/*");
    EXPECT_EQ(r.status, 204);
    EXPECT_TRUE(r.body.empty());
}

// ---- internet_available --------------------------------------------------------------------------
TEST(InternetAvailable, TrueWhenAnyEndpointAnswersEvenWithAnErrorStatus) {
    FakeServer server([](const Request&) { return Reply(500, ""); });
    EnvGuard env(kOverrideEnv, server.base());
    EXPECT_TRUE(internet_available());          // "any HTTP answer proves connectivity"
    EXPECT_EQ(server.requests().size(), 1u);    // stops at the first answer
}
TEST(InternetAvailable, FalseWhenEveryEndpointIsUnreachable) {
    EnvGuard env(kOverrideEnv, "http://127.0.0.1:1");
    EXPECT_FALSE(internet_available());
}

// ---- sources_for ------------------------------------------------------------------------------------------
TEST(SourcesFor, IsbnUsesOpenLibraryThenGoogleBooksThenCrossref) {
    EnvGuard env(kOverrideEnv, std::nullopt);
    const auto s = sources_for(kIsbn);
    ASSERT_EQ(s.size(), 3u);
    EXPECT_EQ(s[0].parser, Source::Parser::OpenLibrary);
    EXPECT_EQ(s[0].url, "https://openlibrary.org/api/books?bibkeys=ISBN:9780131103627&format=json&jscmd=data");
    EXPECT_EQ(s[0].label, "GET " + s[0].url);
    EXPECT_EQ(s[1].parser, Source::Parser::GoogleBooks);
    EXPECT_EQ(s[1].url, "https://www.googleapis.com/books/v1/volumes?q=isbn:9780131103627");
    EXPECT_EQ(s[2].parser, Source::Parser::CrossrefIsbn);
    EXPECT_EQ(s[2].url, "https://api.crossref.org/works?filter=isbn:9780131103627&rows=20");
    EXPECT_EQ(s[2].label, "GET " + s[2].url);
}
TEST(SourcesFor, DoiAsksDoiOrgForBibtexFirstThenCslJsonCrossrefOpenAlexAndPercentEncodesTheDoi) {
    EnvGuard env(kOverrideEnv, std::nullopt);
    const auto s = sources_for(Code{Code::Kind::Doi, "10.1000/a b#c"});
    ASSERT_EQ(s.size(), 4u);
    EXPECT_EQ(s[0].parser, Source::Parser::Bibtex);
    EXPECT_EQ(s[0].url, "https://doi.org/10.1000/a%20b%23c");
    EXPECT_EQ(s[0].accept, "application/x-bibtex");
    EXPECT_EQ(s[0].label, "GET https://doi.org/10.1000/a%20b%23c [Accept: application/x-bibtex]");
    EXPECT_EQ(s[1].parser, Source::Parser::CslJson);
    EXPECT_EQ(s[1].url, "https://doi.org/10.1000/a%20b%23c");
    EXPECT_EQ(s[1].accept, "application/vnd.citationstyles.csl+json");
    EXPECT_NE(s[1].label.find("[Accept: application/vnd.citationstyles.csl+json]"), std::string::npos);
    EXPECT_EQ(s[2].parser, Source::Parser::Crossref);
    EXPECT_EQ(s[2].url, "https://api.crossref.org/works/10.1000/a%20b%23c");
    EXPECT_EQ(s[3].parser, Source::Parser::OpenAlex);
    EXPECT_EQ(s[3].url, "https://api.openalex.org/works/doi:10.1000/a%20b%23c");
    EXPECT_EQ(s[3].label, "GET " + s[3].url);
}
TEST(SourcesFor, IsbnSourcesNeverAskForBibtex) {
    EnvGuard env(kOverrideEnv, std::nullopt);
    for (const auto& s : sources_for(kIsbn)) {
        EXPECT_NE(s.parser, Source::Parser::Bibtex);
        EXPECT_NE(s.accept, "application/x-bibtex");
    }
}
TEST(SourcesFor, TheBibtexRequestUsesTheDoiAsItIsWrittenInTheUrlPath) {
    EnvGuard env(kOverrideEnv, std::nullopt);
    EXPECT_EQ(sources_for(kDoi)[0].url, "https://doi.org/10.1038/nphys1170");   // https://doi.org/{DOI}
    EXPECT_EQ(sources_for(Code{Code::Kind::Doi, "10.1002/(SICI)1097-4571(199806)49:8<693::AID-ASI4>3.0.CO;2-O"})[0].url,
              "https://doi.org/10.1002/(SICI)1097-4571(199806)49:8<693::AID-ASI4>3.0.CO;2-O");
}
TEST(SourcesFor, UrlsHonourTheOverride) {
    EnvGuard env(kOverrideEnv, "http://127.0.0.1:7");
    EXPECT_EQ(sources_for(kDoi)[0].url, "http://127.0.0.1:7/10.1038/nphys1170");
    EXPECT_EQ(sources_for(kDoi)[2].url, "http://127.0.0.1:7/works/10.1038/nphys1170");
    EXPECT_EQ(sources_for(kDoi)[3].url, "http://127.0.0.1:7/works/doi:10.1038/nphys1170");
    EXPECT_EQ(sources_for(kIsbn)[2].url, "http://127.0.0.1:7/works?filter=isbn:9780131103627&rows=20");
}

// ---- clamp_delay ----------------------------------------------------------------------------------------------
TEST(ClampDelay, NanNegativeAndHugeValuesAreMadeSafe) {
    // UB guard: converting a huge/NaN double to the integer nanosecond count of std::chrono is undefined.
    EXPECT_EQ(clamp_delay(0.5), 0.5);
    EXPECT_EQ(clamp_delay(0), 0);
    EXPECT_EQ(clamp_delay(-3), 0);
    EXPECT_EQ(clamp_delay(std::numeric_limits<double>::quiet_NaN()), 0);
    EXPECT_EQ(clamp_delay(-std::numeric_limits<double>::infinity()), 0);
    EXPECT_EQ(clamp_delay(1e300), kMaxDelaySeconds);
    EXPECT_EQ(clamp_delay(std::numeric_limits<double>::infinity()), kMaxDelaySeconds);
    EXPECT_EQ(clamp_delay(kMaxDelaySeconds), kMaxDelaySeconds);
}

// ---- fetch ------------------------------------------------------------------------------------------------------
TEST(Fetch, SuccessReturnsBodyAndZeroRetries) {
    FakeServer server([](const Request&) { return Reply(200, "ok"); });
    const auto [body, retries] = fetch(source_for(server), 3, 0, no_retry_log());
    EXPECT_EQ(body, "ok");
    EXPECT_EQ(retries, 0);
}
TEST(Fetch, RetriesOn429And408ThenSucceeds) {
    std::atomic<int> calls{0};
    FakeServer server([&](const Request&) -> Reply {
        const int n = ++calls;
        if (n == 1) return Reply(429, "slow down");
        if (n == 2) return Reply(408, "timeout");
        return Reply(200, "finally");
    });
    std::vector<std::string> log;
    const auto [body, retries] = fetch(source_for(server), 5, 0, [&](const Source& s, int attempt, const std::string& reason) {
        EXPECT_EQ(s.label, "label");
        log.push_back(std::to_string(attempt) + ":" + reason);
    });
    EXPECT_EQ(body, "finally");
    EXPECT_EQ(retries, 2);
    EXPECT_EQ((std::vector<std::string>{"1:HTTP 429 Too Many Requests", "2:HTTP 408 Request Timeout"}), log);
}
TEST(Fetch, GivesUpAfterMaxRetriesAndReportsHowManyWereDone) {
    FakeServer server([](const Request&) { return Reply(429, ""); });
    try {
        fetch(source_for(server), 2, 0, no_retry_log());
        FAIL();
    } catch (const FetchError& e) {
        EXPECT_STREQ(e.what(), "HTTP 429 Too Many Requests");
        EXPECT_EQ(e.retries_done, 2);
    }
    EXPECT_EQ(server.requests().size(), 3u);   // 1 request + 2 retries
}
TEST(Fetch, NoRetriesByDefaultAndOtherErrorsAreNeverRetried) {
    {
        FakeServer server([](const Request&) { return Reply(429, ""); });
        EXPECT_THROW(fetch(source_for(server), 0, 0, no_retry_log()), FetchError);
        EXPECT_EQ(server.requests().size(), 1u);
    }
    for (int status : {400, 404, 500, 503, 301 /* redirect without Location: not followed */}) {
        FakeServer server([=](const Request&) { return Reply(status, ""); });
        try {
            fetch(source_for(server), 5, 0, no_retry_log());
            FAIL() << status;
        } catch (const FetchError& e) {
            EXPECT_EQ(e.retries_done, 0) << status;
        }
        EXPECT_EQ(server.requests().size(), 1u) << status;
    }
}
TEST(Fetch, NegativeMaxRetriesBehavesLikeZero) {
    FakeServer server([](const Request&) { return Reply(429, ""); });
    EXPECT_THROW(fetch(source_for(server), -5, 0, no_retry_log()), FetchError);
    EXPECT_EQ(server.requests().size(), 1u);
}
TEST(Fetch, TransportErrorsAreWrappedAndNotRetried) {
    const Source src{Source::Parser::OpenLibrary, "http://127.0.0.1:1/a", "application/json", "label"};
    try {
        fetch(src, 5, 0, no_retry_log());
        FAIL();
    } catch (const FetchError& e) {
        EXPECT_EQ(std::string(e.what()).rfind("network error: ", 0), 0u);
        EXPECT_EQ(e.retries_done, 0);
    }
}
TEST(Fetch, DelayBetweenRetriesIsHonoured) {
    FakeServer server([](const Request&) { return Reply(429, ""); });
    const auto t0 = std::chrono::steady_clock::now();
    EXPECT_THROW(fetch(source_for(server), 2, 0.1, no_retry_log()), FetchError);
    EXPECT_GE(std::chrono::steady_clock::now() - t0, std::chrono::milliseconds(190));
}
TEST(Fetch, NegativeAndNanDelaysDoNotCrashOrSleepForever) {
    FakeServer server([](const Request&) { return Reply(429, ""); });
    const auto t0 = std::chrono::steady_clock::now();
    EXPECT_THROW(fetch(source_for(server), 1, -1.0, no_retry_log()), FetchError);
    EXPECT_THROW(fetch(source_for(server), 1, std::numeric_limits<double>::quiet_NaN(), no_retry_log()), FetchError);
    EXPECT_LT(std::chrono::steady_clock::now() - t0, std::chrono::seconds(5));
}
TEST(Fetch, HugeRetryCountTerminatesWhenServerRecovers) {
    std::atomic<int> calls{0};
    FakeServer server([&](const Request&) -> Reply { return ++calls < 4 ? Reply(429, "") : Reply(200, "ok"); });
    EXPECT_EQ(fetch(source_for(server), 1'000'000'000, 0, no_retry_log()).second, 3);
}

// ---- resolve ---------------------------------------------------------------------------------------------------------
TEST(Resolve, IsbnFromOpenLibrary) {
    FakeServer server(standard_handler());
    EnvGuard env(kOverrideEnv, server.base());
    const auto [rec, label] = resolve(kIsbn, 0, 0, no_retry_log());
    EXPECT_EQ(rec.publisher, "Prentice Hall");
    EXPECT_EQ(label.rfind("GET http://127.0.0.1:", 0), 0u);
    EXPECT_NE(label.find("/api/books"), std::string::npos);
    EXPECT_EQ(server.count_target_prefix("/books/v1"), 0u);   // Google Books is not contacted
}
TEST(Resolve, FallsBackToGoogleBooksWhenOpenLibraryHasNoRecord) {
    FakeServer server([](const Request& r) -> Reply {
        if (r.target.starts_with("/api/books")) return Reply(200, "{}");
        return standard_handler()(r);
    });
    EnvGuard env(kOverrideEnv, server.base());
    const auto [rec, label] = resolve(kIsbn, 0, 0, no_retry_log());
    EXPECT_EQ(rec.address, "");
    EXPECT_NE(label.find("/books/v1/volumes"), std::string::npos);
}
TEST(Resolve, FallsBackWhenOpenLibraryFailsWithHttpErrorGarbageOrHangUp) {
    for (const Reply& bad : {Reply(500, ""), Reply(200, "<html>"), Reply::HangUp()}) {
        FakeServer server([&](const Request& r) -> Reply {
            if (r.target.starts_with("/api/books")) return bad;
            return standard_handler()(r);
        });
        EnvGuard env(kOverrideEnv, server.base());
        EXPECT_NE(resolve(kIsbn, 0, 0, no_retry_log()).second.find("/books/v1"), std::string::npos);
    }
}
TEST(Resolve, DoiGetsTheBibtexEntryDirectlyFromDoiOrg) {
    FakeServer server(standard_handler());
    EnvGuard env(kOverrideEnv, server.base());
    const auto [rec, label] = resolve(kDoi, 0, 0, no_retry_log());
    EXPECT_EQ(rec.served_bibtex, kBibtexNaturePretty);
    EXPECT_NE(label.find("/10.1038/nphys1170 [Accept: application/x-bibtex]"), std::string::npos) << label;
    ASSERT_EQ(server.requests().size(), 1u);                                   // nothing else is contacted
    EXPECT_EQ(server.requests()[0].method, "GET");
    EXPECT_EQ(server.requests()[0].target, "/10.1038/nphys1170");
    EXPECT_EQ(server.requests()[0].accept, "application/x-bibtex");
}
TEST(Resolve, DoiFallsBackToCslJsonWhenDoiOrgCannotProduceBibtex) {
    const std::vector<Reply> bad = {Reply(404, ""), Reply(406, "Not Acceptable"), Reply(500, ""), Reply(200, "<html>oops</html>"),
                                    Reply(200, ""), Reply(200, "{\"title\": \"json\"}"), Reply::HangUp(),
                                    Reply(200, "@article{k, title={unbalanced}"),
                                    Reply(200, "@article{a, x={1}}\n@article{b, x={2}}")};
    for (const Reply& reply : bad) {
        FakeServer server([&](const Request& r) -> Reply {
            if (r.accept == "application/x-bibtex") return reply;
            return standard_handler()(r);
        });
        EnvGuard env(kOverrideEnv, server.base());
        const auto [rec, label] = resolve(kDoi, 0, 0, no_retry_log());
        EXPECT_TRUE(rec.served_bibtex.empty()) << reply.body;
        EXPECT_EQ(rec.container, "Nature Physics") << reply.body;                  // the CSL JSON record
        EXPECT_NE(label.find("[Accept: application/vnd.citationstyles.csl+json]"), std::string::npos) << label;
        ASSERT_EQ(server.requests().size(), 2u) << reply.body;
        EXPECT_EQ(server.requests()[0].accept, "application/x-bibtex");            // asked first
        EXPECT_EQ(server.requests()[1].accept, "application/vnd.citationstyles.csl+json");
    }
}
TEST(Resolve, BibtexRequestIsRetriedOnlyFor408And429) {
    std::atomic<int> calls{0};
    FakeServer server([&](const Request& r) -> Reply {
        if (r.accept == "application/x-bibtex" && ++calls <= 2) return Reply(429, "");
        return standard_handler()(r);
    });
    EnvGuard env(kOverrideEnv, server.base());
    std::vector<std::string> log;
    const auto [rec, label] = resolve(kDoi, 3, 0, [&](const Source& s, int n, const std::string& why) {
        log.push_back(std::to_string(n) + " " + why + " " + s.accept);
    });
    EXPECT_FALSE(rec.served_bibtex.empty());
    EXPECT_NE(label.find("(succeeded on retry attempt 2 of 3)"), std::string::npos) << label;
    EXPECT_EQ(log, (std::vector<std::string>{"1 HTTP 429 Too Many Requests application/x-bibtex",
                                             "2 HTTP 429 Too Many Requests application/x-bibtex"}));
}
TEST(Resolve, ANotFoundBibtexAnswerIsNotRetried) {
    FakeServer server([](const Request& r) -> Reply {
        if (r.accept == "application/x-bibtex") return Reply(404, "");
        return standard_handler()(r);
    });
    EnvGuard env(kOverrideEnv, server.base());
    resolve(kDoi, 5, 0, no_retry_log());
    std::size_t bibtex_requests = 0;
    for (const auto& r : server.requests()) bibtex_requests += r.accept == "application/x-bibtex";
    EXPECT_EQ(bibtex_requests, 1u);
}
TEST(Resolve, IsbnLookupsNeverSendTheBibtexAcceptHeader) {
    FakeServer server(standard_handler());
    EnvGuard env(kOverrideEnv, server.base());
    resolve(kIsbn, 0, 0, no_retry_log());
    for (const auto& r : server.requests()) EXPECT_NE(r.accept, "application/x-bibtex");
}
TEST(Resolve, FailureReasonListsTheBibtexRequestAndWhyItWasRejected) {
    FakeServer server([](const Request& r) -> Reply {
        if (r.accept == "application/x-bibtex") return Reply(200, "<html></html>");
        return Reply(404, "");
    });
    EnvGuard env(kOverrideEnv, server.base());
    try {
        resolve(kDoi, 0, 0, no_retry_log());
        FAIL();
    } catch (const FetchError& e) {
        const std::string msg = e.what();
        EXPECT_NE(msg.find("[Accept: application/x-bibtex] -> response is not a single BibTeX entry"), std::string::npos) << msg;
        EXPECT_NE(msg.find("/10.1038/nphys1170 [Accept: application/vnd.citationstyles.csl+json] -> HTTP 404 Not Found"),
                  std::string::npos) << msg;
    }
}
TEST(Resolve, DoiFromCslJsonKeepsWorkingWhenBibtexIsUnavailable) {
    FakeServer server([](const Request& r) -> Reply {
        if (r.accept == "application/x-bibtex") return Reply(406, "");
        return standard_handler()(r);
    });
    EnvGuard env(kOverrideEnv, server.base());
    const auto [rec, label] = resolve(kDoi, 0, 0, no_retry_log());
    EXPECT_EQ(rec.container, "Nature Physics");
    EXPECT_EQ(server.requests().back().accept, "application/vnd.citationstyles.csl+json");
}
TEST(Resolve, DoiFallsBackToCrossref) {
    FakeServer server([](const Request& r) -> Reply {
        if (r.target.starts_with("/10.")) return Reply(404, "");   // neither the BibTeX nor the CSL JSON request works
        return standard_handler()(r);
    });
    EnvGuard env(kOverrideEnv, server.base());
    const auto [rec, label] = resolve(kDoi, 0, 0, no_retry_log());
    EXPECT_EQ(rec.title, "Crossref title");
    EXPECT_NE(label.find("/works/"), std::string::npos);
}
TEST(Resolve, IsbnFallsBackToCrossrefWhenOpenLibraryAndGoogleBooksFail) {
    FakeServer server([](const Request& r) -> Reply {
        if (r.target.starts_with("/api/books")) return Reply(500, "");
        if (r.target.starts_with("/books/v1/volumes")) return Reply(200, R"({"totalItems": 0})");
        return standard_handler()(r);
    });
    EnvGuard env(kOverrideEnv, server.base());
    const auto [rec, label] = resolve(kIsbn, 0, 0, no_retry_log());
    EXPECT_EQ(rec.publisher, "Pearson");
    EXPECT_EQ(rec.address, "Upper Saddle River");
    EXPECT_EQ(rec.isbn, "9780131103627");
    EXPECT_NE(label.find("/works?filter=isbn:9780131103627"), std::string::npos) << label;
}
TEST(Resolve, DoiFallsBackToOpenAlexWhenDoiOrgAndCrossrefFail) {
    FakeServer server([](const Request& r) -> Reply {
        if (r.target.starts_with("/10.") || r.target.starts_with("/works/10.")) return Reply(404, "");
        return standard_handler()(r);
    });
    EnvGuard env(kOverrideEnv, server.base());
    const auto [rec, label] = resolve(kDoi, 0, 0, no_retry_log());
    EXPECT_EQ(rec.title, "OpenAlex title");
    EXPECT_NE(label.find("/works/doi:10.1038/nphys1170"), std::string::npos) << label;
}
TEST(Resolve, OpenAlexIsNotContactedWhenAnEarlierSourceSucceeds) {
    FakeServer server(standard_handler());
    EnvGuard env(kOverrideEnv, server.base());
    resolve(kDoi, 0, 0, no_retry_log());
    EXPECT_EQ(server.count_target_prefix("/works/doi:"), 0u);
}
TEST(Resolve, EveryDoiSourceFailingListsAllThreeRequests) {
    FakeServer server([](const Request&) { return Reply(404, ""); });
    EnvGuard env(kOverrideEnv, server.base());
    try {
        resolve(kDoi, 0, 0, no_retry_log());
        FAIL();
    } catch (const FetchError& e) {
        const std::string msg = e.what();
        EXPECT_NE(msg.find("/10.1038/nphys1170"), std::string::npos) << msg;
        EXPECT_NE(msg.find("/works/10.1038/nphys1170"), std::string::npos) << msg;
        EXPECT_NE(msg.find("/works/doi:10.1038/nphys1170"), std::string::npos) << msg;
        EXPECT_NE(msg.find("HTTP 404 Not Found"), std::string::npos) << msg;
    }
}
TEST(Resolve, EveryIsbnSourceFailingListsAllThreeRequests) {
    FakeServer server([](const Request&) { return Reply(404, ""); });
    EnvGuard env(kOverrideEnv, server.base());
    try {
        resolve(kIsbn, 0, 0, no_retry_log());
        FAIL();
    } catch (const FetchError& e) {
        const std::string msg = e.what();
        EXPECT_NE(msg.find("/api/books"), std::string::npos) << msg;
        EXPECT_NE(msg.find("/books/v1/volumes"), std::string::npos) << msg;
        EXPECT_NE(msg.find("/works?filter=isbn:"), std::string::npos) << msg;
    }
}
TEST(Resolve, LabelMentionsRetriesThatWereNeeded) {
    std::atomic<int> calls{0};
    FakeServer server([&](const Request& r) -> Reply {
        if (r.target.starts_with("/api/books") && ++calls == 1) return Reply(429, "");
        return standard_handler()(r);
    });
    EnvGuard env(kOverrideEnv, server.base());
    const auto [rec, label] = resolve(kIsbn, 3, 0, no_retry_log());
    EXPECT_NE(label.find("(succeeded on retry attempt 1 of 3)"), std::string::npos) << label;
}
TEST(Resolve, AllSourcesFailingListsEveryFailure) {
    FakeServer server([](const Request& r) -> Reply {
        if (r.target.starts_with("/api/books")) return Reply(429, "");
        return Reply(200, "{}");
    });
    EnvGuard env(kOverrideEnv, server.base());
    try {
        resolve(kIsbn, 1, 0, no_retry_log());
        FAIL();
    } catch (const FetchError& e) {
        const std::string msg = e.what();
        EXPECT_NE(msg.find("HTTP 429 Too Many Requests (after 1 retry)"), std::string::npos) << msg;
        EXPECT_NE(msg.find("; GET "), std::string::npos) << msg;
        EXPECT_NE(msg.find("no record found"), std::string::npos) << msg;
    }
}
TEST(Resolve, PluralRetriesWording) {
    FakeServer server([](const Request&) { return Reply(429, ""); });
    EnvGuard env(kOverrideEnv, server.base());
    try {
        resolve(kIsbn, 2, 0, no_retry_log());
        FAIL();
    } catch (const FetchError& e) {
        EXPECT_NE(std::string(e.what()).find("(after 2 retries)"), std::string::npos) << e.what();
    }
}
