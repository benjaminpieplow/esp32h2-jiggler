#pragma once
#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

void ble_mouse_init(void);
/* Send a relative movement to every connected, paired host. Returns host count. */
int  ble_mouse_move(int8_t dx, int8_t dy);
void ble_mouse_start_pairing(void);
void ble_mouse_clear_bonds(void);
bool ble_mouse_is_pairing(void);

#ifdef __cplusplus
}
#endif
