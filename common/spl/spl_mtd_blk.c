// SPDX-License-Identifier: GPL-2.0
/*
 * Copyright (c) 2019 Fuzhou Rockchip Electronics Co., Ltd
 */

#include <common.h>
#include <blk.h>
#include <boot_rkimg.h>
#include <dm.h>
#include <errno.h>
#include <image.h>
#include <malloc.h>
#include <mtd_blk.h>
#include <part.h>
#include <spl.h>
#include <spl_ab.h>
#include <spl_rkfw.h>
#include <asm/u-boot.h>
#include <dm/device-internal.h>
#include <linux/compiler.h>
#include <linux/mtd/mtd.h>

static int spl_mtd_get_device_index(u32 boot_device)
{
	switch (boot_device) {
	case BOOT_DEVICE_MTD_BLK_NAND:
		return 0;
	case BOOT_DEVICE_MTD_BLK_SPI_NAND:
		return 1;
	case BOOT_DEVICE_MTD_BLK_SPI_NOR:
		return 2;
	}

#ifdef CONFIG_SPL_LIBCOMMON_SUPPORT
	printf("spl: unsupported mtd boot device.\n");
#endif

	return -ENODEV;
}

struct blk_desc *find_mtd_device(int dev_num)
{
	struct udevice *dev;
	struct blk_desc *desc;
	int ret;

	ret = blk_find_device(IF_TYPE_MTD, dev_num, &dev);

	if (ret) {
#if !defined(CONFIG_SPL_BUILD) || defined(CONFIG_SPL_LIBCOMMON_SUPPORT)
		printf("MTD Device %d not found\n", dev_num);
#endif
		return NULL;
	}

	ret = device_probe(dev);
	if (ret) {
#if !defined(CONFIG_SPL_BUILD) || defined(CONFIG_SPL_LIBCOMMON_SUPPORT)
		printf("MTD Device %d not found\n", dev_num);
#endif
		return NULL;
	}

	desc = dev_get_uclass_platdata(dev);
	if (!desc)
		return NULL;

	return desc;
}

static ulong mtd_spl_load_read(struct spl_load_info *load, ulong sector,
			       ulong count, void *buf)
{
	struct blk_desc *desc = load->dev;

	return blk_dread(desc, sector, count, buf);
}

#ifdef CONFIG_SPL_LOAD_RKFW
int spl_mtd_load_rkfw(struct spl_image_info *spl_image, struct blk_desc *desc)
{
	struct spl_load_info load;
	int ret;

	load.dev = desc;
	load.priv = NULL;
	load.filename = NULL;
	load.bl_len = desc->blksz;
	load.read = mtd_spl_load_read;

	ret = spl_load_rkfw_image(spl_image, &load);
	if (ret) {
#ifdef CONFIG_SPL_LIBCOMMON_SUPPORT
		puts("spl_mtd_load_rkfw: mtd block read error\n");
#endif
		return -1;
	}

	return 0;
}
#endif

#define SLOT_STATUS_MAGIC 0x53544C54u
#define SLOT_UNKNOWN_STATE 0xFFu
#define SLOT_GOOD_STATE 0xFEu

#define SLOT_FAIL0 0xFFu
#define SLOT_FAIL1 0xFEu
#define SLOT_FAIL2 0xFCu
#define SLOT_FAIL3 0xF8u
#define SLOT_FAIL4 0xF0u
#define SLOT_FAIL5 0xE0u
#define SLOT_FAIL6 0xC0u
#define SLOT_FAIL7 0x80u
#define SLOT_FAIL8 0x00u

struct slot_status_record {
	uint32_t magic;
	uint32_t seq;
	uint8_t slot;
	uint8_t fail_count;
	uint8_t good;
	uint8_t reserved;
	uint32_t crc32;
};

