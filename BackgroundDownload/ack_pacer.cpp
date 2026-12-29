#include "ack_pacer.h"
#include <string.h>

static const DWORD ETHERNET_SIZE = 14;
static const DWORD IP_SIZE = 20;
static const DWORD TCP_SIZE = 20;
// The network stores only about 40 KB for the port.
static const DWORD MAX_BURST_US = 500;
static const DWORD MAX_TIMER_DELAY_US = 2100;

static const BYTE FLAG_FIN = 0x01;
static const BYTE FLAG_SYN = 0x02;
static const BYTE FLAG_RST = 0x04;
static const BYTE FLAG_ACK = 0x10;

static DWORD Read16(const BYTE* data)
{
    return data[0] << 8 | data[1];
}

static DWORD Read32(const BYTE* data)
{
    return Read16(data) << 16 | Read16(data + 2);
}

static void Write16(BYTE* data, DWORD value)
{
    data[0] = (BYTE)(value >> 8);
    data[1] = (BYTE)value;
}

static void WriteWindow(BYTE* tcp, DWORD field)
{
    BYTE* const window = tcp + 14;
    BYTE* const checksum = tcp + 16;
    // RFC 1624
    DWORD sum = (~Read16(checksum) & 0xFFFF) + (~Read16(window) & 0xFFFF) + field;
    sum = (sum & 0xFFFF) + (sum >> 16);
    sum = (sum & 0xFFFF) + (sum >> 16);
    Write16(window, field);
    Write16(checksum, ~sum & 0xFFFF);
}

static DWORD ReadShift(const BYTE* tcp, DWORD headerSize)
{
    static const BYTE END = 0, PADDING = 1, WINDOW_SCALE = 3;
    for (DWORD i = TCP_SIZE; i + 2 < headerSize && tcp[i] != END;)
    {
        if (tcp[i] == WINDOW_SCALE)
            return tcp[i + 2];
        if (tcp[i] != PADDING && tcp[i + 1] < 2)
            break;
        i += tcp[i] == PADDING ? 1 : tcp[i + 1];
    }
    return 0; // The option is absent, so the field contains the size.
}

void AckPacer::Start()
{
    memset(this, 0, sizeof *this);
}

AckPacer::Flow* AckPacer::FindFlow(const BYTE* ip)
{
    const DWORD address = Read32(ip + 16);
    const DWORD ports = Read32(ip + IP_SIZE);
    for (DWORD i = 0; i < FLOW_COUNT; ++i)
        if (m_flows[i].address == address && m_flows[i].ports == ports)
            return &m_flows[i];
    Flow* const flow = &m_flows[m_nextFlow++ % FLOW_COUNT];
    memset(flow, 0, sizeof *flow);
    flow->address = address;
    flow->ports = ports;
    return flow;
}

void AckPacer::StartFlow(BYTE* ip, DWORD headerSize)
{
    BYTE* const tcp = ip + IP_SIZE;
    Flow* const flow = FindFlow(ip);
    flow->controlled = true;
    flow->hasEdge = false;
    flow->shift = ReadShift(tcp, headerSize);
    flow->window = FIRST_WINDOW;
    WriteWindow(tcp, FIRST_WINDOW); // The shift does not apply to this frame.
}

// Reduces the window of the frame to the permitted size. Returns how much more
// data the server can send because of the frame.
DWORD AckPacer::Permit(Flow* flow, BYTE* tcp, bool canOpen)
{
    const DWORD acknowledged = Read32(tcp + 8);
    if (!flow->hasEdge)
    {
        flow->hasEdge = true;
        flow->acknowledged = acknowledged;
        flow->edge = acknowledged + FIRST_WINDOW;
    }
    LONG received = (LONG)(acknowledged - flow->acknowledged);
    if (received < 0)
        received = 0;
    flow->acknowledged += received;
    if (!flow->controlled)
        return received;

    const DWORD available = Read16(tcp + 14) << flow->shift;
    flow->window += received;
    if (flow->window > available && available > FIRST_WINDOW)
        flow->window = available;
    DWORD opened = 0;
    if (canOpen)
    {
        const DWORD window = flow->window < available ? flow->window : available;
        const DWORD edge = (acknowledged + window) & ~((1u << flow->shift) - 1);
        if ((LONG)(edge - flow->edge) > 0)
        {
            opened = edge - flow->edge;
            flow->edge = edge;
        }
    }
    const LONG remaining = (LONG)(flow->edge - acknowledged);
    const DWORD field = remaining > 0 ? (DWORD)remaining >> flow->shift : 0;
    WriteWindow(tcp, field < 0xFFFF ? field : 0xFFFF);
    return opened;
}

void AckPacer::Charge(DWORD bytes, ULONGLONG time, DWORD unusedUs)
{
    if (m_next + unusedUs < time)
        m_next = time - unusedUs;
    m_next += (ULONGLONG)bytes * 1000 / FULL_RATE;
}

bool AckPacer::Hold(BYTE* frame, DWORD size, ULONGLONG time)
{
    if (size < ETHERNET_SIZE + IP_SIZE + TCP_SIZE)
        return false;
    BYTE* const ip = frame + ETHERNET_SIZE;
    BYTE* const tcp = ip + IP_SIZE;
    if (Read16(frame + 12) != 0x0800 || ip[0] != 0x45 || ip[9] != 6)
        return false;
    const DWORD headerSize = (tcp[12] >> 4) * 4;
    if (headerSize < TCP_SIZE || size < ETHERNET_SIZE + IP_SIZE + headerSize)
        return false;
    const BYTE flags = tcp[13];
    if ((flags & (FLAG_SYN | FLAG_ACK)) == FLAG_SYN)
    {
        // Without the option, windows larger than the first one need no control.
        if (ReadShift(tcp, headerSize) != 0)
            StartFlow(ip, headerSize);
        return false;
    }
    if ((flags & (FLAG_SYN | FLAG_FIN | FLAG_RST)) != 0)
        return false;

    const bool canWait = flags == FLAG_ACK && size <= sizeof m_entries[0].frame.data && Read16(ip + 2) == IP_SIZE + headerSize;
    Flow* const flow = FindFlow(ip);
    if (!canWait)
    {
        if (flow->controlled)
            Permit(flow, tcp, false);
        return false;
    }
    const DWORD permitted = Permit(flow, tcp, true);
    if ((m_count == 0 && m_next <= time) || m_count == CAPACITY)
    {
        Charge(permitted, time, MAX_BURST_US);
        return false;
    }
    Entry& entry = m_entries[(m_first + m_count++) % CAPACITY];
    entry.permitted = permitted;
    entry.frame.size = size;
    memcpy(entry.frame.data, frame, size);
    return true;
}

bool AckPacer::Take(ULONGLONG time, AckFrame* frame)
{
    if (m_count == 0 || m_next > time)
        return false;
    const Entry& entry = m_entries[m_first];
    *frame = entry.frame;
    Charge(entry.permitted, time, MAX_TIMER_DELAY_US);
    m_first = (m_first + 1) % CAPACITY;
    --m_count;
    return true;
}
