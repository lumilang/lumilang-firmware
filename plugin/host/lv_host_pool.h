#pragma once
/* @req CAP-1: a 64-bit host's free pool is a board's times its charge ratio, so it admits what a board admits (benchmarks/host-pool-ratio.yml). */
#if __SIZEOF_POINTER__ == 8 && !defined(__ANDROID__)
#define HOST_POOL_BYTES(board) ((((board) - 5896) * 1231 / 1000 + 9448) & ~7)   /* 5896 / 9448: a box's resident pool, 32 / 64-bit */
#else
#define HOST_POOL_BYTES(board) (board)
#endif
#define LV_MEM_SIZE HOST_POOL_BYTES(CONFIG_LV_MEM_SIZE)
