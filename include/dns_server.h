#pragma once

#include <Arduino.h>

// Lightweight asynchronous UDP DNS proxy:
//   * client queries arrive on UDP port 53;
//   * blocklisted names are answered locally with A = 0.0.0.0;
//   * everything else is forwarded to the upstream resolver and the reply is
//     passed back to the client.
//
// All operations are non-blocking: pending upstream requests are kept in a
// small table, retransmitted on timeout and answered with SERVFAIL on failure,
// so the main loop (and the display) stays responsive.
//
// The counters and the blocking flag are read from the HTTP task as well, so
// they are volatile; the recent-blocked ring buffer is protected by a spinlock.
namespace dns_server {

struct Stats {
  volatile uint32_t totalQueries;      // valid DNS packets received from clients
  volatile uint32_t blockedQueries;    // answered locally from the blocklist
  volatile uint32_t forwardedQueries;  // forwarded to the upstream resolver
  volatile uint32_t failedResponses;   // SERVFAIL sent because upstream did not answer
  volatile uint32_t droppedPackets;    // packets dropped without an answer (malformed,
                                       // oversized, stray responses, pending table full)
};

struct RecentBlocked {
  char domain[96];
  uint32_t ageSec;  // seconds since the block
};

// Opens the DNS sockets. Call once after Wi-Fi is connected.
bool begin();

// Must be called from the main loop as often as possible.
void loop();

// Closes the sockets and drops all pending queries.
void stop();

void setBlockingEnabled(bool enabled);
bool blockingEnabled();

const Stats &stats();

// Number of queries currently waiting for an upstream answer.
uint8_t pendingCount();

// Copies up to maxItems recently blocked domains (newest first) to out and
// returns the number of entries written.
uint8_t recentBlocked(RecentBlocked *out, uint8_t maxItems);

}  // namespace dns_server
