// Reflex entry points resolved from the driver's nvapi64.dll, so no NVAPI import library is needed.
// Structures, versions and interface IDs are from https://github.com/NVIDIA/nvapi at 51e5aae.
//
// Copyright (c) 2019-2026 NVIDIA CORPORATION & AFFILIATES. All rights reserved.
// SPDX-License-Identifier: MIT
//
// Permission is hereby granted, free of charge, to any person obtaining a copy of this software and
// associated documentation files (the "Software"), to deal in the Software without restriction, including
// without limitation the rights to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
// copies of the Software, and to permit persons to whom the Software is furnished to do so, subject to the
// following conditions:
//
// The above copyright notice and this permission notice shall be included in all copies or substantial
// portions of the Software.
//
// THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED, INCLUDING BUT NOT
// LIMITED TO THE WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO
// EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER
// IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR
// THE USE OR OTHER DEALINGS IN THE SOFTWARE.
#pragma once
#include <windows.h>
#include <unknwn.h>
#include <cstdint>

namespace reflex {

struct SleepMode {
    uint32_t version;
    uint8_t lowLatency, lowLatencyBoost;
    uint32_t minimumIntervalUs;
    uint8_t useMarkersToOptimize, useMinQueueTime, reserved[30];
};
struct SleepStatus {
    uint32_t version;
    uint8_t lowLatency, fullscreenVrr, controlPanelVsync;
    uint32_t sleepIntervalUs;
    uint8_t gameSleep, fullscreenIFlip, fgMultiplier, dynamicFg;
    uint32_t dynamicFrameTimeUs;
    uint8_t reserved[114];
};
struct LatencyMarker {
    uint32_t version;
    uint64_t frame;
    int32_t type;
    uint64_t reserved0;
    uint8_t reserved[56];
};
enum MarkerType : int32_t { SimulationStart, SimulationEnd, SubmitStart, SubmitEnd, PresentStart, PresentEnd, InputSample };

template <class T> T versioned() {
    T t{};
    t.version = uint32_t(sizeof(T) | 1 << 16);
    return t;
}

using Plain = int(__cdecl*)();
inline Plain initialize, unload;
inline int(__cdecl* setSleepMode)(IUnknown*, SleepMode*);
inline int(__cdecl* getSleepStatus)(IUnknown*, SleepStatus*);
inline int(__cdecl* sleep)(IUnknown*);
inline int(__cdecl* setMarker)(IUnknown*, LatencyMarker*);

inline bool load() {
    HMODULE dll = LoadLibraryExW(L"nvapi64.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!dll) return false;
    auto query = reinterpret_cast<void*(__cdecl*)(uint32_t)>(GetProcAddress(dll, "nvapi_QueryInterface"));
    if (!query) return false;
    auto resolve = [&](auto& f, uint32_t id) { return (f = reinterpret_cast<std::remove_reference_t<decltype(f)>>(query(id))) != nullptr; };
    return resolve(initialize, 0x0150E828) && resolve(unload, 0xD22BDD7E) && resolve(setSleepMode, 0xAC1CA9E0) &&
           resolve(getSleepStatus, 0xAEF96CA1) && resolve(sleep, 0x852CD1D2) && resolve(setMarker, 0xD9984C05);
}

} // namespace reflex
