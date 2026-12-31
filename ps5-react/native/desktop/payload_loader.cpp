// Copyright (C) 2026 half144 and PS5 React contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// Additional attribution term: see LICENSE-ATTRIBUTION.
// For the companion service's desktop test (tools/test_link_install.py): the "loader" is a test's own server,
// on the port PS5_REACT_TEST_LOADER names. Nothing but the request is sent. Without it, no loader answers.
#include "payload_loader.hpp"
#include <arpa/inet.h>
#include <cstdlib>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

namespace payload_loader {
int send(const char*, const std::string& request, int timeout_us, const char* what, std::string& error) {
  const char* port = std::getenv("PS5_REACT_TEST_LOADER");
  const int fd = port ? socket(AF_INET, SOCK_STREAM, 0) : -1;
  sockaddr_in address{};
  address.sin_family = AF_INET;
  address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  address.sin_port = htons(static_cast<std::uint16_t>(port ? std::atoi(port) : 0));
  if (fd >= 0) receive_timeout(fd, timeout_us);
  if (fd < 0 || connect(fd, reinterpret_cast<sockaddr*>(&address), sizeof address) || !write(fd, request.data(), request.size())) {
    if (fd >= 0) ::close(fd);
    error = std::string(what) + ": the payload loader on port 9021 did not answer; load an ELF loader and retry";
    return -1;
  }
  return fd;
}
int receive(int fd, char* data, std::size_t size) { return static_cast<int>(recv(fd, data, size, 0)); }
bool write(int fd, const char* data, std::size_t size) {
  while (size) {
    const ssize_t count = ::send(fd, data, size, 0);
    if (count <= 0) return false;
    data += count; size -= static_cast<std::size_t>(count);
  }
  return true;
}
void receive_timeout(int fd, int timeout_us) {
  const timeval wait{timeout_us / 1'000'000, timeout_us % 1'000'000};
  setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &wait, sizeof wait);
}
void close(int fd) { ::close(fd); }
}
