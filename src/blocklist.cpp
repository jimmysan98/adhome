#include "blocklist.h"

#include <LittleFS.h>
#include <esp_heap_caps.h>

#include <algorithm>
#include <cctype>
#include <cstring>
#include <utility>

#include "config.h"

namespace {

// --------------------------- Data structures -------------------------------
struct DomainSet {
  uint64_t *hashes = nullptr;  // sorted ascending, allocated in PSRAM
  size_t count = 0;
  size_t capacity = 0;
};

// Forward declarations (implemented in the "Set building" section below).
bool appendHash(DomainSet *set, uint64_t hash);
uint64_t fnv1a(const char *data, size_t len);

DomainSet *g_active = nullptr;      // accessed from the main loop only
volatile uint32_t g_activeCount = 0;  // published for the HTTP task / display

volatile size_t g_lines = 0;
volatile size_t g_skipped = 0;
volatile size_t g_bytesUsed = 0;
volatile bool g_fileFound = false;
volatile blocklist::State g_state = blocklist::State::Idle;
char g_lastError[96] = "not loaded";
portMUX_TYPE g_stateMux = portMUX_INITIALIZER_UNLOCKED;

// Staged set produced by reload() and installed by process() on the main loop.
portMUX_TYPE g_publishMux = portMUX_INITIALIZER_UNLOCKED;
DomainSet *g_pendingSet = nullptr;
bool g_pendingReady = false;
size_t g_stageLines = 0;
size_t g_stageSkipped = 0;

bool g_psram = false;

// --------------------------- PSRAM helpers ---------------------------------
void *psAlloc(size_t bytes) {
  if (g_psram) {
    void *p = heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (p) {
      return p;
    }
  }
  return malloc(bytes);
}

void *psRealloc(void *ptr, size_t bytes) {
  if (g_psram) {
    void *p = heap_caps_realloc(ptr, bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (p) {
      return p;
    }
  }
  return realloc(ptr, bytes);
}

// ----------------------------- Parsing -------------------------------------
bool isWhitespace(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }

bool isValidDomain(const char *domain, size_t len) {
  if (len == 0 || len > 253) {
    return false;
  }
  size_t labelLength = 0;
  for (size_t i = 0; i < len; ++i) {
    const char c = domain[i];
    if (c == '.') {
      if (labelLength == 0 || domain[i - 1] == '-') {
        return false;  // empty label or label ending with a hyphen
      }
      labelLength = 0;
      continue;
    }
    if (c == '-') {
      if (labelLength == 0) {
        return false;
      }
      ++labelLength;
      continue;
    }
    if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_')) {
      return false;
    }
    ++labelLength;
    if (labelLength > 63) {
      return false;
    }
  }
  return labelLength > 0 && domain[len - 1] != '-';
}

// True for IPv4/IPv6-like tokens ("0.0.0.0", "::1", "127.0.0.1").
bool looksLikeIpAddress(const String &token) {
  if (token.indexOf(':') >= 0) {
    return true;  // IPv6
  }
  bool hasDot = false;
  for (size_t i = 0; i < token.length(); ++i) {
    const char c = token[i];
    if (c == '.') {
      hasDot = true;
    } else if (c < '0' || c > '9') {
      return false;
    }
  }
  return hasDot;
}

// Normalizes one token from a blocklist line:
//   example.com
//   *.example.com
//   0.0.0.0 example.com        (first token is skipped by the caller)
//   ||example.com^             (basic AdGuard/adblock syntax)
//   ||example.com^$important
//   example.com/path
// Returns false for comments, allowlist rules (@@), URLs, single labels and
// other entries that are not plain hostnames.
bool normalizeToken(const String &token, char *out, size_t outSize) {
  String text = token;
  text.trim();
  if (text.isEmpty() || text.startsWith("@@")) {
    return false;
  }

  // Strip adblock anchors / wildcard prefixes.
  while (text.startsWith("|") || text.startsWith("*")) {
    text.remove(0, 1);
  }
  while (text.startsWith(".")) {
    text.remove(0, 1);
  }

  // Strip URL paths and rule modifiers.
  int cut = text.indexOf('/');
  if (cut < 0) {
    cut = text.indexOf('$');
  }
  if (cut < 0) {
    cut = text.indexOf('?');
  }
  if (cut >= 0) {
    text = text.substring(0, cut);
  }
  while (!text.isEmpty() &&
         (text.endsWith("^") || text.endsWith(".") || text.endsWith("|"))) {
    text.remove(text.length() - 1);
  }
  if (text.isEmpty() || looksLikeIpAddress(text)) {
    return false;
  }
  if (text.indexOf('*') >= 0 || text.indexOf('|') >= 0 || text.indexOf(':') >= 0) {
    return false;
  }

  size_t len = 0;
  for (size_t i = 0; i < text.length(); ++i) {
    char c = text[i];
    if (c >= 'A' && c <= 'Z') {
      c = (char)(c - 'A' + 'a');
    }
    if (len + 1 >= outSize) {
      return false;
    }
    out[len++] = c;
  }
  out[len] = '\0';

  // Blocklist entries are always hostnames, not single-label local names.
  if (memchr(out, '.', len) == nullptr) {
    return false;
  }
  return isValidDomain(out, len);
}

// Parses one blocklist line and appends all hostnames found in it.
// Supports plain domain lists, hosts files with several names per line,
// wildcard entries, inline comments and basic adblock syntax.
// Returns the number of domains appended; sets *appendOk to false if PSRAM
// allocation failed.
int parseLineIntoSet(const String &rawLine, DomainSet *set, bool *appendOk) {
  // A comment starts with '#' only at the beginning of a token, so cosmetic
  // adblock rules such as "example.com##.advert" are not truncated to a domain.
  int hashPos = -1;
  for (int i = 0; i < (int)rawLine.length(); ++i) {
    if (rawLine[i] == '#' && (i == 0 || isWhitespace(rawLine[i - 1]))) {
      hashPos = i;
      break;
    }
  }
  String body = (hashPos >= 0) ? rawLine.substring(0, hashPos) : rawLine;
  // Strip a UTF-8 BOM from the first line of files saved by some editors.
  if (body.startsWith("\xEF\xBB\xBF")) {
    body.remove(0, 3);
  }
  body.trim();
  if (body.isEmpty() || body[0] == '!' || body[0] == ';') {
    return 0;  // blank line or adblock-style comment
  }

  int count = 0;
  bool firstToken = true;
  size_t pos = 0;
  char domain[256];

  while (pos < body.length()) {
    while (pos < body.length() && isWhitespace(body[pos])) {
      ++pos;
    }
    const size_t start = pos;
    while (pos < body.length() && !isWhitespace(body[pos])) {
      ++pos;
    }
    if (pos <= start) {
      break;
    }
    const String token = body.substring(start, pos);

    if (firstToken) {
      firstToken = false;
      if (looksLikeIpAddress(token)) {
        continue;  // hosts file: "0.0.0.0 example.com"
      }
    }

    if (normalizeToken(token, domain, sizeof(domain))) {
      if (!appendHash(set, fnv1a(domain, strlen(domain)))) {
        *appendOk = false;
        return count;
      }
      ++count;
    }
  }
  return count;
}

// ------------------------------ Hashing ------------------------------------
uint64_t fnv1a(const char *data, size_t len) {
  uint64_t hash = 1469598103934665603ULL;  // FNV offset basis
  for (size_t i = 0; i < len; ++i) {
    hash ^= (uint8_t)data[i];
    hash *= 1099511628211ULL;  // FNV prime
  }
  return hash;
}

bool contains(const DomainSet *set, uint64_t hash) {
  size_t low = 0;
  size_t high = set->count;
  while (low < high) {
    const size_t mid = low + (high - low) / 2;
    if (set->hashes[mid] < hash) {
      low = mid + 1;
    } else {
      high = mid;
    }
  }
  return low < set->count && set->hashes[low] == hash;
}

void setError(const char *message) {
  portENTER_CRITICAL(&g_stateMux);
  strncpy(g_lastError, message, sizeof(g_lastError) - 1);
  g_lastError[sizeof(g_lastError) - 1] = '\0';
  portEXIT_CRITICAL(&g_stateMux);
}

// --------------------------- Set building ----------------------------------
void freeSet(DomainSet *set) {
  if (!set) {
    return;
  }
  free(set->hashes);
  delete set;
}

bool appendHash(DomainSet *set, uint64_t hash) {
  if (set->count == set->capacity) {
    size_t newCapacity = (set->capacity == 0) ? 4096 : set->capacity * 2;
    uint64_t *grown =
        (uint64_t *)psRealloc(set->hashes, newCapacity * sizeof(uint64_t));
    if (!grown) {
      return false;
    }
    set->hashes = grown;
    set->capacity = newCapacity;
  }
  set->hashes[set->count++] = hash;
  return true;
}

// Parses the file and returns a sorted, de-duplicated set in PSRAM.
// Returns nullptr on error (lastError() is set).
DomainSet *buildFromFile(const char *path, bool allowEmpty, size_t *linesOut,
                         size_t *skippedOut, bool *foundOut) {
  *linesOut = 0;
  *skippedOut = 0;
  *foundOut = LittleFS.exists(path);
  if (!*foundOut) {
    setError("file not found in LittleFS");
    return nullptr;
  }

  File file = LittleFS.open(path, "r");
  if (!file) {
    setError("cannot open blocklist file");
    return nullptr;
  }

  DomainSet *set = new DomainSet();
  if (!set) {
    file.close();
    setError("out of memory");
    return nullptr;
  }

  size_t lines = 0;
  size_t skipped = 0;
  bool ok = true;

  while (file.available()) {
    String line = file.readStringUntil('\n');
    ++lines;

    bool appendOk = true;
    const int validDomains = parseLineIntoSet(line, set, &appendOk);
    if (!appendOk) {
      ok = false;
      break;
    }
    if (validDomains == 0) {
      String trimmed = line;
      trimmed.trim();
      if (!trimmed.isEmpty() && trimmed[0] != '#' && trimmed[0] != '!' &&
          trimmed[0] != ';') {
        ++skipped;
      }
    }

    // Yield every ~1024 lines: parsing a large uploaded list runs in the HTTP
    // task, and this keeps its scheduler slot friendly to the rest of the
    // system. The DNS loop runs on the other core and is unaffected.
    if ((lines & 0x3FF) == 0) {
      vTaskDelay(1);
    }
  }
  file.close();

  if (!ok) {
    freeSet(set);
    setError("out of PSRAM while loading list");
    return nullptr;
  }
  if (set->count == 0 && !allowEmpty) {
    freeSet(set);
    setError("no valid domains in file");
    return nullptr;
  }

  // Sort and remove duplicate hashes in place.
  if (set->count > 1) {
    std::sort(set->hashes, set->hashes + set->count);
  }
  size_t unique = 0;
  for (size_t i = 0; i < set->count; ++i) {
    if (unique == 0 || set->hashes[i] != set->hashes[unique - 1]) {
      set->hashes[unique++] = set->hashes[i];
    }
  }
  set->count = unique;

  // Shrink the array to the final size to give PSRAM back to the upload buffer.
  if (set->count > 0 && set->capacity > set->count * 2) {
    uint64_t *shrunk =
        (uint64_t *)psRealloc(set->hashes, set->count * sizeof(uint64_t));
    if (shrunk) {
      set->hashes = shrunk;
      set->capacity = set->count;
    }
  }

  *linesOut = lines;
  *skippedOut = skipped;
  return set;
}

// Installs a set. Must run on the main loop task (DNS reads happen there too).
void installSet(DomainSet *set, size_t lines, size_t skipped) {
  DomainSet *old = g_active;
  g_active = set;
  g_activeCount = (uint32_t)set->count;
  g_bytesUsed = set->capacity * sizeof(uint64_t);
  g_lines = lines;
  g_skipped = skipped;
  g_fileFound = true;
  g_state = blocklist::State::Ready;
  if (old) {
    freeSet(old);
  }
}

}  // namespace

