#include "net_stream.h"
#include "chacha20_poly1305.h"
#include <string.h>

#pragma warning(disable : 4127) // FD_ZERO and FD_SET contain do ... while (0).

static const DWORD CONNECT_TIMEOUT_MS = 15 * 1000;
static const DWORD IDLE_TIMEOUT_MS = 60 * 1000;
static const DWORD WAIT_SLICE_MS = 50; // Delay of a cancel
static const DWORD MAX_RECEIVE_BUFFER_SIZE = 255 * 1024; // The network stack permits no more.

static DWORD g_totalReceiveBufferSize = 128 * 1024; // Fits in the original packet pool.

static const DownloadOutcome SUCCESS = { BGDL_FAILURE_NONE, 0 };

static DownloadOutcome Failure(BGDL_FAILURE failure, DWORD detail)
{
    const DownloadOutcome outcome = { failure, detail };
    return outcome;
}

static DownloadOutcome SocketFailure()
{
    return Failure(BGDL_FAILURE_NETWORK, WSAGetLastError());
}

void SetTotalReceiveBufferSize(DWORD size)
{
    g_totalReceiveBufferSize = size;
}

NetStream::NetStream() : m_callback(NULL), m_context(NULL), m_socket(INVALID_SOCKET), m_secure(false),
      m_receiveBufferSize(0)
{
}

NetStream::~NetStream()
{
    Close();
}

void NetStream::SetCallback(ContinueCallback callback, void* context)
{
    m_callback = callback;
    m_context = context;
}

void NetStream::Close()
{
    CloseSocket();
    memset(&m_tls, 0, sizeof m_tls);
}

void NetStream::CloseSocket()
{
    if (m_socket != INVALID_SOCKET)
        closesocket(m_socket);
    m_socket = INVALID_SOCKET;
}

DownloadOutcome NetStream::Resolve(const char* host, IN_ADDR (&addresses)[8], DWORD* count)
{
    // XNetDnsLookup does not accept numeric addresses.
    addresses[0].s_addr = inet_addr(host);
    if (addresses[0].s_addr != INADDR_NONE)
    {
        *count = 1;
        return SUCCESS;
    }

    XNDNS* dns = NULL;
    const int error = XNetDnsLookup(host, NULL, &dns);
    if (error != 0)
        return Failure(BGDL_FAILURE_NETWORK, error);
    DownloadOutcome outcome = SUCCESS;
    const DWORD start = GetTickCount();
    while (dns->iStatus == WSAEINPROGRESS && outcome.failure == BGDL_FAILURE_NONE)
    {
        if (!m_callback(m_context))
            outcome = Failure(BGDL_FAILURE_CANCELED, 0);
        else if (GetTickCount() - start >= CONNECT_TIMEOUT_MS)
            outcome = Failure(BGDL_FAILURE_NETWORK, WSAETIMEDOUT);
        else
            Sleep(10);
    }
    if (outcome.failure == BGDL_FAILURE_NONE && dns->iStatus != 0)
        outcome = Failure(BGDL_FAILURE_NETWORK, dns->iStatus);
    if (outcome.failure == BGDL_FAILURE_NONE)
    {
        *count = dns->cina < 8 ? dns->cina : 8;
        memcpy(addresses, dns->aina, *count * sizeof *addresses);
        if (*count == 0)
            outcome = Failure(BGDL_FAILURE_NETWORK, WSAHOST_NOT_FOUND);
    }
    XNetDnsRelease(dns);
    return outcome;
}

// start is the time of the last transfer on the socket.
DownloadOutcome NetStream::WaitForSocket(bool writable, DWORD start)
{
    const DWORD timeout = writable ? CONNECT_TIMEOUT_MS : IDLE_TIMEOUT_MS;
    for (;;)
    {
        if (!m_callback(m_context))
            return Failure(BGDL_FAILURE_CANCELED, 0);
        fd_set ready, failed;
        FD_ZERO(&ready);
        FD_ZERO(&failed);
        FD_SET(m_socket, &ready);
        FD_SET(m_socket, &failed);
        timeval slice = { 0, WAIT_SLICE_MS * 1000 };
        // Urgent data also sets the failed state, but recv does not return it.
        const int count = select((int)m_socket + 1, writable ? NULL : &ready, writable ? &ready : NULL,
            writable ? &failed : NULL, &slice);
        if (count == SOCKET_ERROR)
            return SocketFailure();
        if (count > 0)
            return SUCCESS;
        if (GetTickCount() - start >= timeout)
            return Failure(BGDL_FAILURE_NETWORK, WSAETIMEDOUT);
    }
}

