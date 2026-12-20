// End-to-end tests: run the real `isbn2bibtex` binary (so that main.cpp is exercised too) against the fake
// API server. The binary path is injected by CMake as ISBN2BIBTEX_BIN.
#include "fake_server.hpp"
#include "isbn2bibtex.hpp"

#include <gtest/gtest.h>

#include <fcntl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <array>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fstream>

using namespace testutil;

namespace {

struct Outcome {
    int exit_code = -1;
    int signal = 0;
    std::string output;   // stdout + stderr
};

// Runs `command` through /bin/sh from the current directory.
Outcome sh(const std::string& command) {
    Outcome o;
    FILE* p = popen((command + " 2>&1").c_str(), "r");
    if (!p) return o;
    std::array<char, 4096> buf{};
    std::size_t n;
    while ((n = fread(buf.data(), 1, buf.size(), p)) > 0) o.output.append(buf.data(), n);
    const int status = pclose(p);
    if (WIFEXITED(status)) o.exit_code = WEXITSTATUS(status);
    if (WIFSIGNALED(status)) o.signal = WTERMSIG(status);
    return o;
}

const std::string kBin = ISBN2BIBTEX_BIN;

struct E2E : testing::Test {
    TempDir dir;
    FakeServer server{standard_handler()};
    std::string env;   // environment prefix for every command

    E2E() {
        std::filesystem::create_directory(dir.path() / "bin");
        const auto xclip = dir.path() / "bin" / "xclip";
        std::ofstream(xclip) << "#!/bin/sh\n/bin/cat > \"" << dir.file("clip.txt") << "\"\n";
        ::chmod(xclip.c_str(), 0755);
        env = "env -u WAYLAND_DISPLAY PATH=" + (dir.path() / "bin").string() + " " + std::string(i2b::kOverrideEnv) + "=" +
              server.base() + " ";
    }
};

}  // namespace

