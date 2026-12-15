#ifndef LV_HELPER
#define LV_HELPER
#include "livero_types.h"
#include <stdint.h>
uint64_t lv_convert_date_to_epoch(const LVDate* date);
void lv_convert_epoch_to_date(const uint64_t epoch_date, LVDate* date);
int lv_date_is_valid(const LVDate* date);
int lv_check_option(const LVOption* option);
int lv_check_config(const LVConfig* config);
int lv_check_version(const char* version);
#endif
