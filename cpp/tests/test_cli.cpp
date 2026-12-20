// Unit tests for the command line layer: option parsing, file handling, run(), clipboard and error guards.
#include "fake_server.hpp"
#include "isbn2bibtex.hpp"

#include <gtest/gtest.h>

#include <signal.h>
#include <sys/stat.h>
#include <unistd.h>

#include <atomic>
#include <fstream>
#include <iostream>

using namespace i2b;
using namespace testutil;
using namespace std::string_literals;
using testing::internal::CaptureStderr;
using testing::internal::CaptureStdout;
using testing::internal::GetCapturedStderr;
using testing::internal::GetCapturedStdout;

// ---- parse_args --------------------------------------------------------------------------
TEST(ParseArgs, EmptyCommandLine) {
    const Options o = parse_args({});
    EXPECT_FALSE(o.code || o.input_file || o.bib_file || o.log_file || o.retry || o.delay || o.help || o.version);
}
TEST(ParseArgs, PositionalCodeAndAllOptions) {
    const Options o = parse_args({"978-0-13-110362-7", "--save-to-file", "r.bib", "--log", "l.log", "--retry", "3", "--delay", "0.25"});
    EXPECT_EQ(*o.code, "978-0-13-110362-7");
    EXPECT_EQ(*o.bib_file, "r.bib");
    EXPECT_EQ(*o.log_file, "l.log");
    EXPECT_EQ(*o.retry, 3);
    EXPECT_DOUBLE_EQ(*o.delay, 0.25);
}
TEST(ParseArgs, OptionsMayPrecedeThePositionalAndUseEqualsSyntax) {
    const Options o = parse_args({"--read-from-file=codes.txt", "--retry=2", "--delay=1e-1", "--log=x.log"});
    EXPECT_EQ(*o.input_file, "codes.txt");
    EXPECT_EQ(*o.retry, 2);
    EXPECT_DOUBLE_EQ(*o.delay, 0.1);
    EXPECT_EQ(*o.log_file, "x.log");
}
TEST(ParseArgs, EqualsSignInsideTheValueIsKept) {
    const Options o = parse_args({"--save-to-file=a=b.bib"});
    EXPECT_EQ(*o.bib_file, "a=b.bib");   // only the first '=' splits
}
TEST(ParseArgs, HelpAndVersionFlags) {
    EXPECT_TRUE(parse_args({"--help"}).help);
    EXPECT_TRUE(parse_args({"--version"}).version);
}
TEST(ParseArgs, FlagsDoNotAcceptAValue) {
    // Defect fixed: "--help=whatever" used to be accepted silently.
    EXPECT_THROW(parse_args({"--help=1"}), UsageError);
    EXPECT_THROW(parse_args({"--version="}), UsageError);
}
TEST(ParseArgs, SingleDashIsAPositionalButOtherDashOptionsAreRejected) {
    EXPECT_EQ(*parse_args({"-"}).code, "-");
    EXPECT_THROW(parse_args({"-h"}), UsageError);
    EXPECT_THROW(parse_args({"-5"}), UsageError);
    EXPECT_THROW(parse_args({"--bogus"}), UsageError);
    EXPECT_THROW(parse_args({"--bogus=1"}), UsageError);
    EXPECT_THROW(parse_args({"--"}), UsageError);
}
TEST(ParseArgs, EmptyStringPositionalIsAcceptedHereAndRejectedLaterAsAnEmptyCode) {
    EXPECT_EQ(*parse_args({""}).code, "");
}
TEST(ParseArgs, TwoPositionalsAreRejected) { EXPECT_THROW(parse_args({"a", "b"}), UsageError); }
TEST(ParseArgs, OptionRequiresAValue) {
    for (const char* opt : {"--read-from-file", "--save-to-file", "--log", "--retry", "--delay"})
        EXPECT_THROW(parse_args({opt}), UsageError) << opt;   // edge: args[++i] past the end must be checked
}
TEST(ParseArgs, OptionValueMayLookLikeAnOption) {
    EXPECT_EQ(*parse_args({"--log", "--help"}).log_file, "--help");   // taken verbatim as the value
}
TEST(ParseArgs, RepeatedOptionsAreRejected) {
    EXPECT_THROW(parse_args({"--log", "a", "--log", "b"}), UsageError);
    EXPECT_THROW(parse_args({"--save-to-file", "a", "--save-to-file=b"}), UsageError);
    EXPECT_THROW(parse_args({"--read-from-file", "a", "--read-from-file", "b"}), UsageError);
}
TEST(ParseArgs, RetryValidation) {
    EXPECT_EQ(*parse_args({"--retry", "0"}).retry, 0);
    EXPECT_EQ(*parse_args({"--retry", "9223372036854775807"}).retry, 9223372036854775807L);
    for (const char* bad : {"", "-1", "1.5", "abc", "1x", " 1", "+1", "9223372036854775808", "99999999999999999999999"})
        EXPECT_THROW(parse_args({"--retry", bad}), UsageError) << "[" << bad << "]";   // from_chars overflow is reported, not UB
}
TEST(ParseArgs, DelayValidation) {
    EXPECT_DOUBLE_EQ(*parse_args({"--delay", "0"}).delay, 0.0);
    EXPECT_DOUBLE_EQ(*parse_args({"--delay", "86400"}).delay, 86400.0);
    EXPECT_DOUBLE_EQ(*parse_args({"--delay", ".5"}).delay, 0.5);
    for (const char* bad : {"", "-0.1", "abc", "1s", "nan", "inf", "-inf", "1e999", "1e308", "86400.001", " "})
        EXPECT_THROW(parse_args({"--delay", bad}), UsageError) << "[" << bad << "]";
}
TEST(ParseArgs, ErrorMessagesNameTheOffendingOption) {
    try {
        parse_args({"--retry", "x"});
        FAIL();
    } catch (const UsageError& e) {
        EXPECT_STREQ(e.what(), "--retry must be an integer >= 0");
    }
    try {
        parse_args({"--log"});
        FAIL();
    } catch (const UsageError& e) {
        EXPECT_STREQ(e.what(), "--log requires a value");
    }
    try {
        parse_args({"--wat"});
        FAIL();
    } catch (const UsageError& e) {
        EXPECT_STREQ(e.what(), "unknown option '--wat' (try --help)");
    }
}

