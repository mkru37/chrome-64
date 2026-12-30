#include "jvm/handle_table.h"

#include "core/diagnostics.h"

namespace chrome::jvm {

RuntimeHandleTable::RuntimeHandleTable() {
    // Reserve slot 0 as permanently invalid (handle == 0 means null).
    entries_.push_back(RuntimeHandleEntry{});
}

uint32_t RuntimeHandleTable::MakeHandle(uint32_t index, uint32_t generation) {
    CHROME_VERIFY(index > 0 && index <= kIndexMask, "RuntimeHandleTable slot index out of 20-bit range");
    CHROME_VERIFY(generation > 0 && generation <= kMaxGeneration, "RuntimeHandleTable generation out of 11-bit range");
    return (generation << kIndexBits) | (index & kIndexMask);
}

uint32_t RuntimeHandleTable::Allocate(void* ptr, RuntimeHandleType type) {
    CHROME_VERIFY(ptr != nullptr, "RuntimeHandleTable::Allocate requires non-null pointer");
    CHROME_VERIFY(type != RuntimeHandleType::None, "RuntimeHandleTable::Allocate requires valid type tag");

    uint32_t slotIndex = 0;
    if (!freeSlots_.empty()) {
        slotIndex = freeSlots_.back();
        freeSlots_.pop_back();
    } else {
        slotIndex = static_cast<uint32_t>(entries_.size());
        CHROME_VERIFY(slotIndex <= kIndexMask, "RuntimeHandleTable capacity exhausted");
        entries_.push_back(RuntimeHandleEntry{});
    }

    RuntimeHandleEntry& entry = entries_[slotIndex];
    if (entry.generation == 0) {
        entry.generation = 1;
    }
    entry.ptr = ptr;
    entry.typeTag = static_cast<uint32_t>(type);
    ++activeCount_;

    return MakeHandle(slotIndex, entry.generation);
}

void* RuntimeHandleTable::Resolve(uint32_t handle, RuntimeHandleType expectedType) const {
    if (handle == 0) {
        return nullptr;
    }
    const uint32_t index = ExtractIndex(handle);
    const uint32_t gen = ExtractGeneration(handle);
    if (index == 0 || index >= entries_.size()) {
        return nullptr;
    }
    const RuntimeHandleEntry& entry = entries_[index];
    if (entry.ptr == nullptr || entry.generation != gen) {
        return nullptr;
    }
    if (expectedType != RuntimeHandleType::None &&
        entry.typeTag != static_cast<uint32_t>(expectedType)) {
        return nullptr;
    }
    return entry.ptr;
}

RuntimeHandleType RuntimeHandleTable::GetType(uint32_t handle) const {
    if (handle == 0) {
        return RuntimeHandleType::None;
    }
    const uint32_t index = ExtractIndex(handle);
    const uint32_t gen = ExtractGeneration(handle);
    if (index == 0 || index >= entries_.size()) {
        return RuntimeHandleType::None;
    }
    const RuntimeHandleEntry& entry = entries_[index];
    if (entry.ptr == nullptr || entry.generation != gen) {
        return RuntimeHandleType::None;
    }
    return static_cast<RuntimeHandleType>(entry.typeTag);
}

bool RuntimeHandleTable::Free(uint32_t handle) {
    if (handle == 0) {
        return false;
    }
    const uint32_t index = ExtractIndex(handle);
    const uint32_t gen = ExtractGeneration(handle);
    if (index == 0 || index >= entries_.size()) {
        return false;
    }
    RuntimeHandleEntry& entry = entries_[index];
    if (entry.ptr == nullptr || entry.generation != gen) {
        return false;
    }

    entry.ptr = nullptr;
    entry.typeTag = 0;
    entry.generation = (entry.generation >= kMaxGeneration) ? 1u : (entry.generation + 1u);
    freeSlots_.push_back(index);
    if (activeCount_ > 0) {
        --activeCount_;
    }
    return true;
}

void RuntimeHandleTable::Clear() {
    entries_.clear();
    entries_.push_back(RuntimeHandleEntry{});
    freeSlots_.clear();
    activeCount_ = 0;
}

} // namespace chrome::jvm
