#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <utility>

// Owner-backed published storage for the audited Joshua balcony grass arena.
//
// The registry only owns the reusable GPU view. A consumer receives a shared
// owner lease and must retain it until its slot fence retires. Invalidating or
// releasing this registry therefore cannot revoke a lease already handed out.
namespace xbg_resident_storage {

inline constexpr uint64_t target_address = 0x7a1c9d0860ull;
inline constexpr uint64_t target_bytes = 56889344ull;
inline constexpr char target_writer_key[] = "3c2b8a10818baf41";

template<class Owner, class View>
class Registry {
public:
    struct Entry {
        uint64_t address = 0;
        uint64_t bytes = 0;
        uint64_t stamp = 0;
        uint64_t producer_slot_serial = 0;
        std::string writer_key;
        std::shared_ptr<Owner> owner;
        View view{};
    };

    bool publish(uint64_t address, uint64_t bytes, uint64_t stamp,
                 uint64_t producer_slot_serial, uint64_t expected_generation,
                 const char *writer_key, std::shared_ptr<Owner> owner,
                 const View &view) {
        if (!exact_target(address, bytes) || !writer_key ||
            std::string(writer_key) != target_writer_key ||
            !producer_slot_serial || expected_generation != generation_ ||
            !owner || !view.mapped || view.size < bytes) {
            return false;
        }
        Entry next;
        next.address = address;
        next.bytes = bytes;
        next.stamp = stamp;
        next.producer_slot_serial = producer_slot_serial;
        next.writer_key = writer_key;
        next.owner = std::move(owner);
        next.view = view;
        entry_ = std::make_unique<Entry>(std::move(next));
        ++generation_;
        return true;
    }

    bool lookup(uint64_t address, uint64_t bytes, uint64_t expected_generation,
                const char *writer_key, uint64_t align,
                std::shared_ptr<Owner> &owner, View &view) const {
        if (!entry_ || expected_generation != generation_ ||
            !exact_target(address, bytes) || !writer_key ||
            entry_->writer_key != writer_key ||
            (align > 1 && entry_->view.offset % align)) {
            return false;
        }
        owner = entry_->owner;
        view = entry_->view;
        return true;
    }

    bool invalidate_range(uint64_t address, uint64_t bytes) {
        if (!entry_ || !overlaps(address, bytes, entry_->address, entry_->bytes))
            return false;
        release();
        return true;
    }

    bool drop_pool(uint64_t address, uint64_t bytes) {
        return invalidate_range(address, bytes);
    }

    bool release() {
        if (!entry_)
            return false;
        entry_.reset();
        ++generation_;
        return true;
    }

    bool release_if_owner(const std::shared_ptr<Owner> &owner) {
        if (!entry_ || !owner || entry_->owner != owner)
            return false;
        entry_.reset();
        ++generation_;
        return true;
    }

    const Entry *current() const { return entry_.get(); }
    uint64_t generation() const { return generation_; }
    bool live() const { return bool(entry_); }

    // Advance the epoch while preserving the current published owner. Used
    // when a newer producer starts but must not reuse the old result.
    uint64_t supersede() {
        if (!entry_)
            return generation_;
        entry_.reset();
        return ++generation_;
    }

    static bool exact_target(uint64_t address, uint64_t bytes) {
        return address == target_address && bytes == target_bytes;
    }

private:
    static bool overlaps(uint64_t a, uint64_t a_bytes,
                         uint64_t b, uint64_t b_bytes) {
        return a_bytes && b_bytes && a <= UINT64_MAX - a_bytes &&
               b <= UINT64_MAX - b_bytes &&
               a < b + b_bytes && b < a + a_bytes;
    }

    std::unique_ptr<Entry> entry_;
    uint64_t generation_ = 0;
};

}  // namespace xbg_resident_storage
