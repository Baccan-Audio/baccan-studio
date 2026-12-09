// Local HTTP transport for the embedded MCP server (SPEC AI-2): Streamable HTTP (`POST /mcp`)
// and the legacy HTTP+SSE transport (`GET /sse` + `POST /messages`). Loopback only.

#include "ai/mcp_server.hpp"

#include <nlohmann/json.hpp>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <random>
#include <string>
#include <string_view>
#include <vector>

namespace baccan::ai {

namespace {

using json = nlohmann::json;

constexpr std::size_t kMaxRequestBytes = 8U * 1024U * 1024U;
constexpr std::size_t kMaxHeaderBytes = 64U * 1024U;
constexpr std::size_t kMaxClients = 16;
using Clock = std::chrono::steady_clock;
constexpr auto kRequestTimeout = std::chrono::seconds(15);

struct HttpRequest {
    std::string method;
    std::string target; ///< path + query
    std::string path;
    std::string query;
    std::vector<std::pair<std::string, std::string>> headers; ///< lower-case names
    std::string body;

    [[nodiscard]] std::string header(std::string_view name) const {
        for (const auto& [k, v] : headers) {
            if (k == name) {
                return v;
            }
        }
        return {};
    }
};

struct Client {
    int fd = -1;
    std::string in;
    bool sse = false;          ///< Long-lived legacy SSE stream
    std::string session_id;    ///< SSE session
    Clock::time_point deadline;
};

std::string to_lower(std::string s) {
    for (char& c : s) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return s;
}

std::string trim(std::string_view s) {
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) {
        s.remove_prefix(1);
    }
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r')) {
        s.remove_suffix(1);
    }
    return std::string(s);
}

/// Returns 1 when a full request was parsed, 0 when more data is needed, -1 on error.
int parse_request(std::string& buf, HttpRequest& req) {
    const std::size_t header_end = buf.find("\r\n\r\n");
    if (header_end == std::string::npos) {
        return buf.size() > kMaxHeaderBytes ? -1 : 0;
    }
    if (header_end > kMaxHeaderBytes) {
        return -1;
    }
    std::string_view head(buf.data(), header_end);
    const std::size_t line_end = head.find("\r\n");
    const std::string_view request_line = head.substr(0, line_end);
    const std::size_t sp1 = request_line.find(' ');
    const std::size_t sp2 = request_line.find(' ', sp1 + 1);
    if (sp1 == std::string_view::npos || sp2 == std::string_view::npos) {
        return -1;
    }
    req = {};
    req.method = std::string(request_line.substr(0, sp1));
    req.target = std::string(request_line.substr(sp1 + 1, sp2 - sp1 - 1));
    const std::size_t q = req.target.find('?');
    req.path = req.target.substr(0, q);
    req.query = q == std::string::npos ? std::string{} : req.target.substr(q + 1);

    std::size_t pos = line_end == std::string_view::npos ? head.size() : line_end + 2;
    while (pos < head.size()) {
        std::size_t next = head.find("\r\n", pos);
        if (next == std::string_view::npos) {
            next = head.size();
        }
        const std::string_view line = head.substr(pos, next - pos);
        if (const std::size_t colon = line.find(':'); colon != std::string_view::npos) {
            req.headers.emplace_back(to_lower(std::string(line.substr(0, colon))),
                                     trim(line.substr(colon + 1)));
        }
        pos = next + 2;
    }
    std::size_t content_length = 0;
    bool content_length_seen = false;
    for (const auto& [name, value] : req.headers) {
        if (name == "transfer-encoding") {
            return -1; // request bodies must use a single explicit Content-Length
        }
        if (name == "content-length") {
            const auto [end, ec] = std::from_chars(value.data(), value.data() + value.size(), content_length);
            if (content_length_seen || ec != std::errc{} || end != value.data() + value.size()) {
                return -1;
            }
            content_length_seen = true;
        }
    }
    if (content_length > kMaxRequestBytes) {
        return -1;
    }
    if (buf.size() < header_end + 4 + content_length) {
        return 0;
    }
    req.body = buf.substr(header_end + 4, content_length);
    buf.erase(0, header_end + 4 + content_length);
    return 1;
}

bool send_all(int fd, std::string_view data) {
    while (!data.empty()) {
        const ssize_t n = ::send(fd, data.data(), data.size(), MSG_NOSIGNAL);
        if (n <= 0) {
            return false;
        }
        data.remove_prefix(static_cast<std::size_t>(n));
    }
    return true;
}

void send_response(int fd, int status, std::string_view reason, std::string_view content_type,
                   std::string_view body, std::string_view extra_headers = {}) {
    std::string out = "HTTP/1.1 " + std::to_string(status) + " " + std::string(reason) + "\r\n";
    if (!content_type.empty()) {
        out += "Content-Type: " + std::string(content_type) + "\r\n";
    }
    out += "Content-Length: " + std::to_string(body.size()) + "\r\n";
    out += "Cache-Control: no-store\r\nConnection: close\r\n";
    out += extra_headers;
    out += "\r\n";
    out += body;
    (void)send_all(fd, out);
}

