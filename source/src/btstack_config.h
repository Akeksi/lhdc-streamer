// BTstack configuration for lhdc_streamer (Windows, WinUSB, Classic only)
#ifndef BTSTACK_CONFIG_H
#define BTSTACK_CONFIG_H

// Port related features
#define HAVE_ASSERT
#define HAVE_BTSTACK_STDIN
#define HAVE_MALLOC
#define HAVE_POSIX_FILE_IO
#define HAVE_POSIX_TIME

// BTstack features
#define ENABLE_CLASSIC
#define ENABLE_LOG_ERROR
#define ENABLE_PRINTF_TO_LOG

// Large ACL buffers so LHDC packets at up to 1 Mbps fit into 2-DH5/3-DH5 frames
#define HCI_ACL_PAYLOAD_SIZE (1691 + 4)
#define HCI_INCOMING_PRE_BUFFER_SIZE 14

#define NVM_NUM_DEVICE_DB_ENTRIES 16
#define NVM_NUM_LINK_KEYS         16

#endif
