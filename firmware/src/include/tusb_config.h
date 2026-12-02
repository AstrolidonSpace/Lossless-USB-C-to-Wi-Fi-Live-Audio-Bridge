#ifndef TUSB_CONFIG_H
#define TUSB_CONFIG_H

#ifdef __cplusplus
extern "C" {
#endif

/*--------------------------------------------------------------------+
 * Board / MCU Configuration (ESP32-S3 Native Full-Speed USB 1.1 OTG)
 *--------------------------------------------------------------------*/
#ifndef CFG_TUSB_MCU
#define CFG_TUSB_MCU              OPT_MCU_ESP32S3
#endif

#ifndef CFG_TUSB_OS
#define CFG_TUSB_OS               OPT_OS_FREERTOS
#endif

#define CFG_TUSB_RHPORT0_MODE     (OPT_MODE_DEVICE | OPT_MODE_FULL_SPEED)

#ifndef CFG_TUSB_MEM_SECTION
#define CFG_TUSB_MEM_SECTION
#endif

#ifndef CFG_TUSB_MEM_ALIGN
#define CFG_TUSB_MEM_ALIGN        __attribute__((aligned(4)))
#endif

#define CFG_TUD_ENDPOINT0_SIZE    64

/*--------------------------------------------------------------------+
 * USB Class Drivers
 *--------------------------------------------------------------------*/
#define CFG_TUD_CDC               0
#define CFG_TUD_MSC               0
#define CFG_TUD_HID               0
#define CFG_TUD_MIDI              0
#define CFG_TUD_VENDOR            0
#define CFG_TUD_AUDIO             1

/*--------------------------------------------------------------------+
 * UAC2 Speaker Configuration (Stereo, 44.1/48 kHz, 16/24-bit + Async FB)
 *--------------------------------------------------------------------*/
#include "usb_descriptors.h"

#define CFG_TUD_AUDIO_FUNC_1_DESC_LEN                                   UAC2_AUDIO_FUNC_1_DESC_LEN
#define CFG_TUD_AUDIO_FUNC_1_N_AS_INT                                   1
#define CFG_TUD_AUDIO_FUNC_1_CTRL_BUF_SZ                                64

#define CFG_TUD_AUDIO_ENABLE_EP_OUT                                     1
#define CFG_TUD_AUDIO_ENABLE_FEEDBACK_EP                                1
#define CFG_TUD_AUDIO_ENABLE_FEEDBACK_FORMAT_CORRECTION                 1

/* Maximum stereo format: 24-bit (3 bytes/sample) @ 48 kHz + 1 extra frame margin */
#define CFG_TUD_AUDIO_FUNC_1_N_CHANNELS_RX                              2
#define CFG_TUD_AUDIO_FUNC_1_MAX_SAMPLE_RATE                            48000
#define CFG_TUD_AUDIO_FUNC_1_N_FORMATS                                  2

/* Format 1 (Alt 1): 16-bit */
#define CFG_TUD_AUDIO_FUNC_1_FORMAT_1_N_BYTES_PER_SAMPLE_RX             2
#define CFG_TUD_AUDIO_FUNC_1_FORMAT_1_RESOLUTION_RX                     16
#define CFG_TUD_AUDIO_FUNC_1_FORMAT_1_EP_SZ_OUT                         196

/* Format 2 (Alt 2): 24-bit packed */
#define CFG_TUD_AUDIO_FUNC_1_FORMAT_2_N_BYTES_PER_SAMPLE_RX             3
#define CFG_TUD_AUDIO_FUNC_1_FORMAT_2_RESOLUTION_RX                     24
#define CFG_TUD_AUDIO_FUNC_1_FORMAT_2_EP_SZ_OUT                         294

/* 49 frames/ms * 2 ch * 3 bytes = 294 bytes max USB FS isochronous packet */
#define CFG_TUD_AUDIO_FUNC_1_EP_OUT_SZ_MAX                              294
#define CFG_TUD_AUDIO_FUNC_1_EP_OUT_SW_BUF_SZ                           (16 * CFG_TUD_AUDIO_FUNC_1_EP_OUT_SZ_MAX)

#define CFG_TUD_AUDIO_ENABLE_EP_IN                                      0
#define CFG_TUD_AUDIO_ENABLE_ENCODING                                   0
#define CFG_TUD_AUDIO_ENABLE_DECODING                                   0

#ifdef __cplusplus
}
#endif

#endif /* TUSB_CONFIG_H */
