#include "router/http.hpp"
#include <algorithm>
#include <cstring>
#include <exception>
#include <iostream>
#include <mutex>
#include <new>
#include <thread>

#if defined(_WIN32)
// windows.h (pulled in by winsock2.h) defines min/max macros
// unless NOMINMAX is set; they break std::min/std::max below.
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
typedef SOCKET SocketHandle;
static const SocketHandle kInvalidSocket = INVALID_SOCKET;
#else
#include <arpa/inet.h>
#include <csignal>
#include <fcntl.h>
#include <netinet/in.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
typedef int SocketHandle;
static const SocketHandle kInvalidSocket = -1;
#endif

namespace router
{
namespace
{

const size_t kMaxHeaderBytes = 64 * 1024;
const size_t kMaxBodyBytes = 128 * 1024 * 1024;

bool ensureSockets()
{
    static std::once_flag flag;
    static bool ok = true;
    std::call_once(flag,
                   []()
                   {
#if defined(_WIN32)
                       WSADATA wsa;
                       ok = WSAStartup(MAKEWORD(2, 2), &wsa) == 0;
#else
                       std::signal(SIGPIPE, SIG_IGN);
                       ok = true;
#endif
                   });
    return ok;
}

void closeSocket(SocketHandle handle)
{
    if (handle == kInvalidSocket)
    {
        return;
    }
#if defined(_WIN32)
    closesocket(handle);
#else
    close(handle);
#endif
}

bool sendAll(SocketHandle handle, const std::string& data)
{
    size_t sent = 0;
    while (sent < data.size())
    {
        size_t remaining = data.size() - sent;
        int want = static_cast<int>(
            remaining > 65536 ? 65536 : remaining);
#if defined(_WIN32)
        int chunk = static_cast<int>(
            send(handle, data.data() + sent, want, 0));
#else
        int chunk = static_cast<int>(send(
            handle, data.data() + sent,
            static_cast<size_t>(static_cast<unsigned int>(want)),
            0));
#endif
        if (chunk <= 0)
        {
            return false;
        }
        sent += static_cast<size_t>(
            static_cast<unsigned int>(chunk));
    }
    return true;
}

std::string lowerCase(std::string text)
{
    for (char& c : text)
    {
        if (c >= 'A' && c <= 'Z')
        {
            c = static_cast<char>(c - 'A' + 'a');
        }
    }
    return text;
}

std::string trim(const std::string& text)
{
    size_t first = text.find_first_not_of(" \t\r\n");
    if (first == std::string::npos)
    {
        return "";
    }
    size_t last = text.find_last_not_of(" \t\r\n");
    return text.substr(first, last - first + 1);
}

void setRecvTimeout(SocketHandle handle, int timeout_sec)
{
    if (timeout_sec <= 0)
    {
        return;
    }
#if defined(_WIN32)
    DWORD ms = static_cast<DWORD>(timeout_sec) * 1000;
    setsockopt(handle, SOL_SOCKET, SO_RCVTIMEO,
               reinterpret_cast<const char*>(&ms), sizeof(ms));
    setsockopt(handle, SOL_SOCKET, SO_SNDTIMEO,
               reinterpret_cast<const char*>(&ms), sizeof(ms));
#else
    timeval tv;
    tv.tv_sec = timeout_sec;
    tv.tv_usec = 0;
    setsockopt(handle, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(handle, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
#endif
}

// Buffered reader over one socket: headers first, then a body
// framed by Content-Length, chunked encoding, or close.
class SocketReader
{
public:
    explicit SocketReader(SocketHandle handle)
        : handle_(handle)
    {
    }

    // Reads until the header terminator; returns the header block
    // without it and keeps any body bytes already received.
    bool readHeaderBlock(std::string& header)
    {
        while (true)
        {
            size_t end = buffer_.find("\r\n\r\n");
            if (end != std::string::npos)
            {
                header = buffer_.substr(0, end);
                buffer_.erase(0, end + 4);
                return true;
            }
            if (buffer_.size() > kMaxHeaderBytes)
            {
                return false;
            }
            if (!fill())
            {
                return false;
            }
        }
    }

    bool readExact(size_t count, std::string& out)
    {
        while (buffer_.size() < count)
        {
            if (!fill())
            {
                return false;
            }
        }
        out = buffer_.substr(0, count);
        buffer_.erase(0, count);
        return true;
    }

    // Reads one CRLF-terminated line (without the CRLF).
    bool readLine(std::string& line)
    {
        while (true)
        {
            size_t end = buffer_.find("\r\n");
            if (end != std::string::npos)
            {
                line = buffer_.substr(0, end);
                buffer_.erase(0, end + 2);
                return true;
            }
            if (buffer_.size() > kMaxHeaderBytes)
            {
                return false;
            }
            if (!fill())
            {
                return false;
            }
        }
    }

    // Delivers the next piece of an unframed (close-delimited)
    // body. Returns false at end of stream.
    bool readSome(std::string& piece)
    {
        if (!buffer_.empty())
        {
            piece = buffer_;
            buffer_.clear();
            return true;
        }
        char chunk[16384];
        int count = static_cast<int>(
            recv(handle_, chunk, sizeof(chunk), 0));
        if (count <= 0)
        {
            return false;
        }
        piece.assign(chunk, static_cast<size_t>(count));
        return true;
    }

private:
    bool fill()
    {
        char chunk[16384];
        int count = static_cast<int>(
            recv(handle_, chunk, sizeof(chunk), 0));
        if (count <= 0)
        {
            return false;
        }
        buffer_.append(chunk, static_cast<size_t>(count));
        return true;
    }

    SocketHandle handle_;
    std::string buffer_;
};

struct HeaderInfo
{
    std::map<std::string, std::string> headers;
    bool chunked = false;
    long long content_length = -1;
};

HeaderInfo parseHeaders(const std::string& header_block,
                        size_t first_line_end)
{
    HeaderInfo info;
    size_t pos = first_line_end + 2;
    while (pos < header_block.size())
    {
        size_t end = header_block.find("\r\n", pos);
        if (end == std::string::npos)
        {
            end = header_block.size();
        }
        std::string line = header_block.substr(pos, end - pos);
        pos = end + 2;
        size_t colon = line.find(':');
        if (colon == std::string::npos)
        {
            continue;
        }
        std::string name = lowerCase(trim(line.substr(0, colon)));
        std::string value = trim(line.substr(colon + 1));
        info.headers[name] = value;
    }
    auto encoding = info.headers.find("transfer-encoding");
    if (encoding != info.headers.end() &&
        lowerCase(encoding->second).find("chunked") !=
            std::string::npos)
    {
        info.chunked = true;
    }
    auto length = info.headers.find("content-length");
    if (length != info.headers.end())
    {
        try
        {
            info.content_length = std::stoll(length->second);
        }
        catch (const std::exception&)
        {
            info.content_length = -1;
        }
    }
    return info;
}

// Reads a framed body, delivering pieces to sink (or collecting
// when sink is empty). Returns false on transport error or when
// the sink asks to stop.
bool readBody(SocketReader& reader, const HeaderInfo& info,
              const std::function<bool(const std::string&)>& sink,
              std::string& collected)
{
    size_t total = 0;
    auto deliver = [&](const std::string& piece) -> bool
    {
        total += piece.size();
        if (total > kMaxBodyBytes)
        {
            return false;
        }
        if (sink)
        {
            return sink(piece);
        }
        collected += piece;
        return true;
    };

    if (info.chunked)
    {
        while (true)
        {
            std::string line;
            if (!reader.readLine(line))
            {
                return false;
            }
            size_t semi = line.find(';');
            std::string size_text = trim(line.substr(0, semi));
            long long size = 0;
            try
            {
                size = std::stoll(size_text, nullptr, 16);
            }
            catch (const std::exception&)
            {
                return false;
            }
            if (size == 0)
            {
                // Trailer lines until an empty line.
                while (true)
                {
                    std::string trailer;
                    if (!reader.readLine(trailer))
                    {
                        return false;
                    }
                    if (trailer.empty())
                    {
                        return true;
                    }
                }
            }
            if (size < 0 ||
                static_cast<unsigned long long>(size) >
                    kMaxBodyBytes)
            {
                return false;
            }
            std::string piece;
            if (!reader.readExact(static_cast<size_t>(size), piece))
            {
                return false;
            }
            std::string crlf;
            if (!reader.readExact(2, crlf))
            {
                return false;
            }
            if (!deliver(piece))
            {
                return false;
            }
        }
    }
    else if (info.content_length >= 0)
    {
        if (static_cast<unsigned long long>(info.content_length) >
            kMaxBodyBytes)
        {
            return false;
        }
        size_t remaining =
            static_cast<size_t>(info.content_length);
        while (remaining > 0)
        {
            size_t want = std::min<size_t>(remaining, 65536);
            std::string piece;
            if (!reader.readExact(want, piece))
            {
                return false;
            }
            remaining -= piece.size();
            if (!deliver(piece))
            {
                return false;
            }
        }
        return true;
    }
    else
    {
        std::string piece;
        while (reader.readSome(piece))
        {
            if (!deliver(piece))
            {
                return false;
            }
        }
        return true;
    }
}

const char* statusText(int status)
{
    if (status == 200)
    {
        return "200 OK";
    }
    else if (status == 400)
    {
        return "400 Bad Request";
    }
    else if (status == 401)
    {
        return "401 Unauthorized";
    }
    else if (status == 404)
    {
        return "404 Not Found";
    }
    else if (status == 413)
    {
        return "413 Payload Too Large";
    }
    else if (status == 500)
    {
        return "500 Internal Server Error";
    }
    else if (status == 502)
    {
        return "502 Bad Gateway";
    }
    else
    {
        return "503 Service Unavailable";
    }
}

SocketHandle connectTo(const std::string& host, int port,
                       int timeout_ms)
{
    if (!ensureSockets())
    {
        return kInvalidSocket;
    }
    SocketHandle handle = socket(AF_INET, SOCK_STREAM, 0);
    if (handle == kInvalidSocket)
    {
        return kInvalidSocket;
    }
    sockaddr_in address;
    std::memset(&address, 0, sizeof(address));
    address.sin_family = AF_INET;
    address.sin_port = htons(static_cast<unsigned short>(port));
    if (inet_pton(AF_INET, host.c_str(), &address.sin_addr) != 1)
    {
        closeSocket(handle);
        return kInvalidSocket;
    }
    if (timeout_ms <= 0)
    {
        if (connect(handle,
                    reinterpret_cast<sockaddr*>(&address),
                    sizeof(address)) != 0)
        {
            closeSocket(handle);
            return kInvalidSocket;
        }
        return handle;
    }
#if defined(_WIN32)
    unsigned long non_blocking = 1;
    ioctlsocket(handle, FIONBIO, &non_blocking);
#else
    int flags = fcntl(handle, F_GETFL, 0);
    fcntl(handle, F_SETFL, flags | O_NONBLOCK);
#endif
    int rc = connect(handle, reinterpret_cast<sockaddr*>(&address),
                     sizeof(address));
    if (rc != 0)
    {
        fd_set write_set;
        FD_ZERO(&write_set);
        FD_SET(handle, &write_set);
        timeval tv;
        tv.tv_sec = timeout_ms / 1000;
        tv.tv_usec = (timeout_ms % 1000) * 1000;
        int ready = select(static_cast<int>(handle) + 1, nullptr,
                           &write_set, nullptr, &tv);
        int socket_error = 0;
#if defined(_WIN32)
        int length = static_cast<int>(sizeof(socket_error));
        getsockopt(handle, SOL_SOCKET, SO_ERROR,
                   reinterpret_cast<char*>(&socket_error), &length);
#else
        socklen_t length = sizeof(socket_error);
        getsockopt(handle, SOL_SOCKET, SO_ERROR, &socket_error,
                   &length);
#endif
        if (ready <= 0 || socket_error != 0)
        {
            closeSocket(handle);
            return kInvalidSocket;
        }
    }
#if defined(_WIN32)
    unsigned long blocking = 0;
    ioctlsocket(handle, FIONBIO, &blocking);
#else
    fcntl(handle, F_SETFL, flags);
#endif
    return handle;
}

class SocketResponder : public HttpResponder
{
public:
    explicit SocketResponder(SocketHandle handle)
        : handle_(handle)
    {
    }

    bool send(int status, const std::string& content_type,
              const std::string& body,
              const std::string& extra_headers) override
    {
        std::string response =
            "HTTP/1.1 " + std::string(statusText(status)) +
            "\r\nContent-Type: " + content_type +
            "\r\nContent-Length: " + std::to_string(body.size()) +
            "\r\n" + extra_headers + "Connection: close\r\n\r\n" +
            body;
        return sendAll(handle_, response);
    }

    bool sendStreamHead(int status,
                        const std::string& content_type) override
    {
        std::string response =
            "HTTP/1.1 " + std::string(statusText(status)) +
            "\r\nContent-Type: " + content_type +
            "\r\nCache-Control: no-cache\r\n"
            "Connection: close\r\n\r\n";
        return sendAll(handle_, response);
    }

    bool write(const std::string& chunk) override
    {
        return sendAll(handle_, chunk);
    }

private:
    SocketHandle handle_;
};

bool readRequest(SocketHandle handle, HttpRequest& request)
{
    SocketReader reader(handle);
    std::string header_block;
    if (!reader.readHeaderBlock(header_block))
    {
        return false;
    }
    size_t first_end = header_block.find("\r\n");
    if (first_end == std::string::npos)
    {
        first_end = header_block.size();
    }
    std::string first_line = header_block.substr(0, first_end);
    size_t first_space = first_line.find(' ');
    size_t second_space = first_line.find(' ', first_space + 1);
    if (first_space == std::string::npos ||
        second_space == std::string::npos)
    {
        return false;
    }
    request.method = first_line.substr(0, first_space);
    std::string target = first_line.substr(
        first_space + 1, second_space - first_space - 1);
    size_t query_pos = target.find('?');
    if (query_pos == std::string::npos)
    {
        request.path = target;
        request.query = "";
    }
    else
    {
        request.path = target.substr(0, query_pos);
        request.query = target.substr(query_pos + 1);
    }
    HeaderInfo info = parseHeaders(header_block, first_end);
    request.headers = info.headers;

    auto expect = info.headers.find("expect");
    if (expect != info.headers.end() &&
        lowerCase(expect->second).find("100-continue") !=
            std::string::npos)
    {
        if (!sendAll(handle, "HTTP/1.1 100 Continue\r\n\r\n"))
        {
            return false;
        }
    }
    if (!info.chunked && info.content_length < 0)
    {
        request.body = "";
        return true; // no body framing: treat as empty
    }
    std::string collected;
    if (!readBody(reader, info, nullptr, collected))
    {
        return false;
    }
    request.body = collected;
    return true;
}

} // namespace

std::string HttpRequest::header(const std::string& name) const
{
    auto it = headers.find(lowerCase(name));
    if (it == headers.end())
    {
        return "";
    }
    return it->second;
}

HttpResponder::~HttpResponder()
{
}

struct HttpServer::Impl
{
    SocketHandle listener = kInvalidSocket;
};

HttpServer::HttpServer()
    : impl_(new Impl())
{
}

HttpServer::~HttpServer()
{
    closeSocket(impl_->listener);
    delete impl_;
}

bool HttpServer::listenOn(const std::string& host, int port,
                          std::string& error)
{
    if (!ensureSockets())
    {
        error = "socket subsystem failed to start";
        return false;
    }
    SocketHandle listener = socket(AF_INET, SOCK_STREAM, 0);
    if (listener == kInvalidSocket)
    {
        error = "socket() failed";
        return false;
    }
    int reuse = 1;
    setsockopt(listener, SOL_SOCKET, SO_REUSEADDR,
               reinterpret_cast<const char*>(&reuse), sizeof(reuse));
    sockaddr_in address;
    std::memset(&address, 0, sizeof(address));
    address.sin_family = AF_INET;
    address.sin_port = htons(static_cast<unsigned short>(port));
    if (inet_pton(AF_INET, host.c_str(), &address.sin_addr) != 1)
    {
        error = "bad host address: " + host;
        closeSocket(listener);
        return false;
    }
    if (bind(listener, reinterpret_cast<sockaddr*>(&address),
             sizeof(address)) != 0)
    {
        error = "bind failed on " + host + ":" +
                std::to_string(port) +
                " (already in use?)";
        closeSocket(listener);
        return false;
    }
    if (listen(listener, 64) != 0)
    {
        error = "listen failed";
        closeSocket(listener);
        return false;
    }
    impl_->listener = listener;
    error.clear();
    return true;
}

void HttpServer::serve(const Handler& handler,
                       std::atomic<bool>& stop)
{
    while (!stop.load())
    {
        fd_set read_set;
        FD_ZERO(&read_set);
        FD_SET(impl_->listener, &read_set);
        timeval tv;
        tv.tv_sec = 0;
        tv.tv_usec = 200 * 1000;
        int ready = select(static_cast<int>(impl_->listener) + 1,
                           &read_set, nullptr, nullptr, &tv);
        if (ready <= 0)
        {
            continue;
        }
        SocketHandle connection =
            accept(impl_->listener, nullptr, nullptr);
        if (connection == kInvalidSocket)
        {
            continue;
        }
        std::thread worker(
            [connection, handler]()
            {
                HttpRequest request;
                if (readRequest(connection, request))
                {
                    SocketResponder responder(connection);
                    try
                    {
                        handler(request, responder);
                    }
                    catch (const std::bad_alloc&)
                    {
                        std::cerr << "[router] out of memory "
                                     "handling request"
                                  << std::endl;
                        closeSocket(connection);
                        throw;
                    }
                    catch (const std::exception& e)
                    {
                        std::cerr << "[router] request handler "
                                     "exception: "
                                  << e.what() << std::endl;
                        responder.send(
                            500, "application/json",
                            std::string("{\"error\":{\"message\":"
                                        "\"internal error\"}}"),
                            "");
                    }
                }
                closeSocket(connection);
            });
        worker.detach();
    }
}

bool httpClientRequest(
    const std::string& host, int port, const std::string& method,
    const std::string& path, const std::string& body,
    const std::string& content_type, int timeout_sec,
    const std::function<bool(int, const std::string&)>& on_head,
    const std::function<bool(const std::string&)>& on_chunk,
    HttpClientResult& result)
{
    result = HttpClientResult{};
    int connect_timeout_ms =
        timeout_sec > 0 ? (std::min)(timeout_sec, 10) * 1000
                        : 10000;
    SocketHandle handle = connectTo(host, port, connect_timeout_ms);
    if (handle == kInvalidSocket)
    {
        result.error = "connect failed to " + host + ":" +
                       std::to_string(port);
        return false;
    }
    setRecvTimeout(handle, timeout_sec);

    std::string request = method + " " + path +
                          " HTTP/1.1\r\nHost: " + host + ":" +
                          std::to_string(port) +
                          "\r\nConnection: close\r\n";
    if (!body.empty() || method == "POST")
    {
        request += "Content-Type: " + content_type +
                   "\r\nContent-Length: " +
                   std::to_string(body.size()) + "\r\n";
    }
    request += "\r\n";
    request += body;
    if (!sendAll(handle, request))
    {
        result.error = "send failed to " + host + ":" +
                       std::to_string(port);
        closeSocket(handle);
        return false;
    }

    SocketReader reader(handle);
    std::string header_block;
    if (!reader.readHeaderBlock(header_block))
    {
        result.error = "no response from " + host + ":" +
                       std::to_string(port);
        closeSocket(handle);
        return false;
    }
    size_t first_end = header_block.find("\r\n");
    if (first_end == std::string::npos)
    {
        first_end = header_block.size();
    }
    std::string first_line = header_block.substr(0, first_end);
    size_t first_space = first_line.find(' ');
    if (first_space == std::string::npos)
    {
        result.error = "bad response line: " + first_line;
        closeSocket(handle);
        return false;
    }
    try
    {
        result.status =
            std::stoi(first_line.substr(first_space + 1));
    }
    catch (const std::exception&)
    {
        result.error = "bad response status: " + first_line;
        closeSocket(handle);
        return false;
    }
    HeaderInfo info = parseHeaders(header_block, first_end);
    auto type = info.headers.find("content-type");
    result.content_type =
        type == info.headers.end() ? "application/json"
                                   : type->second;

    bool stream = false;
    if (on_head && on_chunk)
    {
        stream = on_head(result.status, result.content_type);
    }
    std::string collected;
    bool body_ok = readBody(
        reader, info,
        stream ? on_chunk
               : std::function<bool(const std::string&)>(),
        collected);
    closeSocket(handle);
    // Record streaming even on failure: the head and any
    // chunks already reached the client, so the caller must
    // not append a second HTTP response to the open stream.
    result.streamed = stream;
    if (!body_ok)
    {
        result.error = "response body read failed from " + host +
                       ":" + std::to_string(port);
        return false;
    }
    result.ok = true;
    result.body = collected;
    return true;
}

bool tcpConnectable(const std::string& host, int port,
                    int timeout_ms)
{
    SocketHandle handle = connectTo(host, port, timeout_ms);
    if (handle == kInvalidSocket)
    {
        return false;
    }
    closeSocket(handle);
    return true;
}

} // namespace router
