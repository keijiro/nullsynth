#pragma once

#include "usb_descriptors.h"

//----------------------------------------------------------------------------
// Common configuration (CFG_TUSB_MCU and CFG_TUSB_OS come from the SDK)
//----------------------------------------------------------------------------

#define BOARD_TUD_RHPORT      0
#define CFG_TUD_ENABLED       1
#define CFG_TUD_MAX_SPEED     OPT_MODE_FULL_SPEED

#ifndef CFG_TUSB_DEBUG
#define CFG_TUSB_DEBUG        0
#endif

#define CFG_TUSB_MEM_SECTION
#define CFG_TUSB_MEM_ALIGN    __attribute__((aligned(4)))

#define CFG_TUD_ENDPOINT0_SIZE 64

//----------------------------------------------------------------------------
// Classes
//----------------------------------------------------------------------------

#define CFG_TUD_AUDIO  1
#define CFG_TUD_MIDI   1
#define CFG_TUD_CDC    1
#define CFG_TUD_MSC    0
#define CFG_TUD_HID    0
#define CFG_TUD_VENDOR 0

//----------------------------------------------------------------------------
// CDC
//----------------------------------------------------------------------------

#define CFG_TUD_CDC_RX_BUFSIZE 256
#define CFG_TUD_CDC_TX_BUFSIZE 1024
#define CFG_TUD_CDC_EP_BUFSIZE 64

//----------------------------------------------------------------------------
// MIDI
//----------------------------------------------------------------------------

#define CFG_TUD_MIDI_RX_BUFSIZE 512
#define CFG_TUD_MIDI_TX_BUFSIZE 512
#define CFG_TUD_MIDI_EP_BUFSIZE MIDI_EP_SIZE

//----------------------------------------------------------------------------
// UAC2
//----------------------------------------------------------------------------

#define CFG_TUD_AUDIO_FUNC_1_DESC_LEN       AUDIO_DESC_LEN
#define CFG_TUD_AUDIO_FUNC_1_N_AS_INT       2
#define CFG_TUD_AUDIO_FUNC_1_CTRL_BUF_SZ    64

#define CFG_TUD_AUDIO_ENABLE_EP_IN          1
#define CFG_TUD_AUDIO_FUNC_1_EP_IN_SZ_MAX   AUDIO_EP_SIZE_MAX
#define CFG_TUD_AUDIO_FUNC_1_EP_IN_SW_BUF_SZ (AUDIO_EP_SIZE_MAX * 4)

#define CFG_TUD_AUDIO_ENABLE_EP_OUT         1
#define CFG_TUD_AUDIO_FUNC_1_EP_OUT_SZ_MAX  AUDIO_EP_SIZE_MAX
#define CFG_TUD_AUDIO_FUNC_1_EP_OUT_SW_BUF_SZ (AUDIO_EP_SIZE_MAX * 4)

// Explicit feedback for the asynchronous OUT endpoint. The value is set by
// the application (fixed nominal rate, optionally offset to simulate drift).
#define CFG_TUD_AUDIO_ENABLE_FEEDBACK_EP    1

#define CFG_TUD_AUDIO_ENABLE_INTERRUPT_EP   0
#define CFG_TUD_AUDIO_EP_IN_FLOW_CONTROL    0
#define CFG_TUD_AUDIO_ENABLE_ENCODING       0
#define CFG_TUD_AUDIO_ENABLE_DECODING       0