// ---- read_code_file -----------------------------------------------------------------------------
TEST(ReadCodeFile, SkipsBlankLinesAndCommentsAndTrims) {
    TempDir dir;
    dir.write("c.txt", "# header\n\n  978-0-13-110362-7  # trailing\n\t\n#only\r\ndoi:10.1/x\r\n");
    EXPECT_EQ((std::vector<std::string>{"978-0-13-110362-7", "doi:10.1/x"}), read_code_file(dir.file("c.txt")));
}
TEST(ReadCodeFile, RemovesUtf8BomOnlyOnTheFirstLine) {
    TempDir dir;
    dir.write("c.txt", "\xEF\xBB\xBF" "a\n\xEF\xBB\xBF" "b\n");
    const auto codes = read_code_file(dir.file("c.txt"));
    ASSERT_EQ(codes.size(), 2u);
    EXPECT_EQ(codes[0], "a");
    EXPECT_EQ(codes[1], "\xEF\xBB\xBF" "b");
}
TEST(ReadCodeFile, BomFollowedByCommentOrNothing) {
    TempDir dir;
    dir.write("c.txt", "\xEF\xBB\xBF# comment\n");
    EXPECT_TRUE(read_code_file(dir.file("c.txt")).empty());
    dir.write("d.txt", "\xEF\xBB\xBF");
    EXPECT_TRUE(read_code_file(dir.file("d.txt")).empty());
}
TEST(ReadCodeFile, LastLineWithoutNewlineAndEmptyFile) {
    TempDir dir;
    dir.write("c.txt", "a\nb");
    EXPECT_EQ((std::vector<std::string>{"a", "b"}), read_code_file(dir.file("c.txt")));
    dir.write("e.txt", "");
    EXPECT_TRUE(read_code_file(dir.file("e.txt")).empty());
}
TEST(ReadCodeFile, MissingFileAndDirectory) {
    TempDir dir;
    EXPECT_THROW(read_code_file(dir.file("missing.txt")), UsageError);
    // Opening a directory succeeds for ifstream on Linux but reading fails: must yield no codes, not hang.
    std::filesystem::create_directory(dir.file("d"));
    EXPECT_TRUE(read_code_file(dir.file("d")).empty());
}
TEST(ReadCodeFile, BinaryAndVeryLongLinesAreHandled) {
    TempDir dir;
    dir.write("c.txt", "a\0b\n"s + std::string(5'000'000, 'x') + "\n");
    const auto codes = read_code_file(dir.file("c.txt"));
    ASSERT_EQ(codes.size(), 2u);
    EXPECT_EQ(codes[0], "a\0b"s);
    EXPECT_EQ(codes[1].size(), 5'000'000u);
}
TEST(ReadCodeFile, TextAfterHashInsideACodeIsDropped) {
    TempDir dir;
    dir.write("c.txt", "doi:10.1000/a#frag\n");
    EXPECT_EQ(read_code_file(dir.file("c.txt")).at(0), "doi:10.1000/a");   // documented: text after '#' is ignored
}

