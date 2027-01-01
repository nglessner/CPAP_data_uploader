#include "build.h"
#include <Arduino.h>
#include <fcntl.h>
#include <unistd.h>
#include <atomic>
#include <vector>
#include "sim.h"
// The card is in memory.
#define open sim::open
#define write sim::write
#define fsync sim::fsync
#define close sim::close
#define mkdir sim::mkdir
#include "../../src/store.cpp"
