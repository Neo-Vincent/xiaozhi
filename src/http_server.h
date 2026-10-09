#ifndef XIAOZHI_CLI_HTTP_SERVER_H
#define XIAOZHI_CLI_HTTP_SERVER_H

#include <atomic>
#include <functional>
#include <map>
#include <string>
#include <thread>

namespace xzcli {

// Minimal single-threaded HTTP server for the config web UI.
//
// Usage:
//   HttpServer server(8080);
//   server.OnGet("/", [](const HttpRequest&, HttpResponse& res) { ... });
//   server.OnPost("/config", handler);
//   server.Start();          // spawns a background thread
//   ...
//   server.Stop();
struct HttpRequest {
    std::string method;             // GET / POST
    std::string path;               // URL path (without query)
    std::string query;              // raw query string
    std::string body;               // request body
    std::map<std::string, std::string> form;  // URL-decoded form fields
};

struct HttpResponse {
    int status = 200;
    std::string content_type = "text/html";
    std::string body;
};

using HttpHandler = std::function<void(const HttpRequest&, HttpResponse&)>;

class HttpServer {
public:
    explicit HttpServer(int port);
    ~HttpServer();

    HttpServer(const HttpServer&) = delete;
    HttpServer& operator=(const HttpServer&) = delete;

    void OnGet(const std::string& path, HttpHandler handler);
    void OnPost(const std::string& path, HttpHandler handler);

    bool Start();          // background thread; returns false on bind failure
    void Stop();
    bool running() const { return running_; }

private:
    void ListenLoop();
    void HandleClient(int fd);

    int port_;
    // Written by Stop()/Start(), read by the listen thread's accept loop: use
    // atomic load/exchange so Stop()'s close can't race the accept() load.
    std::atomic<int> listen_fd_{-1};
    std::atomic<bool> running_{false};
    std::thread thread_;
    std::map<std::string, HttpHandler> get_handlers_;
    std::map<std::string, HttpHandler> post_handlers_;
};

// URL-decode a string in place (percent-encoding). Used for form parsing.
std::string UrlDecode(const std::string& in);
// Build a small HTML page with escaping for user-controlled strings.
std::string HtmlEscape(const std::string& in);

}  // namespace xzcli

#endif  // XIAOZHI_CLI_HTTP_SERVER_H
