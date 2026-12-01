#pragma once

#include <Arduino.h>

#include <stddef.h>
#include <stdint.h>
#include <string>

// In-memory domain blocklist stored in OPI PSRAM.
//
// The list is kept as a sorted array of 64-bit FNV-1a hashes. That makes large
// real-world lists (AdGuard DNS, StevenBlack, ~100k+ entries) fit easily:
// 8 bytes per domain (~0.8 MB for 100k entries) instead of heap-allocated
// strings. A 64-bit hash collision is practically impossible at these sizes,
// and lookups are O(log n) binary searches per label suffix.
//
// Matching is suffix-aware: "ads.doubleclick.net" is blocked when
// "doubleclick.net" is in the list.
//
// Reloading after a web upload is done from the HTTP task: the new set is built
// in PSRAM there, then installed by the main loop (process()), so the DNS loop
// is never paused while a multi-megabyte list is parsed.
namespace blocklist {

enum class State : uint8_t { Idle, Loading, Ready, Error };

// Synchronous load used once at boot, before DNS/HTTP services are started.
bool begin(const char *path);

// Rebuilds the active set from `path` and installs it. Called from the HTTP
// task: this task blocks while the file is parsed, the DNS loop is not.
// On failure the previous list stays active and lastError() describes why.
bool reload(const char *path);

// Must be called from the main loop. Installs a set published by reload().
void process();

// True when the domain itself or one of its parent domains is blocklisted.
bool isBlocked(const std::string &domain);

size_t size();
bool fileFound();
size_t skippedLines();
size_t loadedLines();
size_t bytesUsed();
State state();
const char *lastError();
bool psramAvailable();
size_t psramFree();
size_t psramTotal();

}  // namespace blocklist
