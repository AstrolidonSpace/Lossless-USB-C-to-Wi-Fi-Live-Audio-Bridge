#include "tusb.h"
#include "usb_descriptors.h"
#include <string.h>

/*--------------------------------------------------------------------+
 * Device Descriptor (ESP32-S3 Native USB 2.0 Full-Speed OTG)
 *--------------------------------------------------------------------*/
static tusb_desc_device_t const desc_device = {
    .bLength            = sizeof(tusb_desc_device_t),
    .bDescriptorType    = TUSB_DESC_DEVICE,
    .bcdUSB             = 0x0200,
    .bDeviceClass       = TUSB_CLASS_MISC,
    .bDeviceSubClass    = MISC_SUBCLASS_COMMON,
    .bDeviceProtocol    = MISC_PROTOCOL_IAD,
    .bMaxPacketSize0    = CFG_TUD_ENDPOINT0_SIZE,
    .idVendor           = 0x303A, /* Espressif VID */
    .idProduct          = 0x8201, /* ESP32-S3 Lossless Wi-Fi Audio Bridge */
    .bcdDevice          = 0x0100,
    .iManufacturer      = 0x01,
    .iProduct           = 0x02,
    .iSerialNumber      = 0x03,
    .bNumConfigurations = 0x01
};

uint8_t const *tud_descriptor_device_cb(void)
{
    return (uint8_t const *)&desc_device;
}

/*--------------------------------------------------------------------+
 * UAC2 Configuration Descriptor
 *   - Alt 0: Zero-bandwidth idle
 *   - Alt 1: 16-bit / 2-byte Stereo (44.1 kHz & 48.0 kHz) + Async FB EP
 *   - Alt 2: 24-bit / 3-byte Stereo (44.1 kHz & 48.0 kHz) + Async FB EP
 *--------------------------------------------------------------------*/
#define CONFIG_TOTAL_LEN        (TUD_CONFIG_DESC_LEN + UAC2_AUDIO_FUNC_1_DESC_LEN)
#define CS_AC_TOTAL_LEN         (9 + 8 + 17 + 18 + 12) /* 64 bytes */

#define EP_OUT_MAX_PKT_16BIT    196U /* 49 frames/ms * 2 ch * 2 B */
#define EP_OUT_MAX_PKT_24BIT    294U /* 49 frames/ms * 2 ch * 3 B */

