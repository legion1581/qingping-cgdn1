// Keeps the most recent log output in RAM (PSRAM when there is some) so the web page can show it
// (GET /api/log) with the case closed: the console UART needs the case open.
#pragma once

#include <stddef.h>

// Call first in app_main: hooks esp_log (output still goes to the UART as well).
void logbuf_start(void);
// Copies the buffered log, oldest first, into out (not NUL-terminated); returns the length.
size_t logbuf_read(char *out, size_t max);
size_t logbuf_size(void);
