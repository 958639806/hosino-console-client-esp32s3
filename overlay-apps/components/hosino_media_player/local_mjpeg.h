// SPDX-License-Identifier: Apache-2.0
#pragma once
#include "esp_video_dec_reg.h"

#define HOSINO_LOCAL_MJPEG_CC ESP_VIDEO_CODEC_FOURCC('L','M','J','G')
const esp_video_dec_ops_t *hosino_local_mjpeg_ops(void);
