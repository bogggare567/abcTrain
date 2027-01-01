#pragma once

#include <atomic>
#include <cstddef>

// Non-parametric, non-APVTS layer of temporary parameter values for the
// "Ear" practice session (G's DAW state safety audit, variant B).
//
// Entries are resolved from parameter IDs to std::atomic<float>* pointers on
// the message thread only. Audio-thread lookup compares parameter pointers
// against fixed lock-free atomic slots inside a seqlock window: no String,
// no vector, no std::function, no locks, no heap allocation on the audio thread.
//
// Priority in the processors' valueOf/read is:
//   single setCheckOverride  ->  this practice layer  ->  apvts raw value.
// When the layer is empty (count == 0) and never written (seq == 0), valueFor
// returns raw->load() directly - identical to the pre-layer DSP path.
class PracticeOverrideLayer
{
public:
    static constexpr int maxOverrides = 24;

    struct Entry
    {
        std::atomic<float>* param = nullptr;
        float value = 0.0f;
    };

    PracticeOverrideLayer() noexcept
    {
        for (int i = 0; i < maxOverrides; ++i)
        {
            paramPtrs[i].store (nullptr, std::memory_order_relaxed);
            values[i].store (0.0f, std::memory_order_relaxed);
        }
    }

    // Message thread only (single writer). Each slot is its own native
    // lock-free atomic, so even a torn seqlock read never races non-atomic data.
    void publish (const Entry* entries, int count) noexcept
    {
        seq.fetch_add (1u, std::memory_order_acq_rel);   // odd: write in progress

        const int n = count < 0 ? 0 : (count > maxOverrides ? maxOverrides : count);
        for (int i = 0; i < n; ++i)
        {
            values[(size_t) i].store (entries[(size_t) i].value, std::memory_order_relaxed);
            paramPtrs[(size_t) i].store (entries[(size_t) i].param, std::memory_order_release);
        }

        slotCount.store (n, std::memory_order_relaxed);
        for (int i = n; i < maxOverrides; ++i)
            paramPtrs[(size_t) i].store (nullptr, std::memory_order_relaxed);

        seq.fetch_add (1u, std::memory_order_release);   // even: stable snapshot
    }

    void clear() noexcept
    {
        seq.fetch_add (1u, std::memory_order_acq_rel);

        slotCount.store (0, std::memory_order_relaxed);
        for (int i = 0; i < maxOverrides; ++i)
            paramPtrs[(size_t) i].store (nullptr, std::memory_order_relaxed);

        seq.fetch_add (1u, std::memory_order_release);
    }

    // Audio thread safe: bounded fixed array, atomic loads only, no retry loop
    // that can spin - on a concurrent publish it takes raw->load() for this block.
    float valueFor (std::atomic<float>* raw) const noexcept
    {
        if (raw == nullptr)
            return 0.0f;

        const auto s1 = seq.load (std::memory_order_acquire);

        if (s1 != 0u && (s1 & 1u) == 0u)
        {
            const int n = slotCount.load (std::memory_order_relaxed);
            const int limit = n < 0 ? 0 : (n > maxOverrides ? maxOverrides : n);

            for (int i = 0; i < limit; ++i)
            {
                if (paramPtrs[(size_t) i].load (std::memory_order_acquire) == raw)
                {
                    const float v = values[(size_t) i].load (std::memory_order_relaxed);
                    if (seq.load (std::memory_order_acquire) == s1)
                        return v;
                    break;
                }
            }

            if (seq.load (std::memory_order_acquire) == s1)
                return raw->load();
        }

        return raw->load();
    }

    int activeCount() const noexcept { return slotCount.load (std::memory_order_relaxed); }

private:
    PracticeOverrideLayer (const PracticeOverrideLayer&) = delete;
    PracticeOverrideLayer& operator= (const PracticeOverrideLayer&) = delete;

    std::atomic<std::atomic<float>*> paramPtrs[maxOverrides];
    std::atomic<float> values[maxOverrides];
    std::atomic<int> slotCount { 0 };
    std::atomic<unsigned> seq { 0 };
};

enum class EarPracticeFamily { eq, comp, verb };
