// Dev builds: the MCP server. One connection at a time, HTTP/1.1 POST /mcp, JSON-RPC 2.0, JSON answers, on a Unix
// socket (<home>/mcp.sock, 0600). Settings in <home>/settings/skyline.ini [MCP]: Token=, Port= (the bridge's),
// NativeCalls=1 (tools that run game code).
#include "debug/mcp.h"

#include "core/core.h"
#include "debug/tools.h"
#include "version.h"

#include <nlohmann/json.hpp>

#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <fstream>
#include <mutex>
#include <thread>

using json = nlohmann::json;

namespace mcp {
namespace {

std::atomic<bool> g_stop{false};
std::thread g_thread;
std::mutex g_sockMutex;
int g_listen = -1, g_client = -1;
std::string g_token;

std::string SockPath() { return (core::Home() / "mcp.sock").string(); }

void ReadSettings() {
    std::ifstream f(core::Home() / "settings" / "skyline.ini");
    std::string line;
    bool inMcp = false;
    while (std::getline(f, line)) {
        while (!line.empty() && (line.back() == '\r' || line.back() == ' '))
            line.pop_back();
        if (!line.empty() && line[0] == '[') {
            inMcp = line == "[MCP]";
            continue;
        }
        if (!inMcp)
            continue;
        if (line.rfind("Token=", 0) == 0)
            g_token = line.substr(6);
        else if (line.rfind("NativeCalls=", 0) == 0)
            tools::g_nativeCalls = line.substr(12) == "1";
    }
}

json Handle(const json& req, bool& notification) {
    notification = !req.contains("id");
    const std::string method = req.value("method", "");
    const json id = req.contains("id") ? req["id"] : json();
    auto ok = [&](json result) { return json{{"jsonrpc", "2.0"}, {"id", id}, {"result", std::move(result)}}; };
    auto fail = [&](int code, const std::string& msg) {
        return json{{"jsonrpc", "2.0"}, {"id", id}, {"error", {{"code", code}, {"message", msg}}}};
    };
    if (method == "initialize")
        return ok({{"protocolVersion", req.value("params", json::object()).value("protocolVersion", "2025-06-18")},
                   {"capabilities", {{"tools", {{"listChanged", false}}}}},
                   {"serverInfo", {{"name", "skyline"}, {"version", SKYLINE_VERSION}}},
                   {"instructions", "Skyline's dev tools inside the running game (PengVIn). Addresses: 'title+0xRVA' or "
                                    "'0x...'. Start with status."}});
    if (method == "ping")
        return ok(json::object());
    if (method == "tools/list") {
        json arr = json::array();
        for (const tools::Tool& t : tools::All())
            arr.push_back({{"name", t.name},
                           {"description", t.description},
                           {"inputSchema", t.schema},
                           {"annotations", {{"readOnlyHint", t.readOnly}, {"destructiveHint", false}}}});
        return ok({{"tools", arr}});
    }
    if (method == "tools/call") {
        const json params = req.value("params", json::object());
        const std::string name = params.value("name", "");
        json args = params.value("arguments", json::object());
        if (args.is_null())
            args = json::object();
        for (const tools::Tool& t : tools::All()) {
            if (name != t.name)
                continue;
            try {
                if (!t.readOnly)
                    LOG_I("MCP %s %s", t.name, args.dump().c_str());
                json r = t.fn(args);
                json result{{"content", {{{"type", "text"}, {"text", r.dump(1)}}}}, {"isError", false}};
                if (r.is_object())
                    result["structuredContent"] = r;
                return ok(result);
            } catch (const std::exception& e) {
                return ok({{"content", {{{"type", "text"}, {"text", std::string("error: ") + e.what()}}}}, {"isError", true}});
            }
        }
        return fail(-32602, "unknown tool " + name);
    }
    if (notification)
        return json();
    return fail(-32601, "method not found: " + method);
}

std::string Lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return char(std::tolower(c)); });
    return s;
}

std::string HeaderValue(const std::string& head, const char* name) {
    const std::string lower = Lower(head), key = std::string("\r\n") + name + ":";
    size_t p = lower.find(key);
    if (p == std::string::npos)
        return "";
    p += key.size();
    const size_t e = head.find("\r\n", p);
    std::string v = head.substr(p, e == std::string::npos ? std::string::npos : e - p);
    v.erase(0, v.find_first_not_of(" \t"));
    return v;
}

bool RecvAll(int s, std::string& head, std::string& body) {
    std::string data;
    char buf[8192];
    size_t headerEnd = std::string::npos, length = 0;
    for (;;) {
        const ssize_t n = recv(s, buf, sizeof buf, 0);
        if (n <= 0)
            return false;
        data.append(buf, size_t(n));
        if (headerEnd == std::string::npos && (headerEnd = data.find("\r\n\r\n")) != std::string::npos) {
            head = data.substr(0, headerEnd);
            const std::string cl = HeaderValue(head, "content-length");
            length = cl.empty() ? 0 : std::stoul(cl);
            if (length > (1u << 20))
                return false;
        }
        if (headerEnd != std::string::npos && data.size() >= headerEnd + 4 + length) {
            body = data.substr(headerEnd + 4, length);
            return true;
        }
        if (data.size() > (2u << 20))
            return false;
    }
}

