//-----------------------------------------------------------------------------
// File: CGameTimer.cpp
//-----------------------------------------------------------------------------

#include "stdafx.h"
#include "Timer.h"

CGameTimer::CGameTimer()
{
	::QueryPerformanceFrequency((LARGE_INTEGER *)&m_nPerformanceFrequencyPerSec);
	::QueryPerformanceCounter((LARGE_INTEGER *)&m_nLastPerformanceCounter); 
	m_fTimeScale = 1.0 / (double)m_nPerformanceFrequencyPerSec;
	m_nCurrentPerformanceCounter = m_nLastPerformanceCounter;
	m_frameTimer = ::CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_MODIFY_STATE | SYNCHRONIZE);

	m_nBasePerformanceCounter = m_nLastPerformanceCounter;
	m_nPausedPerformanceCounter = 0;
	m_nStopPerformanceCounter = 0;

	m_nSampleCount = 0;
	m_nCurrentFrameRate = 0;
	m_nFramesPerSecond = 0;
	m_fFPSTimeElapsed = 0.0f;
}

CGameTimer::~CGameTimer()
{
	if (m_frameTimer)
		::CloseHandle(m_frameTimer);
}

void CGameTimer::Tick(float fLockFPS)
{
	if (m_bStopped)
	{
		m_fTimeElapsed = 0.0f;
		return;
	}
	float fTimeElapsed;

	::QueryPerformanceCounter((LARGE_INTEGER *)&m_nCurrentPerformanceCounter);
	fTimeElapsed = float((m_nCurrentPerformanceCounter - m_nLastPerformanceCounter) * m_fTimeScale);

	if (fLockFPS > 0.0f)
	{
		const auto frameTicks = static_cast<__int64>(std::ceil(m_nPerformanceFrequencyPerSec / static_cast<double>(fLockFPS)));
		auto deadline = m_nextFrameDeadline;
		if (!deadline || m_framePeriodTicks != frameTicks)
			deadline = m_nLastPerformanceCounter + frameTicks;

		// Resume from the current counter after falling a full frame behind.
		if (m_nCurrentPerformanceCounter - deadline >= frameTicks)
			deadline = m_nCurrentPerformanceCounter;

		while (m_nCurrentPerformanceCounter < deadline)
		{
			const double remaining = (deadline - m_nCurrentPerformanceCounter) * m_fTimeScale;
			LARGE_INTEGER dueTime{};
			dueTime.QuadPart = -static_cast<__int64>(std::ceil(remaining * 10000000.0));
			if (!m_frameTimer || !::SetWaitableTimer(m_frameTimer, &dueTime, 0, nullptr, nullptr, FALSE) ||
				::WaitForSingleObject(m_frameTimer, INFINITE) != WAIT_OBJECT_0)
			{
				::Sleep(static_cast<DWORD>((std::max)(1.0, std::ceil(remaining * 1000.0))));
			}

			::QueryPerformanceCounter((LARGE_INTEGER*)&m_nCurrentPerformanceCounter);
		}

		// Keep the next deadline independent of the actual wake-up time.
		m_nextFrameDeadline = deadline + frameTicks;
		m_framePeriodTicks = frameTicks;
		fTimeElapsed = static_cast<float>((m_nCurrentPerformanceCounter - m_nLastPerformanceCounter) * m_fTimeScale);
	}
	else
	{
		m_nextFrameDeadline = 0;
	}

	m_nLastPerformanceCounter = m_nCurrentPerformanceCounter;

    if (fabsf(fTimeElapsed - m_fTimeElapsed) < 1.0f)
    {
        ::memmove(&m_fFrameTime[1], m_fFrameTime, (MAX_SAMPLE_COUNT - 1) * sizeof(float));
        m_fFrameTime[0] = fTimeElapsed;
        if (m_nSampleCount < MAX_SAMPLE_COUNT) m_nSampleCount++;
    }

	m_nFramesPerSecond++;
	m_fFPSTimeElapsed += fTimeElapsed;
	if (m_fFPSTimeElapsed > 1.0f) 
    {
		m_nCurrentFrameRate	= m_nFramesPerSecond;
		m_nFramesPerSecond = 0;
		m_fFPSTimeElapsed = 0.0f;
	} 

    m_fTimeElapsed = 0.0f;
    for (ULONG i = 0; i < m_nSampleCount; i++) m_fTimeElapsed += m_fFrameTime[i];
    if (m_nSampleCount > 0) m_fTimeElapsed /= m_nSampleCount;
}

unsigned long CGameTimer::GetFrameRate(LPTSTR lpszString, int nCharacters) 
{
    if (lpszString)
    {
        _itow_s(m_nCurrentFrameRate, lpszString, nCharacters, 10);
        wcscat_s(lpszString, nCharacters, _T(" FPS)"));
    } 

    return(m_nCurrentFrameRate);
}

float CGameTimer::GetTimeElapsed() 
{
    return(m_fTimeElapsed);
}

float CGameTimer::GetTotalTime()
{
	if (m_bStopped) return(float(((m_nStopPerformanceCounter - m_nPausedPerformanceCounter) - m_nBasePerformanceCounter) * m_fTimeScale));
	return(float(((m_nCurrentPerformanceCounter - m_nPausedPerformanceCounter) - m_nBasePerformanceCounter) * m_fTimeScale));
}

void CGameTimer::Reset()
{
	__int64 nPerformanceCounter;
	::QueryPerformanceCounter((LARGE_INTEGER*)&nPerformanceCounter);

	m_nBasePerformanceCounter = nPerformanceCounter;
	m_nLastPerformanceCounter = nPerformanceCounter;
	m_nextFrameDeadline = 0;
	m_nStopPerformanceCounter = 0;
	m_bStopped = false;
}

void CGameTimer::Start()
{
	__int64 nPerformanceCounter;
	::QueryPerformanceCounter((LARGE_INTEGER *)&nPerformanceCounter);
	if (m_bStopped)
	{
		m_nPausedPerformanceCounter += (nPerformanceCounter - m_nStopPerformanceCounter);
		m_nLastPerformanceCounter = nPerformanceCounter;
		m_nextFrameDeadline = 0;
		m_nStopPerformanceCounter = 0;
		m_bStopped = false;
	}
}

void CGameTimer::Stop()
{
	if (!m_bStopped)
	{
		::QueryPerformanceCounter((LARGE_INTEGER *)&m_nStopPerformanceCounter);
		m_bStopped = true;
	}
}
