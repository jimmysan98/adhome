#pragma once

// Built-in web interface, served by a dedicated FreeRTOS task so that HTTP
// requests (especially multi-megabyte blocklist uploads) never stall the DNS
// loop running in the main Arduino task.
namespace web_ui {

// Registers the HTTP routes, starts the server and spawns the HTTP task.
// Call once after Wi-Fi is connected.
bool begin();

}  // namespace web_ui
