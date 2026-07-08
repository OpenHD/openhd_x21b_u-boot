/*
 * SPDX-License-Identifier:     GPL-2.0+
 *
 * Copyright (c) 2026 OpenHD
 */

#ifndef __CONFIGS_RV1126B_X21_H
#define __CONFIGS_RV1126B_X21_H

#include <configs/rv1126b_common.h>

#ifndef CONFIG_SPL_BUILD

#undef ROCKCHIP_DEVICE_SETTINGS
#define ROCKCHIP_DEVICE_SETTINGS \
		"stdout=serial,vidconsole\0" \
		"stderr=serial,vidconsole\0"

#define CONFIG_SYS_MMC_ENV_DEV		0

#undef CONFIG_BOOTCOMMAND
#define CONFIG_BOOTCOMMAND	RKIMG_BOOTCOMMAND

#endif /* CONFIG_SPL_BUILD */
#endif /* __CONFIGS_RV1126B_X21_H */
