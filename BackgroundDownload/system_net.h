// Directs the socket functions to the network stack for system callers, which
// does not depend on the running title.
#pragma once
#include <xtl.h>
#include <winsockx.h>

static const DWORD SYSTEM_CALLER = 2;

extern "C"
{
    SOCKET NetDll_socket(DWORD caller, int family, int type, int protocol);
    int NetDll_closesocket(DWORD caller, SOCKET socket);
    int NetDll_ioctlsocket(DWORD caller, SOCKET socket, long command, unsigned long* value);
    int NetDll_setsockopt(DWORD caller, SOCKET socket, int level, int option, const char* value, int size);
    int NetDll_getpeername(DWORD caller, SOCKET socket, sockaddr* address, int* size);
    int NetDll_connect(DWORD caller, SOCKET socket, const sockaddr* address, int size);
    int NetDll_select(DWORD caller, int count, fd_set* read, fd_set* write, fd_set* except, const timeval* timeout);
    int NetDll_recv(DWORD caller, SOCKET socket, char* buffer, int size, int flags);
    int NetDll_send(DWORD caller, SOCKET socket, const char* buffer, int size, int flags);
    int NetDll_WSAGetLastError();
    unsigned long NetDll_inet_addr(const char* text);
    int NetDll_XNetDnsLookup(DWORD caller, const char* host, WSAEVENT event, XNDNS** dns);
    int NetDll_XNetDnsRelease(DWORD caller, XNDNS* dns);
    void XeCryptRandom(BYTE* buffer, DWORD size);
}

#define socket(...) NetDll_socket(SYSTEM_CALLER, __VA_ARGS__)
#define closesocket(...) NetDll_closesocket(SYSTEM_CALLER, __VA_ARGS__)
#define ioctlsocket(...) NetDll_ioctlsocket(SYSTEM_CALLER, __VA_ARGS__)
#define setsockopt(...) NetDll_setsockopt(SYSTEM_CALLER, __VA_ARGS__)
#define getpeername(...) NetDll_getpeername(SYSTEM_CALLER, __VA_ARGS__)
#define connect(...) NetDll_connect(SYSTEM_CALLER, __VA_ARGS__)
#define select(...) NetDll_select(SYSTEM_CALLER, __VA_ARGS__)
#define recv(...) NetDll_recv(SYSTEM_CALLER, __VA_ARGS__)
#define send(...) NetDll_send(SYSTEM_CALLER, __VA_ARGS__)
#define inet_addr(...) NetDll_inet_addr(__VA_ARGS__)
#define WSAGetLastError() NetDll_WSAGetLastError()
#define XNetDnsLookup(...) NetDll_XNetDnsLookup(SYSTEM_CALLER, __VA_ARGS__)
#define XNetDnsRelease(...) NetDll_XNetDnsRelease(SYSTEM_CALLER, __VA_ARGS__)

typedef int socklen_t;

// Without this option, a socket can reach only Xbox Live security gateways.
inline bool MarkInsecure(SOCKET handle)
{
    static const int SO_MARKINSECURE = 0x5801;
    const BOOL enable = TRUE;
    return setsockopt(handle, SOL_SOCKET, SO_MARKINSECURE, (const char*)&enable, sizeof enable) == 0;
}