// ---- ensure_extension / same_file --------------------------------------------------------------------------
TEST(EnsureExtension, KeepsNamesThatAlreadyHaveTheExtensionSilently) {
    CaptureStderr();
    EXPECT_EQ(ensure_extension("refs.bib", ".bib", "BibTeX file"), "refs.bib");
    EXPECT_EQ(ensure_extension("REFS.BIB", ".bib", "BibTeX file"), "REFS.BIB");
    EXPECT_EQ(GetCapturedStderr(), "");
}
TEST(EnsureExtension, AppendsExtensionAndWarns) {
    CaptureStderr();
    EXPECT_EQ(ensure_extension("refs", ".bib", "BibTeX file"), "refs.bib");
    EXPECT_EQ(GetCapturedStderr(), "WARNING: BibTeX file 'refs' does not have extension '.bib'; using 'refs.bib' instead\n");
}
TEST(EnsureExtension, EmptyNameAndNameEndingWithTheExtensionTextButNoDot) {
    CaptureStderr();
    EXPECT_EQ(ensure_extension("", ".log", "log file"), ".log");
    EXPECT_EQ(ensure_extension("bib", ".bib", "x"), "bib.bib");
    GetCapturedStderr();
}
TEST(SameFile, SamePathInDifferentSpellings) {
    TempDir dir;
    dir.write("a.txt", "x");
    EXPECT_TRUE(same_file("a.txt", "./a.txt"));
    EXPECT_TRUE(same_file(dir.file("a.txt"), "a.txt"));
    EXPECT_TRUE(same_file("sub/../a.txt", "a.txt"));
}
TEST(SameFile, DifferentFilesAndNonExistentPaths) {
    TempDir dir;
    dir.write("a.txt", "x");
    dir.write("b.txt", "y");
    EXPECT_FALSE(same_file("a.txt", "b.txt"));
    EXPECT_TRUE(same_file("new.txt", "./new.txt"));     // neither exists: weakly_canonical still works
    EXPECT_FALSE(same_file("new1.txt", "new2.txt"));
}
TEST(SameFile, SymlinksAreResolved) {
    TempDir dir;
    dir.write("a.txt", "x");
    std::filesystem::create_symlink("a.txt", dir.file("link.txt"));
    EXPECT_TRUE(same_file("a.txt", "link.txt"));
}
TEST(SameFile, PathThroughARegularFileDoesNotThrow) {
    // A path component that is a regular file ("file/sub") must not make the comparison throw.
    TempDir dir;
    dir.write("file", "x");
    EXPECT_TRUE(same_file("file/sub", "file/./sub"));
    EXPECT_FALSE(same_file("file/sub", "file/other"));
}
TEST(SameFile, SymlinkLoopFallsBackToALexicalComparison) {
    // weakly_canonical() fails with ELOOP for a self-referencing symlink; the function must neither throw
    // nor hang, and compares the normalised absolute paths instead.
    TempDir dir;
    std::filesystem::create_symlink("loop", dir.file("loop"));
    EXPECT_TRUE(same_file("loop", "./loop"));
    EXPECT_FALSE(same_file("loop", "other"));
}
TEST(SameFile, DoesNotThrowWhenTheWorkingDirectoryWasDeleted) {
    // Crash guard: std::filesystem::absolute(path) throws when getcwd() fails. This used to end in main()'s
    // catch-all ("unexpected error") instead of a normal result. The directory is removed under our feet.
    TempDir dir;
    const auto sub = dir.path() / "gone";
    std::filesystem::create_directory(sub);
    std::filesystem::current_path(sub);
    std::filesystem::remove(sub);
    bool same = false;
    EXPECT_NO_THROW(same = same_file("a.txt", "a.txt"));
    EXPECT_TRUE(same);
    EXPECT_NO_THROW(same = same_file("a.txt", "b.txt"));
    EXPECT_FALSE(same);
    std::filesystem::current_path(dir.path());
}

// ---- Reporter ----------------------------------------------------------------------------------------------------
TEST(Reporter, WritesToLogAndTheRightStream) {
    TempDir dir;
    CaptureStdout();
    CaptureStderr();
    {
        Reporter rep(dir.file("r.log"));
        rep.line("to stdout");
        rep.line("to stderr", true);
    }
    EXPECT_EQ(GetCapturedStdout(), "to stdout\n");
    EXPECT_EQ(GetCapturedStderr(), "to stderr\n");
    EXPECT_EQ(dir.read("r.log"), "to stdout\nto stderr\n");
}
TEST(Reporter, AppendsToAnExistingLog) {
    TempDir dir;
    dir.write("r.log", "old\n");
    CaptureStdout();
    {
        Reporter rep(dir.file("r.log"));
        rep.line("new");
    }
    GetCapturedStdout();
    EXPECT_EQ(dir.read("r.log"), "old\nnew\n");
}
TEST(Reporter, UnopenableLogIsAUsageError) {
    TempDir dir;
    EXPECT_THROW(Reporter(dir.file("no/such/dir/x.log")), UsageError);
    EXPECT_THROW(Reporter(dir.path().string()), UsageError);   // a directory
}