DownloadOutcome NetStream::Connect(const IN_ADDR& address, WORD port)
{
    m_socket = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (m_socket == INVALID_SOCKET)
        return SocketFailure();
    unsigned long nonblocking = 1;
    if (!MarkInsecure(m_socket) || ioctlsocket(m_socket, FIONBIO, &nonblocking) != 0)
        return SocketFailure();
    // A failure only makes the transfer slower.
    setsockopt(m_socket, SOL_SOCKET, SO_RCVBUF, (const char*)&m_receiveBufferSize, sizeof m_receiveBufferSize);

    sockaddr_in target;
    memset(&target, 0, sizeof target);
    target.sin_family = AF_INET;
    target.sin_port = htons(port);
    target.sin_addr = address;
    if (connect(m_socket, (const sockaddr*)&target, sizeof target) == 0)
        return SUCCESS;
    if (WSAGetLastError() != WSAEWOULDBLOCK)
        return SocketFailure();
    const DownloadOutcome outcome = WaitForSocket(true, GetTickCount());
    if (outcome.failure != BGDL_FAILURE_NONE)
        return outcome;
    // The console has no SO_ERROR option to read the result of connect.
    socklen_t size = sizeof target;
    return getpeername(m_socket, (sockaddr*)&target, &size) == 0 ? SUCCESS : SocketFailure();
}

DownloadOutcome NetStream::ConnectToAny(const IN_ADDR* addresses, DWORD count, WORD port)
{
    DownloadOutcome outcome = Failure(BGDL_FAILURE_NETWORK, WSAHOST_NOT_FOUND);
    for (DWORD i = 0; i < count && outcome.failure == BGDL_FAILURE_NETWORK; ++i)
    {
        CloseSocket();
        outcome = Connect(addresses[i], port);
    }
    return outcome;
}

// A server that accepts none of the offered ciphers sends an alert or closes
// the connection.
static bool RefusedByServer(const DownloadOutcome& outcome)
{
    return (outcome.failure == BGDL_FAILURE_TLS && outcome.detail >= BR_ERR_RECV_FATAL_ALERT
               && outcome.detail < BR_ERR_SEND_FATAL_ALERT)
        || outcome.failure == BGDL_FAILURE_INCOMPLETE
        || (outcome.failure == BGDL_FAILURE_NETWORK && outcome.detail == WSAECONNRESET);
}

DownloadOutcome NetStream::Open(const char* host, WORD port, bool secure, DWORD connections)
{
    Close();
    m_receiveBufferSize = g_totalReceiveBufferSize / connections;
    if (m_receiveBufferSize > MAX_RECEIVE_BUFFER_SIZE)
        m_receiveBufferSize = MAX_RECEIVE_BUFFER_SIZE;
    m_secure = secure;
    IN_ADDR addresses[8];
    DWORD count = 0;
    DownloadOutcome outcome = Resolve(host, addresses, &count);
    if (outcome.failure != BGDL_FAILURE_NONE)
        return outcome;
    outcome = ConnectToAny(addresses, count, port);
    if (outcome.failure != BGDL_FAILURE_NONE || !secure)
        return outcome;
    // Many servers select AES if they can, but the console is several times
    // faster with ChaCha20.
    outcome = StartTls(host, OFFER_CHACHA20);
    if (!RefusedByServer(outcome))
        return outcome;
    outcome = ConnectToAny(addresses, count, port);
    return outcome.failure == BGDL_FAILURE_NONE ? StartTls(host, OFFER_ALL) : outcome;
}

DownloadOutcome NetStream::Receive(void* buffer, DWORD size, DWORD* received)
{
    const DWORD start = GetTickCount();
    for (;;)
    {
        if (!m_callback(m_context))
            return Failure(BGDL_FAILURE_CANCELED, 0);
        const int count = recv(m_socket, (char*)buffer, size, 0);
        if (count >= 0)
        {
            *received = count;
            return SUCCESS;
        }
        if (WSAGetLastError() != WSAEWOULDBLOCK)
            return SocketFailure();
        const DownloadOutcome outcome = WaitForSocket(false, start);
        if (outcome.failure != BGDL_FAILURE_NONE)
            return outcome;
    }
}

DownloadOutcome NetStream::Send(const void* data, DWORD size, DWORD* sent)
{
    const DWORD start = GetTickCount();
    for (;;)
    {
        const int count = send(m_socket, (const char*)data, size, 0);
        if (count >= 0)
        {
            *sent = count;
            return SUCCESS;
        }
        if (WSAGetLastError() != WSAEWOULDBLOCK)
            return SocketFailure();
        const DownloadOutcome outcome = WaitForSocket(true, start);
        if (outcome.failure != BGDL_FAILURE_NONE)
            return outcome;
    }
}

