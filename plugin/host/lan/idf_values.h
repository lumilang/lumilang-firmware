#pragma once
/* @req PLG-186 - what ESP-IDF's own esp_http_server.h names and the host shims lack, for every source of the build. */
#include "esp_heap_caps.h"

#define tskIDLE_PRIORITY 0
#define tskNO_AFFINITY   0x7FFFFFFF

/* The values of the shipped image (IDF's defaults, which panel/sdkconfig.defaults leaves). */
#define CONFIG_HTTPD_MAX_REQ_HDR_LEN 1024
#define CONFIG_HTTPD_MAX_URI_LEN 512
#define CONFIG_HTTPD_ERR_RESP_NO_DELAY 1
#define CONFIG_HTTPD_PURGE_BUF_LEN 32
#define CONFIG_LWIP_MAX_SOCKETS 32
#define CONFIG_LWIP_UDP_RECVMBOX_SIZE 6
#define CONFIG_LWIP_IPV4 1
#define CONFIG_LWIP_NETIF_LOOPBACK 1

#define ESP_COMPILER_DIAGNOSTIC_PUSH_IGNORE(warning)
#define ESP_COMPILER_DIAGNOSTIC_POP(warning)