// ------------------------------ Public API ---------------------------------
bool blocklist::begin(const char *path) {
  g_psram = (ESP.getPsramSize() > 0);
  size_t lines = 0;
  size_t skipped = 0;
  bool found = false;
  DomainSet *set = buildFromFile(path, true, &lines, &skipped, &found);
  if (!set) {
    g_fileFound = found;
    g_state = State::Error;
    return false;
  }
  installSet(set, lines, skipped);
  Serial.printf("[BLOCKLIST] Loaded %u domains from %s (%u lines, %u skipped)\n",
                (unsigned)g_active->count, path, (unsigned)lines, (unsigned)skipped);
  return true;
}

bool blocklist::reload(const char *path) {
  g_state = State::Loading;
  size_t lines = 0;
  size_t skipped = 0;
  bool found = false;
  DomainSet *set = buildFromFile(path, false, &lines, &skipped, &found);
  if (!set) {
    g_state = State::Error;
    Serial.printf("[BLOCKLIST] Reload failed: %s\n", blocklist::lastError());
    return false;
  }

  portENTER_CRITICAL(&g_publishMux);
  g_stageLines = lines;
  g_stageSkipped = skipped;
  g_pendingSet = set;
  g_pendingReady = true;
  portEXIT_CRITICAL(&g_publishMux);

  // The main loop installs the set; wait for it (milliseconds) so the upload
  // handler can report success. If the main loop is somehow not running, the
  // set is still installed later by process().
  const uint32_t start = millis();
  while (g_pendingReady && (uint32_t)(millis() - start) < 3000) {
    vTaskDelay(1);
  }
  if (g_pendingReady) {
    setError("timeout waiting for the main loop to install the list");
    g_state = State::Error;
    return false;
  }
  Serial.printf("[BLOCKLIST] Reloaded %u domains from %s (%u lines, %u skipped)\n",
                (unsigned)g_activeCount, path, (unsigned)g_lines, (unsigned)g_skipped);
  return true;
}

