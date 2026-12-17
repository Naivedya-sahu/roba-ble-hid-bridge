#ifndef TEST_DEVICE_H
#define TEST_DEVICE_H
#include <stdbool.h>
struct device { unsigned int index; };
const struct device *device_get_binding(const char *name);
bool device_is_ready(const struct device *dev);
#endif
