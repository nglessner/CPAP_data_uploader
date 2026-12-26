// Sending one file to a server that keeps it: always continue from the size
// the server has, so a lost answer or an upload cut short costs nothing.
#pragma once

#include <cstddef>
#include <cstdint>

namespace as11 {

struct Answer {
    int status;       // HTTP status, 0 if there was no answer
    uint32_t size;    // what the server has of the file
};

// size_t read(uint32_t from)               fills a buffer, 0 to stop
// Answer send(uint32_t offset, size_t n)   sends n bytes of that buffer; none asks for the size
template <class Read, class Send>
bool pushFile(uint32_t size, Read read, Send send) {
    Answer a = send(0, 0);
    for (;;) {
        if (a.status != 200 && a.status != 409) return false;
        if (a.size >= size) return true;
        uint32_t from = a.size;
        size_t n = read(from);
        if (!n) return false;
        a = send(from, n);
        if (a.size <= from) return false;
    }
}

}  // namespace as11