// ---- args_from_argv / guarded_run --------------------------------------------------------------------------------
TEST(ArgsFromArgv, SkipsTheProgramName) {
    char a0[] = "prog", a1[] = "x", a2[] = "--y";
    char* argv[] = {a0, a1, a2, nullptr};
    EXPECT_EQ((std::vector<std::string>{"x", "--y"}), args_from_argv(3, argv));
}
TEST(ArgsFromArgv, NoArgumentsAtAll) {
    char a0[] = "prog";
    char* argv[] = {a0, nullptr};
    EXPECT_TRUE(args_from_argv(1, argv).empty());
    // UB guard: execve() may legally start a program with argc == 0. std::vector(argv + 1, argv + 0)
    // would then be an invalid iterator range (undefined behaviour, typically a huge allocation / crash).
    char* empty[] = {nullptr};
    EXPECT_TRUE(args_from_argv(0, empty).empty());
    EXPECT_TRUE(args_from_argv(-1, empty).empty());
    EXPECT_TRUE(args_from_argv(5, nullptr).empty());
}
TEST(GuardedRun, ReturnsTheRunnersStatusAndPassesTheArguments) {
    std::vector<std::string> seen;
    const int rc = guarded_run({"a", "b"}, [&](const std::vector<std::string>& v) { seen = v; return 7; });
    EXPECT_EQ(rc, 7);
    EXPECT_EQ((std::vector<std::string>{"a", "b"}), seen);
}
TEST(GuardedRun, UsageErrorBecomesExitCode2) {
    CaptureStderr();
    EXPECT_EQ(guarded_run({}, [](const auto&) -> int { throw UsageError("bad"); }), kExitUsage);
    EXPECT_EQ(GetCapturedStderr(), "isbn2bibtex: error: bad\n");
}
TEST(GuardedRun, OtherStdExceptionsBecomeExitCode1) {
    CaptureStderr();
    EXPECT_EQ(guarded_run({}, [](const auto&) -> int { throw std::runtime_error("boom"); }), kExitSomeFailed);
    EXPECT_EQ(GetCapturedStderr(), "isbn2bibtex: unexpected error: boom\n");
    CaptureStderr();
    EXPECT_EQ(guarded_run({}, [](const auto&) -> int { throw std::bad_alloc(); }), kExitSomeFailed);
    GetCapturedStderr();
}
TEST(GuardedRun, NonStdExceptionsAreCaughtToo) {
    // Crash guard: `throw 42;` used to escape main() and call std::terminate (SIGABRT).
    CaptureStderr();
    EXPECT_EQ(guarded_run({}, [](const auto&) -> int { throw 42; }), kExitSomeFailed);
    EXPECT_EQ(GetCapturedStderr(), "isbn2bibtex: unexpected error: unknown exception\n");
}

// ---- clipboard --------------------------------------------------------------------------------------------------------
namespace {
// Creates an executable shell script `name` in <dir>/bin.
void make_tool(const TempDir& dir, const std::string& name, const std::string& body) {
    std::filesystem::create_directories(dir.path() / "bin");
    const auto path = dir.path() / "bin" / name;
    std::ofstream(path) << "#!/bin/sh\n" << body << "\n";
    ::chmod(path.c_str(), 0755);
}
}  // namespace

