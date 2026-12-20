#include "fake_server.hpp"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cstdlib>
#include <fstream>
#include <sstream>
#include <stdexcept>

namespace testutil {

FakeServer::FakeServer(Handler handler) : handler_(std::move(handler)) {
    listen_fd_ = ::socket(AF_INET, SOCK_STREAM, 0);
    if (listen_fd_ < 0) throw std::runtime_error("socket() failed");
    int one = 1;
    ::setsockopt(listen_fd_, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;  // let the kernel pick a free port
    if (::bind(listen_fd_, reinterpret_cast<sockaddr*>(&addr), sizeof addr) != 0 || ::listen(listen_fd_, 16) != 0)
        throw std::runtime_error("bind/listen failed");
    socklen_t len = sizeof addr;
    ::getsockname(listen_fd_, reinterpret_cast<sockaddr*>(&addr), &len);
    port_ = ntohs(addr.sin_port);
    thread_ = std::thread([this] { loop(); });
}

FakeServer::~FakeServer() {
    stop_ = true;
    if (thread_.joinable()) thread_.join();
    ::close(listen_fd_);
}

std::string FakeServer::base() const { return "http://127.0.0.1:" + std::to_string(port_); }

std::vector<Request> FakeServer::requests() const {
    std::lock_guard lock(mutex_);
    return seen_;
}

std::size_t FakeServer::count_target_prefix(const std::string& prefix) const {
    std::lock_guard lock(mutex_);
    std::size_t n = 0;
    for (const auto& r : seen_)
        if (r.target.starts_with(prefix)) ++n;
    return n;
}

void FakeServer::loop() {
    while (!stop_) {
        pollfd p{listen_fd_, POLLIN, 0};
        if (::poll(&p, 1, 20) <= 0) continue;
        const int fd = ::accept(listen_fd_, nullptr, nullptr);
        if (fd < 0) continue;
        serve(fd);
        ::close(fd);
    }
}

void FakeServer::serve(int fd) {
    std::string raw;
    char buf[4096];
    while (raw.find("\r\n\r\n") == std::string::npos && raw.size() < 65536) {
        pollfd p{fd, POLLIN, 0};
        if (::poll(&p, 1, 2000) <= 0) return;
        const ssize_t n = ::recv(fd, buf, sizeof buf, 0);
        if (n <= 0) return;
        raw.append(buf, static_cast<std::size_t>(n));
    }
    Request req;
    std::istringstream in(raw);
    std::string version, line;
    in >> req.method >> req.target >> version;
    while (std::getline(in, line)) {
        if (line.size() > 7 && (line.starts_with("Accept:") || line.starts_with("accept:"))) {
            req.accept = line.substr(7);
            while (!req.accept.empty() && req.accept.front() == ' ') req.accept.erase(0, 1);
            while (!req.accept.empty() && req.accept.back() == '\r') req.accept.pop_back();
        }
    }
    {
        std::lock_guard lock(mutex_);
        seen_.push_back(req);
    }
    const Reply reply = handler_(req);
    if (reply.hang_up) return;

    std::ostringstream out;
    out << "HTTP/1.1 " << reply.status << " X\r\nContent-Type: " << reply.content_type
        << "\r\nContent-Length: " << reply.body.size() << "\r\nConnection: close\r\n";
    if (!reply.location.empty()) out << "Location: " << reply.location << "\r\n";
    out << "\r\n";
    std::string wire = out.str();
    if (req.method != "HEAD") wire += reply.body;
    std::size_t sent = 0;
    while (sent < wire.size()) {
        const ssize_t n = ::send(fd, wire.data() + sent, wire.size() - sent, MSG_NOSIGNAL);
        if (n <= 0) return;  // client gave up (e.g. body size cap) - fine
        sent += static_cast<std::size_t>(n);
    }
}

// ---------------------------------------------------------------------------
TempDir::TempDir() {
    old_cwd_ = std::filesystem::current_path();
    std::string tmpl = (std::filesystem::temp_directory_path() / "i2b-test-XXXXXX").string();
    if (!::mkdtemp(tmpl.data())) throw std::runtime_error("mkdtemp failed");
    path_ = tmpl;
    std::filesystem::current_path(path_);
}

TempDir::~TempDir() {
    std::error_code ec;
    std::filesystem::current_path(old_cwd_, ec);
    std::filesystem::remove_all(path_, ec);
}

void TempDir::write(const std::string& name, const std::string& content) const {
    std::ofstream(path_ / name, std::ios::binary) << content;
}

std::string TempDir::read(const std::string& name) const {
    std::ifstream in(path_ / name, std::ios::binary);
    std::ostringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

bool TempDir::exists(const std::string& name) const { return std::filesystem::exists(path_ / name); }

EnvGuard::EnvGuard(std::string name, std::optional<std::string> value) : name_(std::move(name)) {
    if (const char* old = std::getenv(name_.c_str())) old_ = old;
    if (value) ::setenv(name_.c_str(), value->c_str(), 1);
    else ::unsetenv(name_.c_str());
}

EnvGuard::~EnvGuard() {
    if (old_) ::setenv(name_.c_str(), old_->c_str(), 1);
    else ::unsetenv(name_.c_str());
}

// ---------------------------------------------------------------------------
const char* const kOpenLibraryKr = R"({"ISBN:9780131103627": {
  "url": "https://openlibrary.org/books/OL1M/The_C_programming_language",
  "title": "The C programming language", "subtitle": "ANSI C",
  "authors": [{"name": "Brian W. Kernighan"}, {"name": "Dennis M. Ritchie"}],
  "publishers": [{"name": "Prentice Hall"}], "publish_places": [{"name": "Englewood Cliffs, N.J"}],
  "publish_date": "March 22, 1988"}})";

