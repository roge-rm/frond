#ifndef _SCHEDULER_H_
#define _SCHEDULER_H_

#include <algorithm>
#include <cstdint>

#include "Logging.h"
#include "cputil.h"
#include "savestate/savestateAll.h"

#define SCHEDULER_TASK_TIMER 0
#define SCHEDULER_TASK_RTC 1
#define SCHEDULER_TASK_LCD 2
#define SCHEDULER_TASK_I2S 3
#define SCHEDULER_TASK_PCM 4
#define SCHEDULER_TASK_AUX_1 5
#define SCHEDULER_TASK_AUX_2 6
#define SCHEDULER_TASK_AUX_3 7

constexpr uint64_t operator""_sec(unsigned long long seconds) { return seconds * 1000000000ull; }
constexpr uint64_t operator""_msec(unsigned long long mseconds) { return mseconds * 1000000ull; }
constexpr uint64_t operator""_usec(unsigned long long useconds) { return useconds * 1000ull; }
constexpr uint64_t operator""_nsec(unsigned long long nseconds) { return nseconds; }

template <typename T>
class Scheduler {
   public:
    explicit Scheduler(T& dispatchDelegate);

    void ScheduleTask(uint32_t taskType, uint64_t period, uint32_t batchTicks);
    void ScheduleTaskFrom(uint32_t taskType, uint64_t period, uint64_t guestNs);
    void RescheduleTask(uint32_t taskType, uint32_t batchTicks);
    void RescheduleTaskAtLeast(uint32_t taskType, uint32_t batchTicks);
    inline void UnscheduleTask(uint32_t taskType);

    uint64_t CyclesToNextUpdate(uint64_t cyclesPerSecond);

    void Advance(uint64_t cycles, uint64_t cyclesPerSecond);
    uint64_t ElapsedNsec(uint64_t cycles, uint64_t cyclesPerSecond) const;

    uint64_t GetTime() const;
    // CPU clocks of every Advance so far, whatever a saved state does to the time. Not saved.
    uint64_t Clocks() const { return clocks; }
    // The task whose deadline comes first (SCHEDULER_TASK_MAX + 1 and up: none).
    uint32_t NextTask() const { return queue[-1]; }
    bool TaskPeriodIs(uint32_t type, uint64_t period) const { return tasks[type].period == period; }
    uint64_t ElapsedTicks(uint32_t taskType, uint64_t extraNsec = 0) const {
        const auto& task = tasks[taskType];
        const uint64_t now = accTime + extraNsec;
        return now >= task.lastUpdate ? (now - task.lastUpdate) / task.period : 0;
    }

    uint64_t NextUpdate(uint32_t taskType) const { return tasks[taskType].nextUpdate; }
    uint32_t BatchedTicks(uint32_t taskType) const { return tasks[taskType].batchedTicks; }
    // Takes the ticks of a batch due by now, except its last one, out of it and leaves the task a batch of one tick.
    // The caller runs them itself.
    uint32_t TakeDueTicks(uint32_t taskType, uint64_t now);

    template <typename U>
    void Save(U& savestate);

    void Load(SavestateLoader<ChunkType>& loader);

   private:
    template <bool atLeast>
    inline void RescheduleTaskImpl(uint32_t taskType, uint32_t batchTicks);

    template <typename U>
    void DoSaveLoad(U& ChunkHelper);

   private:
    static constexpr int32_t SCHEDULER_TASK_MAX = SCHEDULER_TASK_AUX_3;
    static constexpr int32_t SCHEDULER_TASK_NONE = 0xff;
    static constexpr uint32_t SAVESTATE_VERSION = 1;

    struct Task {
        uint32_t batchedTicks{0};

        uint64_t period{0};
        uint64_t lastUpdate{0};
        uint64_t nextUpdate{0};
    };

   private:
    void UpdateNextUpdate();
    uint64_t PhaseAtRate(uint64_t rate) const;
    uint64_t ConvertCycles(uint64_t cycles, uint64_t rate, uint64_t& remainder) const;

   private:
    T& dispatchDelegate;

    Task tasks[SCHEDULER_TASK_MAX + 1];
    uint32_t queueBuffer[SCHEDULER_TASK_MAX + 2];
    uint32_t* queue{&queueBuffer[1]};

    uint64_t accTime{0};
    uint64_t clocks{0};
    // The part of a nanosecond left after Advance, in units of 1 / phaseRate.
    uint64_t phase{0}, phaseRate{0};
    uint64_t nextUpdate{1_sec};
};

///////////////////////////////////////////////////////////////////////////////
// IMPLEMENTATION
///////////////////////////////////////////////////////////////////////////////