/// Host must be loopback; Origin (if any, i.e. a browser) must be loopback too.
bool is_loopback_authority(const std::string& value) {
    if (value.empty()) {
        return true;
    }
    std::string v = to_lower(value);
    if (const std::size_t scheme = v.find("://"); scheme != std::string::npos) {
        v = v.substr(scheme + 3);
    }
    if (!v.empty() && v.front() == '[') { // [::1]:port
        return v.starts_with("[::1]");
    }
    v = v.substr(0, v.find(':'));
    v = v.substr(0, v.find('/'));
    return v == "127.0.0.1" || v == "localhost";
}

bool valid_token(std::string_view token) {
    return token.size() >= 32 && token.size() <= 256 && std::ranges::all_of(token, [](char c) {
        return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
               c == '-' || c == '_' || c == '.' || c == '~';
    });
}

bool authorized(std::string_view value, std::string_view token) {
    constexpr std::string_view prefix = "Bearer ";
    if (value.size() != prefix.size() + token.size() || to_lower(std::string(value.substr(0, prefix.size()))) != "bearer ") {
        return false;
    }
    value.remove_prefix(prefix.size());
    unsigned int difference = 0;
    for (std::size_t i = 0; i < token.size(); ++i) {
        difference |= static_cast<unsigned int>(value[i] ^ token[i]);
    }
    return difference == 0;
}

std::string query_param(const std::string& query, std::string_view key) {
    std::size_t pos = 0;
    while (pos <= query.size()) {
        std::size_t amp = query.find('&', pos);
        if (amp == std::string::npos) {
            amp = query.size();
        }
        const std::string_view kv(query.data() + pos, amp - pos);
        if (kv.starts_with(key) && kv.size() > key.size() && kv[key.size()] == '=') {
            return std::string(kv.substr(key.size() + 1));
        }
        pos = amp + 1;
    }
    return {};
}

std::string make_session_id() {
    static std::mt19937_64 rng{std::random_device{}()};
    std::array<char, 33> buf{};
    std::snprintf(buf.data(), buf.size(), "%016llx%016llx",
                  static_cast<unsigned long long>(rng()), static_cast<unsigned long long>(rng()));
    return buf.data();
}

} // namespace

bool McpServer::start_http_server(std::uint16_t port, std::string_view token) {
    stop_http_server();
    if (!valid_token(token)) {
        return false;
    }
    const int fd = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) {
        return false;
    }
    const int one = 1;
    (void)::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (::bind(fd, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) != 0 ||
        ::listen(fd, 8) != 0) {
        ::close(fd);
        return false;
    }
    if (port == 0) { // ephemeral port (tests): report the one the kernel picked
        sockaddr_in bound{};
        socklen_t len = sizeof(bound);
        if (::getsockname(fd, reinterpret_cast<sockaddr*>(&bound), &len) == 0) {
            port = ntohs(bound.sin_port);
        }
    }
    http_fd_ = fd;
    http_port_ = port;
    http_running_.store(true, std::memory_order_release);
    http_thread_ = std::thread(&McpServer::http_thread_loop, this, std::string(token));
    return true;
}

void McpServer::stop_http_server() {
    http_running_.store(false, std::memory_order_release);
    if (http_fd_ >= 0) {
        (void)::shutdown(http_fd_, SHUT_RDWR);
    }
    if (http_thread_.joinable()) {
        http_thread_.join();
    }
    if (http_fd_ >= 0) { // closed only once no thread reads the descriptor
        ::close(http_fd_);
        http_fd_ = -1;
    }
}

