#pragma once
#include <atomic>
#include <functional>
#include <map>
#include <string>

namespace router
{

// Small HTTP/1.1 layer on plain sockets (Winsock on Windows,
// POSIX sockets on Linux). Standard library plus the platform
// socket API only; no external HTTP library. One request per
// connection (Connection: close), which OpenAI-compatible
// clients handle fine. Personal use / LAN scope: no TLS.

struct HttpRequest
{
    std::string method;
    std::string path;  // without query string
    std::string query; // after '?', may be empty
    std::map<std::string, std::string> headers; // lower-case keys
    std::string body;

    std::string header(const std::string& name) const;
};

// Writes one response to a client connection. Either send() a
// complete body, or sendStreamHead() then write() chunks (SSE).
class HttpResponder
{
public:
    virtual ~HttpResponder();
    virtual bool send(int status, const std::string& content_type,
                      const std::string& body,
                      const std::string& extra_headers = "") = 0;
    virtual bool sendStreamHead(int status,
                                const std::string& content_type) = 0;
    virtual bool write(const std::string& chunk) = 0;
};

class HttpServer
{
public:
    using Handler =
        std::function<void(const HttpRequest&, HttpResponder&)>;

    HttpServer();
    ~HttpServer();
    HttpServer(const HttpServer&) = delete;
    HttpServer& operator=(const HttpServer&) = delete;

    bool listenOn(const std::string& host, int port,
                  std::string& error);
    // Accept loop; one std::thread per connection. Returns when
    // stop becomes true. Handler exceptions are contained per
    // connection (500 response), allocation failure terminates.
    void serve(const Handler& handler, std::atomic<bool>& stop);

private:
    struct Impl;
    Impl* impl_; // single ownership, deleted in destructor
};

struct HttpClientResult
{
    bool ok = false; // transport succeeded and a status was read
    int status = 0;
    std::string content_type;
    std::string body; // empty when streamed
    bool streamed = false;
    std::string error;
};

// One request to a backend on host:port. on_head (when set) is
// called with status/content-type before the body is read;
// returning true streams the body through on_chunk instead of
// collecting it. timeout_sec bounds connect and each read;
// 0 means no read timeout (long generations).
bool httpClientRequest(
    const std::string& host, int port, const std::string& method,
    const std::string& path, const std::string& body,
    const std::string& content_type, int timeout_sec,
    const std::function<bool(int, const std::string&)>& on_head,
    const std::function<bool(const std::string&)>& on_chunk,
    HttpClientResult& result);

// True when something accepts a TCP connection on host:port.
// Used to wait for a same-port exclusive backend to release
// its port before starting the next one.
bool tcpConnectable(const std::string& host, int port,
                    int timeout_ms);

} // namespace router
