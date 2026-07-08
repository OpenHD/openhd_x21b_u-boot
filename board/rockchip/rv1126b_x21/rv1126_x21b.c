/*
 * SPDX-License-Identifier:     GPL-2.0+
 *
 * (C) Copyright 2019 Rockchip Electronics Co., Ltd
 */

#include <common.h>
#include <dwc3-uboot.h>
#include <usb.h>
#include <serial.h>
#include <dm.h>
#include <asm/global_data.h>

DECLARE_GLOBAL_DATA_PTR;

#ifdef CONFIG_USB_DWC3
static struct dwc3_device dwc3_device_data = {
	.maximum_speed = USB_SPEED_HIGH,
	.base = 0xffd00000,
	.dr_mode = USB_DR_MODE_PERIPHERAL,
	.index = 0,
	.dis_u2_susphy_quirk = 1,
	.usb2_phyif_utmi_width = 16,
};

int usb_gadget_handle_interrupts(void)
{
	dwc3_uboot_handle_interrupt(0);
	return 0;
}

int board_usb_init(int index, enum usb_init_type init)
{
	return dwc3_uboot_init(&dwc3_device_data);
}
#endif

static uint8_t crc8_led(const uint8_t *data, size_t len)
{
	uint8_t crc = 0x00;

	while (len--) {
		crc ^= *data++;

		for (int i = 0; i < 8; i++) {
			if (crc & 0x80)
				crc = (uint8_t)((crc << 1) ^ 0x07);
			else
				crc <<= 1;
		}
	}

	return crc;
}

static void send_uart3_boot_packet(void)
{
	struct udevice *dev;
	struct dm_serial_ops *ops;
	int ret;
	uint8_t cmd = 0x06;
	uint8_t pkt[2];

	pkt[0] = cmd;
	pkt[1] = crc8_led(&cmd, 1);

	ret = uclass_get_device_by_seq(UCLASS_SERIAL, 3, &dev);
	if (ret) {
		printf("Failed to get UART3 for LED MCU: %d\n", ret);
		return;
	}

	ops = serial_get_ops(dev);

	if (ops->setbrg) {
		ops->setbrg(dev, 115200);
	}

	if (!ops || !ops->putc) {
		printf("UART3 has no putc op\n");
		return;
	}

	ops->putc(dev, pkt[0]);
	ops->putc(dev, pkt[1]);
}

int rk_board_late_init(void)
{
	send_uart3_boot_packet();
	return 0;
}