// SPDX-License-Identifier: MIT
// Minimal host-test stub for <sys/resource_private.h>.
#pragma once

#define PRIO_DARWIN_GPU_ALLOW 0
#define PRIO_DARWIN_GPU_BACKGROUND 1
#define PRIO_DARWIN_GPU_UTILITY 2

extern "C" int task_get_gpu_role(void *task);