const char* const kGoogleBooksKr = R"({"totalItems": 1, "items": [{
  "selfLink": "https://www.googleapis.com/books/v1/volumes/abc",
  "volumeInfo": {"title": "The C Programming Language", "authors": ["Brian W. Kernighan", "Dennis M. Ritchie"],
  "publisher": "Prentice Hall", "publishedDate": "1988-04",
  "canonicalVolumeLink": "https://books.google.com/books/about/C.html?id=abc"}}]})";

const char* const kCslNature = R"({"type": "article-journal", "title": "Quantum &amp; <i>entanglement</i>",
  "author": [{"family": "Smith", "given": "Jane"}, {"literal": "The Consortium"}],
  "issued": {"date-parts": [[2009, 3]]}, "container-title": "Nature Physics", "volume": "5", "issue": "3",
  "page": "190-196", "publisher": "Springer", "ISSN": ["1745-2473"]})";

const char* const kCrossrefNature = R"({"status": "ok", "message": {"type": "journal-article",
  "title": ["Crossref title"], "author": [{"family": "Doe", "given": "John"}],
  "issued": {"date-parts": [[2010]]}, "container-title": ["Nature Physics"]}})";

const char* const kBibtexNature =
    "@article{Smith_2009, title={Quantum {\\&} entanglement}, volume={5}, ISSN={1745-2481}, "
    "url={http://dx.doi.org/10.1038/nphys1170}, DOI={10.1038/nphys1170}, number={3}, journal={Nature Physics}, "
    "publisher={Springer Science and Business Media LLC}, author={Smith, Jane}, year={2009}, month=mar, "
    "pages={190\xE2\x80\x93" "196} }\n";

// kBibtexNature as it must be written: one field per line, in the usual order, UTF-8 dash normalised.
const char* const kBibtexNaturePretty =
    "@article{Smith_2009,\n"
    "  author    = {Smith, Jane},\n"
    "  title     = {Quantum {\\&} entanglement},\n"
    "  journal   = {Nature Physics},\n"
    "  publisher = {Springer Science and Business Media LLC},\n"
    "  year      = {2009},\n"
    "  month     = mar,\n"
    "  volume    = {5},\n"
    "  number    = {3},\n"
    "  pages     = {190--196},\n"
    "  url       = {http://dx.doi.org/10.1038/nphys1170},\n"
    "  issn      = {1745-2481},\n"
    "  doi       = {10.1038/nphys1170},\n"
    "}";

const char* const kCrossrefIsbnKr = R"({"status": "ok", "message": {"total-results": 2, "items": [
  {"type": "book-chapter", "DOI": "10.1000/chapter", "title": ["A chapter"], "author": [{"family": "Wrong", "given": "Ann"}]},
  {"type": "monograph", "DOI": "10.1000/kr", "title": ["The C Programming Language"],
   "author": [{"family": "Kernighan", "given": "Brian W."}, {"family": "Ritchie", "given": "Dennis M."}],
   "publisher": "Pearson", "publisher-location": "Upper Saddle River", "issued": {"date-parts": [[1988]]},
   "ISBN": ["http://id.crossref.org/isbn/9780131103627"]}]}})";

const char* const kOpenAlexNature = R"({"id": "https://openalex.org/W1", "doi": "https://doi.org/10.1038/nphys1170",
  "title": "OpenAlex title", "publication_year": 2011, "type": "article",
  "authorships": [{"author": {"display_name": "Jane Q. Public"}}, {"author": {"display_name": "John Roe"}}],
  "biblio": {"volume": "7", "issue": "2", "first_page": "100", "last_page": "108"},
  "primary_location": {"source": {"display_name": "Nature Physics", "issn_l": "1745-2473",
                                  "host_organization_name": "Springer Nature"}}})";

FakeServer::Handler standard_handler() {
    return [](const Request& r) -> Reply {
        if (r.method == "HEAD") return Reply();
        if (r.target.starts_with("/api/books")) return Reply(200, kOpenLibraryKr);
        if (r.target.starts_with("/books/v1/volumes")) return Reply(200, kGoogleBooksKr);
        if (r.target.starts_with("/works?filter=isbn:")) return Reply(200, kCrossrefIsbnKr);
        if (r.target.starts_with("/works/doi:")) return Reply(200, kOpenAlexNature);
        if (r.target.starts_with("/works/")) return Reply(200, kCrossrefNature);
        if (r.target.starts_with("/10.")) {
            if (r.accept == "application/x-bibtex") return Reply(200, kBibtexNature, "application/x-bibtex");
            return Reply(200, kCslNature, "application/vnd.citationstyles.csl+json");
        }
        return Reply(404, "{}");
    };
}

}  // namespace testutil