void McpServer::http_thread_loop(std::string token) {
    std::vector<Client> clients;
    const auto close_client = [](Client& c) {
        if (c.fd >= 0) {
            ::close(c.fd);
            c.fd = -1;
        }
    };

    while (http_running_.load(std::memory_order_acquire)) {
        const auto now = Clock::now();
        std::erase_if(clients, [&](Client& c) {
            if (!c.sse && now >= c.deadline) {
                close_client(c);
                return true;
            }
            return false;
        });
        std::vector<pollfd> fds;
        fds.push_back({http_fd_, clients.size() < kMaxClients ? static_cast<short>(POLLIN) : short{0}, 0});
        for (const Client& c : clients) {
            fds.push_back({c.fd, POLLIN, 0});
        }
        if (::poll(fds.data(), fds.size(), 100) <= 0) {
            continue;
        }
        if ((fds[0].revents & POLLIN) != 0) {
            const int cfd = ::accept4(http_fd_, nullptr, nullptr, SOCK_CLOEXEC);
            if (cfd >= 0) {
                // A client that stops reading must not block this thread (and so quitting).
                const timeval send_limit{5, 0};
                (void)::setsockopt(cfd, SOL_SOCKET, SO_SNDTIMEO, &send_limit, sizeof(send_limit));
                clients.push_back(Client{cfd, {}, false, {}, Clock::now() + kRequestTimeout});
            }
        }

        for (std::size_t i = 1; i < fds.size(); ++i) {
            Client& c = clients[i - 1];
            if ((fds[i].revents & (POLLIN | POLLHUP | POLLERR)) == 0) {
                continue;
            }
            std::array<char, 8192> buf{};
            const ssize_t n = ::recv(c.fd, buf.data(), buf.size(), 0);
            if (n <= 0) {
                close_client(c);
                continue;
            }
            if (c.sse) {
                continue; // SSE clients do not send anything else
            }
            c.in.append(buf.data(), static_cast<std::size_t>(n));

            HttpRequest req;
            const int parsed = parse_request(c.in, req);
            if (parsed == 0) {
                continue;
            }
            if (parsed < 0) {
                send_response(c.fd, 400, "Bad Request", "text/plain", "bad request");
                close_client(c);
                continue;
            }
            const std::string host = req.header("host");
            if (host.empty() || !is_loopback_authority(host) || !is_loopback_authority(req.header("origin"))) {
                send_response(c.fd, 403, "Forbidden", "text/plain", "loopback only");
                close_client(c);
                continue;
            }

            if (req.method == "GET" && req.path == "/health") {
                send_response(c.fd, 200, "OK", "text/plain", "ok");
                close_client(c);
            } else if (!authorized(req.header("authorization"), token)) {
                send_response(c.fd, 401, "Unauthorized", "text/plain", "bearer token required",
                              "WWW-Authenticate: Bearer\r\n");
                close_client(c);
            } else if (req.path == "/mcp" && req.method == "POST") {
                // Streamable HTTP: one JSON-RPC message (or batch) per POST.
                const json body = json::parse(req.body, nullptr, false);
                if (body.is_discarded()) {
                    send_response(c.fd, 400, "Bad Request", "application/json",
                                  R"({"jsonrpc":"2.0","id":null,"error":{"code":-32700,"message":"Parse error"}})");
                } else if (body.is_array()) {
                    json results = json::array();
                    for (const json& msg : body) {
                        const std::string resp = dispatch_socket_request(msg.dump(), http_running_, true);
                        if (msg.contains("id")) {
                            results.push_back(json::parse(resp, nullptr, false));
                        }
                    }
                    if (results.empty()) {
                        send_response(c.fd, 202, "Accepted", "", "");
                    } else {
                        send_response(c.fd, 200, "OK", "application/json", results.dump());
                    }
                } else {
                    const std::string resp = dispatch_socket_request(req.body, http_running_, true);
                    if (!body.contains("id")) {
                        send_response(c.fd, 202, "Accepted", "", "");
                    } else {
                        send_response(c.fd, 200, "OK", "application/json", resp);
                    }
                }
                close_client(c);
            } else if (req.path == "/mcp") {
                send_response(c.fd, 405, "Method Not Allowed", "text/plain",
                              "use POST", "Allow: POST\r\n");
                close_client(c);
            } else if (req.method == "GET" && req.path == "/sse") {
                // Legacy HTTP+SSE transport: announce the message endpoint, keep the stream open.
                c.sse = true;
                c.session_id = make_session_id();
                const std::string head =
                    "HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\n"
                    "Cache-Control: no-store\r\nConnection: keep-alive\r\n\r\n";
                const std::string ev =
                    "event: endpoint\ndata: /messages?session_id=" + c.session_id + "\n\n";
                if (!send_all(c.fd, head) || !send_all(c.fd, ev)) {
                    close_client(c);
                }
            } else if (req.method == "POST" && req.path == "/messages") {
                const std::string sid = query_param(req.query, "session_id");
                const auto sse = std::ranges::find_if(clients, [&sid](const Client& o) {
                    return o.sse && o.fd >= 0 && o.session_id == sid;
                });
                if (sid.empty() || sse == clients.end()) {
                    send_response(c.fd, 404, "Not Found", "text/plain", "unknown session");
                } else {
                    send_response(c.fd, 202, "Accepted", "text/plain", "Accepted");
                    const json body = json::parse(req.body, nullptr, false);
                    const std::string resp = dispatch_socket_request(req.body, http_running_, true);
                    if (!body.is_discarded() && body.is_object() && body.contains("id")) {
                        if (!send_all(sse->fd, "event: message\ndata: " + resp + "\n\n")) {
                            close_client(*sse);
                        }
                    }
                }
                close_client(c);
            } else {
                send_response(c.fd, 404, "Not Found", "text/plain", "not found");
                close_client(c);
            }
        }
        std::erase_if(clients, [](const Client& c) { return c.fd < 0; });
    }
    for (Client& c : clients) {
        close_client(c);
    }
}

} // namespace baccan::ai