template <typename T>
Scheduler<T>::Scheduler(T& dispatchDelegate) : dispatchDelegate(dispatchDelegate) {
    for (int i = -1; i <= SCHEDULER_TASK_MAX; i++) queue[i] = SCHEDULER_TASK_NONE;
}

template <typename T>
void Scheduler<T>::ScheduleTask(uint32_t taskType, uint64_t period, uint32_t batchTicks) {
    Task& task{tasks[taskType]};

    task.period = period;
    task.lastUpdate = accTime;
    task.batchedTicks = 0;

    RescheduleTask(taskType, batchTicks);
}

template <typename T>
void Scheduler<T>::ScheduleTaskFrom(uint32_t taskType, uint64_t period, uint64_t guestNs) {
    Task& task{tasks[taskType]};
    task.period = period;
    task.lastUpdate = guestNs;
    task.batchedTicks = 1;
    RescheduleTask(taskType, 1);
}

template <typename T>
void Scheduler<T>::RescheduleTask(uint32_t taskType, uint32_t batchTicks) {
    RescheduleTaskImpl<false>(taskType, batchTicks);
}

template <typename T>
void Scheduler<T>::RescheduleTaskAtLeast(uint32_t taskType, uint32_t batchTicks) {
    RescheduleTaskImpl<true>(taskType, batchTicks);
}

template <typename T>
template <bool atLeast>
void Scheduler<T>::RescheduleTaskImpl(uint32_t taskType, uint32_t batchTicks) {
    if (batchTicks == 0) return UnscheduleTask(taskType);

    Task& task{tasks[taskType]};

    if constexpr (atLeast) {
        const uint64_t accumulatedTicks = (accTime - task.lastUpdate) / task.period;
        if (accumulatedTicks > batchTicks) batchTicks = accumulatedTicks;
    }

    if (task.batchedTicks == 0) {
        task.lastUpdate =
            ((accTime - task.nextUpdate) / task.period) * task.period + task.nextUpdate;
    }

    task.batchedTicks = batchTicks;
    uint64_t nextUpdate = task.nextUpdate = task.lastUpdate + batchTicks * task.period;

    // The high-frequency timer usually remains the first task. Keep its
    // queue link when its new deadline is still strictly before its successor.
    // Equal deadlines use normal reinsertion to retain the existing tie order.
    if (queue[-1] == taskType &&
        (queue[taskType] > SCHEDULER_TASK_MAX ||
         nextUpdate < tasks[queue[taskType]].nextUpdate)) {
        UpdateNextUpdate();
        return;
    }

    int32_t idx = -1;
    bool inserted = false;
    bool deleted = false;
    const uint32_t nextTaskTypeBeforeReschedule = queue[taskType];

    do {
        uint32_t nextTaskType = queue[idx];

        if (nextTaskType == taskType) {
            queue[idx] = nextTaskTypeBeforeReschedule;
            nextTaskType = queue[idx];

            deleted = true;
            if (inserted) break;
        }

        if (!inserted &&
            (nextTaskType > SCHEDULER_TASK_MAX || tasks[nextTaskType].nextUpdate > nextUpdate)) {
            queue[idx] = taskType;
            queue[taskType] = nextTaskType;

            inserted = true;
            if (deleted) break;
        }

        idx = nextTaskType;
    } while (idx <= SCHEDULER_TASK_MAX);

    UpdateNextUpdate();
}

template <typename T>
uint32_t Scheduler<T>::TakeDueTicks(uint32_t taskType, uint64_t now) {
    Task& task{tasks[taskType]};
    if (task.batchedTicks <= 1) return 0;
    const uint64_t elapsed = now >= task.lastUpdate ? (now - task.lastUpdate) / task.period : 0;
    const uint32_t due = uint32_t(std::min<uint64_t>(elapsed, task.batchedTicks - 1));
    task.lastUpdate += due * task.period;
    RescheduleTaskImpl<false>(taskType, 1);
    return due;
}

template <typename T>
void Scheduler<T>::UnscheduleTask(uint32_t taskType) {
    tasks[taskType].batchedTicks = 0;

    for (int32_t idx = -1; idx <= SCHEDULER_TASK_MAX; idx = queue[idx]) {
        const uint32_t nextTaskType = queue[idx];

        if (nextTaskType == taskType) {
            queue[idx] = queue[nextTaskType];
            break;
        }
    }

    UpdateNextUpdate();
}

