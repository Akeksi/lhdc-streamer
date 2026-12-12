// Bluetooth driver setup help and device instance identification.
#ifndef DRIVER_WIZARD_H
#define DRIVER_WIZARD_H

#include <stdbool.h>
#include <windows.h>

void driver_wizard_open(HWND parent, HICON icon_big, HICON icon_small, void (*command)(const char *));
int driver_restore(const char *instance);
bool driver_wizard_handle_message(MSG *msg);

#endif
