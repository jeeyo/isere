#include <stdio.h>

#include "pico/unique_id.h"
#include "tusb.h"

enum { STRING_LANGUAGE, STRING_MANUFACTURER, STRING_PRODUCT, STRING_SERIAL, STRING_MAC };
enum { INTERFACE_NCM, INTERFACE_DATA, INTERFACE_COUNT };

/* Development VID/PID for CDC-NCM, distinct from the previous ECM device. A distributed USB product needs its own IDs. */
static const tusb_desc_device_t device = {
  .bLength = sizeof(tusb_desc_device_t),
  .bDescriptorType = TUSB_DESC_DEVICE,
  .bcdUSB = 0x0200,
  .bDeviceClass = TUSB_CLASS_MISC,
  .bDeviceSubClass = MISC_SUBCLASS_COMMON,
  .bDeviceProtocol = MISC_PROTOCOL_IAD,
  .bMaxPacketSize0 = CFG_TUD_ENDPOINT0_SIZE,
  .idVendor = 0xcafe,
  .idProduct = 0x40a0,
  .bcdDevice = 0x0100,
  .iManufacturer = STRING_MANUFACTURER,
  .iProduct = STRING_PRODUCT,
  .iSerialNumber = STRING_SERIAL,
  .bNumConfigurations = 1,
};

#define CONFIG_SIZE (TUD_CONFIG_DESC_LEN + TUD_CDC_NCM_DESC_LEN)
static const uint8_t config[] = {
  TUD_CONFIG_DESCRIPTOR(1, INTERFACE_COUNT, 0, CONFIG_SIZE, 0, 100),
  TUD_CDC_NCM_DESCRIPTOR(INTERFACE_NCM, 0, STRING_MAC, 0x81, 16, 0x02, 0x82, CFG_TUD_NET_ENDPOINT_SIZE, CFG_TUD_NET_MTU),
};

uint8_t const *tud_descriptor_device_cb(void)
{
  return (const uint8_t *)&device;
}

uint8_t const *tud_descriptor_configuration_cb(uint8_t index)
{
  return index == 0 ? config : NULL;
}

uint16_t const *tud_descriptor_string_cb(uint8_t index, uint16_t langid)
{
  (void)langid;
  static uint16_t descriptor[32];
  const char *value;
  char dynamic[2 * PICO_UNIQUE_BOARD_ID_SIZE_BYTES + 1];

  switch (index) {
    case STRING_LANGUAGE:
      descriptor[0] = (TUSB_DESC_STRING << 8) | 4;
      descriptor[1] = 0x0409;
      return descriptor;
    case STRING_MANUFACTURER:
      value = "isere";
      break;
    case STRING_PRODUCT:
      value = "isere Pico 2 Ethernet";
      break;
    case STRING_SERIAL:
      pico_get_unique_board_id_string(dynamic, sizeof(dynamic));
      value = dynamic;
      break;
    case STRING_MAC:
      snprintf(dynamic, sizeof(dynamic), "%02X%02X%02X%02X%02X%02X",
               tud_network_mac_address[0], tud_network_mac_address[1], tud_network_mac_address[2],
               tud_network_mac_address[3], tud_network_mac_address[4], tud_network_mac_address[5]);
      value = dynamic;
      break;
    default:
      return NULL;
  }

  unsigned n = 0;
  while (value[n] && n < TU_ARRAY_SIZE(descriptor) - 1) {
    descriptor[n + 1] = (uint8_t)value[n];
    n++;
  }
  descriptor[0] = (TUSB_DESC_STRING << 8) | (2 * n + 2);
  return descriptor;
}