TEST(Clipboard, UsesXclipWhenNotOnWayland) {
    TempDir dir;
    make_tool(dir, "xclip", "/bin/cat > \"$CLIP_OUT\"");
    make_tool(dir, "wl-copy", "echo wrong > \"$CLIP_OUT\"");
    EnvGuard path("PATH", (dir.path() / "bin").string()), out("CLIP_OUT", dir.file("clip.txt")),
        wl("WAYLAND_DISPLAY", std::nullopt);
    EXPECT_TRUE(copy_to_clipboard("hello\nworld\n"));
    EXPECT_EQ(dir.read("clip.txt"), "hello\nworld\n");
}
TEST(Clipboard, PrefersWlCopyOnWayland) {
    TempDir dir;
    make_tool(dir, "xclip", "echo wrong > \"$CLIP_OUT\"");
    make_tool(dir, "wl-copy", "/bin/cat > \"$CLIP_OUT\"");
    EnvGuard path("PATH", (dir.path() / "bin").string()), out("CLIP_OUT", dir.file("clip.txt")),
        wl("WAYLAND_DISPLAY", "wayland-0");
    EXPECT_TRUE(copy_to_clipboard("x"));
    EXPECT_EQ(dir.read("clip.txt"), "x");
}
TEST(Clipboard, FallsBackThroughTheListWhenToolsFail) {
    TempDir dir;
    make_tool(dir, "xclip", "exit 1");
    make_tool(dir, "xsel", "/bin/cat > \"$CLIP_OUT\"");
    EnvGuard path("PATH", (dir.path() / "bin").string()), out("CLIP_OUT", dir.file("clip.txt")),
        wl("WAYLAND_DISPLAY", std::nullopt);
    EXPECT_TRUE(copy_to_clipboard("via xsel"));
    EXPECT_EQ(dir.read("clip.txt"), "via xsel");
}
TEST(Clipboard, LastResortOnX11IsWlCopy) {
    TempDir dir;
    make_tool(dir, "wl-copy", "/bin/cat > \"$CLIP_OUT\"");
    EnvGuard path("PATH", (dir.path() / "bin").string()), out("CLIP_OUT", dir.file("clip.txt")),
        wl("WAYLAND_DISPLAY", std::nullopt);
    EXPECT_TRUE(copy_to_clipboard("via wl"));
    EXPECT_EQ(dir.read("clip.txt"), "via wl");
}
TEST(Clipboard, NoToolInstalledReturnsFalse) {
    TempDir dir;
    std::filesystem::create_directory(dir.path() / "empty");
    EnvGuard path("PATH", (dir.path() / "empty").string()), wl("WAYLAND_DISPLAY", std::nullopt);
    EXPECT_FALSE(copy_to_clipboard("x"));
}
TEST(Clipboard, ToolThatExitsWithoutReadingDoesNotKillUsWithSigpipe) {
    // Crash guard: writing a large buffer to a pipe whose reader already exited raises SIGPIPE, which
    // terminates the process by default. copy_to_clipboard() must ignore the signal.
    TempDir dir;
    make_tool(dir, "xclip", "exit 0");
    EnvGuard path("PATH", (dir.path() / "bin").string()), wl("WAYLAND_DISPLAY", std::nullopt);
    ::signal(SIGPIPE, SIG_DFL);   // undo any earlier SIG_IGN so that this test is meaningful
    const std::string big(8 * 1024 * 1024, 'x');
    (void)copy_to_clipboard(big);   // reaching the next line proves the process survived
    SUCCEED();
}
TEST(Clipboard, PipeToReportsExitStatus) {
    EXPECT_TRUE(pipe_to("/bin/cat >/dev/null", "data"));
    EXPECT_FALSE(pipe_to("exit 3", "data"));
    EXPECT_TRUE(pipe_to("/bin/cat >/dev/null", ""));
}
TEST(Clipboard, TextWithNulAndNonAsciiBytesIsPassedThroughUnchanged) {
    TempDir dir;
    make_tool(dir, "xclip", "/bin/cat > \"$CLIP_OUT\"");
    EnvGuard path("PATH", (dir.path() / "bin").string()), out("CLIP_OUT", dir.file("clip.txt")),
        wl("WAYLAND_DISPLAY", std::nullopt);
    const std::string text = "caf\xC3\xA9\0z"s;
    EXPECT_TRUE(copy_to_clipboard(text));
    EXPECT_EQ(dir.read("clip.txt"), text);
}

// ---- run() ----------------------------------------------------------------------------------------------------------------
namespace {

// A temp working directory, a fake API server, a fake clipboard tool and a clean environment.
struct RunFixture : testing::Test {
    TempDir dir;
    FakeServer server{standard_handler()};
    EnvGuard override_env{kOverrideEnv, server.base()};
    EnvGuard wayland{"WAYLAND_DISPLAY", std::nullopt};
    EnvGuard clip_out{"CLIP_OUT", dir.file("clip.txt")};
    EnvGuard path_env{"PATH", (dir.path() / "bin").string()};

    RunFixture() { make_tool(dir, "xclip", "/bin/cat > \"$CLIP_OUT\""); }

    static constexpr int kUsage = -2;   // run() threw UsageError
    struct Result { int rc; std::string out, err; };
    Result go(const std::vector<std::string>& args) {
        CaptureStdout();
        CaptureStderr();
        int rc = -1;
        try {
            rc = run(args);
        } catch (const UsageError& e) {
            rc = kUsage;
            std::cerr << "USAGE: " << e.what();
        }
        return {rc, GetCapturedStdout(), GetCapturedStderr()};
    }
};

}  // namespace