static uint8_t const desc_configuration[] = {
    /* Configuration Descriptor (9 bytes) */
    TUD_CONFIG_DESCRIPTOR(1, ITF_NUM_TOTAL, 0, CONFIG_TOTAL_LEN, 0x00, 100),

    /* 1. Interface Association Descriptor (8 bytes) */
    0x08, TUSB_DESC_INTERFACE_ASSOCIATION,
    ITF_NUM_AUDIO_CONTROL, 0x02,
    TUSB_CLASS_AUDIO, AUDIO_SUBCLASS_UNDEFINED, AUDIO_INT_PROTOCOL_CODE_V2, 0x00,

    /* 2. Standard Audio Control Interface Descriptor (9 bytes) */
    0x09, TUSB_DESC_INTERFACE,
    ITF_NUM_AUDIO_CONTROL, 0x00, 0x00,
    TUSB_CLASS_AUDIO, AUDIO_SUBCLASS_CONTROL, AUDIO_INT_PROTOCOL_CODE_V2, 0x04,

    /* 3. Class-Specific AC Interface Header Descriptor (9 bytes) */
    0x09, TUSB_DESC_CS_INTERFACE, AUDIO_CS_AC_INTERFACE_HEADER,
    U16_TO_U8S_LE(0x0200),          /* bcdADC = UAC 2.0 */
    AUDIO_FUNC_DESKTOP_SPEAKER,     /* bCategory */
    U16_TO_U8S_LE(CS_AC_TOTAL_LEN), /* wTotalLength = 64 */
    0x00,                           /* bmControls */

    /* 4. Clock Source Descriptor (8 bytes) */
    0x08, TUSB_DESC_CS_INTERFACE, AUDIO_CS_AC_INTERFACE_CLOCK_SOURCE,
    UAC2_ENTITY_CLOCK,              /* bClockID */
    0x03,                           /* Internal programmable clock */
    0x07,                           /* Clock Freq RW (0x03) + Clock Valid RO (0x04) */
    0x00,                           /* bAssocTerminal */
    0x00,                           /* iClockSource */

    /* 5. Input Terminal Descriptor: USB Streaming (17 bytes) */
    0x11, TUSB_DESC_CS_INTERFACE, AUDIO_CS_AC_INTERFACE_INPUT_TERMINAL,
    UAC2_ENTITY_INPUT_TERMINAL,     /* bTerminalID */
    U16_TO_U8S_LE(AUDIO_TERM_TYPE_USB_STREAMING),
    0x00,                           /* bAssocTerminal */
    UAC2_ENTITY_CLOCK,              /* bCSourceID */
    0x02,                           /* bNrChannels = 2 (Stereo) */
    U32_TO_U8S_LE(0x00000003UL),    /* bmChannelConfig = Front Left | Front Right */
    0x00,                           /* iChannelNames */
    U16_TO_U8S_LE(0x0000),          /* bmControls */
    0x00,                           /* iTerminal */

    /* 6. Feature Unit Descriptor: Mute + Volume (18 bytes = 6 + 3*4) */
    0x12, TUSB_DESC_CS_INTERFACE, AUDIO_CS_AC_INTERFACE_FEATURE_UNIT,
    UAC2_ENTITY_FEATURE_UNIT,       /* bUnitID */
    UAC2_ENTITY_INPUT_TERMINAL,     /* bSourceID */
    U32_TO_U8S_LE(0x0000000FUL),    /* bmaControls(0) Master: Mute RW + Vol RW */
    U32_TO_U8S_LE(0x0000000FUL),    /* bmaControls(1) Left:   Mute RW + Vol RW */
    U32_TO_U8S_LE(0x0000000FUL),    /* bmaControls(2) Right:  Mute RW + Vol RW */
    0x00,                           /* iFeature */

    /* 7. Output Terminal Descriptor: Speaker / Wi-Fi Bridge (12 bytes) */
    0x0C, TUSB_DESC_CS_INTERFACE, AUDIO_CS_AC_INTERFACE_OUTPUT_TERMINAL,
    UAC2_ENTITY_OUTPUT_TERMINAL,    /* bTerminalID */
    U16_TO_U8S_LE(AUDIO_TERM_TYPE_OUT_DESKTOP_SPEAKER),
    0x00,                           /* bAssocTerminal */
    UAC2_ENTITY_FEATURE_UNIT,       /* bSourceID */
    UAC2_ENTITY_CLOCK,              /* bCSourceID */
    U16_TO_U8S_LE(0x0000),          /* bmControls */
    0x00,                           /* iTerminal */

    /* 8. Audio Streaming Interface Alt 0: Zero-Bandwidth Idle (9 bytes) */
    0x09, TUSB_DESC_INTERFACE,
    ITF_NUM_AUDIO_STREAMING, 0x00, 0x00,
    TUSB_CLASS_AUDIO, AUDIO_SUBCLASS_STREAMING, AUDIO_INT_PROTOCOL_CODE_V2, 0x00,

    /* 9. Audio Streaming Interface Alt 1: 16-bit Stereo (53 bytes) */
    0x09, TUSB_DESC_INTERFACE,
    ITF_NUM_AUDIO_STREAMING, 0x01, 0x02,
    TUSB_CLASS_AUDIO, AUDIO_SUBCLASS_STREAMING, AUDIO_INT_PROTOCOL_CODE_V2, 0x00,
    /* CS AS Interface (16 bytes) */
    0x10, TUSB_DESC_CS_INTERFACE, AUDIO_CS_AS_INTERFACE_AS_GENERAL,
    UAC2_ENTITY_INPUT_TERMINAL,     /* bTerminalLink */
    0x00,                           /* bmControls */
    AUDIO_FORMAT_TYPE_I,            /* bFormatType */
    U32_TO_U8S_LE(AUDIO_DATA_FORMAT_TYPE_I_PCM),
    0x02,                           /* bNrChannels = 2 */
    U32_TO_U8S_LE(0x00000003UL),    /* bmChannelConfig = FL | FR */
    0x00,                           /* iChannelNames */
    /* Type I Format Descriptor (6 bytes): 2 bytes/slot, 16-bit */
    0x06, TUSB_DESC_CS_INTERFACE, AUDIO_CS_AS_INTERFACE_FORMAT_TYPE,
    AUDIO_FORMAT_TYPE_I,
    0x02,                           /* bSubslotSize = 2 bytes */
    0x10,                           /* bBitResolution = 16 bits */
    /* Standard Isochronous OUT Data EP (7 bytes) */
    0x07, TUSB_DESC_ENDPOINT,
    EPNUM_AUDIO_OUT,
    (uint8_t)(TUSB_XFER_ISOCHRONOUS | TUSB_ISO_EP_ATT_ASYNCHRONOUS | TUSB_ISO_EP_ATT_DATA),
    U16_TO_U8S_LE(EP_OUT_MAX_PKT_16BIT),
    0x01,                           /* bInterval = 1 ms (Full Speed) */
    /* Class-Specific Isochronous EP Descriptor (8 bytes) */
    0x08, TUSB_DESC_CS_ENDPOINT, AUDIO_CS_EP_SUBTYPE_GENERAL,
    0x00,                           /* bmAttributes */
    0x00,                           /* bmControls */
    0x00,                           /* bLockDelayUnits */
    U16_TO_U8S_LE(0x0000),          /* wLockDelay */
    /* Standard Isochronous IN Feedback EP (7 bytes) */
    0x07, TUSB_DESC_ENDPOINT,
    EPNUM_AUDIO_FB,
    (uint8_t)(TUSB_XFER_ISOCHRONOUS | TUSB_ISO_EP_ATT_NO_SYNC | TUSB_ISO_EP_ATT_EXPLICIT_FB),
    U16_TO_U8S_LE(4),               /* 4-byte feedback packet */
    0x01,                           /* bInterval = 1 (2^(1-1) = 1 ms) */

    /* 10. Audio Streaming Interface Alt 2: 24-bit Hi-Res Stereo (53 bytes) */
    0x09, TUSB_DESC_INTERFACE,
    ITF_NUM_AUDIO_STREAMING, 0x02, 0x02,
    TUSB_CLASS_AUDIO, AUDIO_SUBCLASS_STREAMING, AUDIO_INT_PROTOCOL_CODE_V2, 0x00,
    /* CS AS Interface (16 bytes) */
    0x10, TUSB_DESC_CS_INTERFACE, AUDIO_CS_AS_INTERFACE_AS_GENERAL,
    UAC2_ENTITY_INPUT_TERMINAL,
    0x00,
    AUDIO_FORMAT_TYPE_I,
    U32_TO_U8S_LE(AUDIO_DATA_FORMAT_TYPE_I_PCM),
    0x02,
    U32_TO_U8S_LE(0x00000003UL),
    0x00,
    /* Type I Format Descriptor (6 bytes): 3 bytes/slot, 24-bit packed */
    0x06, TUSB_DESC_CS_INTERFACE, AUDIO_CS_AS_INTERFACE_FORMAT_TYPE,
    AUDIO_FORMAT_TYPE_I,
    0x03,                           /* bSubslotSize = 3 bytes */
    0x18,                           /* bBitResolution = 24 bits */
    /* Standard Isochronous OUT Data EP (7 bytes) */
    0x07, TUSB_DESC_ENDPOINT,
    EPNUM_AUDIO_OUT,
    (uint8_t)(TUSB_XFER_ISOCHRONOUS | TUSB_ISO_EP_ATT_ASYNCHRONOUS | TUSB_ISO_EP_ATT_DATA),
    U16_TO_U8S_LE(EP_OUT_MAX_PKT_24BIT),
    0x01,
    /* Class-Specific Isochronous EP Descriptor (8 bytes) */
    0x08, TUSB_DESC_CS_ENDPOINT, AUDIO_CS_EP_SUBTYPE_GENERAL,
    0x00,
    0x00,
    0x00,
    U16_TO_U8S_LE(0x0000),
    /* Standard Isochronous IN Feedback EP (7 bytes) */
    0x07, TUSB_DESC_ENDPOINT,
    EPNUM_AUDIO_FB,
    (uint8_t)(TUSB_XFER_ISOCHRONOUS | TUSB_ISO_EP_ATT_NO_SYNC | TUSB_ISO_EP_ATT_EXPLICIT_FB),
    U16_TO_U8S_LE(4),
    0x01,
};

