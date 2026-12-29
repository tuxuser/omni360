#pragma once
#include <xtl.h>

// Raises the thread above all title threads while it holds a lock that the
// title can wait for, such as the lock of a volume during disk access.
// Otherwise a busy title keeps the thread from releasing it.
class RaisedPriority
{
public:
    RaisedPriority();
    ~RaisedPriority();

private:
    RaisedPriority(const RaisedPriority&);
    void operator=(const RaisedPriority&);

    LONG m_previous;
};
