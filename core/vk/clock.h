// Open2GPU core: host clock. SPDX-License-Identifier: MIT
// monotonicNs() lives in the platform layer (platform/clock.h): CLOCK_MONOTONIC
// on Linux, QueryPerformanceCounter on Windows. This header stays for existing includes.
#pragma once

#include "platform/clock.h"
