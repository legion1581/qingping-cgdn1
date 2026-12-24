// Stock's temperature self-heating model (private to the sensors component).
#pragma once

#include <stdbool.h>

// From the first raw SHT4x reading and the state saved at the last switch-off.
void tcomp_init(float t_raw);
bool tcomp_ready(void);
// One second. state: 0 on battery, 1 charging, 2 charged on USB.
void tcomp_step(float t_raw, int state, int batt_pct, bool display_on);
float tcomp_temp(void);            // compensated temperature
float tcomp_temp_no_charge(void);  // the same without the charging term (stock's humidity input)
// Saves the state with the current raw temperature (NVS "tcomp"), only if it changed.
void tcomp_save(float t_raw);
void tcomp_info(int *on, int *chg, int *dis, int *lcd, int *mode);
