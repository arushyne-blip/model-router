// OpenAI-compatible HTTP entry point for the OpenVINO backend.
//
//   openvino-backend --model-id <id> --model-dir <dir>
//                    [--device GPU] [--host 127.0.0.1] [--port 8084]
//
// Serves GET /health, GET /v1/models and
// POST /v1/chat/completions (stream=true gives SSE chunks).
// Personal use, LAN only: bind to 127.0.0.1 unless the router in
// front handles authentication. Generation is serialized inside
// OpenVinoBackend; each connection runs on its own std::thread.

#include "router/openvino_backend.hpp"
#include <cstdio>
#include <cstring>
#include <functional>
#include <iostream>
#include <string>
#include <thread>

#if defined(_WIN32)
// windows.h (pulled in by winsock2.h) defines min/max macros
// unless NOMINMAX is set; they break std::min/std::max.
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
typedef SOCKET SocketHandle;
static const SocketHandle kInvalidSocket = INVALID_SOCKET;
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
typedef int SocketHandle;
static const SocketHandle kInvalidSocket = -1;
#endif

namespace
{

void closeSocket(SocketHandle socket_handle)
{
#if defined(_WIN32)
    closesocket(socket_handle);
#else
    close(socket_handle);
#endif
}

bool sendAll(SocketHandle socket_handle, const std::string& data)
{
    size_t sent = 0;
    while (sent < data.size())
    {
        size_t remaining = data.size() - sent;
        int want = static_cast<int>(
            remaining > 65536 ? 65536 : remaining);
#if defined(_WIN32)
        int chunk = static_cast<int>(
            send(socket_handle, data.data() + sent, want, 0));
#else
        int chunk = static_cast<int>(send(
            socket_handle, data.data() + sent,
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

bool readRequest(SocketHandle socket_handle, std::string& method,
                 std::string& path, std::string& body)
{
    std::string data;
    char buffer[8192];
    size_t header_end = std::string::npos;
    while (header_end == std::string::npos)
    {
        int count = static_cast<int>(
            recv(socket_handle, buffer, sizeof(buffer), 0));
        if (count <= 0)
        {
            return false;
        }
        data.append(buffer, static_cast<size_t>(count));
        header_end = data.find("\r\n\r\n");
        if (data.size() > 1024 * 1024)
        {
            return false;
        }
    }
    std::string header = data.substr(0, header_end);
    body = data.substr(header_end + 4);

    size_t first_space = header.find(' ');
    size_t second_space = header.find(' ', first_space + 1);
    if (first_space == std::string::npos ||
        second_space == std::string::npos)
    {
        return false;
    }
    method = header.substr(0, first_space);
    path = header.substr(first_space + 1, second_space - first_space - 1);

    size_t content_length = 0;
    std::string lowered = lowerCase(header);
    size_t length_pos = lowered.find("content-length:");
    if (length_pos != std::string::npos)
    {
        content_length = static_cast<size_t>(
            std::stoul(header.substr(length_pos + 15)));
    }
    while (body.size() < content_length)
    {
        int count = static_cast<int>(
            recv(socket_handle, buffer, sizeof(buffer), 0));
        if (count <= 0)
        {
            return false;
        }
        body.append(buffer, static_cast<size_t>(count));
    }
    body.resize(content_length);
    return true;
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
    else if (status == 404)
    {
        return "404 Not Found";
    }
    else
    {
        return "503 Service Unavailable";
    }
}

void sendJson(SocketHandle socket_handle, int status,
              const std::string& json)
{
    std::string response = "HTTP/1.1 " + std::string(statusText(status)) +
                           "\r\nContent-Type: application/json\r\n"
                           "Content-Length: " +
                           std::to_string(json.size()) +
                           "\r\nConnection: close\r\n\r\n" + json;
    sendAll(socket_handle, response);
}

bool wantsStream(const std::string& body)
{
    // The codec parses the flag properly; this only decides the
    // response framing before generation starts.
    router::OpenAiCodec codec;
    router::ChatRequest request;
    std::string error;
    if (!codec.parseChatRequest(body, request, error))
    {
        return false;
    }
    return request.stream;
}

void handleConnection(SocketHandle socket_handle,
                      router::OpenVinoBackend& backend)
{
    std::string method;
    std::string path;
    std::string body;
    if (!readRequest(socket_handle, method, path, body))
    {
        std::cerr << "[openvino-backend] unreadable request"
                  << std::endl;
        closeSocket(socket_handle);
        return;
    }
    if (path != "/health")
    {
        // Flushed per request: stdout/stderr go to a log
        // file, and a crash or TerminateJobObject must not
        // take the trace with it (0-byte log, 2026-12-31).
        std::cerr << "[openvino-backend] " << method << " "
                  << path << " body_bytes=" << body.size()
                  << std::endl;
    }
    std::string response;
    if (method == "GET" && path == "/health")
    {
        int status = backend.handleHealth(response);
        sendJson(socket_handle, status, response);
    }
    else if (method == "GET" && path == "/v1/models")
    {
        int status = backend.handleModels(response);
        sendJson(socket_handle, status, response);
    }
    else if (method == "POST" && path == "/v1/chat/completions" &&
             wantsStream(body))
    {
        // Validate first through the non-streaming error path: if
        // the model is not loaded, answer plain JSON, not SSE.
        std::string health;
        if (backend.handleHealth(health) != 200)
        {
            int status = backend.handleChat(body, response);
            sendJson(socket_handle, status, response);
        }
        else
        {
            std::string header =
                "HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\n"
                "Cache-Control: no-cache\r\nConnection: close\r\n\r\n";
            if (sendAll(socket_handle, header))
            {
                auto on_chunk = [socket_handle](const std::string& chunk)
                {
                    return sendAll(socket_handle, chunk);
                };
                backend.handleChatStream(body, on_chunk, response);
            }
        }
    }
    else if (method == "POST" && path == "/v1/chat/completions")
    {
        int status = backend.handleChat(body, response);
        sendJson(socket_handle, status, response);
    }
    else
    {
        router::OpenAiCodec codec;
        sendJson(socket_handle, 404,
                 codec.errorJson("not found: " + method + " " + path,
                                 "invalid_request_error", "not_found"));
    }
    closeSocket(socket_handle);
}

std::string argValue(int argc, char** argv, const std::string& name,
                     const std::string& fallback)
{
    for (int i = 1; i + 1 < argc; i++)
    {
        if (name == argv[i])
        {
            return argv[i + 1];
        }
    }
    return fallback;
}

} // namespace

int main(int argc, char** argv)
{
    // Log to a file, not a terminal: without unit buffering
    // every line sits in the stream buffer and is lost when
    // the router terminates this process or it crashes.
    std::cout << std::unitbuf;
    std::cerr << std::unitbuf;
    std::string model_id = argValue(argc, argv, "--model-id", "");
    std::string model_dir = argValue(argc, argv, "--model-dir", "");
    std::string device = argValue(argc, argv, "--device", "GPU");
    std::string host = argValue(argc, argv, "--host", "127.0.0.1");
    int port = std::stoi(argValue(argc, argv, "--port", "8084"));
    if (model_id.empty() || model_dir.empty())
    {
        std::cerr << "usage: openvino-backend --model-id <id> "
                     "--model-dir <dir> [--device GPU] "
                     "[--host 127.0.0.1] [--port 8084]\n";
        return 2;
    }

    std::cerr << "[openvino-backend] starting model-id="
              << model_id << " model-dir=" << model_dir
              << " device=" << device << " host=" << host
              << " port=" << port << std::endl;
    router::OpenVinoBackend backend(model_id,
                                    router::makeOpenVinoEngine());
    std::string error;
    if (!backend.load(model_dir, device, error))
    {
        std::cerr << "model load failed: " << error << std::endl;
        return 1;
    }
    std::cout << "loaded " << model_id << " on " << device
              << std::endl;

#if defined(_WIN32)
    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0)
    {
        std::cerr << "WSAStartup failed\n";
        return 1;
    }
#endif
    SocketHandle listener = socket(AF_INET, SOCK_STREAM, 0);
    if (listener == kInvalidSocket)
    {
        std::cerr << "socket failed\n";
        return 1;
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
        std::cerr << "bad host: " << host << "\n";
        closeSocket(listener);
        return 1;
    }
    if (bind(listener, reinterpret_cast<sockaddr*>(&address),
             sizeof(address)) != 0)
    {
        std::cerr << "bind failed on " << host << ":" << port << "\n";
        closeSocket(listener);
        return 1;
    }
    if (listen(listener, 16) != 0)
    {
        std::cerr << "listen failed\n";
        closeSocket(listener);
        return 1;
    }
    std::cout << "listening on http://" << host << ":" << port
              << "/v1/chat/completions" << std::endl;
    while (true)
    {
        SocketHandle connection = accept(listener, nullptr, nullptr);
        if (connection == kInvalidSocket)
        {
            continue;
        }
        std::thread worker(handleConnection, connection,
                           std::ref(backend));
        worker.detach();
    }
}
