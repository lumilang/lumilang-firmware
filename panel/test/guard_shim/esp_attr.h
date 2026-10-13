#pragma once
/* @req SEC-22. RTC memory is a static on a host; test_confirm_guard.c resets it between cases. */
#define RTC_NOINIT_ATTR   // namecheck: ok ESP-IDF macro shimmed
