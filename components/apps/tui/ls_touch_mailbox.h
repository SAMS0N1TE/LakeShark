#pragma once
#include <stdint.h>

/* The caller holds the touch lock. Back has its own one-shot entry and always
   takes priority over the edge ring. */
template <class Sample, unsigned Capacity>
struct ls_touch_mailbox_t {
    struct Back { int64_t at; unsigned generation; };
    Sample edges[Capacity];
    unsigned head = 0, tail = 0, dropped = 0, recognized = 0;
    Back back = {};

    bool empty() const { return head == tail; }
    const Sample &front() const { return edges[tail % Capacity]; }
    void pop() { ++tail; }
    bool push(const Sample &sample)
    {
        if (head - tail == Capacity) {
            ++dropped;
            return false;
        }
        edges[head++ % Capacity] = sample;
        return true;
    }

    void recognize(int64_t at, unsigned generation)
    {
        ++recognized;
        if (!back.at) back = {at, generation};
        tail = head;
    }

    Back take_back()
    {
        const Back entry = back;
        back = {};
        return entry;
    }
};
