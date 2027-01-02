// iOS-accurate-enough stub for host tests: dispatch_async_f takes a plain C function pointer,
// so the fake backend can run the scan inline instead of needing clang blocks.
#pragma once
typedef void* dispatch_queue_t;
typedef void (*dispatch_function_t)(void*);
#define DISPATCH_QUEUE_PRIORITY_DEFAULT 0
dispatch_queue_t dispatch_get_global_queue(long priority, unsigned long flags);
void dispatch_async_f(dispatch_queue_t queue, void* context, dispatch_function_t work);