TEST_F(RunFixture, HelpPrintsTheTextWithTheVersionSubstituted) {
    const auto r = go({"--help"});
    EXPECT_EQ(r.rc, kExitOk);
    EXPECT_NE(r.out.find("isbn2bibtex 3.1.0 - generate BibTeX"), std::string::npos);
    EXPECT_EQ(r.out.find("@VERSION@"), std::string::npos);
    EXPECT_NE(r.out.find("EXIT STATUS"), std::string::npos);
    EXPECT_EQ(server.requests().size(), 0u);   // help never touches the network
}
TEST_F(RunFixture, VersionPrintsNameAndVersion) {
    const auto r = go({"--version"});
    EXPECT_EQ(r.rc, kExitOk);
    EXPECT_EQ(r.out, "isbn2bibtex 3.1.0\n");
}
TEST_F(RunFixture, HelpWinsOverVersionAndOverMissingArguments) {
    const auto r = go({"--version", "--help"});
    EXPECT_EQ(r.rc, kExitOk);
    EXPECT_NE(r.out.find("USAGE"), std::string::npos);
}
TEST_F(RunFixture, MissingCodeOrBothSourcesIsAUsageError) {
    EXPECT_EQ(go({}).rc, kUsage);
    EXPECT_EQ(go({"--log", "x.log"}).rc, kUsage);
    EXPECT_EQ(go({"978-0-13-110362-7", "--read-from-file", "c.txt"}).rc, kUsage);
}
TEST_F(RunFixture, DelayWithoutRetryWarnsButContinues) {
    const auto r = go({"978-0-13-110362-7", "--delay", "3"});
    EXPECT_EQ(r.rc, kExitOk);
    EXPECT_NE(r.err.find("WARNING: --delay is ignored because --retry was not provided"), std::string::npos);
}
TEST_F(RunFixture, SuccessfulIsbnWritesLogBibFileAndClipboard) {
    const auto r = go({"978-0-13-110362-7", "--save-to-file", "refs.bib"});
    EXPECT_EQ(r.rc, kExitOk);
    EXPECT_NE(r.out.find("9780131103627: BibTeX generated with request: GET http://127.0.0.1:"), std::string::npos);
    EXPECT_NE(r.out.find("1 BibTeX entry copied to the clipboard"), std::string::npos);
    const std::string bib = dir.read("refs.bib");
    EXPECT_EQ(bib.rfind("@book{kernighan1988programming,\n", 0), 0u) << bib;   // "The" and "C" are skipped in the key
    EXPECT_NE(bib.find("author    = {Brian W. Kernighan and Dennis M. Ritchie}"), std::string::npos);
    EXPECT_TRUE(bib.ends_with("}\n\n")) << "entry followed by a blank line";
    EXPECT_EQ(dir.read("clip.txt"), bib.substr(0, bib.size() - 1));   // clipboard = entry + one newline
    EXPECT_NE(dir.read("isbn2bibtex.log").find("BibTeX generated with request"), std::string::npos);
}
TEST_F(RunFixture, Isbn10InputIsConvertedBeforeLookup) {
    const auto r = go({"0-13-110362-8"});
    EXPECT_EQ(r.rc, kExitOk);
    EXPECT_NE(r.out.find("9780131103627:"), std::string::npos);
    EXPECT_EQ(server.count_target_prefix("/api/books?bibkeys=ISBN:9780131103627"), 1u);
}
TEST_F(RunFixture, DoiIsResolvedThroughDoiOrgBibtexContentNegotiation) {
    const auto r = go({"doi:10.1038/nphys1170"});
    EXPECT_EQ(r.rc, kExitOk);
    EXPECT_EQ(dir.read("clip.txt"), std::string(kBibtexNaturePretty) + "\n");   // the entry served by doi.org, pretty-printed
    EXPECT_NE(r.out.find("10.1038/nphys1170: BibTeX generated with request: GET http://127.0.0.1:"), std::string::npos) << r.out;
    EXPECT_NE(r.out.find("/10.1038/nphys1170 [Accept: application/x-bibtex]"), std::string::npos) << r.out;
    EXPECT_NE(r.out.find("1 BibTeX entry copied to the clipboard"), std::string::npos);
}
TEST_F(RunFixture, DoiIsRenderedFromCslJsonWhenDoiOrgDoesNotServeBibtex) {
    FakeServer no_bibtex([](const Request& r) -> Reply {
        if (r.accept == "application/x-bibtex") return Reply(406, "");
        return standard_handler()(r);
    });
    EnvGuard local(kOverrideEnv, no_bibtex.base());
    const auto r = go({"doi:10.1038/nphys1170"});
    EXPECT_EQ(r.rc, kExitOk);
    const std::string clip = dir.read("clip.txt");
    EXPECT_NE(clip.find("@article{smith2009quantum,"), std::string::npos) << clip;
    EXPECT_NE(clip.find("title     = {Quantum \\& entanglement}"), std::string::npos);
    EXPECT_NE(clip.find("pages     = {190--196}"), std::string::npos);
    EXPECT_NE(clip.find("author    = {Smith, Jane and {The Consortium}}"), std::string::npos);
}
TEST_F(RunFixture, BibFileIsAppendedToNotTruncated) {
    dir.write("refs.bib", "% existing\n");
    go({"978-0-13-110362-7", "--save-to-file", "refs.bib"});
    go({"978-0-13-110362-7", "--save-to-file", "refs.bib"});
    const std::string bib = dir.read("refs.bib");
    EXPECT_EQ(bib.rfind("% existing\n@book{", 0), 0u);
    EXPECT_NE(bib.find("@book{", bib.find("@book{") + 1), std::string::npos);   // second entry present
}
TEST_F(RunFixture, MissingExtensionsAreAddedWithWarnings) {
    const auto r = go({"978-0-13-110362-7", "--save-to-file", "refs", "--log", "run"});
    EXPECT_EQ(r.rc, kExitOk);
    EXPECT_TRUE(dir.exists("refs.bib"));
    EXPECT_TRUE(dir.exists("run.log"));
    EXPECT_NE(r.err.find("BibTeX file 'refs' does not have extension '.bib'"), std::string::npos);
    EXPECT_NE(r.err.find("log file 'run' does not have extension '.log'"), std::string::npos);
}
TEST_F(RunFixture, InvalidCodeFailsWithExitCode1AndNoNetworkTraffic) {
    const auto r = go({"978-0-13-110362-9"});
    EXPECT_EQ(r.rc, kExitSomeFailed);
    EXPECT_NE(r.err.find("978-0-13-110362-9: FAILED: invalid ISBN-13 check digit '9' (expected '7')"), std::string::npos);
    EXPECT_EQ(server.count_target_prefix("/api"), 0u);
    EXPECT_FALSE(dir.exists("clip.txt"));   // nothing to copy
}
TEST_F(RunFixture, EmptyCodeArgumentFailsCleanly) {
    const auto r = go({""});
    EXPECT_EQ(r.rc, kExitSomeFailed);
    EXPECT_NE(r.err.find(": FAILED: empty ISBN/DOI"), std::string::npos);
}
TEST_F(RunFixture, NotFoundEverywhereFailsWithTheReasonsLogged) {
    FakeServer none([](const Request& r) -> Reply { return r.method == "HEAD" ? Reply() : Reply(404, "{}"); });
    EnvGuard o(kOverrideEnv, none.base());
    const auto r = go({"978-0-13-110362-7"});
    EXPECT_EQ(r.rc, kExitSomeFailed);
    EXPECT_NE(r.err.find("HTTP 404 Not Found"), std::string::npos);
    EXPECT_NE(dir.read("isbn2bibtex.log").find("FAILED"), std::string::npos);
}
TEST_F(RunFixture, BatchFileMixesSuccessesAndFailuresAndDeduplicatesCiteKeys) {
    dir.write("codes.txt",
              "\xEF\xBB\xBF# my references\n"
              "978-0-13-110362-7\n"
              "0-13-110362-8   # same book again as ISBN-10\n"
              "\n"
              "bogus\n"
              "doi:10.1038/nphys1170\n");
    const auto r = go({"--read-from-file", "codes.txt"});
    EXPECT_EQ(r.rc, kExitSomeFailed);   // one code failed
    const std::string clip = dir.read("clip.txt");
    EXPECT_NE(clip.find("@book{kernighan1988programming,"), std::string::npos) << clip;
    EXPECT_NE(clip.find("@book{kernighan1988programming2,"), std::string::npos) << clip;   // duplicate key gets a suffix
    EXPECT_NE(clip.find("@article{Smith_2009,"), std::string::npos);   // the DOI entry comes straight from doi.org
    EXPECT_NE(r.out.find("3 BibTeX entries copied to the clipboard"), std::string::npos);
    EXPECT_TRUE(dir.exists("codes.log"));    // default log name follows the input file
    EXPECT_FALSE(dir.exists("isbn2bibtex.log"));
    EXPECT_NE(dir.read("codes.log").find("bogus: FAILED"), std::string::npos);
}
TEST_F(RunFixture, DefaultLogForInputFileInAnotherDirectoryUsesOnlyTheStemInTheWorkingDirectory) {
    std::filesystem::create_directory(dir.path() / "sub");
    dir.write("sub/list.v2.txt", "978-0-13-110362-7\n");
    EXPECT_EQ(go({"--read-from-file", "sub/list.v2.txt"}).rc, kExitOk);
    EXPECT_TRUE(dir.exists("list.v2.log"));
}
TEST_F(RunFixture, InputPathWithoutStemFallsBackToTheProgramLogNameAndFailsCleanly) {
    // Edge: path "d/" has an empty stem (-> default log name "isbn2bibtex.log"). Opening a directory as an
    // input file "succeeds" but yields no codes, which is reported as a usage error.
    std::filesystem::create_directory(dir.path() / "d");
    const auto r = go({"--read-from-file", "d/"});
    EXPECT_EQ(r.rc, kUsage);
    EXPECT_NE(r.err.find("no ISBN/DOI codes found"), std::string::npos);
}
TEST_F(RunFixture, EmptyOrCommentOnlyInputFileIsAUsageErrorWithoutSideEffects) {
    dir.write("c.txt", "# nothing\n\n");
    const auto r = go({"--read-from-file", "c.txt"});
    EXPECT_EQ(r.rc, kUsage);
    EXPECT_NE(r.err.find("no ISBN/DOI codes found in 'c.txt'"), std::string::npos);
    EXPECT_FALSE(dir.exists("c.log"));
}
TEST_F(RunFixture, UnreadableInputFileIsAUsageError) {
    const auto r = go({"--read-from-file", "missing.txt"});
    EXPECT_EQ(r.rc, kUsage);
    EXPECT_NE(r.err.find("cannot read 'missing.txt'"), std::string::npos);
}
TEST_F(RunFixture, LogAndInputMustBeDifferentFiles) {
    dir.write("same.log", "978-0-13-110362-7\n");
    const auto r = go({"--read-from-file", "same.log", "--log", "same.log"});
    EXPECT_EQ(r.rc, kUsage);
    EXPECT_NE(r.err.find("the log file and the input file must be different files"), std::string::npos);
}
TEST_F(RunFixture, BibAndInputMustBeDifferentFiles) {
    dir.write("same.bib", "978-0-13-110362-7\n");
    const auto r = go({"--read-from-file", "same.bib", "--save-to-file", "./same.bib"});
    EXPECT_EQ(r.rc, kUsage);
    EXPECT_NE(r.err.find("the .bib file and the input file must be different files"), std::string::npos);
    EXPECT_EQ(dir.read("same.bib"), "978-0-13-110362-7\n");   // input file untouched
}
TEST_F(RunFixture, LogAndBibPointingToTheSameFileThroughASymlinkAreRejected) {
    dir.write("shared.bib", "");
    std::filesystem::create_symlink("shared.bib", dir.file("alias.log"));
    const auto r = go({"978-0-13-110362-7", "--log", "alias.log", "--save-to-file", "shared.bib"});
    EXPECT_EQ(r.rc, kUsage);
    EXPECT_NE(r.err.find("the log file and the .bib file must be different files"), std::string::npos);
}
TEST_F(RunFixture, UnwritableLogOrBibIsAUsageErrorBeforeAnyNetworkTraffic) {
    EXPECT_EQ(go({"978-0-13-110362-7", "--log", "no/dir/x.log"}).rc, kUsage);
    const auto r = go({"978-0-13-110362-7", "--save-to-file", "no/dir/x.bib"});
    EXPECT_EQ(r.rc, kUsage);
    EXPECT_NE(r.err.find("cannot open output file 'no/dir/x.bib'"), std::string::npos);
    EXPECT_EQ(server.requests().size(), 0u);
}
TEST_F(RunFixture, NoInternetReturnsExitCode3AndLogsTheError) {
    EnvGuard o(kOverrideEnv, "http://127.0.0.1:1");
    const auto r = go({"978-0-13-110362-7"});
    EXPECT_EQ(r.rc, kExitNoInternet);
    EXPECT_NE(r.err.find("ERROR: no internet connection available"), std::string::npos);
    EXPECT_NE(dir.read("isbn2bibtex.log").find("no internet connection"), std::string::npos);
}
TEST_F(RunFixture, RetryIsLoggedAndSucceeds) {
    std::atomic<int> n{0};
    FakeServer flaky([&](const Request& r) -> Reply {
        if (r.target.starts_with("/api/books") && ++n == 1) return Reply(429, "");
        return standard_handler()(r);
    });
    EnvGuard o(kOverrideEnv, flaky.base());
    const auto r = go({"978-0-13-110362-7", "--retry", "2", "--delay", "0"});
    EXPECT_EQ(r.rc, kExitOk);
    EXPECT_NE(r.out.find("9780131103627: retry attempt 1 of 2 after HTTP 429 Too Many Requests, waiting 0s: GET "),
              std::string::npos) << r.out;
    EXPECT_NE(r.out.find("(succeeded on retry attempt 1 of 2)"), std::string::npos);
}
TEST_F(RunFixture, HugeRetryValueIsClampedAndHugeDelayIsRejected) {
    // static_cast<int>(LONG_MAX) would wrap to -1; the value is clamped first.
    EXPECT_EQ(go({"978-0-13-110362-7", "--retry", "9223372036854775807"}).rc, kExitOk);
    EXPECT_EQ(go({"978-0-13-110362-7", "--retry", "1", "--delay", "1e300"}).rc, kUsage);
}
TEST_F(RunFixture, WithoutAClipboardToolTheBibtexIsPrintedWithAWarning) {
    std::filesystem::remove(dir.path() / "bin" / "xclip");
    const auto r = go({"978-0-13-110362-7"});
    EXPECT_EQ(r.rc, kExitOk);
    EXPECT_NE(r.err.find("WARNING: could not copy to the clipboard"), std::string::npos);
    EXPECT_NE(r.out.find("@book{kernighan1988programming,"), std::string::npos);
    EXPECT_EQ(r.out.find("copied to the clipboard"), std::string::npos);
}
TEST_F(RunFixture, QuotedCodeAndPrefixesAreAccepted) {
    EXPECT_EQ(go({"'ISBN-13: 978-0-13-110362-7'"}).rc, kExitOk);
}
TEST_F(RunFixture, HostileServerResponsesNeverCrashTheProgram) {
    // Robustness: a huge string starting with '<' (used to crash the std::regex tag stripper) and a very
    // long publish date coming back from the "API".
    const std::string huge = "<" + std::string(1'000'000, 'a');
    FakeServer evil([&](const Request& r) -> Reply {
        if (r.method == "HEAD") return Reply();
        return Reply(200, R"({"ISBN:9780131103627": {"title": ")" + huge + R"(", "authors": [{"name": "é"}],
                       "publish_date": ")" + std::string(100'000, '1') + R"("}})");
    });
    EnvGuard o(kOverrideEnv, evil.base());
    const auto r = go({"978-0-13-110362-7"});
    EXPECT_EQ(r.rc, kExitOk);
}
