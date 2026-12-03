#ifndef _I2CDEV_MT9V111_H_
#define _I2CDEV_MT9V111_H_

#include "camera_input.h"
#include "pxa_GPIO.h"
#include "pxa_I2C.h"

struct Mt9v111;

Mt9v111 *mt9v111Init(PxaI2c *, PxaGpio *, uint8_t reset, uint8_t standby);
void mt9v111Destroy(Mt9v111 *);
bool mt9v111Running(const Mt9v111 *);
CameraSensorOutput mt9v111Output(const Mt9v111 *, uint32_t mclkHz);

template <typename T> void mt9v111Save(Mt9v111 *, T &);
template <typename T> bool mt9v111Load(Mt9v111 *, T &);

#endif
