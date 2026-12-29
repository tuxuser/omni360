// Controls how much data the servers can send at a time. A fast server sends in
// bursts, and the network loses what the 100 Mbit/s port of the console cannot
// take. A distant server needs many seconds to recover from a loss. Therefore
// each connection starts with a small window that grows with the received data,
// and the acknowledgments that open the windows are spaced at the rate of the port.
#pragma once
#include <xtl.h>

struct AckFrame
{
    DWORD size;
    BYTE data[116]; // The longest headers of Ethernet, IP without options and TCP
};

// Times are in microseconds. The caller prevents concurrent calls.
class AckPacer
{
public:
    // Bytes of data per ms. The port can receive 11800, but higher rates lose more
    // data and give less throughput from archive.org.
    static const DWORD FULL_RATE = 8000;
    static const DWORD FIRST_WINDOW = 8 * 1024; // Holds the certificates of most servers
    static const DWORD CAPACITY = 768;

    void Start();
    // Handles a frame that the console sends and can reduce the window in it.
    // Returns true if the frame must wait. Take provides it later.
    bool Hold(BYTE* frame, DWORD size, ULONGLONG time);
    // Returns false if no frame is due.
    bool Take(ULONGLONG time, AckFrame* frame);

private:
    struct Flow
    {
        DWORD address;
        DWORD ports;
        bool controlled; // The start of the connection was seen.
        bool hasEdge;
        DWORD shift; // Of the window field
        DWORD window; // Permitted size
        DWORD acknowledged;
        DWORD edge; // The sequence number up to which the server can send
    };
    struct Entry
    {
        AckFrame frame;
        DWORD permitted; // Bytes that the server can send because of it
    };
    static const DWORD FLOW_COUNT = 32;

    Flow* FindFlow(const BYTE* ip);
    void StartFlow(BYTE* ip, DWORD headerSize);
    DWORD Permit(Flow* flow, BYTE* tcp, bool canOpen);
    void Charge(DWORD bytes, ULONGLONG time, DWORD unusedUs);

    ULONGLONG m_next; // When the port has received the permitted data
    DWORD m_first;
    DWORD m_count;
    DWORD m_nextFlow;
    Flow m_flows[FLOW_COUNT];
    Entry m_entries[CAPACITY];
};