DownloadOutcome NetStream::StartTls(const char* host, CipherOffer offer)
{
    br_ssl_engine_context* const engine = &m_tls.client.eng;
    // The BearSSL copy of Omni360 leaves this call out of br_ssl_client_init_full.
    br_x509_minimal_init(&m_tls.x509, &br_sha256_vtable, g_trustAnchors, g_trustAnchorCount);
    br_ssl_client_init_full(&m_tls.client, &m_tls.x509, g_trustAnchors, g_trustAnchorCount);
    SetVectorChaCha20Poly1305(engine);
    if (offer == OFFER_CHACHA20)
    {
        static const uint16_t SUITES[] =
        {
            BR_TLS_ECDHE_ECDSA_WITH_CHACHA20_POLY1305_SHA256,
            BR_TLS_ECDHE_RSA_WITH_CHACHA20_POLY1305_SHA256,
        };
        br_ssl_engine_set_suites(engine, SUITES, sizeof SUITES / sizeof *SUITES);
    }
    br_ssl_engine_set_buffer(engine, m_tls.buffer, sizeof m_tls.buffer, 1);

    FILETIME now;
    GetSystemTimeAsFileTime(&now);
    const ULONGLONG seconds = ((ULONGLONG)now.dwHighDateTime << 32 | now.dwLowDateTime) / 10000000;
    const DWORD DAYS_TO_1601 = 584754; // From the first day of year 0
    br_x509_minimal_set_time(&m_tls.x509, DAYS_TO_1601 + (DWORD)(seconds / 86400), (DWORD)(seconds % 86400));

    BYTE seed[32];
    XeCryptRandom(seed, sizeof seed);
    br_ssl_engine_inject_entropy(engine, seed, sizeof seed);
    if (!br_ssl_client_reset(&m_tls.client, host, 0))
        return Failure(BGDL_FAILURE_TLS, br_ssl_engine_last_error(engine));

    bool closed;
    const DownloadOutcome outcome = RunTls(BR_SSL_SENDAPP, &closed);
    return outcome.failure == BGDL_FAILURE_NONE && closed ? Failure(BGDL_FAILURE_INCOMPLETE, 0) : outcome;
}

// Transfers records until the engine has one of the wanted states and nothing
// to send. *closed is true after a regular end of the TLS connection.
DownloadOutcome NetStream::RunTls(unsigned wanted, bool* closed)
{
    br_ssl_engine_context* const engine = &m_tls.client.eng;
    *closed = false;
    for (;;)
    {
        const unsigned state = br_ssl_engine_current_state(engine);
        DownloadOutcome outcome;
        DWORD count = 0;
        size_t size;
        if (state & BR_SSL_CLOSED)
        {
            const int error = br_ssl_engine_last_error(engine);
            *closed = error == BR_ERR_OK;
            return *closed ? SUCCESS : Failure(BGDL_FAILURE_TLS, error);
        }
        if (state & BR_SSL_SENDREC)
        {
            const BYTE* const record = br_ssl_engine_sendrec_buf(engine, &size);
            outcome = Send(record, (DWORD)size, &count);
            if (outcome.failure != BGDL_FAILURE_NONE)
                return outcome;
            br_ssl_engine_sendrec_ack(engine, count);
            continue;
        }
        if (state & wanted)
            return SUCCESS;
        BYTE* const record = br_ssl_engine_recvrec_buf(engine, &size);
        if (!record)
            return Failure(BGDL_FAILURE_TLS, BR_ERR_BAD_STATE);
        outcome = Receive(record, (DWORD)size, &count);
        if (outcome.failure != BGDL_FAILURE_NONE)
            return outcome;
        // Without a closure alert, an attacker can have cut off the data.
        if (count == 0)
            return Failure(BGDL_FAILURE_INCOMPLETE, 0);
        br_ssl_engine_recvrec_ack(engine, count);
    }
}

DownloadOutcome NetStream::Read(void* buffer, DWORD size, DWORD* received)
{
    if (!m_secure)
        return Receive(buffer, size, received);
    *received = 0;
    bool closed;
    const DownloadOutcome outcome = RunTls(BR_SSL_RECVAPP, &closed);
    if (outcome.failure != BGDL_FAILURE_NONE || closed)
        return outcome;
    size_t available;
    const BYTE* const data = br_ssl_engine_recvapp_buf(&m_tls.client.eng, &available);
    *received = available < size ? (DWORD)available : size;
    memcpy(buffer, data, *received);
    br_ssl_engine_recvapp_ack(&m_tls.client.eng, *received);
    return SUCCESS;
}

DownloadOutcome NetStream::Write(const void* data, DWORD size)
{
    const BYTE* p = (const BYTE*)data;
    while (size != 0)
    {
        DWORD count = 0;
        DownloadOutcome outcome;
        if (m_secure)
        {
            bool closed;
            outcome = RunTls(BR_SSL_SENDAPP, &closed);
            if (outcome.failure == BGDL_FAILURE_NONE && closed)
                outcome = Failure(BGDL_FAILURE_INCOMPLETE, 0);
            if (outcome.failure != BGDL_FAILURE_NONE)
                return outcome;
            size_t space;
            BYTE* const record = br_ssl_engine_sendapp_buf(&m_tls.client.eng, &space);
            count = space < size ? (DWORD)space : size;
            memcpy(record, p, count);
            br_ssl_engine_sendapp_ack(&m_tls.client.eng, count);
            // The next RunTls sends the record.
            br_ssl_engine_flush(&m_tls.client.eng, 0);
        }
        else
            outcome = Send(p, size, &count);
        if (outcome.failure != BGDL_FAILURE_NONE)
            return outcome;
        p += count;
        size -= count;
    }
    return SUCCESS;
}
