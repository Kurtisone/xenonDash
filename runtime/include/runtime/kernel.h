/**
 * @file        kernel.h
 * @brief       Umbrella header for Xbox kernel types and objects
 *
 * @copyright   Copyright (c) 2026 Tom Clay <tomc@tctechstuff.com>
 *              All rights reserved.
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#pragma once

// Core system types (X_STATUS, X_RESULT, X_HRESULT, X_HANDLE)
#include <runtime/system/xtypes.h>

// I/O types (file attributes, overlapped)
#include <runtime/system/xio.h>

// Kernel objects
#include <runtime/system/xevent.h>
#include <runtime/system/xfile.h>
#include <runtime/system/xmutant.h>
#include <runtime/system/xobject.h>
#include <runtime/system/xsemaphore.h>
#include <runtime/system/xthread.h>
#include <runtime/system/xtimer.h>

// Memory (Xbox API wrappers - core Memory class is in runtime/memory.h)
#include <runtime/system/xmemory.h>

// System state
#include <runtime/system/kernel_state.h>