_Static_assert(sizeof(desc_configuration) == CONFIG_TOTAL_LEN,
               "Configuration descriptor size mismatch with UAC2_AUDIO_FUNC_1_DESC_LEN");

uint8_t const *tud_descriptor_configuration_cb(uint8_t index)
{
    (void)index;
    return desc_configuration;
}

/*--------------------------------------------------------------------+
 * String Descriptors
 *--------------------------------------------------------------------*/
static char const *string_desc_arr[] = {
    (const char[]){0x09, 0x04},             /* 0: English (0x0409) */
    "ESP32-S3 Audio Bridge",                /* 1: Manufacturer */
    "Lossless Wi-Fi UAC2 Bridge",           /* 2: Product */
    "S3-UAC2-WIFI-0001",                    /* 3: Serial */
    "Wi-Fi Lossless Audio Output",          /* 4: Audio Control Interface */
};

static uint16_t _desc_str[32 + 1];

uint16_t const *tud_descriptor_string_cb(uint8_t index, uint16_t langid)
{
    (void)langid;
    size_t chr_count;

    if (index == 0) {
        memcpy(&_desc_str[1], string_desc_arr[0], 2);
        chr_count = 1;
    } else {
        if (index >= (sizeof(string_desc_arr) / sizeof(string_desc_arr[0]))) {
            return NULL;
        }
        const char *str = string_desc_arr[index];
        chr_count = strlen(str);
        if (chr_count > 31) {
            chr_count = 31;
        }
        for (size_t i = 0; i < chr_count; i++) {
            _desc_str[1 + i] = (uint8_t)str[i];
        }
    }

    _desc_str[0] = (uint16_t)((TUSB_DESC_STRING << 8) | (2 * chr_count + 2));
    return _desc_str;
}