TEST_F(E2E, VersionAndHelp) {
    auto o = sh(kBin + " --version");
    EXPECT_EQ(o.exit_code, 0);
    EXPECT_EQ(o.output, "isbn2bibtex 3.1.0\n");
    o = sh(kBin + " --help");
    EXPECT_EQ(o.exit_code, 0);
    EXPECT_NE(o.output.find("USAGE"), std::string::npos);
}
TEST_F(E2E, SuccessfulLookup) {
    const auto o = sh(env + kBin + " 978-0-13-110362-7 --save-to-file refs");
    EXPECT_EQ(o.exit_code, 0) << o.output;
    EXPECT_TRUE(dir.exists("refs.bib"));
    EXPECT_NE(dir.read("clip.txt").find("@book{kernighan1988programming"), std::string::npos);
}
TEST_F(E2E, IsbnFallsBackToCrossref) {
    FakeServer only_crossref([](const Request& r) -> Reply {
        if (r.target.starts_with("/works?filter=isbn:")) return standard_handler()(r);
        return Reply(404, "{}");
    });
    const auto o = sh("env -u WAYLAND_DISPLAY PATH=" + (dir.path() / "bin").string() + " " + std::string(i2b::kOverrideEnv) + "=" +
                      only_crossref.base() + " " + kBin + " 978-0-13-110362-7 --log x.log");
    EXPECT_EQ(o.exit_code, 0) << o.output;
    EXPECT_NE(o.output.find("9780131103627: BibTeX generated with request: GET http://127.0.0.1:"), std::string::npos) << o.output;
    EXPECT_NE(o.output.find("/works?filter=isbn:9780131103627"), std::string::npos) << o.output;
}
TEST_F(E2E, DoiLookupWritesTheEntryServedByDoiOrgPrettyPrinted) {
    const auto o = sh(env + kBin + " doi:10.1038/nphys1170 --save-to-file refs --log run.log");
    EXPECT_EQ(o.exit_code, 0) << o.output;
    const std::string entry = kBibtexNaturePretty;
    EXPECT_EQ(dir.read("refs.bib"), entry + "\n\n");
    EXPECT_EQ(dir.read("clip.txt"), entry + "\n");
    EXPECT_NE(dir.read("run.log").find("10.1038/nphys1170: BibTeX generated with request: GET http://127.0.0.1:"), std::string::npos);
    EXPECT_NE(dir.read("run.log").find("/10.1038/nphys1170 [Accept: application/x-bibtex]\n"), std::string::npos);
    std::size_t bibtex_requests = 0, other = 0;
    for (const auto& r : server.requests()) (r.accept == "application/x-bibtex" ? bibtex_requests : other) += r.method == "GET";
    EXPECT_EQ(bibtex_requests, 1u);
    EXPECT_EQ(other, 0u);                                                     // no JSON request was needed
}
TEST_F(E2E, SameDoiTwiceGivesUniqueCiteKeys) {
    dir.write("codes.txt", "10.1038/nphys1170\ndoi:10.1038/nphys1170\n");
    const auto o = sh(env + kBin + " --read-from-file codes.txt --save-to-file refs.bib --log run.log");
    EXPECT_EQ(o.exit_code, 0) << o.output;
    const std::string bib = dir.read("refs.bib");
    EXPECT_NE(bib.find("@article{Smith_2009,"), std::string::npos) << bib;
    EXPECT_NE(bib.find("@article{Smith_20092,"), std::string::npos) << bib;
}
TEST_F(E2E, DoiFallsBackToCslJsonWhenDoiOrgAnswersNotAcceptableToBibtex) {
    FakeServer no_bibtex([](const Request& r) -> Reply {
        if (r.accept == "application/x-bibtex") return Reply(406, "");
        return standard_handler()(r);
    });
    const auto o = sh("env -u WAYLAND_DISPLAY PATH=" + (dir.path() / "bin").string() + " " + std::string(i2b::kOverrideEnv) + "=" +
                      no_bibtex.base() + " " + kBin + " doi:10.1038/nphys1170 --log z.log");
    EXPECT_EQ(o.exit_code, 0) << o.output;
    EXPECT_NE(o.output.find("[Accept: application/vnd.citationstyles.csl+json]"), std::string::npos) << o.output;
    EXPECT_NE(dir.read("clip.txt").find("journal   = {Nature Physics}"), std::string::npos);
}
TEST_F(E2E, DoiFallsBackToOpenAlex) {
    FakeServer only_openalex([](const Request& r) -> Reply {
        if (r.target.starts_with("/works/doi:") || r.method == "HEAD") return standard_handler()(r);   // others: 404
        return Reply(404, "{}");
    });
    const auto o = sh("env -u WAYLAND_DISPLAY PATH=" + (dir.path() / "bin").string() + " " + std::string(i2b::kOverrideEnv) + "=" +
                      only_openalex.base() + " " + kBin + " doi:10.1038/nphys1170 --log y.log");
    EXPECT_EQ(o.exit_code, 0) << o.output;
    EXPECT_NE(o.output.find("/works/doi:10.1038/nphys1170"), std::string::npos) << o.output;
    EXPECT_NE(dir.read("clip.txt").find("title     = {OpenAlex title}"), std::string::npos);
}
TEST_F(E2E, UsageErrorsExitWithCode2) {
    for (const char* args : {"", "--bogus", "a b", "--retry", "--retry x 978-0-13-110362-7", "--delay 1e400 --retry 1 x"}) {
        const auto o = sh(env + kBin + " " + args);
        EXPECT_EQ(o.exit_code, 2) << args << "\n" << o.output;
        EXPECT_NE(o.output.find("isbn2bibtex: error: "), std::string::npos) << o.output;
    }
}
TEST_F(E2E, InvalidCodeExitsWithCode1) { EXPECT_EQ(sh(env + kBin + " 123").exit_code, 1); }
TEST_F(E2E, NoInternetExitsWithCode3) {
    const auto o = sh("env " + std::string(i2b::kOverrideEnv) + "=http://127.0.0.1:1 " + kBin + " 978-0-13-110362-7");
    EXPECT_EQ(o.exit_code, 3) << o.output;
}
TEST_F(E2E, StartedWithAnEmptyArgvDoesNotCrash) {
    // UB guard: argc == 0 is legal with execve(). std::vector(argv + 1, argv + 0) is an invalid range.
    // (Linux >= 5.18 silently turns an empty argv into {""}; older kernels deliver a real argc == 0.
    // Both must end with the usage error, exit code 2.)
    //
    // The child may only call async-signal-safe functions between fork() and execve(): the test process
    // is multi-threaded (fake server), so everything it needs is prepared before the fork.
    const int devnull = ::open("/dev/null", O_RDWR | O_CLOEXEC);
    ASSERT_GE(devnull, 0) << "cannot open /dev/null";
    // The child keeps the parent's environment (LD_LIBRARY_PATH, ASAN_OPTIONS, GCOV_PREFIX, ...): an empty
    // environment is not what this test is about, and it can change how instrumented binaries start up.
    extern char** environ;
    std::string child_output;   // stderr of the child, shown when the test fails
    const char* bin = kBin.c_str();
    int exec_errno = 0;
    int status = 0;
    // execve() can fail transiently with ETXTBSY (binary still open for writing by a parallel build/test).
    for (int attempt = 0; attempt < 50; ++attempt) {
        int err_pipe[2], out_pipe[2];
        ASSERT_EQ(::pipe2(err_pipe, O_CLOEXEC), 0);
        ASSERT_EQ(::pipe2(out_pipe, O_CLOEXEC), 0);
        const pid_t pid = fork();
        ASSERT_GE(pid, 0);
        if (pid == 0) {
            ::dup2(devnull, 0);
            ::dup2(out_pipe[1], 1);
            ::dup2(out_pipe[1], 2);
            char* argv[] = {nullptr};
            ::execve(bin, argv, environ);
            const int e = errno;
            const ssize_t ignored = ::write(err_pipe[1], &e, sizeof e);
            (void)ignored;
            _exit(127);
        }
        ::close(err_pipe[1]);
        ::close(out_pipe[1]);
        child_output.clear();
        for (char buf[512];;) {
            const ssize_t n = ::read(out_pipe[0], buf, sizeof buf);
            if (n > 0) child_output.append(buf, static_cast<std::size_t>(n));
            else if (n == 0 || errno != EINTR) break;
        }
        ::close(out_pipe[0]);
        pid_t w;
        do { w = ::waitpid(pid, &status, 0); } while (w < 0 && errno == EINTR);
        ASSERT_EQ(w, pid);
        exec_errno = 0;
        const ssize_t got = ::read(err_pipe[0], &exec_errno, sizeof exec_errno);
        if (got != static_cast<ssize_t>(sizeof exec_errno)) exec_errno = 0;   // exec succeeded (pipe closed by CLOEXEC)
        ::close(err_pipe[0]);
        if (exec_errno != ETXTBSY) break;
        ::usleep(20'000);
    }
    ::close(devnull);
    ASSERT_EQ(exec_errno, 0) << "execve(" << bin << ") failed: " << std::strerror(exec_errno);
    ASSERT_TRUE(WIFEXITED(status)) << "terminated by signal " << WTERMSIG(status) << "\n" << child_output;
    EXPECT_EQ(WEXITSTATUS(status), 2) << "child output:\n" << child_output;   // "missing <isbn-or-doi>"
}
TEST_F(E2E, HugeArgumentDoesNotCrash) {
    // 100 000 characters fit into one argv entry (limit 128 KiB) and crashed the regex-based parser.
    const auto o = sh(env + kBin + " \"doi:10.1000/" + std::string(100'000, 'a') + "\"");
    EXPECT_EQ(o.signal, 0) << "terminated by signal";
    EXPECT_EQ(o.exit_code, 0) << o.output.substr(0, 300);
}
TEST_F(E2E, RunsFromADeletedWorkingDirectoryWithoutAbort) {
    // Crash guard: std::filesystem::absolute() throws when the cwd no longer exists.
    const auto o = sh("mkdir " + dir.file("gone") + " && cd " + dir.file("gone") + " && rmdir " + dir.file("gone") + " && " +
                      env + kBin + " 978-0-13-110362-7 --log x.log");
    EXPECT_EQ(o.signal, 0) << o.output;
    EXPECT_EQ(o.exit_code, 2) << o.output;                          // cannot open the log in a deleted directory
    EXPECT_NE(o.output.find("cannot open log file"), std::string::npos) << o.output;
}
