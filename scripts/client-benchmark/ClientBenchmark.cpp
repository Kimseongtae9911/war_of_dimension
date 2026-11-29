#include "stdafx.h"
#include "GameFramework.h"
#include "NetworkManager.h"
#include "SceneManager.h"
#include "SoundManager.h"
#include <algorithm>
#include <filesystem>
#include <psapi.h>
#include <dbghelp.h>

#pragma comment(lib, "psapi.lib")
#pragma comment(lib, "dbghelp.lib")

namespace
{
    using Clock = std::chrono::steady_clock;

    LONG WINAPI ReportCrash(EXCEPTION_POINTERS* exception)
    {
        const HANDLE process = GetCurrentProcess();
        const HANDLE thread = GetCurrentThread();
        fprintf(stderr, "SEH 0x%08lX at %p\n", exception->ExceptionRecord->ExceptionCode, exception->ExceptionRecord->ExceptionAddress);
        SymSetOptions(SYMOPT_UNDNAME | SYMOPT_DEFERRED_LOADS | SYMOPT_LOAD_LINES);
        if (!SymInitialize(process, nullptr, TRUE))
            return EXCEPTION_EXECUTE_HANDLER;

        CONTEXT context = *exception->ContextRecord;
        STACKFRAME64 frame{};
        frame.AddrPC = {context.Rip, 0, AddrModeFlat};
        frame.AddrStack = {context.Rsp, 0, AddrModeFlat};
        frame.AddrFrame = {context.Rbp, 0, AddrModeFlat};

        for (int i = 0; i < 20 && frame.AddrPC.Offset; ++i)
        {
            alignas(SYMBOL_INFO) char buffer[sizeof(SYMBOL_INFO) + MAX_SYM_NAME]{};
            auto* symbol = reinterpret_cast<SYMBOL_INFO*>(buffer);
            symbol->SizeOfStruct = sizeof(SYMBOL_INFO);
            symbol->MaxNameLen = MAX_SYM_NAME;
            DWORD64 displacement = 0;
            IMAGEHLP_LINE64 line{};
            line.SizeOfStruct = sizeof(line);
            DWORD offset = 0;
            fprintf(stderr, "  %llx", frame.AddrPC.Offset);
            if (SymFromAddr(process, frame.AddrPC.Offset, &displacement, symbol))
                fprintf(stderr, " %s+%llu", symbol->Name, displacement);
            if (SymGetLineFromAddr64(process, frame.AddrPC.Offset, &offset, &line))
                fprintf(stderr, " (%s:%lu)", line.FileName, line.LineNumber);
            fputc('\n', stderr);

            if (!StackWalk64(IMAGE_FILE_MACHINE_AMD64, process, thread, &frame, &context, nullptr,
                SymFunctionTableAccess64, SymGetModuleBase64, nullptr))
                break;
        }

        fflush(stderr);
        return EXCEPTION_EXECUTE_HANDLER;
    }

    UINT64 FileTicks(FILETIME value)
    {
        return (UINT64(value.dwHighDateTime) << 32) | value.dwLowDateTime;
    }

    double ProcessCpuMs()
    {
        FILETIME creation{}, exit{}, kernel{}, user{};
        if (!GetProcessTimes(GetCurrentProcess(), &creation, &exit, &kernel, &user))
            throw std::runtime_error("GetProcessTimes");
        return (FileTicks(kernel) + FileTicks(user)) / 10000.0;
    }

    struct Memory
    {
        UINT64 privateBytes = 0, workingSet = 0, local = 0;
    };

    class MemorySampler
    {
    public:
        MemorySampler() : m_worker([this](std::stop_token stop)
        {
            while (!stop.stop_requested())
            {
                Take();
                std::this_thread::sleep_for(std::chrono::milliseconds(25));
            }
        }) {}

        void SetAdapter(IDXGIAdapter3* adapter)
        {
            std::lock_guard lock(m_mutex);
            m_adapter = adapter;
        }

        Memory ReadAndReset()
        {
            Take();
            std::lock_guard lock(m_mutex);
            return std::exchange(m_peak, {});
        }