// Ensure no invalid state
uint8_t decrease_fail_count(uint8_t fail_count) {
	switch (fail_count) {
		case SLOT_FAIL0:
			return SLOT_FAIL1;
		case SLOT_FAIL1:
			return SLOT_FAIL2;
		case SLOT_FAIL2:
			return SLOT_FAIL3;
		case SLOT_FAIL3:
			return SLOT_FAIL4;
		case SLOT_FAIL4:
			return SLOT_FAIL5;
		case SLOT_FAIL5:
			return SLOT_FAIL6;
		case SLOT_FAIL6:
			return SLOT_FAIL7;
		default:
			return SLOT_FAIL8;
	}
}

static uint32_t crc32_calc(const void *data, size_t len)
{
	const uint8_t *p = (const uint8_t *)data;
	uint32_t crc = 0xFFFFFFFFu;

	while (len--) {
		crc ^= *p++;
		for (int i = 0; i < 8; i++)
			crc = (crc & 1) ? (crc >> 1) ^ 0xEDB88320u : (crc >> 1);
	}

	return crc ^ 0xFFFFFFFFu;
}

static bool slot_record_valid(const struct slot_status_record *rec)
{
	uint32_t crc;

	if (rec->magic != SLOT_STATUS_MAGIC)
		return false;

	if(rec->fail_count == SLOT_FAIL8)
		return false;

	crc = crc32_calc(rec, offsetof(struct slot_status_record, fail_count));
	return crc == rec->crc32;
}

static bool slot_record_empty(const struct slot_status_record *rec)
{
	const uint8_t *p = (const uint8_t *)rec;

	for (size_t i = 0; i < sizeof(*rec); i++) {
		if (p[i] != 0xFF)
			return false;
	}
	return true;
}

int append_slot_status(void *part, size_t part_size, struct slot_status_record *status)
{
	uint8_t *p = (uint8_t *)part;
	size_t count, i;
	size_t empty_idx = (size_t)-1;
	uint32_t max_seq = 0;
	bool have_valid = false;

	if (!part || !status)
		return -1;

	if (part_size < sizeof(struct slot_status_record))
		return -1;

	count = part_size / sizeof(struct slot_status_record);

	for (i = 0; i < count; i++) {
		struct slot_status_record *cur =
			(struct slot_status_record *)(p + i * sizeof(*cur));

		if (slot_record_valid(cur)) {
			if (!have_valid || cur->seq > max_seq) {
				max_seq = cur->seq;
				have_valid = true;
			}
		} else if (empty_idx == (size_t)-1 && slot_record_empty(cur)) {
			empty_idx = i;
		}
	}

	if (empty_idx == (size_t)-1)
		return -1; /* no space left */

	status->magic = SLOT_STATUS_MAGIC;
	status->seq = have_valid ? (max_seq + 1) : 0;
	status->crc32 = crc32_calc(status, offsetof(struct slot_status_record, fail_count));

	memcpy(p + empty_idx * sizeof(struct slot_status_record), status, sizeof(struct slot_status_record));
	return 0;
}

int load_slot_status(const void *part, size_t part_size, struct slot_status_record **out)
{
	const uint8_t *p = (const uint8_t *)part;
	size_t count, i;

	if (!part || !out)
		return -1;

	if (part_size < sizeof(struct slot_status_record))
		return -1;

	count = part_size / sizeof(struct slot_status_record);

	for (i = 0; i < count; i++) {
		struct slot_status_record *rec =
			(struct slot_status_record *)(p + i * sizeof(*rec));

		if (!slot_record_valid(rec))
			continue;

		if (!*out || rec->seq > (*out)->seq)
			*out = rec;
	}

	if (!*out)
		return -1;

	return 0;
}

#define SLOTCONFIG_SIZE (128 * 1024)

// Only highr to lower (on bit level!!!!!!) transitions are allowed to preserve nand life
#define SLOT_UNKNOWN 0xFF
#define SLOT_OK 0xFE
#define SLOT_BAD 0xFC

int spl_mtd_load_image(struct spl_image_info *spl_image,
		       struct spl_boot_device *bootdev)
{
	struct image_header *header;
	struct blk_desc *desc;
	int ret = -1;
	struct slot_status_record *best_slot = NULL;
	lbaint_t image_sector = CONFIG_MTD_BLK_U_BOOT_OFFS;

