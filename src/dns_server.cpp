#include "dns_server.h"

#include <WiFi.h>
#include <WiFiUdp.h>

#include <cctype>
#include <cstring>
#include <string>

#include "blocklist.h"
#include "config.h"

namespace dns_server {
namespace {

// --------------------------- DNS constants --------------------------------
constexpr size_t kHeaderSize = 12;
constexpr uint16_t kTypeA = 1;
constexpr uint16_t kClassIn = 1;
constexpr uint16_t kFlagQr = 0x8000;
constexpr uint16_t kFlagAa = 0x0400;
constexpr uint16_t kFlagRd = 0x0100;
constexpr uint16_t kFlagRa = 0x0080;
constexpr uint8_t kRcodeServFail = 2;
constexpr size_t kMaxLocalResponse = 512;
constexpr size_t kMaxLabels = 128;

// ----------------------------- State ---------------------------------------
WiFiUDP g_server;
WiFiUDP g_upstream;
IPAddress g_upstreamIp;
bool g_started = false;
volatile bool g_blocking = (BLOCKING_ENABLED_DEFAULT != 0);
uint16_t g_nextUpstreamId = 0;
Stats g_stats;

struct PendingQuery {
  bool used;
  uint16_t upstreamId;   // ID seen by the upstream resolver
  uint16_t clientId;     // original ID from the client, restored in the reply
  IPAddress clientIp;
  uint16_t clientPort;
  uint16_t questionEnd;  // offset past the question, 0 if query was unparsable
  uint16_t queryLen;
  uint8_t attempts;      // number of transmissions already made
  uint32_t sentAt;       // millis() of the last transmission
  uint8_t query[DNS_CLIENT_MAX_PACKET];
};

PendingQuery g_pending[DNS_MAX_PENDING];

portMUX_TYPE g_recentMux = portMUX_INITIALIZER_UNLOCKED;
char g_recentDomains[RECENT_BLOCKED_MAX][96];
uint32_t g_recentTimestamps[RECENT_BLOCKED_MAX];
uint8_t g_recentCount = 0;
uint8_t g_recentNext = 0;

struct ParsedQuestion {
  std::string name;
  uint16_t qtype;
  uint16_t qclass;
  size_t questionEnd;
};

// ----------------------------- Helpers -------------------------------------
inline uint16_t read16(const uint8_t *p) {
  return (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
}

inline void write16(uint8_t *p, uint16_t value) {
  p[0] = (uint8_t)(value >> 8);
  p[1] = (uint8_t)(value & 0xFF);
}

inline void write32(uint8_t *p, uint32_t value) {
  p[0] = (uint8_t)(value >> 24);
  p[1] = (uint8_t)(value >> 16);
  p[2] = (uint8_t)(value >> 8);
  p[3] = (uint8_t)(value & 0xFF);
}

void sendToClient(const IPAddress &ip, uint16_t port, const uint8_t *data, size_t len) {
  g_server.beginPacket(ip, port);
  g_server.write(data, len);
  g_server.endPacket();
}

// Parses the header and the question of a DNS query. Compression pointers are
// not accepted in a query question (queries do not use them in practice);
// such packets are forwarded verbatim so the upstream resolver can decide.
bool parseQuestion(const uint8_t *packet, size_t len, ParsedQuestion &out) {
  if (len < kHeaderSize) {
    return false;
  }

  const uint16_t flags = read16(packet + 2);
  if ((flags & kFlagQr) != 0) {
    return false;  // a response, not a query
  }
  if (read16(packet + 4) != 1) {
    return false;  // only single-question queries are inspected
  }
  const uint8_t opcode = (uint8_t)((flags >> 11) & 0x0F);
  if (opcode != 0) {
    return false;  // only standard QUERY
  }

  size_t pos = kHeaderSize;
  out.name.clear();
  out.name.reserve(64);

  size_t labels = 0;
  while (true) {
    if (pos >= len) {
      return false;
    }
    const uint8_t labelLen = packet[pos++];
    if (labelLen == 0) {
      break;
    }
    if ((labelLen & 0xC0) != 0 || labelLen > 63) {
      return false;
    }
    if (pos + labelLen > len) {
      return false;
    }
    if (!out.name.empty()) {
      out.name.push_back('.');
    }
    if (out.name.size() + labelLen > 253) {
      return false;
    }
    for (uint8_t i = 0; i < labelLen; ++i) {
      const uint8_t c = packet[pos + i];
      if (c <= 0x20 || c >= 0x7F || c == '.') {
        return false;  // not a printable ASCII hostname
      }
      out.name.push_back((char)tolower(c));
    }
    pos += labelLen;
    if (++labels > kMaxLabels) {
      return false;
    }
  }

  if (len - pos < 4) {
    return false;
  }
  out.qtype = read16(packet + pos);
  out.qclass = read16(packet + pos + 2);
  out.questionEnd = pos + 4;
  return true;
}

// --------------------- Pending upstream query table ------------------------
PendingQuery *allocPending() {
  for (size_t i = 0; i < DNS_MAX_PENDING; ++i) {
    if (!g_pending[i].used) {
      return &g_pending[i];
    }
  }
  return nullptr;
}

PendingQuery *findPending(uint16_t upstreamId) {
  for (size_t i = 0; i < DNS_MAX_PENDING; ++i) {
    if (g_pending[i].used && g_pending[i].upstreamId == upstreamId) {
      return &g_pending[i];
    }
  }
  return nullptr;
}

uint16_t allocUpstreamId() {
  // DNS_MAX_PENDING is tiny compared to the 16-bit ID space, so a simple
  // incrementing counter with a duplicate check is enough.
  for (size_t i = 0; i < 1024; ++i) {
    uint16_t id = ++g_nextUpstreamId;
    if (id == 0) {
      id = ++g_nextUpstreamId;  // 0 is used as "allocation failed" sentinel
    }
    if (findPending(id) == nullptr) {
      return id;
    }
  }
  return 0;
}

bool sendUpstreamQuery(PendingQuery &slot) {
  if (g_upstream.beginPacket(g_upstreamIp, UPSTREAM_DNS_PORT) == 0) {
    return false;
  }
  const size_t written = g_upstream.write(slot.query, slot.queryLen);
  const int sent = g_upstream.endPacket();
  return written == slot.queryLen && sent != 0;
}

// ------------------------- Local DNS responses -----------------------------
// Builds a local answer for a blocklisted name:
//   * A queries get "name A 0.0.0.0" with a short TTL;
//   * every other type gets an empty NOERROR answer (blocks AAAA/HTTPS/etc.
//     records of the same name without inventing a fake address family).
void sendBlockedResponse(const uint8_t *query, size_t queryLen, const ParsedQuestion &question,
                         const IPAddress &clientIp, uint16_t clientPort) {
  const size_t questionLength = question.questionEnd - kHeaderSize;
  const bool withAddress = (question.qtype == kTypeA);
  const size_t answerLength = withAddress ? 16 : 0;
  if (queryLen < question.questionEnd ||
      kHeaderSize + questionLength + answerLength > kMaxLocalResponse) {
    return;
  }

  uint8_t response[kMaxLocalResponse];
  const uint16_t requestFlags = read16(query + 2);

  response[0] = query[0];
  response[1] = query[1];
  const uint16_t flags = (uint16_t)(kFlagQr | kFlagAa | kFlagRa | (requestFlags & kFlagRd));
  write16(response + 2, flags);
  write16(response + 4, 1);                     // QDCOUNT
  write16(response + 6, withAddress ? 1 : 0);   // ANCOUNT
  write16(response + 8, 0);                     // NSCOUNT
  write16(response + 10, 0);                    // ARCOUNT
  memcpy(response + kHeaderSize, query + kHeaderSize, questionLength);

  size_t offset = kHeaderSize + questionLength;
  if (withAddress) {
    // Answer name is a compression pointer to the question at offset 12.
    response[offset++] = 0xC0;
    response[offset++] = 0x0C;
    write16(response + offset, kTypeA);
    offset += 2;
    write16(response + offset, kClassIn);
    offset += 2;
    write32(response + offset, BLOCKED_TTL);
    offset += 4;
    write16(response + offset, 4);  // RDLENGTH
    offset += 2;
    response[offset++] = 0;
    response[offset++] = 0;
    response[offset++] = 0;
    response[offset++] = 0;  // 0.0.0.0
  }

  sendToClient(clientIp, clientPort, response, offset);
}

// SERVFAIL for a forwarded query whose upstream answer never arrived.
void sendServFail(PendingQuery &slot) {
  uint8_t response[kMaxLocalResponse];
  size_t questionLength = 0;
  if (slot.questionEnd > kHeaderSize && slot.questionEnd <= slot.queryLen &&
      slot.questionEnd <= sizeof(response)) {
    questionLength = slot.questionEnd - kHeaderSize;
  }
  memcpy(response, slot.query, kHeaderSize + questionLength);

  const uint16_t requestFlags = read16(slot.query + 2);
  write16(response, slot.clientId);
  write16(response + 2,
          (uint16_t)(kFlagQr | kFlagRa | kRcodeServFail | (requestFlags & kFlagRd)));
  write16(response + 4, questionLength > 0 ? 1 : 0);  // QDCOUNT
  write16(response + 6, 0);
  write16(response + 8, 0);
  write16(response + 10, 0);

  sendToClient(slot.clientIp, slot.clientPort, response, kHeaderSize + questionLength);
}

// --------------------------- Block statistics ------------------------------
void rememberBlocked(const std::string &domain) {
  portENTER_CRITICAL(&g_recentMux);
  char *slot = g_recentDomains[g_recentNext];
  const size_t domainLen = domain.size();
  if (domainLen >= sizeof(g_recentDomains[0])) {
    memcpy(slot, domain.c_str(), sizeof(g_recentDomains[0]) - 1);
    slot[sizeof(g_recentDomains[0]) - 1] = '\0';
  } else {
    memcpy(slot, domain.c_str(), domainLen + 1);
  }
  g_recentTimestamps[g_recentNext] = millis();
  g_recentNext = (uint8_t)((g_recentNext + 1) % RECENT_BLOCKED_MAX);
  if (g_recentCount < RECENT_BLOCKED_MAX) {
    ++g_recentCount;
  }
  portEXIT_CRITICAL(&g_recentMux);
}

// ------------------------------ Handlers -----------------------------------
void forwardToUpstream(const uint8_t *packet, size_t len, const IPAddress &clientIp,
                       uint16_t clientPort, size_t questionEnd) {
  if (len > DNS_CLIENT_MAX_PACKET) {
    ++g_stats.droppedPackets;
    return;
  }

  PendingQuery *slot = allocPending();
  if (slot == nullptr) {
    ++g_stats.droppedPackets;  // pending table is full; client will retry
    return;
  }
  const uint16_t upstreamId = allocUpstreamId();
  if (upstreamId == 0) {
    ++g_stats.droppedPackets;
    return;
  }

  memcpy(slot->query, packet, len);
  write16(slot->query, upstreamId);
  slot->upstreamId = upstreamId;
  slot->clientId = read16(packet);
  slot->clientIp = clientIp;
  slot->clientPort = clientPort;
  slot->questionEnd = (uint16_t)questionEnd;
  slot->queryLen = (uint16_t)len;
  slot->attempts = 1;
  slot->sentAt = millis();
  slot->used = true;

  if (!sendUpstreamQuery(*slot)) {
    sendServFail(*slot);
    ++g_stats.failedResponses;
    slot->used = false;
    return;
  }
  ++g_stats.forwardedQueries;
}

void processQuery(const uint8_t *packet, size_t len, const IPAddress &clientIp,
                  uint16_t clientPort) {
  ParsedQuestion question;
  const bool parsed = parseQuestion(packet, len, question);

  if (parsed && g_blocking && question.qclass == kClassIn &&
      blocklist::isBlocked(question.name)) {
    ++g_stats.blockedQueries;
    rememberBlocked(question.name);
    sendBlockedResponse(packet, len, question, clientIp, clientPort);
    if (VERBOSE_DNS_LOG) {
      Serial.printf("[DNS] blocked %s (client %s:%u)\n", question.name.c_str(),
                    clientIp.toString().c_str(), (unsigned)clientPort);
    }
    return;
  }

  if (VERBOSE_DNS_LOG) {
    if (parsed) {
      Serial.printf("[DNS] forward %s (type %u)\n", question.name.c_str(),
                    (unsigned)question.qtype);
    } else {
      Serial.println("[DNS] forward unparsed query");
    }
  }

  forwardToUpstream(packet, len, clientIp, clientPort,
                    parsed ? question.questionEnd : 0);
}

void handleClientPackets() {
  // Bound the work per loop() call so the web UI stays responsive.
  for (int i = 0; i < 8; ++i) {
    const int len = g_server.parsePacket();
    if (len <= 0) {
      return;
    }
    const IPAddress clientIp = g_server.remoteIP();
    const uint16_t clientPort = (uint16_t)g_server.remotePort();

    uint8_t packet[DNS_CLIENT_MAX_PACKET];
    if (len > (int)sizeof(packet)) {
      uint8_t drain[64];
      while (g_server.available() > 0) {
        if (g_server.read(drain, sizeof(drain)) <= 0) {
          break;
        }
      }
      ++g_stats.droppedPackets;
      Serial.printf("[DNS] oversized query (%d bytes) dropped\n", len);
      continue;
    }

    const int received = g_server.read(packet, (size_t)len);
    if (received < (int)kHeaderSize) {
      ++g_stats.droppedPackets;
      continue;
    }
    ++g_stats.totalQueries;

    const uint16_t flags = read16(packet + 2);
    if ((flags & kFlagQr) != 0) {
      ++g_stats.droppedPackets;  // stray response packet sent to port 53
      continue;
    }

    processQuery(packet, (size_t)received, clientIp, clientPort);
  }
}

void handleUpstreamPackets() {
  for (int i = 0; i < 8; ++i) {
    const int len = g_upstream.parsePacket();
    if (len <= 0) {
      return;
    }
    const IPAddress sourceIp = g_upstream.remoteIP();
    const uint16_t sourcePort = (uint16_t)g_upstream.remotePort();

    uint8_t packet[DNS_UPSTREAM_MAX_PACKET];
    if (len > (int)sizeof(packet)) {
      uint8_t drain[64];
      while (g_upstream.available() > 0) {
        if (g_upstream.read(drain, sizeof(drain)) <= 0) {
          break;
        }
      }
      ++g_stats.droppedPackets;
      continue;
    }

    const int received = g_upstream.read(packet, (size_t)len);
    if (received < (int)kHeaderSize) {
      continue;
    }
    if (sourceIp != g_upstreamIp || sourcePort != UPSTREAM_DNS_PORT) {
      continue;  // ignore spoofed/unexpected senders
    }

    PendingQuery *slot = findPending(read16(packet));
    if (slot == nullptr) {
      continue;  // duplicate or already expired answer
    }

    write16(packet, slot->clientId);
    sendToClient(slot->clientIp, slot->clientPort, packet, (size_t)received);
    slot->used = false;
  }
}

void checkTimeouts() {
  const uint32_t now = millis();
  for (size_t i = 0; i < DNS_MAX_PENDING; ++i) {
    PendingQuery &slot = g_pending[i];
    if (!slot.used) {
      continue;
    }
    if ((uint32_t)(now - slot.sentAt) < UPSTREAM_TIMEOUT_MS) {
      continue;
    }
    if (slot.attempts <= UPSTREAM_MAX_RETRIES) {
      ++slot.attempts;
      slot.sentAt = now;
      sendUpstreamQuery(slot);
      continue;
    }
    sendServFail(slot);
    ++g_stats.failedResponses;
    slot.used = false;
  }
}

}  // namespace

// ------------------------------ Public API ---------------------------------
bool begin() {
  if (g_started) {
    return true;
  }
  if (!g_upstreamIp.fromString(UPSTREAM_DNS_IP)) {
    Serial.printf("[DNS] Invalid upstream IP: %s\n", UPSTREAM_DNS_IP);
    return false;
  }

  if (!g_server.begin(DNS_PORT)) {
    Serial.printf("[DNS] Cannot bind UDP port %d (is another server running?)\n", DNS_PORT);
    return false;
  }

  // Port 0 lets lwIP choose a free ephemeral port for outgoing queries.
  if (!g_upstream.begin(0)) {
    Serial.println("[DNS] Cannot open upstream UDP socket, retrying on a fixed port");
    if (!g_upstream.begin(53535)) {
      Serial.println("[DNS] Cannot open upstream UDP socket");
      g_server.stop();
      return false;
    }
  }

  memset(g_pending, 0, sizeof(g_pending));
  g_started = true;
  Serial.printf("[DNS] UDP server on port %d, upstream %s:%d\n", DNS_PORT, UPSTREAM_DNS_IP,
                UPSTREAM_DNS_PORT);
  return true;
}

void loop() {
  if (!g_started) {
    return;
  }
  handleClientPackets();
  handleUpstreamPackets();
  checkTimeouts();
}

void stop() {
  if (!g_started) {
    return;
  }
  g_server.stop();
  g_upstream.stop();
  memset(g_pending, 0, sizeof(g_pending));
  g_started = false;
}

void setBlockingEnabled(bool enabled) { g_blocking = enabled; }

bool blockingEnabled() { return g_blocking; }

const Stats &stats() { return g_stats; }

uint8_t pendingCount() {
  uint8_t count = 0;
  for (size_t i = 0; i < DNS_MAX_PENDING; ++i) {
    if (g_pending[i].used) {
      ++count;
    }
  }
  return count;
}

uint8_t recentBlocked(RecentBlocked *out, uint8_t maxItems) {
  if (out == nullptr || maxItems == 0) {
    return 0;
  }
  const uint32_t now = millis();
  const uint8_t count = (g_recentCount < maxItems) ? g_recentCount : maxItems;
  if (count == 0) {
    return 0;
  }
  portENTER_CRITICAL(&g_recentMux);
  for (uint8_t i = 0; i < count; ++i) {
    const uint8_t index =
        (uint8_t)((g_recentNext + RECENT_BLOCKED_MAX - 1 - i) % RECENT_BLOCKED_MAX);
    strncpy(out[i].domain, g_recentDomains[index], sizeof(out[i].domain) - 1);
    out[i].domain[sizeof(out[i].domain) - 1] = '\0';
    out[i].ageSec = (uint32_t)((now - g_recentTimestamps[index]) / 1000UL);
  }
  portEXIT_CRITICAL(&g_recentMux);
  return count;
}

}  // namespace dns_server