void blocklist::process() {
  DomainSet *set = nullptr;
  size_t lines = 0;
  size_t skipped = 0;
  portENTER_CRITICAL(&g_publishMux);
  if (g_pendingReady) {
    set = g_pendingSet;
    lines = g_stageLines;
    skipped = g_stageSkipped;
    g_pendingSet = nullptr;
    g_pendingReady = false;
  }
  portEXIT_CRITICAL(&g_publishMux);

  if (set) {
    installSet(set, lines, skipped);
  }
}

bool blocklist::isBlocked(const std::string &domain) {
  DomainSet *set = g_active;
  if (!set || set->count == 0 || domain.empty()) {
    return false;
  }

  const char *name = domain.c_str();
  const size_t len = domain.size();
  if (contains(set, fnv1a(name, len))) {
    return true;
  }

  size_t pos = domain.find('.');
  while (pos != std::string::npos && pos + 1 < len) {
    const size_t suffixLen = len - pos - 1;
    if (contains(set, fnv1a(name + pos + 1, suffixLen))) {
      return true;
    }
    pos = domain.find('.', pos + 1);
  }
  return false;
}

size_t blocklist::size() { return (size_t)g_activeCount; }

bool blocklist::fileFound() { return g_fileFound; }

size_t blocklist::skippedLines() { return g_skipped; }

size_t blocklist::loadedLines() { return g_lines; }

size_t blocklist::bytesUsed() { return g_bytesUsed; }

blocklist::State blocklist::state() { return g_state; }

const char *blocklist::lastError() { return g_lastError; }

bool blocklist::psramAvailable() { return g_psram; }

size_t blocklist::psramFree() {
  if (!g_psram) {
    return 0;
  }
  return heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
}

size_t blocklist::psramTotal() {
  if (!g_psram) {
    return 0;
  }
  return heap_caps_get_total_size(MALLOC_CAP_SPIRAM);
}