	desc = find_mtd_device(spl_mtd_get_device_index(bootdev->boot_device));
	if (!desc)
		return -ENODEV;

#ifdef CONFIG_SPL_LIBDISK_SUPPORT
	disk_partition_t info;
	mtd_blk_map_partitions(desc);

	char *uboot_part = PART_UBOOT;
	uint8_t *slot_info_part = malloc(SLOTCONFIG_SIZE);
	ret = part_get_info_by_name(desc, "slotconfig", &info);
	if(ret<=0) {
		printf("part_get_info_by_name failed: %d\n", ret);
		goto handle_part;
	}

	ret = blk_dread(desc, info.start, SLOTCONFIG_SIZE / desc->blksz, slot_info_part);
	if(ret != SLOTCONFIG_SIZE / desc->blksz) {
		printf("disk_blk_read failed: %d\n", ret);
		goto handle_part;
	}

	ret = load_slot_status(slot_info_part, SLOTCONFIG_SIZE, &best_slot);
	if(ret) {
		printf("load_slot_status failed: %d\n", ret);
		uboot_part = PART_UBOOT_A;
		// Create new entry
		struct slot_status_record new_slot;
		new_slot.slot = 'a';
		new_slot.fail_count = SLOT_FAIL0;
		new_slot.good = SLOT_UNKNOWN;
		new_slot.reserved = 0xFF;
		append_slot_status(slot_info_part, SLOTCONFIG_SIZE, &new_slot);
		ret = blk_dwrite(desc, info.start, SLOTCONFIG_SIZE / desc->blksz, slot_info_part);
		if(ret !=SLOTCONFIG_SIZE/desc->blksz) {
			printf("blk_dwrite failed: %d that is really strange\n", ret);
		}
		goto handle_part;
	} else {
		if(best_slot->good == SLOT_UNKNOWN) {
			best_slot->fail_count = decrease_fail_count(best_slot->fail_count);
			ret = blk_dwrite(desc, info.start, SLOTCONFIG_SIZE/desc->blksz, slot_info_part);
		}
	}

	if(best_slot->slot == 'b') {
		uboot_part = PART_UBOOT_B;
	} else {
		uboot_part = PART_UBOOT_A;
	}
handle_part:
	printf("Going to load boot from: %s\n", uboot_part);
	ret = part_get_info_by_name(desc, uboot_part, &info);
	if (ret > 0)
		image_sector = info.start;

#endif
	if (IS_ENABLED(CONFIG_SPL_LOAD_FIT)) {
		header = (struct image_header *)(CONFIG_SYS_TEXT_BASE -
					 sizeof(struct image_header));
		ret = blk_dread(desc, image_sector, 1, header);
		if (ret != 1)
			return -ENODEV;

#ifdef CONFIG_SPL_FIT_IMAGE_MULTIPLE
		if (image_get_magic(header) == FDT_MAGIC ||
		    CONFIG_SPL_FIT_IMAGE_MULTIPLE > 1) {
#else
		if (image_get_magic(header) == FDT_MAGIC) {
#endif
			struct spl_load_info load;

			load.dev = desc;
			load.priv = NULL;
			load.filename = NULL;
			load.bl_len = desc->blksz;
			load.read = mtd_spl_load_read;

			ret = spl_load_simple_fit(spl_image, &load,
						  image_sector,
						  header);
		}
	}

	if (!ret)
		return 0;

	if (IS_ENABLED(CONFIG_SPL_LOAD_RKFW)) {
#ifdef CONFIG_SPL_LOAD_RKFW
		ret = spl_mtd_load_rkfw(spl_image, desc);
#endif
	}

	return ret;
}

SPL_LOAD_IMAGE_METHOD("MTD0", 0, BOOT_DEVICE_MTD_BLK_NAND, spl_mtd_load_image);
SPL_LOAD_IMAGE_METHOD("MTD1", 0, BOOT_DEVICE_MTD_BLK_SPI_NAND, spl_mtd_load_image);
SPL_LOAD_IMAGE_METHOD("MTD2", 0, BOOT_DEVICE_MTD_BLK_SPI_NOR, spl_mtd_load_image);