template <typename T>
uint64_t Scheduler<T>::CyclesToNextUpdate(uint64_t cyclesPerSecond) {
    if (nextUpdate <= accTime) return 1;
    // The product nearly always fits in 64 bits, where dividing by the constant is a multiply;
    // a 128-bit divide is a library call on arm64. Same result either way.
    uint64_t product;
    if (!__builtin_mul_overflow(nextUpdate - accTime, cyclesPerSecond, &product))
        return (product - PhaseAtRate(cyclesPerSecond)) / 1_sec + 1;
    const __uint128_t requested = (__uint128_t(nextUpdate - accTime) * cyclesPerSecond - PhaseAtRate(cyclesPerSecond)) / 1_sec + 1;
    return requested > UINT64_MAX ? UINT64_MAX : uint64_t(requested);
}

template <typename T>
uint64_t Scheduler<T>::PhaseAtRate(uint64_t rate) const {
    if (phaseRate == rate || !phase) return phase;
    return uint64_t(__uint128_t(phase) * rate / phaseRate);
}

template <typename T>
uint64_t Scheduler<T>::ConvertCycles(uint64_t cycles, uint64_t rate, uint64_t& remainder) const {
    const uint64_t carry = PhaseAtRate(rate);
    uint64_t numerator;
    if (!__builtin_mul_overflow(cycles, 1_sec, &numerator) &&
        !__builtin_add_overflow(numerator, carry, &numerator)) {
        remainder = numerator % rate;
        return numerator / rate;
    }
    const __uint128_t wide = __uint128_t(cycles) * 1_sec + carry;
    remainder = uint64_t(wide % rate);
    return uint64_t(wide / rate);
}

template <typename T>
uint64_t Scheduler<T>::ElapsedNsec(uint64_t cycles, uint64_t cyclesPerSecond) const {
    uint64_t unused;
    return cycles && cyclesPerSecond ? ConvertCycles(cycles, cyclesPerSecond, unused) : 0;
}

template <typename T>
void Scheduler<T>::Advance(uint64_t cycles, uint64_t cyclesPerSecond) {
    clocks += cycles;
    if (cycles && cyclesPerSecond) {
        accTime += ConvertCycles(cycles, cyclesPerSecond, phase);
        phaseRate = cyclesPerSecond;
    }
    if (accTime < nextUpdate) return;

    while (true) {
        const uint32_t taskType = queue[-1];
        if (taskType > SCHEDULER_TASK_MAX) break;

        Task& task{tasks[taskType]};

        if (task.nextUpdate > accTime) break;

        // IRQ delivery can wake the CPU and reschedule this very task. Account
        // for the batch actually dispatched, not a size changed by that callback.
        const uint32_t dispatchedTicks = task.batchedTicks;
        const uint64_t dispatchedPeriod = task.period;
        const uint32_t batchTicks = dispatchDelegate.DispatchTicks(taskType, dispatchedTicks);
        task.lastUpdate += dispatchedTicks * dispatchedPeriod;

        RescheduleTaskImpl<false>(taskType, batchTicks);
    }

    UpdateNextUpdate();
}

template <typename T>
uint64_t Scheduler<T>::GetTime() const {
    return accTime;
}

template <typename T>
void Scheduler<T>::UpdateNextUpdate() {
    if (queue[-1] <= SCHEDULER_TASK_MAX) {
        nextUpdate = tasks[queue[-1]].nextUpdate;
    } else {
        nextUpdate = accTime + 1_sec;
    }
}

template <typename T>
template <typename U>
void Scheduler<T>::Save(U& savestate) {
    auto chunk = savestate.GetChunk(ChunkType::scheduler, SAVESTATE_VERSION);
    if (!chunk) ERR("unable to allocate chunk");

    SaveChunkHelper helper(*chunk);
    DoSaveLoad(helper);
    helper.Do64(phase).Do64(phaseRate);
}

template <typename T>
void Scheduler<T>::Load(SavestateLoader<ChunkType>& loader) {
    uint32_t version;
    Chunk* chunk = loader.GetChunkOrFail(ChunkType::scheduler, SAVESTATE_VERSION, "scheduler", version);
    if (!chunk) return;

    LoadChunkHelper helper(*chunk);
    DoSaveLoad(helper);
    phase = phaseRate = 0;
    if (version >= 1) {
        helper.Do64(phase).Do64(phaseRate);
        if (phase && phase >= phaseRate) {
            loader.NotifyError();
            return;
        }
    }

    UpdateNextUpdate();
}

template <typename T>
template <typename U>
void Scheduler<T>::DoSaveLoad(U& chunkHelper) {
    for (size_t i = 0; i <= SCHEDULER_TASK_MAX; i++) {
        Task& task(tasks[i]);

        chunkHelper.Do32(task.batchedTicks)
            .Do64(task.period)
            .Do64(task.lastUpdate)
            .Do64(task.nextUpdate)
            .Do32(queue[i]);
    }

    chunkHelper.Do32(queue[-1]).Do64(accTime);
}

#endif  // _SCHEDULER_H_