    private:
        void Take()
        {
            PROCESS_MEMORY_COUNTERS_EX memory{};
            memory.cb = sizeof(memory);
            std::lock_guard lock(m_mutex);
            if (GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&memory), sizeof(memory)))
            {
                m_peak.privateBytes = (std::max)(m_peak.privateBytes, UINT64(memory.PrivateUsage));
                m_peak.workingSet = (std::max)(m_peak.workingSet, UINT64(memory.WorkingSetSize));
            }

            DXGI_QUERY_VIDEO_MEMORY_INFO local{};
            if (m_adapter && SUCCEEDED(m_adapter->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &local)))
                m_peak.local = (std::max)(m_peak.local, local.CurrentUsage);
        }

        std::mutex m_mutex;
        Memory m_peak;
        Microsoft::WRL::ComPtr<IDXGIAdapter3> m_adapter;
        std::jthread m_worker;
    };

    double Quantile(std::vector<double> values, double fraction)
    {
        if (values.empty())
            return 0;

        std::sort(values.begin(), values.end());
        return values[static_cast<size_t>(std::ceil(values.size() * fraction)) - 1];
    }
}

int CGameFramework::BenchmarkClientTest(const wchar_t* reportPath)
{
    const auto started = Clock::now();
    std::ofstream output{std::filesystem::path(reportPath)};
    if (!output)
        return 2;

    _set_error_mode(_OUT_TO_STDERR);
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
    SetUnhandledExceptionFilter(ReportCrash);

    MemorySampler sampler;
    HWND window = nullptr;
    bool initialized = false;
    const auto ms = [](auto duration) { return std::chrono::duration<double, std::milli>(duration).count(); };
    const auto record = [&](const char* phase, Clock::time_point at, double cpu, const std::vector<double>& frames = {})
    {
        const auto elapsed = ms(Clock::now() - at);
        const auto cpuMs = ProcessCpuMs() - cpu;
        const auto peak = sampler.ReadAndReset();
        output << std::setprecision(12) << "{\"phase\":\"" << phase << "\",\"wallMs\":" << elapsed
            << ",\"cpuMs\":" << cpuMs << ",\"peakPrivateBytes\":" << peak.privateBytes
            << ",\"peakWorkingSet\":" << peak.workingSet << ",\"peakLocal\":" << peak.local
            << ",\"frames\":" << frames.size() << ",\"p95Ms\":" << Quantile(frames, 0.95)
            << ",\"p99Ms\":" << Quantile(frames, 0.99) << "}\n" << std::flush;
    };

    try
    {
        const double startupCpu = ProcessCpuMs();
        auto* network = NetworkManager::GetInstance();
        network->Initialize("");
        network->SetId(0);
        network->readySceneInfo->playerJobs = {0, 1, 2, 4};
        constexpr int skills[4][4] = {{48,53,54,58},{60,65,69,70},{72,79,81,82},{24,27,29,30}};
        const ModelCustomize appearance{0,1,0,0,1,1,3,1,0,1,0,0,1,1,1,1,0,1,3,2,2,2,2,1,1,1,1};
        for (int player = 0; player < 4; ++player)
        {
            for (int slot = 0; slot < 4; ++slot)
                network->readySceneInfo->selectSkills[player][slot] = skills[player][slot];

            if (player < 3)
            {
                network->m_ArrayInGameClientsCustom[player] = appearance;
                network->StoreIngameAppearance(player, appearance);
            }
        }

        for (int slot = 0; slot < 5; ++slot)
        {
            network->structureInfo[slot].active = false;
            network->structureInfo[slot].broken = false;
            network->structureInfo[slot].curHp = network->structureInfo[slot].maxHp = 100;
        }

        SceneManager::GetInstance()->SetOrder(ORDER::PLAYER1);
        strcpy_s(SceneManager::GetInstance()->m_Name, NAME_SIZE, "BenchWOD");
        const auto instance = GetModuleHandleW(nullptr);
        ghAppInstance = instance;
        RECT rectangle{0, 0, FRAME_BUFFER_WIDTH, FRAME_BUFFER_HEIGHT};
        AdjustWindowRect(&rectangle, WS_OVERLAPPEDWINDOW, FALSE);
        window = CreateWindowExW(0, L"STATIC", L"WOD client benchmark", WS_OVERLAPPEDWINDOW, 0, 0,
            rectangle.right - rectangle.left, rectangle.bottom - rectangle.top, nullptr, nullptr, instance, nullptr);
        if (!window || !OnCreate(instance, window))
            throw std::runtime_error("OnCreate");
        initialized = true;

        Microsoft::WRL::ComPtr<IDXGIFactory4> factory;
        Microsoft::WRL::ComPtr<IDXGIAdapter3> adapter;
        if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))) ||
            FAILED(factory->EnumAdapterByLuid(m_pd3dDevice->GetAdapterLuid(), IID_PPV_ARGS(&adapter))))
            throw std::runtime_error("DXGI adapter");
        sampler.SetAdapter(adapter.Get());

        const auto checkDevice = [&]
        {
            if (FAILED(m_pd3dDevice->GetDeviceRemovedReason()))
                throw std::runtime_error("Device removed");
        };

        network->playerScene = SCENEKIND::TITLE;
        FrameAdvance();
        WaitForGpuComplete();
        checkDevice();
        record("startup_to_title", started, startupCpu);

        const auto frames = [&](const char* phase, int count)
        {
            sampler.ReadAndReset();
            const auto begin = Clock::now();
            const auto cpu = ProcessCpuMs();
            std::vector<double> samples;
            samples.reserve(count);
            auto previous = begin;
            for (int frame = 0; frame < count; ++frame)
            {
                FrameAdvance();
                const auto now = Clock::now();
                samples.push_back(ms(now - previous));
                previous = now;
            }

            WaitForGpuComplete();
            checkDevice();
            record(phase, begin, cpu, samples);
        };

        const auto transition = [&](SCENEKIND scene, const char* phase, const wchar_t* bgm, float volume)
        {
            sampler.ReadAndReset();
            const auto begin = Clock::now();
            const auto cpu = ProcessCpuMs();
            network->playerScene = scene;
            ChangeScene(scene);
            if (SceneManager::GetInstance()->m_nCurScene != scene)
                throw std::runtime_error("Scene mismatch");

            SoundManager::GetInstance()->Play_BGM(bgm, volume);
            FrameAdvance();
            WaitForGpuComplete();
            checkDevice();
            record(phase, begin, cpu);
        };

        frames("title_idle", 120);
        transition(SCENEKIND::LOBBY, "title_to_lobby", L"LobbyBGM.wav", 0.2f);
        transition(SCENEKIND::READY, "lobby_to_ready", L"ReadyBGM.ogg", 1.4f);
        transition(SCENEKIND::INGAME, "ready_to_ingame", L"IngameBGM.mp3", 0.1f);

        for (int slot = 1; slot < INGAME_PLAYER; ++slot)
        {
            auto& remote = network->otherClientsInfo[slot];
            remote.x = network->myInfo->x + 2.0f * slot;
            remote.y = network->myInfo->y;
            remote.z = network->myInfo->z;
            remote.show = true;
        }

        network->magneticFenceActive = true;
        for (auto type : {PARTICLE_SITUATION::JUMP, PARTICLE_SITUATION::COINBYDEATH})
            for (auto* effect : SceneManager::GetInstance()->m_ParticleInfo[type][0])
                effect->show = true;
        frames("ingame_environment", 120);
        network->magneticFenceActive = false;
        for (int slot = 1; slot < INGAME_PLAYER; ++slot)
            network->otherClientsInfo[slot].show = false;

        transition(SCENEKIND::LOBBY, "ingame_to_lobby", L"LobbyBGM.wav", 0.2f);
        transition(SCENEKIND::READY, "lobby_to_ready_repeat", L"ReadyBGM.ogg", 1.4f);
        transition(SCENEKIND::INGAME, "ready_to_ingame_repeat", L"IngameBGM.mp3", 0.1f);

        initialized = false;
        OnDestroy();
        DestroyWindow(window);
        output << "{\"ok\":true}\n";

        return 0;
    }
    catch (const std::exception& error)
    {
        fprintf(stderr, "%s\n", error.what());
        output << "{\"ok\":false}\n" << std::flush;
        if (initialized)
        {
            try { OnDestroy(); }
            catch (...) { OutputDebugStringA("Benchmark teardown failed\n"); }
        }

        if (window)
            DestroyWindow(window);

        return 1;
    }
}
