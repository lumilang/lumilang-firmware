#pragma once
/* @req CAP-1: a 64-bit host's free pool and LumiLang heap are a board's times their ratio, so it admits what a board admits (benchmarks/host-pool-ratio.yml). */
#if __SIZEOF_POINTER__ == 8 && !defined(__ANDROID__)
#define HOST_POOL_BYTES(board) ((((board) - 5896) * 1231 / 1000 + 9448) & ~7)   /* 5896 / 9448: a box's resident pool, 32 / 64-bit */
/* LumiLang heap peak, host / wasm32, 212 corpus documents at 240x240 round, --scaled-cache 0: median 1.102, largest 1.293 (instrument_attitude). */
#define HOST_HEAP_BYTES(board) ((board) * 13 / 10)
#else
#define HOST_POOL_BYTES(board) (board)
#define HOST_HEAP_BYTES(board) (board)
#endif
#define LV_MEM_SIZE HOST_POOL_BYTES(CONFIG_LV_MEM_SIZE)
