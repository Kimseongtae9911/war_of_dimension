#pragma once
#include <winsock2.h>
#include <Windows.h>
#include <chrono>
#include <optional>
#include <stdexcept>
#include <string>

namespace wod::core
{
// 하나의 timer 소비자와 여러 notifier. Notify는 Wait 직전에 와도 유실되지 않는다.
// 파괴 전에 소비자/생산자 스레드를 모두 join해야 한다.
class DeadlineWait
{
  public:
    using Clock = std::chrono::steady_clock;

    DeadlineWait()
    {
        m_timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_MODIFY_STATE | SYNCHRONIZE);
        m_highResolution = m_timer != nullptr;
        if (!m_timer && GetLastError() == ERROR_INVALID_PARAMETER)
            m_timer = CreateWaitableTimerExW(nullptr, nullptr, 0, TIMER_MODIFY_STATE | SYNCHRONIZE);

        if (!m_timer)
            throw std::runtime_error("CreateWaitableTimerEx: " + std::to_string(GetLastError()));

        m_wake = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        if (!m_wake)
        {
            const auto error = GetLastError();
            CloseHandle(m_timer);
            throw std::runtime_error("CreateEvent: " + std::to_string(error));
        }
    }

    ~DeadlineWait()
    {
        CloseHandle(m_wake);
        CloseHandle(m_timer);
    }

    DeadlineWait(const DeadlineWait&) = delete;
    DeadlineWait& operator=(const DeadlineWait&) = delete;

    bool HighResolution() const
    {
        return m_highResolution;
    }

    void Notify()
    {
        if (!SetEvent(m_wake))
            throw std::runtime_error("SetEvent: " + std::to_string(GetLastError()));
    }

    void Wait(std::optional<Clock::time_point> _deadline = std::nullopt)
    {
        HANDLE handles[] = {m_wake, m_timer};
        DWORD count = 1;
        if (_deadline)
        {
            const auto remaining = *_deadline - Clock::now();
            if (remaining <= Clock::duration::zero())
                return;

            LARGE_INTEGER due{};
            due.QuadPart = -std::chrono::ceil<std::chrono::duration<long long, std::ratio<1, 10000000>>>(remaining).count();
            if (!SetWaitableTimerEx(m_timer, &due, 0, nullptr, nullptr, nullptr, 0))
                throw std::runtime_error("SetWaitableTimerEx: " + std::to_string(GetLastError()));

            count = 2;
        }

        const auto result = WaitForMultipleObjects(count, handles, FALSE, INFINITE);
        if (result != WAIT_OBJECT_0 && !(count == 2 && result == WAIT_OBJECT_0 + 1))
            throw std::runtime_error("Timer wait: " + std::to_string(GetLastError()));
    }

  private:
    HANDLE m_timer = nullptr;
    HANDLE m_wake = nullptr;
    bool m_highResolution = false;
};
}
