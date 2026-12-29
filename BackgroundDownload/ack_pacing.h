#pragma once

// Applies AckPacer to the acknowledgments of the console during its lifetime.
// Has no effect if another module intercepts the packets.
class AckPacing
{
public:
    explicit AckPacing(bool enabled);
    ~AckPacing();

private:
    AckPacing(const AckPacing&);
    void operator=(const AckPacing&);

    bool m_active;
};
