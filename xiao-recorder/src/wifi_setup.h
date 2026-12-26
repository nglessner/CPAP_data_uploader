// The networks the recorder knows, and the page for changing them from a phone.
// Where none of them is in range it opens a network of its own for that page.
#pragma once

#include <WebServer.h>

namespace wifi {

void begin(WebServer& server);    // adds the page
void start();                     // look for a known network and join it
void stop();                      // radio off
void loop();                      // while started
bool joined();
bool serving();                   // joined, or our own network is open

}  // namespace wifi
