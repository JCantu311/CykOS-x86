#ifndef MODLOAD_H
#define MODLOAD_H

#include "module.h"

// Initialize module manager, read /BOOT/MODULES.CFG, and load Level 2 drivers.
int modload_load_all(void);

// Load and register one more module file. Only valid while boot-time modules
// are being initialised (it lets an auto-detector module pull in the driver
// that matches the hardware). Returns the module header, or NULL on failure.
cyk_module_header_t* modload_load_module(const char* path);

// Retrieve registered Level 2 keyboard driver (returns NULL if not loaded)
cyk_keyboard_driver_t* modload_get_keyboard_driver(void);

// Retrieve the best available Level 2 sound driver (auto-selected by capability)
// Returns NULL if no sound driver is loaded.
cyk_sound_driver_t* modload_get_sound_driver(void);

// Retrieve all loaded sound drivers (up to max_drivers), returns count written.
// Useful for manual driver selection by applications.
int modload_get_all_sound_drivers(cyk_sound_driver_t** out_drivers, int max_drivers);

// Select a specific sound driver by index (0 = first loaded, etc.)
// Returns 0 on success, -1 if index is out of range.
int modload_select_sound_driver(int index);

// Retrieve registered Level 2 display driver (returns NULL if not loaded)
cyk_display_driver_t* modload_get_display_driver(void);

// Retrieve registered Level 2 network driver (returns NULL if not loaded)
cyk_net_driver_t* modload_get_net_driver(void);

// Retrieve registered Level 2 mouse driver (returns NULL if not loaded)
cyk_mouse_driver_t* modload_get_mouse_driver(void);

// Retrieve a loaded module by its registered name
cyk_module_header_t* modload_find_module(const char* name);

#endif // MODLOAD_H
