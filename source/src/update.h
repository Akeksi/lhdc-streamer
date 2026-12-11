// Update check against the GitHub releases (see update.c). Runs on its own thread.
#ifndef UPDATE_H
#define UPDATE_H

#include <stdbool.h>

// result() is called once, on the worker thread. url is the page to open, or NULL.
// quiet: report only when a newer version exists (for the check at startup).
void update_check(const char *current_version, bool quiet,
                  void (*result)(const char *title, const char *text, const char *url));

#endif
