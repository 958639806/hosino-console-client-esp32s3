#pragma once

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

// Exclusive use of QMI8658 configuration and its private device handle.
// The touch panel and other devices on the shared I2C bus remain independent.
bool hosino_imu_try_acquire(void);
void hosino_imu_release(void);

#ifdef __cplusplus
}
#endif
