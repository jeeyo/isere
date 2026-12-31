#ifndef TUSB_CONFIG_H
#define TUSB_CONFIG_H

/* RP2350 uses the RP2040 TinyUSB controller driver in the SDK. */
#define CFG_TUSB_MCU          OPT_MCU_RP2040
#ifndef CFG_TUSB_OS
#define CFG_TUSB_OS           OPT_OS_FREERTOS
#endif
#define CFG_TUSB_RHPORT0_MODE (OPT_MODE_DEVICE | OPT_MODE_FULL_SPEED)
#define CFG_TUD_ECM_RNDIS     1
#define CFG_TUD_ENDPOINT0_SIZE 64

#endif
