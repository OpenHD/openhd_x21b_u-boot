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
struct slot_status {
	uint8_t slot;
	uint8_t fail_count;
	uint8_t good;
	uint8_t reserved;
};

struct slot_status_record {
	uint32_t magic;
	uint32_t seq;
	struct slot_status status;
	uint32_t crc32;
};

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

	crc = crc32_calc(rec, offsetof(struct slot_status_record, crc32));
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

int append_slot_status(void *part, size_t part_size, const struct slot_status *status)
{
	uint8_t *p = (uint8_t *)part;
	size_t count, i;
	size_t empty_idx = (size_t)-1;
	uint32_t max_seq = 0;
	bool have_valid = false;
	struct slot_status_record rec;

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

	rec.magic = SLOT_STATUS_MAGIC;
	rec.seq = have_valid ? (max_seq + 1) : 0;
	rec.status = *status;
	rec.crc32 = crc32_calc(&rec, offsetof(struct slot_status_record, crc32));

	memcpy(p + empty_idx * sizeof(rec), &rec, sizeof(rec));
	return 0;
}

int load_slot_status(const void *part, size_t part_size, struct slot_status *out)
{
	const uint8_t *p = (const uint8_t *)part;
	const struct slot_status_record *best = NULL;
	size_t count, i;

	if (!part || !out)
		return -1;

	if (part_size < sizeof(struct slot_status_record))
		return -1;

	count = part_size / sizeof(struct slot_status_record);

	for (i = 0; i < count; i++) {
		const struct slot_status_record *rec =
			(const struct slot_status_record *)(p + i * sizeof(*rec));

		if (!slot_record_valid(rec))
			continue;

		if (!best || rec->seq > best->seq)
			best = rec;
	}

	if (!best)
		return -1;

	*out = best->status;
	return 0;
}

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
	struct slot_status best_slot;
	lbaint_t image_sector = CONFIG_MTD_BLK_U_BOOT_OFFS;

	desc = find_mtd_device(spl_mtd_get_device_index(bootdev->boot_device));
	if (!desc)
		return -ENODEV;

#ifdef CONFIG_SPL_LIBDISK_SUPPORT
	printf("spl_mtd_load_image hiii2\n");
	disk_partition_t info;
	mtd_blk_map_partitions(desc);

	char *uboot_part = PART_UBOOT;
	uint8_t slot_info_part[128 *1024];
	ret = part_get_info_by_name(desc, "slotconfig", &info);
	if(ret<=0) {
		printf("part_get_info_by_name failed: %d\n", ret);
		goto handle_part;
	}

	ret = blk_dread(desc, info.start, (128 *1024)/desc->blksz, (void*)&slot_info_part);
	if(ret != (128 *1024)/desc->blksz) {
		printf("disk_blk_read failed: %d\n", ret);
		goto handle_part;
	}

	ret = load_slot_status((void*)&slot_info_part, sizeof(slot_info_part), &best_slot);
	if(ret) {
		printf("load_slot_status failed: %d\n", ret);
		uboot_part = PART_UBOOT_A;
		// Create new entry
		best_slot.slot = 'a';
		best_slot.fail_count = 0xFF;
		best_slot.good = SLOT_UNKNOWN;
		best_slot.reserved = 0xFF;
		append_slot_status((void*)&slot_info_part, sizeof(slot_info_part), &best_slot);
		ret = blk_dwrite(desc, info.start, (128 *1024)/desc->blksz, (void*)&slot_info_part);
		if(ret != (128 *1024)/desc->blksz) {
			printf("blk_dwrite failed: %d that is really strange\n", ret);
		}
		goto handle_part;
	}

	if(best_slot.slot == 'b') {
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
