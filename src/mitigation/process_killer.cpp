#include "http_server.hpp"
#include <arpa/inet.h>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

namespace blackbox::api {

HTTPServer::HTTPServer(int port) : port_(port) {}

HTTPServer::~HTTPServer() {
    stop();
}

void HTTPServer::start() {
    if (running_.exchange(true)) {
        return;
    }
    if (port_ <= 0 || port_ > 65535) {
        std::cerr << "[HTTP Server] Invalid port: " << port_ << std::endl;
        running_ = false;
        return;
    }

    server_thread_ = std::thread([this]() {
        int server_fd = socket(AF_INET, SOCK_STREAM, 0);
        if (server_fd < 0) {
            std::cerr << "[HTTP Server] Failed to create socket." << std::endl;
            running_ = false;
            return;
        }

        int opt = 1;
        setsockopt(server_fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_addr.s_addr = INADDR_ANY;
        if (const char* bind_ip = std::getenv("BLACKBOX_HTTP_BIND"); bind_ip && *bind_ip) {
            struct in_addr parsed{};
            if (inet_pton(AF_INET, bind_ip, &parsed) == 1) {
                address.sin_addr = parsed;
            }
        }
        address.sin_port = htons(static_cast<uint16_t>(port_));

        if (bind(server_fd, reinterpret_cast<struct sockaddr*>(&address), sizeof(address)) < 0) {
            std::cerr << "[HTTP Server] Bind failed on port " << port_ << std::endl;
            close(server_fd);
            running_ = false;
            return;
        }

        if (listen(server_fd, 16) < 0) {
            std::cerr << "[HTTP Server] Listen failed on port " << port_ << std::endl;
            close(server_fd);
            running_ = false;
            return;
        }

        std::cout << "[HTTP Server] Air-Gapped Web Dashboard active on port: " << port_ << std::endl;

        static constexpr char kBody[] = "{\"status\":\"blackbox_active\"}";
        static constexpr char kResponse[] =
            "HTTP/1.1 200 OK\r\n"
            "Content-Type: application/json\r\n"
            "Content-Length: 28\r\n"
            "Connection: close\r\n\r\n"
            "{\"status\":\"blackbox_active\"}";
        (void)kBody;

        while (running_) {
            struct pollfd pfd{};
            pfd.fd = server_fd;
            pfd.events = POLLIN;
            int pr = poll(&pfd, 1, 150);
            if (pr <= 0) {
                continue;
            }
            if ((pfd.revents & POLLIN) == 0) {
                continue;
            }

            int new_socket = accept(server_fd, nullptr, nullptr);
            if (new_socket >= 0) {
                send(new_socket, kResponse, std::strlen(kResponse), MSG_NOSIGNAL);
                close(new_socket);
            }
        }
        close(server_fd);
    });
}

void HTTPServer::stop() {
    running_ = false;
    if (server_thread_.joinable()) {
        server_thread_.join();
    }
}

} // namespace blackbox::api