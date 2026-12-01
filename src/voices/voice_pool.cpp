#include "tabulasonora/voice_pool.hpp"

#include <algorithm>
#include <limits>

namespace ts {

VoicePool::VoicePool(int polyphony, bool growing)
    : capacity_(std::max(1, polyphony)), high_water_(std::max(1, polyphony)), growing_(growing)
{
    state_.assign(static_cast<std::size_t>(capacity_), VoiceState::free);
    channel_.assign(static_cast<std::size_t>(capacity_), 0);
    note_.assign(static_cast<std::size_t>(capacity_), 0);
    velocity_.assign(static_cast<std::size_t>(capacity_), 0);
    note_group_.assign(static_cast<std::size_t>(capacity_), 0);
    sequence_.assign(static_cast<std::size_t>(capacity_), 0);
}

int VoicePool::grow()
{
    const int first = capacity_;
    ++growth_count_;
    capacity_ += growth_chunk;
    high_water_ = std::max(high_water_, capacity_);

    const auto size = static_cast<std::size_t>(capacity_);
    state_.resize(size, VoiceState::free);
    channel_.resize(size, 0);
    note_.resize(size, 0);
    velocity_.resize(size, 0);
    note_group_.resize(size, 0);
    sequence_.resize(size, 0);
    return first;
}

int VoicePool::active_count() const noexcept
{
    return static_cast<int>(std::count_if(
        state_.begin(), state_.end(), [](VoiceState s) { return s != VoiceState::free; }));
}

Voice VoicePool::allocate(int channel, int note, int velocity, int note_group)
{
    int index = find_free();

    // A growing pool takes the branch a stealing one would have: rather than choosing a victim, it
    // makes room. Every note in the file sounds, at the cost of an unbounded slot count.
    if (index < 0 && growing_) {
        index = grow();
    }

    if (index < 0) {
        index = find_oldest(VoiceState::releasing);
    }
    if (index < 0) {
        index = find_oldest(VoiceState::held);
    }
    if (index < 0) {
        index = 0;
    }

    const auto slot = static_cast<std::size_t>(index);
    if (state_[slot] != VoiceState::free) {
        ++steal_count_;
        // Take the whole note, not half of it: a surviving partial of a stolen note would keep
        // sounding on its own.
        steal_group(note_group_[slot], index);
        if (stealing) {
            stealing(index);
        }
    }

    state_[slot] = VoiceState::held;
    channel_[slot] = channel;
    note_[slot] = note;
    velocity_[slot] = velocity;
    note_group_[slot] = note_group;
    sequence_[slot] = ++counter_;

    // Move the group to most-recently-used, as note_group_lru_push appends to the LRU tail. A
    // re-struck group thus outranks an untouched older one when the next steal chooses a victim.
    const auto group = static_cast<std::size_t>(note_group);
    if (group >= group_lru_.size()) {
        group_lru_.resize(group + 1, 0);
    }
    group_lru_[group] = ++lru_counter_;

    return Voice{this, index};
}

int VoicePool::release(int channel, int note) noexcept
{
    int released = 0;
    for (std::size_t i = 0; i < state_.size(); ++i) {
        if (state_[i] == VoiceState::held && channel_[i] == channel && note_[i] == note) {
            state_[i] = VoiceState::releasing;
            ++released;
        }
    }
    return released;
}

void VoicePool::reset() noexcept
{
    std::fill(state_.begin(), state_.end(), VoiceState::free);
    // The counts are not cleared: a reset is a message in the stream, and whether the render as a
    // whole ever ran out of voices is a property of the render, not of the stretch since the last
    // reset.
    counter_ = 0;
    lru_counter_ = 0;
    next_note_group_ = 0;
    group_lru_.clear();
}

std::vector<Voice> VoicePool::active() const
{
    std::vector<Voice> voices;
    for (int i = 0; i < capacity_; ++i) {
        if (state_[static_cast<std::size_t>(i)] != VoiceState::free) {
            voices.push_back(Voice{this, i});
        }
    }
    return voices;
}

int VoicePool::find_free() const noexcept
{
    for (int i = 0; i < capacity_; ++i) {
        if (state_[static_cast<std::size_t>(i)] == VoiceState::free) {
            return i;
        }
    }
    return -1;
}

int VoicePool::find_oldest(VoiceState state) const noexcept
{
    // Least-recently-used note group in this state, the order voice_steal_run walks the LRU list.
    // The group's last-use stamp (not the slot's allocation sequence) is the key, so a re-struck
    // group is spared ahead of an untouched older one. Lowest slot index breaks ties.
    int best = -1;
    std::int64_t oldest = std::numeric_limits<std::int64_t>::max();
    for (int i = 0; i < capacity_; ++i) {
        const auto slot = static_cast<std::size_t>(i);
        if (state_[slot] != state) {
            continue;
        }
        const auto group = static_cast<std::size_t>(note_group_[slot]);
        const std::int64_t lru = group < group_lru_.size() ? group_lru_[group] : 0;
        if (lru < oldest) {
            oldest = lru;
            best = i;
        }
    }
    return best;
}

void VoicePool::steal_group(int note_group, int except)
{
    if (note_group == 0) {
        return;
    }

    for (int i = 0; i < capacity_; ++i) {
        const auto slot = static_cast<std::size_t>(i);
        if (i != except && note_group_[slot] == note_group && state_[slot] != VoiceState::free) {
            state_[slot] = VoiceState::free;
            if (stealing) {
                stealing(i);
            }
        }
    }
}

} // namespace ts
