// Implementation of the dashboard server. Kept in its own file because it needs <winsock2.h>, which
// clashes with the older <winsock.h> that Geode's headers pull in. This file must NOT include Geode.
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
using sock_t = SOCKET;
#define SOCK_BAD INVALID_SOCKET
#define SOCK_CLOSE closesocket
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
using sock_t = int;
#define SOCK_BAD (-1)
#define SOCK_CLOSE close
#endif

#include "dash_server.hpp"

#include <atomic>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace fly {

class DashServerCore {
public:
    ~DashServerCore() { stop(); }

    // page: the dashboard HTML to serve
    bool start(int port, std::string page) {
        if (running_) return true;
        page_ = std::move(page);
        port_ = port;
#ifdef _WIN32
        WSADATA w;
        if (WSAStartup(MAKEWORD(2, 2), &w) != 0) return false;
#endif
        listen_ = ::socket(AF_INET, SOCK_STREAM, 0);
        if (listen_ == SOCK_BAD) return false;
        int yes = 1;
        setsockopt(listen_, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&yes), sizeof yes);
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_port = htons(static_cast<uint16_t>(port));
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);  // this computer only
        if (::bind(listen_, reinterpret_cast<sockaddr*>(&addr), sizeof addr) != 0 || ::listen(listen_, 8) != 0) {
            SOCK_CLOSE(listen_);
            listen_ = SOCK_BAD;
            return false;
        }
        running_ = true;
        thread_ = std::thread([this] { loop(); });
        return true;
    }

    void stop() {
        if (!running_) return;
        running_ = false;
        if (listen_ != SOCK_BAD) { SOCK_CLOSE(listen_); listen_ = SOCK_BAD; }
        if (thread_.joinable()) thread_.join();
    }

    // game thread: publish the newest state
    void publish(std::string json) {
        std::lock_guard<std::mutex> g(m_);
        state_ = std::move(json);
    }
    // game thread: take the buttons that were pressed since last time
    std::vector<Command> takeCommands() {
        std::lock_guard<std::mutex> g(m_);
        std::vector<Command> out;
        out.swap(cmds_);
        return out;
    }
    // game thread: a short message to show in the dashboard (e.g. "saved")
    void setToast(std::string t) {
        std::lock_guard<std::mutex> g(m_);
        toast_ = std::move(t);
    }
    bool running() const { return running_; }
    int port() const { return port_; }

