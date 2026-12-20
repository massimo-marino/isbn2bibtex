// Test helpers: an in-process fake HTTP server on 127.0.0.1, a temporary working
// directory and an environment-variable guard. Linux only (POSIX sockets).
#pragma once

#include <atomic>
#include <filesystem>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace testutil {

struct Request {
    std::string method, target, accept;
};

struct Reply {
    Reply(int status_ = 200, std::string body_ = {}, std::string content_type_ = "application/json",
          std::string location_ = {}, bool hang_up_ = false)
        : status(status_), body(std::move(body_)), content_type(std::move(content_type_)),
          location(std::move(location_)), hang_up(hang_up_) {}
    static Reply HangUp() { return Reply(0, {}, {}, {}, true); }   // close the socket without answering

    int status;
    std::string body;
    std::string content_type;
    std::string location;   // adds a Location header (for 3xx)
    bool hang_up;
};

// Serves one request per connection ("Connection: close"). The handler runs on the server thread.
class FakeServer {
public:
    using Handler = std::function<Reply(const Request&)>;
    explicit FakeServer(Handler handler);
    ~FakeServer();
    FakeServer(const FakeServer&) = delete;
    FakeServer& operator=(const FakeServer&) = delete;

    int port() const { return port_; }
    std::string base() const;  // "http://127.0.0.1:<port>"
    std::vector<Request> requests() const;
    std::size_t count_target_prefix(const std::string& prefix) const;

private:
    void loop();
    void serve(int fd);

    Handler handler_;
    int listen_fd_ = -1;
    int port_ = 0;
    std::atomic<bool> stop_{false};
    std::thread thread_;
    mutable std::mutex mutex_;
    std::vector<Request> seen_;
};

// Creates a unique temp directory, makes it the working directory, restores everything on destruction.
class TempDir {
public:
    TempDir();
    ~TempDir();
    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;
    const std::filesystem::path& path() const { return path_; }
    std::string file(const std::string& name) const { return (path_ / name).string(); }
    void write(const std::string& name, const std::string& content) const;
    std::string read(const std::string& name) const;  // empty string when the file does not exist
    bool exists(const std::string& name) const;

private:
    std::filesystem::path path_, old_cwd_;
};

// Sets (or unsets, with std::nullopt) an environment variable and restores the old state.
class EnvGuard {
public:
    EnvGuard(std::string name, std::optional<std::string> value);
    ~EnvGuard();
    EnvGuard(const EnvGuard&) = delete;
    EnvGuard& operator=(const EnvGuard&) = delete;

private:
    std::string name_;
    std::optional<std::string> old_;
};

// Canned JSON documents shared by several test files.
extern const char* const kOpenLibraryKr;     // ISBN 9780131103627
extern const char* const kGoogleBooksKr;
extern const char* const kCslNature;         // DOI 10.1038/nphys1170
extern const char* const kCrossrefNature;
extern const char* const kBibtexNature;     // doi.org answer to `Accept: application/x-bibtex` (one entry, one line)
extern const char* const kBibtexNaturePretty;   // the same entry as it must be written out (pretty-printed)
extern const char* const kCrossrefIsbnKr;    // Crossref works?filter=isbn: answer: a chapter, then the book
extern const char* const kOpenAlexNature;    // OpenAlex works/doi: answer

// A handler answering every API of the program with the canned documents above.
FakeServer::Handler standard_handler();

}  // namespace testutil
