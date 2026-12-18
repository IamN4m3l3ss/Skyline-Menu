#pragma once
// The Winsock names debug/mcp.cpp uses, as POSIX sockets (PengVIn dev build).
#include <arpa/inet.h>
#include <cerrno>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

using SOCKET = int;
#define INVALID_SOCKET (-1)
#define SOCKET_ERROR (-1)
#define SD_BOTH SHUT_RDWR
#define SO_EXCLUSIVEADDRUSE SO_REUSEADDR  // a closed core's port is free again at once
#define MAKEWORD(a, b) ((a) | ((b) << 8))
struct WSADATA {
    int unused;
};
inline int WSAStartup(int, WSADATA*) { return 0; }
inline int WSACleanup() { return 0; }
inline int WSAGetLastError() { return errno; }
inline int closesocket(SOCKET s) { return close(s); }