private:
    std::atomic<bool> running_{false};
    sock_t listen_ = SOCK_BAD;
    std::thread thread_;
    std::mutex m_;
    std::string page_, state_ = "{}", toast_;
    std::vector<Command> cmds_;
    int port_ = 0;

    static std::string urlDecode(const std::string& s) {
        std::string o;
        for (size_t i = 0; i < s.size(); ++i) {
            if (s[i] == '+') o.push_back(' ');
            else if (s[i] == '%' && i + 2 < s.size() && std::isxdigit((unsigned char)s[i + 1]) && std::isxdigit((unsigned char)s[i + 2])) {
                o.push_back(static_cast<char>(std::stoi(s.substr(i + 1, 2), nullptr, 16)));
                i += 2;
            } else o.push_back(s[i]);
        }
        return o;
    }
    static std::string param(const std::string& q, const std::string& key) {
        size_t p = 0;
        while (p < q.size()) {
            size_t e = q.find('&', p);
            if (e == std::string::npos) e = q.size();
            std::string kv = q.substr(p, e - p);
            size_t eq = kv.find('=');
            if (kv.substr(0, eq) == key) return eq == std::string::npos ? "" : urlDecode(kv.substr(eq + 1));
            p = e + 1;
        }
        return "";
    }

    void reply(sock_t c, int code, const char* type, const std::string& body) {
        const char* msg = code == 200 ? "OK" : code == 403 ? "Forbidden" : "Not Found";
        std::string h = "HTTP/1.1 " + std::to_string(code) + " " + msg + "\r\nContent-Type: " + type +
                        "\r\nContent-Length: " + std::to_string(body.size()) +
                        "\r\nCache-Control: no-store\r\nConnection: close\r\n\r\n";
        std::string all = h + body;
        size_t sent = 0;
        while (sent < all.size()) {
            int n = ::send(c, all.data() + sent, static_cast<int>(all.size() - sent), 0);
            if (n <= 0) break;
            sent += static_cast<size_t>(n);
        }
    }

    void handle(sock_t c) {
        char buf[4096];
        int n = ::recv(c, buf, sizeof buf - 1, 0);
        if (n <= 0) return;
        buf[n] = 0;
        std::string req(buf, static_cast<size_t>(n));
        size_t sp1 = req.find(' '), sp2 = req.find(' ', sp1 + 1);
        if (sp1 == std::string::npos || sp2 == std::string::npos) return;
        std::string method = req.substr(0, sp1), target = req.substr(sp1 + 1, sp2 - sp1 - 1);

        // Only accept requests that were typed as localhost. This blocks other web pages from poking the
        // server through the browser ("DNS rebinding"), and a page on another site can't press the buttons.
        std::string host;
        size_t hp = req.find("\r\nHost:");
        if (hp == std::string::npos) hp = req.find("\r\nhost:");
        if (hp != std::string::npos) {
            size_t e = req.find("\r\n", hp + 2);
            host = req.substr(hp + 7, e - hp - 7);
            while (!host.empty() && host[0] == ' ') host.erase(0, 1);
        }
        const std::string ok1 = "127.0.0.1:" + std::to_string(port_), ok2 = "localhost:" + std::to_string(port_);
        if (host != ok1 && host != ok2) { reply(c, 403, "text/plain", "forbidden"); return; }

        std::string path = target, query;
        size_t q = target.find('?');
        if (q != std::string::npos) { path = target.substr(0, q); query = target.substr(q + 1); }

        if (method == "GET" && path == "/") reply(c, 200, "text/html; charset=utf-8", page_);
        else if (method == "GET" && path == "/state") {
            std::string s, t;
            { std::lock_guard<std::mutex> g(m_); s = state_; t = toast_; toast_.clear(); }
            if (!t.empty() && s.size() > 1) {
                std::string esc;
                for (char ch : t) { if (ch == '"' || ch == '\\') esc.push_back('\\'); esc.push_back(ch); }
                s.insert(s.size() - 1, ",\"toast\":\"" + esc + "\"");
            }
            reply(c, 200, "application/json", s);
        } else if (method == "POST" && path == "/cmd") {
            Command cm{param(query, "name"), param(query, "value")};
            if (cm.name.size() > 0 && cm.name.size() < 40 && cm.value.size() < 80) {
                std::lock_guard<std::mutex> g(m_);
                cmds_.push_back(cm);
            }
            reply(c, 200, "application/json", "{\"ok\":1}");
        } else reply(c, 404, "text/plain", "not found");
    }

    void loop() {
        while (running_) {
            fd_set fds; FD_ZERO(&fds); FD_SET(listen_, &fds);
            timeval tv{0, 200000};
            int r = ::select(static_cast<int>(listen_) + 1, &fds, nullptr, nullptr, &tv);
            if (!running_) break;
            if (r <= 0) continue;
            sock_t c = ::accept(listen_, nullptr, nullptr);
            if (c == SOCK_BAD) continue;
#ifdef _WIN32
            DWORD to = 2000; setsockopt(c, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&to), sizeof to);
#else
            timeval to{2, 0}; setsockopt(c, SOL_SOCKET, SO_RCVTIMEO, &to, sizeof to);
#endif
            handle(c);
            SOCK_CLOSE(c);
        }
    }
};

DashServer::DashServer() : core_(new DashServerCore()) {}
DashServer::~DashServer() = default;
bool DashServer::start(int port, std::string page) { return core_->start(port, std::move(page)); }
void DashServer::stop() { core_->stop(); }
void DashServer::publish(std::string json) { core_->publish(std::move(json)); }
std::vector<Command> DashServer::takeCommands() { return core_->takeCommands(); }
void DashServer::setToast(std::string t) { core_->setToast(std::move(t)); }
bool DashServer::running() const { return core_->running(); }
int DashServer::port() const { return core_->port(); }

}  // namespace fly
