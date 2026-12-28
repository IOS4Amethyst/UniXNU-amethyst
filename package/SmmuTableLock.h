// SPDX-License-Identifier: BSD-2-Clause-Patent
// One lock for the apps SMMU's stream table (SMR and S2CR). Touch, audio, Wi-Fi, video, Bluetooth and USB each look for a free
// stream-match group and then claim it, from threads of their own that start within the same second. Without a lock two can pick the
// same group: touch noticed and gave up for the whole boot (kaud77, kaud78, kaud83: route commit=-22); the others would overwrite.
// Hold it from the search to the claim. Thread context only, not recursive.
#pragma once
#include <IOKit/IOLib.h>
#include <stdint.h>
extern "C" uint32_t amethyst_smmu_table_busy;   // AmethystTouchLoopbackStage.cpp
class SmmuTableLock {
    bool held = true;
public:
    SmmuTableLock() {while (__atomic_exchange_n(&amethyst_smmu_table_busy, 1u, __ATOMIC_ACQUIRE)) IOSleep(1);}
    ~SmmuTableLock() {release();}
    void release() {if (held) {held = false; __atomic_store_n(&amethyst_smmu_table_busy, 0u, __ATOMIC_RELEASE);}}
    SmmuTableLock(const SmmuTableLock &) = delete;
    SmmuTableLock &operator=(const SmmuTableLock &) = delete;
};
