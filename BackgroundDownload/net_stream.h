#pragma once
#include <system_net.h> // The host tests replace this header.
#include "download_queue.h"
#pragma warning(push, 1)
#include "inc/bearssl.h"
#pragma warning(pop)

// Defined in trust_anchors.cpp.
extern const br_x509_trust_anchor* const g_trustAnchors;
extern const size_t g_trustAnchorCount;

// Called repeatedly while the stream waits. Returns false to cancel.
typedef bool (*ContinueCallback)(void* context);

struct TlsState
{
    br_ssl_client_context client;
    br_x509_minimal_context x509;
    BYTE buffer[BR_SSL_BUFSIZE_BIDI];
};

// For all streams that are open at the same time. Applies to the next Open.
void SetTotalReceiveBufferSize(DWORD size);

// A TCP connection, optionally with TLS. An instance is too large for the stack.
class NetStream
{
public:
    NetStream();
    ~NetStream();
    void SetCallback(ContinueCallback callback, void* context);
    // Closes the previous connection. All open connections share the memory for
    // received data. Without enough of it, the system drops most of the packets.
    DownloadOutcome Open(const char* host, WORD port, bool secure, DWORD connections);
    // *received is 0 at the end of the stream.
    DownloadOutcome Read(void* buffer, DWORD size, DWORD* received);
    DownloadOutcome Write(const void* data, DWORD size);
    void Close();

private:
    enum CipherOffer { OFFER_CHACHA20, OFFER_ALL };

    NetStream(const NetStream&);
    void operator=(const NetStream&);

    DownloadOutcome Resolve(const char* host, IN_ADDR (&addresses)[8], DWORD* count);
    DownloadOutcome Connect(const IN_ADDR& address, WORD port);
    DownloadOutcome ConnectToAny(const IN_ADDR* addresses, DWORD count, WORD port);
    DownloadOutcome WaitForSocket(bool writable, DWORD start);
    DownloadOutcome Receive(void* buffer, DWORD size, DWORD* received);
    DownloadOutcome Send(const void* data, DWORD size, DWORD* sent);
    DownloadOutcome StartTls(const char* host, CipherOffer offer);
    DownloadOutcome RunTls(unsigned wanted, bool* closed);
    void CloseSocket();

    ContinueCallback m_callback;
    void* m_context;
    SOCKET m_socket;
    bool m_secure;
    DWORD m_receiveBufferSize;
    TlsState m_tls;
};
