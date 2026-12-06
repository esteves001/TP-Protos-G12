#ifndef CONFIG_H_Qm7Rt2Lx9Vb4Nc8Hs1Kd6Wp3Fz0Jy5Ga
#define CONFIG_H_Qm7Rt2Lx9Vb4Nc8Hs1Kd6Wp3Fz0Jy5Ga

#include <stdbool.h>
#include <stddef.h>

enum config_key {
    CONFIG_BUFFER_SIZE,
    CONFIG_LINGER_TIMEOUT,
};

enum config_status {
    CONFIG_OK,
    CONFIG_UNKNOWN_KEY,
    CONFIG_OUT_OF_RANGE,
};

unsigned long
config_get(const enum config_key key);

enum config_status
config_set(const char *name, const char *value);

bool
config_entry(const size_t i, const char **name, unsigned long *value);

#endif
