#ifndef USB_DESCRIPTORS_H
#define USB_DESCRIPTORS_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Audio Control Entity IDs */
#define UAC2_ENTITY_CLOCK               0x04
#define UAC2_ENTITY_INPUT_TERMINAL      0x01
#define UAC2_ENTITY_FEATURE_UNIT        0x02
#define UAC2_ENTITY_OUTPUT_TERMINAL     0x03

/* Interfaces */
enum {
    ITF_NUM_AUDIO_CONTROL = 0,
    ITF_NUM_AUDIO_STREAMING,
    ITF_NUM_TOTAL
};

/* Exact byte length of Audio Function 1 descriptor tree (IAD + AC + AS Alt0/1/2) */
#define UAC2_AUDIO_FUNC_1_DESC_LEN      196U

/* Endpoints (ESP32-S3 Native OTG) */
#define EPNUM_AUDIO_OUT     0x01
#define EPNUM_AUDIO_FB      0x81

#ifdef __cplusplus
}
#endif

#endif /* USB_DESCRIPTORS_H */
