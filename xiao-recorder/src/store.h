// Recorded data on the microSD card.
//
// Files are /as11/<boot id>-<nnnn>.log, append-only, one hour each. A record is
//   u32 length, u32 crc32(body), body        (little-endian)
// and a body is one of
//   "CDS1" ...                               one second of waveform
//   "EVNT" json                              an event the machine scored
//   "TIME" u64 machine_ms, u64 utc_ms        the machine's clock against NTP
//   "STAT" json                              dock only: its own state, no identifiers
// A power cut can only leave a cut-short record at the end of a file, because
// a file is never reopened for writing.
#pragma once

#include <Arduino.h>
#include "frame.h"

namespace store {

struct Status {
    bool cardOk;
    uint32_t files;       // written since boot
    uint32_t records;     // on the card and synced
    uint32_t queued;      // waiting for the card
    uint32_t dropped;     // lost because memory ran out
    uint32_t errors;
    uint64_t freeBytes;
};

constexpr const char* DIR = "/sd/as11";

// Keeps the card from being remounted while its files are being read.
class Reader {
  public:
    Reader();
    ~Reader();
    bool ok() const;
};

bool begin();
#ifdef AS11_DOCK
bool writerHealthy();
void note(const std::string& json);
#endif
void block(const as11::Bytes& cds1);
void event(const std::string& json);
void time(uint64_t machineMs, uint64_t utcMs);
void endSession();        // closes the current file once the queue drains
Status status();
const char* bootName();     // this boot's files start with it

}  // namespace store