void Send(int s, int code, const char* status, const std::string& body) {
    const std::string resp = "HTTP/1.1 " + std::to_string(code) + " " + status +
                             "\r\nContent-Type: application/json\r\nContent-Length: " + std::to_string(body.size()) +
                             "\r\nConnection: close\r\n\r\n" + body;
    send(s, resp.data(), resp.size(), MSG_NOSIGNAL);  // a closed client must not kill the game with SIGPIPE
}

void Serve(int c) {
    std::string head, body;
    if (!RecvAll(c, head, body))
        return;
    const std::string first = head.substr(0, head.find("\r\n"));
    if (g_token.empty() || HeaderValue(head, "authorization") != "Bearer " + g_token) {
        Send(c, 401, "Unauthorized", R"j({"error":"missing or wrong token (settings/skyline.ini [MCP] Token)"})j");
        return;
    }
    if (first.rfind("POST /mcp", 0) != 0) {
        Send(c, 405, "Method Not Allowed", R"({"error":"POST /mcp only"})");
        return;
    }
    try {
        const json req = json::parse(body);
        json resp;
        bool any = false;
        if (req.is_array()) {
            resp = json::array();
            for (const json& r : req) {
                bool notification;
                json one = Handle(r, notification);
                if (!notification)
                    resp.push_back(std::move(one)), any = true;
            }
        } else {
            bool notification;
            resp = Handle(req, notification);
            any = !notification;
        }
        if (any)
            Send(c, 200, "OK", resp.dump());
        else
            Send(c, 202, "Accepted", "");
    } catch (const std::exception& e) {
        Send(c, 400, "Bad Request", json{{"jsonrpc", "2.0"}, {"id", nullptr}, {"error", {{"code", -32700}, {"message", e.what()}}}}.dump());
    }
}

void ServerThread() {
    int s = -1;
    const std::string path = SockPath();
    for (int attempt = 0; !g_stop; ++attempt) {  // the previous core's socket may take a moment to go
        s = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
        sockaddr_un addr{};
        addr.sun_family = AF_UNIX;
        snprintf(addr.sun_path, sizeof addr.sun_path, "%s", path.c_str());
        unlink(path.c_str());  // an earlier core's or session's
        if (s >= 0 && path.size() < sizeof addr.sun_path && bind(s, reinterpret_cast<sockaddr*>(&addr), sizeof addr) == 0 &&
            chmod(path.c_str(), 0600) == 0 && listen(s, 8) == 0)
            break;
        const int err = errno;
        if (s >= 0)
            close(s);
        s = -1;
        if (attempt == 0 || attempt == 60)
            LOG_W("MCP: can't listen on %s yet (errno %d), retrying", path.c_str(), err);
        for (int i = 0; i < 5 && !g_stop; ++i)
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    if (s < 0)
        return;
    {
        std::lock_guard lock(g_sockMutex);
        g_listen = s;
    }
    LOG_I("MCP server listening on %s", path.c_str());
    while (!g_stop) {
        const int c = accept4(s, nullptr, nullptr, SOCK_CLOEXEC);
        if (c < 0) {
            if (g_stop)
                break;
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
            continue;
        }
        {
            std::lock_guard lock(g_sockMutex);
            g_client = c;
        }
        timeval t{5, 0};
        setsockopt(c, SOL_SOCKET, SO_RCVTIMEO, &t, sizeof t);
        if (!g_stop)
            Serve(c);
        std::lock_guard lock(g_sockMutex);
        g_client = -1;
        close(c);
    }
    std::lock_guard lock(g_sockMutex);
    if (g_listen >= 0)
        close(g_listen);
    g_listen = -1;
    LOG_I("MCP server stopped");
}

}  // namespace

void Start() {
    if (g_thread.joinable())
        return;
    ReadSettings();
    if (g_token.empty()) {
        LOG_W("MCP: no Token= in [MCP] of settings/skyline.ini: server not started");
        return;
    }
    g_stop = false;
    g_thread = std::thread(ServerThread);
}

void Stop() {
    if (!g_thread.joinable())
        return;
    g_stop = true;
    {
        std::lock_guard lock(g_sockMutex);
        if (g_listen >= 0)
            shutdown(g_listen, SHUT_RDWR);  // close() alone doesn't wake a thread in accept()
        if (g_client >= 0)
            shutdown(g_client, SHUT_RDWR);
    }
    g_thread.join();
}

}  // namespace mcp
