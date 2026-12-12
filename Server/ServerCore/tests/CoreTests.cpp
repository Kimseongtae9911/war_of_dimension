#include <ServerCore/DeadlineWait.h>
#include <ServerCore/Concurrency.h>
#include <ServerCore/Diagnostics.h>
#include <ServerCore/PeerManager.h>
#include <ServerCore/PeerRewards.h>
#include <ServerCore/Session.h>
#include <ServerCore/Telemetry.h>
#include <algorithm>
#include <array>
#include <iostream>
#include <thread>
#include <unordered_set>
#include <cstring>
#include <future>
#include <Protocol/Validation.h>

void DumpAbi();
int RunJobQueueBenchmark(int _argc, char** _argv);
int RunExtractionTests();
int RunResourceTests();
int RunGameObjectTests();
int RunTerrainTests();
int RunTerrainAssetChecks();
int RunLobbyDispatcherTests();
int RunDatabaseQueueTests();
int RunDatabaseBenchmark();
int RunVisibilityCellsTests();
int RunPacketBatchTests();
using namespace wod::core;

namespace
{
int checks = 0;

void Check(bool _value, const char* _name)
{
    ++checks;
    if (!_value)
        throw std::runtime_error(_name);
}

template <class F> void ExpectThrow(F _f, const char* _name)
{
    bool threw = false;
    try
    {
        _f();
    }
    catch (...)
    {
        threw = true;
    }
    Check(threw, _name);
}

void Frames()
{
    char buffer[256]{};
    size_t remain = 0;
    std::vector<FrameDecoder::Frame> frames;
    buffer[0] = 4;
    Check(FrameDecoder::Extract(buffer, 1, remain, frames) && remain == 1 && frames.empty(), "one byte header");
    buffer[remain] = 8;
    Check(FrameDecoder::Extract(buffer, 1, remain, frames) && remain == 2 && frames.empty(), "split body");
    std::memcpy(buffer + remain, "ab\x03\x09x\x04", 6);
    Check(FrameDecoder::Extract(buffer, 6, remain, frames) && frames.size() == 2 && remain == 1 && buffer[0] == 4, "frames plus tail");
    Check(frames[0] == FrameDecoder::Frame({4, 8, 'a', 'b'}), "owned frame");
    for (const char invalid : {char{0}, char{1}})
    {
        remain = 0;
        frames.clear();
        buffer[0] = invalid;
        buffer[1] = 8;
        Check(!FrameDecoder::Extract(buffer, 2, remain, frames), "invalid length");
    }
    remain = 0;
    frames.clear();
    buffer[0] = static_cast<char>(255);
    buffer[1] = 7;
    Check(FrameDecoder::Extract(buffer, 255, remain, frames) && frames.size() == 1 && remain == 0, "maximum frame");
    remain = 255;
    Check(!FrameDecoder::Extract(buffer, 2, remain, frames), "receive overflow");
    for (int i = 0; i < 1000; ++i)
    {
        remain = 0;
        frames.clear();
        buffer[0] = 2;
        buffer[1] = 4;
        if (!FrameDecoder::Extract(buffer, 2, remain, frames) || frames.size() != 1)
            throw std::runtime_error("long stream");
    }
    ++checks;
}

void MemoryPeerRewards()
{
    using wod::peer::Reward;
    const auto legacyPath = std::filesystem::temp_directory_path() / ("wod-test-memory-reward-" + PeerIdText(NewPeerId()));
    Reward reward{NewPeerId(), 8910, 1, 15, {{{"P0", 10}, {"P1", 11}, {"P2", 12}, {"P3", 13}}}};
    PeerRewardQueue queue;
    queue.LoadLegacy(legacyPath);
    Check(queue.Enqueue(reward) && queue.Enqueue(reward), "memory reward and duplicate accepted");
    auto conflict = reward;
    ++conflict.players[0].token;
    Check(!queue.Enqueue(conflict), "conflicting result ID rejected");

    std::vector<Reward> attempts;
    const auto send = [&](const Reward& _reward) {
        attempts.push_back(_reward);

        return true;
    };
    queue.SendAvailable([](const Reward&) { return false; });
    queue.SendAvailable(send);
    Check(!queue.Acknowledge(reward.id, 8914), "reward ACK from another lobby ignored");
    queue.SendAvailable(send);
    Check(attempts.size() == 2 && std::memcmp(&attempts[0], &reward, sizeof(reward)) == 0 &&
        std::memcmp(&attempts[1], &reward, sizeof(reward)) == 0, "reward sent with original ID and data after reconnect and ACK loss");
    Check(queue.Acknowledge(reward.id, reward.lobby), "origin lobby ACK removed reward");
    queue.SendAvailable(send);
    Check(attempts.size() == 2, "acknowledged reward was not resent");

    Check(queue.Enqueue(reward) && queue.Clear() == 1, "unacknowledged reward lives for the process lifetime");
    queue.LoadLegacy(legacyPath);
    queue.SendAvailable(send);
    Check(attempts.size() == 2 && !std::filesystem::exists(legacyPath), "new rewards do not create a disk outbox");
}

void PeerOutputBudgets()
{
    using namespace std::chrono_literals;
    using namespace wod::peer;

    const auto availablePort = [] {
        IocpService service;
        const auto socket = service.CreateSocket();
        service.Bind(socket, SockAddr(0));
        sockaddr_in address{};
        int length = sizeof(address);
        if (getsockname(socket, reinterpret_cast<sockaddr*>(&address), &length) != 0)
            throw SocketError("peer test getsockname", WSAGetLastError());

        return ntohs(address.sin_port);
    };
    const auto config = [](Role _role, uint16_t _instance) {
        PeerConfig value{};
        value.m_role = _role;
        value.m_instance = _instance;
        value.m_loopbackRole = _role == Role::Lobby ? Role::Game : Role::Lobby;
        value.m_publicEndpoint = {{'1', '2', '7', '.', '0', '.', '0', '.', '1'}, _instance};

        return value;
    };
    const PeerAddress firstAddress{"127.0.0.1", availablePort()};
    auto firstConfig = config(Role::Lobby, 101);
    firstConfig.m_listener = firstAddress;
    std::atomic_uint firstCount = 0;
    std::atomic_bool controlFirst = false;
    PeerManager first(std::move(firstConfig),
        [&](const auto&, Type _type, std::span<const char> _body) {
            if (_type != static_cast<Type>(64) || _body.size() < sizeof(uint32_t) || !controlFirst)
                return false;

            uint32_t sequence = 0;
            std::memcpy(&sequence, _body.data(), sizeof(sequence));
            if (sequence != firstCount)
                return false;

            ++firstCount;

            return true;
        },
        [&](const auto&, const std::optional<Status>& _status) {
            if (_status && _status->state == ServiceState::Draining)
                controlFirst = true;
        });

    const PeerAddress secondAddress{"127.0.0.1", availablePort()};
    auto secondConfig = config(Role::Lobby, 102);
    secondConfig.m_listener = secondAddress;
    std::atomic_uint secondCount = 0;
    PeerManager second(std::move(secondConfig),
        [&](const auto&, Type _type, std::span<const char>) {
            ++secondCount;

            return _type == static_cast<Type>(64);
        }, [](const auto&, const auto&) {});

    auto dialerConfig = config(Role::Game, 201);
    dialerConfig.m_targets = {{firstAddress, {}}, {secondAddress, {}}};
    std::promise<PeerConnection> firstReady;
    std::promise<PeerConnection> secondReady;
    auto firstFuture = firstReady.get_future();
    auto secondFuture = secondReady.get_future();
    std::atomic_bool pause = false;
    std::atomic_bool paused = false;
    PeerManager dialer(std::move(dialerConfig), [](const auto&, Type, std::span<const char>) { return false; },
        [&](const PeerConnection& _peer, const std::optional<Status>& _status) {
            if (_status && _status->state == ServiceState::Ready)
                (_peer.m_instance == 101 ? firstReady : secondReady).set_value(_peer);
        },
        [&] {
            if (!pause)
                return;

            paused = true;
            pause.wait(true);
            paused = false;
        });
    ThreadGroup peers([&] {
        pause = false;
        pause.notify_all();
        dialer.Stop();
        first.Stop();
        second.Stop();
    }, [](std::exception_ptr) {});
    first.Publish(ServiceState::Ready);
    second.Publish(ServiceState::Ready);
    dialer.Publish(ServiceState::Ready, 1);
    peers.Launch([&] { first.Run(); });
    peers.Launch([&] { second.Run(); });
    peers.Launch([&] { dialer.Run(); });
    Check(firstFuture.wait_for(3s) == std::future_status::ready && secondFuture.wait_for(3s) == std::future_status::ready, "both peer budgets available");
    const auto firstPeer = firstFuture.get();
    const auto secondPeer = secondFuture.get();

    const auto await = [](auto _predicate) {
        const auto end = std::chrono::steady_clock::now() + 3s;
        while (!_predicate() && std::chrono::steady_clock::now() < end)
            std::this_thread::sleep_for(2ms);

        return _predicate();
    };
    const auto frame = [](uint16_t _bytes, uint32_t _sequence) {
        std::vector<char> result(_bytes);
        const Header header{_bytes, FrameVersion, static_cast<Type>(64)};
        std::memcpy(result.data(), &header, sizeof(header));
        std::memcpy(result.data() + sizeof(header), &_sequence, sizeof(_sequence));

        return result;
    };
    pause = true;
    Check(await([&] { return paused.load(); }), "peer dispatcher paused before queue test");
    for (uint32_t i = 0; i < 256; ++i)
        Check(dialer.Send(firstPeer, frame(8, i)), "business frame accepted under frame limit");

    Check(!dialer.Send(firstPeer, frame(8, 256)), "per-link frame limit reports busy");
    Check(dialer.Send(secondPeer, frame(8, 0)), "saturated link leaves the other link available");
    dialer.Publish(ServiceState::Draining);
    pause = false;
    pause.notify_all();
    Check(await([&] { return firstCount == 256 && secondCount == 1; }), "control precedes queued business and both links preserve delivery");

    pause = true;
    Check(await([&] { return paused.load(); }), "peer dispatcher paused before byte test");
    for (uint32_t i = 256; i < 272; ++i)
        Check(dialer.Send(firstPeer, frame(MaxFrame, i)), "business frame accepted within byte budget");

    Check(!dialer.Send(firstPeer, frame(8, 272)), "per-link byte limit reports busy for smaller messages");
    pause = false;
    pause.notify_all();
    Check(await([&] { return firstCount == 272; }), "maximum frames delivered in original order");
    peers.StopAndJoin();
    Check(!peers.Failed(), "peer budget workers shut down normally");
}

void Jobs()
{
    JobQueue queue(JobBudget::Five);
    int count = 0;
    for (int i = 0; i < 12; ++i)
        queue.PushJob([&] {
            ++count;
        });
    queue.ProcessJob();
    Check(count == 5 && queue.HasJobs(), "lobby five budget");
    queue.ProcessJob();
    queue.ProcessJob();
    Check(count == 12 && !queue.HasJobs(), "remaining jobs");
    auto fn = [&] {
        ++count;
    };
    queue.PushJob(std::make_shared<Job<decltype(fn)>>(fn));
    queue.PushJob([owned = std::make_unique<int>(10), &count] {
        count += *owned;
    });
    queue.ProcessJob();
    Check(count == 23, "JobRef and move-only callable");
    JobQueue snapshot(JobBudget::Snapshot);
    int executed = 0;
    snapshot.PushJob([&] {
        ++executed;
        snapshot.PushJob([&] {
            ++executed;
        });
    });
    snapshot.ProcessJob();
    Check(executed == 1 && snapshot.HasJobs(), "snapshot budget");
    snapshot.ProcessJob();
    Check(executed == 2, "snapshot remainder");
    std::atomic_int concurrent = 0;
    std::vector<std::thread> producers;
    for (int p = 0; p < 4; ++p)
        producers.emplace_back([&] {
            for (int i = 0; i < 1000; ++i)
                snapshot.PushJob([&] {
                    ++concurrent;
                });
        });
    for (auto& thread : producers)
        thread.join();
    std::thread first([&] {
        snapshot.ProcessJob();
    });
    std::thread second([&] {
        snapshot.ProcessJob();
    });
    first.join();
    second.join();
    while (snapshot.HasJobs())
        snapshot.ProcessJob();

    Check(concurrent == 4000, "concurrent jobs exactly once");
}

void Pool()
{
    ObjectPool<IoContext> pool;
    auto* first = pool.Acquire();
    auto* second = pool.Acquire();
    Check(pool.Size() == 2 && pool.Leased() == 2, "pool growth");
    ExpectThrow(
        [&] {
            pool.Clear();
        },
        "cannot clear borrowed pool");
    first->m_pending = true;
    ExpectThrow(
        [&] {
            pool.push(first);
        },
        "pool rejects pending return");
    Check(pool.Leased() == 2, "failed return retains lease");
    first->m_pending = false;
    pool.push(first);
    ExpectThrow(
        [&] {
            pool.push(first);
        },
        "double return");
    auto* same = pool.Acquire();
    Check(same == first, "pool reuse");
    pool.push(second);
    pool.push(same);
    pool.Clear();
    Check(pool.Size() == 0 && pool.Leased() == 0, "pool teardown");
    IoContext context;
    context.m_pending = true;
    ExpectThrow(
        [&] {
            context.Reset();
        },
        "pending context reset");
    context.m_pending = false;
    const char invalid[] = {1};
    ExpectThrow(
        [&] {
            context.CopyPacket(invalid);
        },
        "send length check");
    Check(IoContext::FromOver(&context.GetOver()) == &context, "native owner recovery");
}

void DeadlineWakeups()
{
    using Clock = DeadlineWait::Clock;
    DeadlineWait wait;
    // 대기 직전 알림 및 대기 중 종료 알림은 긴 deadline을 기다리지 않는다.
    wait.Notify();
    auto task = std::async(std::launch::async, [&] { wait.Wait(Clock::now() + std::chrono::seconds(10)); });
    Check(task.wait_for(std::chrono::seconds(2)) == std::future_status::ready, "wake before wait retained");
    task.get();
    task = std::async(std::launch::async, [&] { wait.Wait(); });
    wait.Notify();
    Check(task.wait_for(std::chrono::seconds(2)) == std::future_status::ready, "empty queue wait interrupted");
    task.get();
    const auto deadline = Clock::now() + std::chrono::milliseconds(15);
    do { wait.Wait(deadline); } while (Clock::now() < deadline);
    Check(Clock::now() >= deadline, "relative deadline rechecked");
}

void PackedFrames()
{
    IoContext context;
    const char valid[] = {3, 4, 'a', 4, 5, 'b', 'c'};
    context.CopyPackets(valid);
    Check(context.m_length == sizeof(valid), "packed length");
    for (const std::vector<char>& invalid : {std::vector<char>{}, {1, 4}, {3, 4}, {2, 4, 0}, {2, 4, 3, 5}})
        ExpectThrow([&] { context.CopyPackets(invalid); }, "reject incomplete packed frame");

    IocpService* owner = nullptr;
    std::vector<char> wire;
    IocpService service([&](SOCKET, WSABUF* _bytes, OVERLAPPED* _over) {
        wire.push_back(_bytes->buf[0]);
        PostQueuedCompletionStatus(owner->Handle(), 1, 77, _over);
        WSASetLastError(WSA_IO_PENDING);

        return SOCKET_ERROR;
    });
    owner = &service;
    const auto socket = service.CreateSocket();
    service.Attach(socket, 77);
    JobMetrics::m_enabled = true;
    Check(service.Send(socket, context), "packed submission");
    Check(service.Stats().m_sendPendingBytes == sizeof(valid), "pending payload bytes");
    Completion completion;
    Check(service.Poll(completion) && completion.m_context == &context && !completion.m_error, "packed partial completion once");
    Check(wire == std::vector<char>(valid, valid + sizeof(valid)), "partial send preserves every packed frame");
    Check(service.Stats().m_sendPendingBytes == 0, "packed pending bytes drained");
    context.Reset();
    Check(context.m_sendEnqueuedUs == 0, "pooled enqueue timestamp cleared");
    std::vector<char> large;
    for (size_t index = 0; index < 2048; ++index)
        large.insert(large.end(), {2, 4});

    context.CopyPackets(large);
    wire.clear();
    Check(service.Send(socket, context), "4KiB packed send");
    Check(service.Poll(completion) && !completion.m_error && wire == large, "4KiB one-byte partial sends conserve bytes");
    context.CopyPackets(large);
    IocpService::SendRequest invalidBlock{socket, &context, uint64_t{7}};
    ExpectThrow([&] { service.SendMany(std::span(&invalidBlock, 1)); }, "packed block cannot overwrite entity frame");
    Check(!context.m_pending && !invalidBlock.m_submitted, "invalid coalescing keeps caller ownership");
    context.CopyPacket(std::span(valid, 3));
    Check(context.m_length == 3 && context.GetWSA().buf == context.GetSendBuf(), "large pooled context reused for small frame");
    JobMetrics::m_enabled = false;
    completion.Clear();
    service.RequestStop(1);
    service.Drain();
    service.Finish();
}

void SendFailureAndPartial()
{
    IocpService* owner = nullptr;
    int calls = 0;
    std::vector<char> submitted;
    IocpService service([&](SOCKET, WSABUF* _data, OVERLAPPED* _over) {
        const ULONG completed = (std::min)(_data->len, ULONG{1});
        submitted.insert(submitted.end(), _data->buf, _data->buf + completed);
        ++calls;
        PostQueuedCompletionStatus(owner->Handle(), completed, 7, _over);
        WSASetLastError(WSA_IO_PENDING);

        return SOCKET_ERROR;
    });
    owner = &service;
    auto socket = service.CreateSocket();
    service.Attach(socket, 7);
    IoContext first, second;
    const char a[] = {4, 3, 'a', 'b'}, b[] = {3, 4, 'c'};
    first.CopyPacket(a);
    second.CopyPacket(b);
    Check(service.Send(socket, first) && service.Send(socket, second), "queued send");
    Check(service.Stats().m_queuedSends == 2 && service.Stats().m_maxSocketQueuedSends == 2, "queued sends include active and waiting contexts");
    const SOCKET querySockets[] = {socket, INVALID_SOCKET, socket};
    uint64_t queryBytes[] = {99, 99, 99};
    service.PendingSendBytes(querySockets, queryBytes);
    Check(queryBytes[0] == 7 && queryBytes[1] == 0 && queryBytes[2] == 7, "batch pending bytes preserve order and unknown socket zero");
    ExpectThrow([&] { service.PendingSendBytes(querySockets, std::span(queryBytes).first(1)); }, "batch pending byte query rejects mismatched spans");
    Completion complete;
    Check(service.Poll(complete) && complete.m_context == &first && !complete.m_error && first.m_offset == 4, "partial send continuation");
    Check(service.Poll(complete) && complete.m_context == &second && !complete.m_error, "send order");
    Check(calls == 7 && submitted == std::vector<char>({4, 3, 'a', 'b', 3, 4, 'c'}), "no duplicate send bytes");
    Check(service.Stats().m_queuedSends == 0, "send completion drains queue observations");
    service.PendingSendBytes(querySockets, queryBytes);
    Check(queryBytes[0] == 0 && queryBytes[2] == 0, "batch pending bytes drain after partial completion");
    service.RequestStop(1);
    service.Drain();
    service.Finish();
    Check(service.Stats().m_pending == 0 && service.Stats().m_sockets == 0, "partial stop cleanup");
    IocpService failed([](SOCKET, WSABUF*, OVERLAPPED*) {
        WSASetLastError(WSAECONNRESET);

        return SOCKET_ERROR;
    });
    auto failedSocket = failed.CreateSocket();
    failed.Attach(failedSocket, 8);
    IoContext error;
    error.CopyPacket(a);
    Check(failed.Send(failedSocket, error) && failed.Poll(complete) && complete.m_error == WSAECONNRESET && !error.m_pending, "immediate send error");
    Check(failed.Stats().m_errors == 1 && failed.Stats().m_sent == 0 && failed.Stats().m_pending == 0, "send error accounted once on final delivery");
    const auto detail = failed.Stats();
    Check(detail.m_errorDetails.size() == 1 && detail.m_errorDetails[0].m_code == WSAECONNRESET && detail.m_errorDetails[0].m_origin == IoErrorOrigin::Submission && detail.m_errorDetails[0].m_frameType == 3,
          "submission failure preserves actual code and public frame header");
    Check(!detail.m_errorDetails[0].m_teardown && !detail.m_errorDetails[0].m_serviceStopping, "active reset is not classified as local teardown");
    failed.RequestStop(1);
    failed.Drain();
    failed.Finish();
}

void Loopback()
{
    IocpService service;
    const SOCKET listener = service.CreateSocket();
    service.Attach(listener, 1);
    service.Bind(listener, SockAddr(0));
    service.Listen(listener, 4);
    sockaddr_in address{};
    int length = sizeof(address);
    if (getsockname(listener, reinterpret_cast<sockaddr*>(&address), &length))
        throw SocketError("getsockname", WSAGetLastError());

    const SOCKET accepted = service.CreateSocket();
    service.Attach(accepted, 2);
    IoContext accept;
    Check(service.Accept(listener, accepted, accept), "accept submitted");
    const SOCKET client = service.CreateSocket();
    service.Connect(client, "127.0.0.1", ntohs(address.sin_port));
    service.Attach(client, 3);
    Completion completion;
    Check(service.Poll(completion) && completion.m_context == &accept && !completion.m_error, "real AcceptEx");
    IoContext recv, send;
    const char frame[] = {4, 7, 'o', 'k'};
    send.CopyPacket(frame);
    Check(service.Receive(accepted, recv) && service.Send(client, send), "real recv/send submitted");
    size_t received = 0;
    int finished = 0;
    while (finished < 2)
    {
        service.Poll(completion);
        Check(!completion.m_error, "loopback completion");
        if (completion.m_context == &recv)
            received = completion.m_bytes;

        ++finished;
    }

    Check(received == 4 && std::memcmp(recv.GetSendBuf(), frame, 4) == 0, "loopback bytes");
    Check(service.Stats().m_received == 4 && service.Stats().m_sent == 4, "receive and send completion byte accounting");
    recv.Reset();
    Check(service.Receive(accepted, recv), "pending receive before stop");
    service.RequestStop(1);
    service.Drain();
    service.Finish();
    Check(service.Stats().m_pending == 0 && service.Stats().m_sockets == 0 && !recv.m_pending, "cancel drain");
}

void DisconnectedSocketReuse()
{
    IocpService service;
    const auto listener = service.CreateSocket();
    service.Attach(listener, 61);
    service.Bind(listener, SockAddr(0));
    service.Listen(listener, 4);
    sockaddr_in address{};
    int length = sizeof(address);
    if (getsockname(listener, reinterpret_cast<sockaddr*>(&address), &length))
        throw SocketError("getsockname", WSAGetLastError());

    const auto accepted = service.CreateSocket();
    service.Attach(accepted, 62);
    IoContext accept, disconnect, duplicate, receive, send;
    Check(service.Accept(listener, accepted, accept), "pooled socket first accept submitted");
    const auto first = service.CreateSocket();
    service.Connect(first, "127.0.0.1", ntohs(address.sin_port));
    service.Attach(first, 63);
    Completion completion;
    Check(service.Poll(completion) && completion.m_context == &accept && !completion.m_error, "pooled socket connected");
    service.Close(first); // 실제 로비처럼 peer 종료 후 서버가 DisconnectEx를 완료한다.
    Check(service.Disconnect(accepted, disconnect), "pooled socket disconnect submitted");
    Check(service.Poll(completion) && completion.m_context == &disconnect && !completion.m_error, "native disconnect completes before app cleanup");
    const char frame[] = {3, 7, 'x'};
    send.CopyPacket(frame);
    Check(!service.Send(accepted, send) && !send.m_pending, "send rejected after DisconnectEx completion until socket reuse");
    Check(!service.Receive(accepted, receive) && !receive.m_pending && !service.Disconnect(accepted, duplicate) && !duplicate.m_pending, "ended connection cannot restart recv or duplicate disconnect");
    Check(service.Stats().m_endedSendRejects == 1 && !service.Stats().m_errors, "rejected stale send is not a fabricated I/O error");
    Check(service.Accept(listener, accepted, accept), "same disconnected handle accepted again");
    const auto second = service.CreateSocket();
    service.Connect(second, "127.0.0.1", ntohs(address.sin_port));
    service.Attach(second, 64);
    Check(service.Poll(completion) && completion.m_context == &accept && !completion.m_error, "AcceptEx success restores pooled socket readiness");
    Check(service.Receive(second, receive) && service.Send(accepted, send), "reused socket can receive and send normally");
    bool sent = false;
    std::vector<char> bytes;
    while (!sent || bytes.size() < sizeof(frame))
    {
        Check(service.Poll(completion) && !completion.m_error, "reused socket I/O completion");
        if (completion.m_context == &send)
        {
            sent = true;
        }
        else
        {
            Check(completion.m_context == &receive && completion.m_bytes > 0, "reused socket receive makes progress");
            bytes.insert(bytes.end(), receive.GetSendBuf(), receive.GetSendBuf() + completion.m_bytes);
            if (bytes.size() < sizeof(frame))
                service.Receive(second, receive);
        }
    }

    Check(bytes == std::vector<char>(std::begin(frame), std::end(frame)) && !service.Stats().m_errors, "reused socket delivers exact frame with no errors");
    completion.Clear();
    service.RequestStop(1);
    service.Drain();
    service.Finish();
}

void ThreadLifetimes()
{
    std::atomic_bool stopping = false;
    std::atomic_int failures = 0, exited = 0;
    {
        ThreadGroup workers(
            [&] {
                stopping = true;
            },
            [&](std::exception_ptr) {
                ++failures;
            });
        workers.Launch([] {
            throw std::runtime_error("injected worker failure");
        });
        workers.Launch([&] {
            while (!stopping)
                std::this_thread::yield();

            ++exited;
        });
        workers.StopAndJoin();
        workers.StopAndJoin();
        Check(workers.Failed() && failures == 1 && exited == 1, "worker failure and idempotent join");
    }
    stopping = false;
    exited = 0;
    try
    {
        ThreadGroup workers(
            [&] {
                stopping = true;
            },
            [](std::exception_ptr) {
            });
        workers.Launch([&] {
            while (!stopping)
                std::this_thread::yield();

            ++exited;
        });
        throw std::runtime_error("partial startup");
    }
    catch (const std::runtime_error&)
    {
    }
    Check(exited == 1, "partial thread startup scope cleanup");
}

void BatchedSends()
{
    for (int mode = 0; mode < 3; ++mode)
    {
        IocpService* owner = nullptr;
        int calls = 0;
        std::vector<char> wire;
        IocpService service([&](SOCKET, WSABUF* _data, OVERLAPPED* _over) {
            ++calls;
            if (mode == 1 && calls > 1)
            {
                WSASetLastError(WSAECONNRESET);

                return SOCKET_ERROR;
            }

            const auto bytes = (std::min)(_data->len, ULONG{5});
            wire.insert(wire.end(), _data->buf, _data->buf + bytes);
            PostQueuedCompletionStatus(owner->Handle(), bytes, 9, _over);
            WSASetLastError(WSA_IO_PENDING);

            return SOCKET_ERROR;
        });
        owner = &service;
        auto socket = service.CreateSocket();
        service.Attach(socket, 9);
        std::array<IoContext, 8> contexts;
        std::vector<char> expected;
        for (int i = 0; i < 8; ++i)
        {
            const char frame[] = {3, 4, static_cast<char>(i)};
            contexts[i].CopyPacket(frame);
            expected.insert(expected.end(), frame, frame + 3);
            service.Send(socket, contexts[i]);
        }

        Completion completion;
        Check(service.Poll(completion) && completion.m_context == &contexts[0] && !completion.m_error, "batch starts after first frame completes");
        Check(completion.AdditionalSends().empty(), "initial single send has no additional contexts");
        if (mode == 2)
            service.RequestStop(1);

        Check(service.Poll(completion) && completion.m_context == &contexts[1], "one poll returns the final native batch");
        const auto additional = completion.AdditionalSends();
        Check(additional.size() == contexts.size() - 2, "same completion carries all additional contexts");
        for (int i = 1; i < 8; ++i)
        {
            const auto* retired = i == 1 ? completion.m_context : additional[i - 2];
            Check(retired == &contexts[i] && !retired->m_pending, "batch retires each context once in order");
        }

        if (mode == 0)
        {
            Check(!completion.m_error && wire == expected && calls == 6 && service.Stats().m_sent == expected.size(), "batch preserves frame bytes across partial sends with fewer native calls");
            DWORD bytes = 0;
            ULONG_PTR key = 0;
            OVERLAPPED* over = nullptr;
            Check(!GetQueuedCompletionStatus(service.Handle(), &bytes, &key, &over, 0) && !over && GetLastError() == WAIT_TIMEOUT, "successful batch leaves no synthetic send completions in IOCP");
        }
        else
        {
            const DWORD expectedError = mode == 1 ? WSAECONNRESET : ERROR_OPERATION_ABORTED;
            Check(completion.m_error == expectedError && service.Stats().m_errors == 7, "batch failure or cancellation counts every active context");
        }

        completion.Clear();
        service.RequestStop(1);
        service.Drain();
        service.Finish();
        Check(!service.Stats().m_pending && !service.Stats().m_queuedSends, "batch teardown drains contexts and send queue");
    }
}

void IndependentSocketSends()
{
    using namespace std::chrono_literals;
    const char frame[] = {3, 4, 1};
    IoContext first, next, unrelated;
    for (auto* context : {&first, &next, &unrelated})
        context->CopyPacket(frame);

    SOCKET firstSocket = INVALID_SOCKET;
    IocpService* owner = nullptr;
    size_t firstCalls = 0;
    std::promise<void> inNextSend;
    std::promise<void> resume;
    auto entered = inNextSend.get_future();
    auto unblocked = resume.get_future();
    IocpService service([&](SOCKET _socket, WSABUF* _data, OVERLAPPED* _over) {
        if (_socket == firstSocket && ++firstCalls == 2)
        {
            inNextSend.set_value();
            unblocked.wait_for(5s);
        }
        const ULONG_PTR key = _socket == firstSocket ? 41 : 42;
        PostQueuedCompletionStatus(owner->Handle(), _data->len, key, _over);
        WSASetLastError(WSA_IO_PENDING);

        return SOCKET_ERROR;
    });
    owner = &service;
    firstSocket = service.CreateSocket();
    const auto secondSocket = service.CreateSocket();
    service.Attach(firstSocket, 41);
    service.Attach(secondSocket, 42);
    Check(service.Send(firstSocket, first) && service.Send(firstSocket, next), "two sends queued on the first socket");
    auto completion = std::async(std::launch::async, [&] {
        Completion result;
        return service.Poll(result) && result.m_context == &first && !result.m_error;
    });
    const bool nextEntered = entered.wait_for(2s) == std::future_status::ready;
    std::promise<void> closingStarted;
    auto started = closingStarted.get_future();
    auto close = std::async(std::launch::async, [&] {
        closingStarted.set_value();
        service.Close(firstSocket);
    });
    auto submit = std::async(std::launch::async, [&] {
        const bool accepted = service.Send(secondSocket, unrelated);
        const std::array sockets = {firstSocket, secondSocket};
        std::array<uint64_t, 2> bytes{};
        service.PendingSendBytes(sockets, bytes);

        return accepted && bytes == std::array<uint64_t, 2>{3, 3};
    });
    const bool secondFinished = submit.wait_for(2s) == std::future_status::ready;
    const bool closeWaited = started.wait_for(1s) == std::future_status::ready && close.wait_for(25ms) == std::future_status::timeout;
    resume.set_value();
    const bool firstComplete = completion.get();
    const bool secondAccepted = submit.get();
    close.get();

    std::unordered_set<IoContext*> retired;
    for (size_t index = 0; index < 2; ++index)
    {
        Completion result;
        Check(service.Poll(result) && !result.m_error && !result.m_context->m_pending, "independent socket completion succeeds");
        retired.insert(result.m_context);
    }

    service.RequestStop(1);
    service.Drain();
    service.Finish();
    Check(nextEntered && firstComplete, "first socket completion holds the next native send");
    Check(secondFinished && secondAccepted, "other socket send and byte query finish while first socket is in WSASend");
    Check(closeWaited, "closing the first socket waits for its WSASend call to finish");
    Check(retired == std::unordered_set<IoContext*>{&next, &unrelated}, "both socket contexts complete exactly once");
}

void GroupedLatestSends()
{
    for (int mode = 0; mode < 3; ++mode)
    {
        IocpService* owner = nullptr;
        std::vector<char> wire;
        int calls = 0;
        IocpService service([&](SOCKET, WSABUF* _bytes, OVERLAPPED* _over) {
            ++calls;
            if (mode == 1 && calls > 1)
            {
                WSASetLastError(WSAECONNRESET);

                return SOCKET_ERROR;
            }

            const auto count = (std::min)(_bytes->len, ULONG{3});
            wire.insert(wire.end(), _bytes->buf, _bytes->buf + count);
            PostQueuedCompletionStatus(owner->Handle(), count, 19, _over);
            WSASetLastError(WSA_IO_PENDING);

            return SOCKET_ERROR;
        });
        owner = &service;
        const auto socket = service.CreateSocket();
        service.Attach(socket, 19);
        std::array<IoContext, 12> contexts;
        for (size_t index = 0; index < contexts.size(); ++index)
        {
            const char data[] = {3, 4, static_cast<char>(index)};
            contexts[index].CopyPacket(data);
        }
        std::array<IocpService::SendRequest, 10> requests = {{{socket, &contexts[0], std::nullopt},
                                                              {socket, &contexts[1], 7},
                                                              {socket, &contexts[2], 7},
                                                              {socket, &contexts[3], 8},
                                                              {socket, &contexts[4], std::nullopt},
                                                              {socket, &contexts[5], 7},
                                                              {socket, &contexts[6], 7},
                                                              {socket, &contexts[7], 8},
                                                              {socket, &contexts[8], std::nullopt},
                                                              {socket, &contexts[9], 7}}};
        service.SendMany(requests);
        Check(!requests[2].m_submitted && !requests[6].m_submitted && !contexts[2].m_pending && !contexts[6].m_pending, "coalesced candidates keep caller ownership");
        auto stats = service.Stats();
        Check(stats.m_queuedSends == 8 && stats.m_coalescedSends == 2 && stats.m_sendLocks == 1 && stats.m_sendSubmissions == 10, "one group lock and bounded latest queue");
        Check(contexts[1].GetSendBuf()[2] == 2 && contexts[5].GetSendBuf()[2] == 6 && contexts[0].GetSendBuf()[2] == 0, "only waiting frames replaced across control barriers");
        Completion completion;
        Check(service.Poll(completion) && completion.m_context == &contexts[0], "active frame retires before grouped batch");
        std::array<IocpService::SendRequest, 2> later = {{{socket, &contexts[10], 7}, {socket, &contexts[11], 7}}};
        service.SendMany(later);
        Check(later[0].m_submitted && !later[1].m_submitted && contexts[9].GetSendBuf()[2] == 9, "native batch is immutable while newer latest frame waits");
        if (mode == 2)
            service.RequestStop(1);

        const std::array<int, 8> accepted = {1, 3, 4, 5, 7, 8, 9, 10};
        std::unordered_set<IoContext*> retired;
        int errors = 0;
        while (retired.size() < accepted.size())
        {
            Check(service.Poll(completion) && retired.insert(completion.m_context).second && !completion.m_context->m_pending, "grouped completion returned exactly once");
            const auto additional = completion.AdditionalSends();
            for (auto* completed : additional)
                Check(retired.insert(completed).second && !completed->m_pending, "each additional context is complete once");

            if (completion.m_error)
                errors += 1 + static_cast<int>(additional.size());
        }
        for (int index : accepted)
            Check(retired.contains(&contexts[index]), "every accepted group context retired");

        if (mode == 0)
        {
            std::vector<char> expected;
            for (int value : {0, 2, 3, 4, 6, 7, 8, 9, 11})
                expected.insert(expected.end(), {3, 4, static_cast<char>(value)});

            Check(wire == expected && !errors, "partial native writes preserve latest values and control order");
        }
        else
        {
            Check(errors == 8, "grouped failure and cancellation retire all accepted contexts");
        }

        completion.Clear();
        service.RequestStop(1);
        service.Drain();
        service.Finish();
        stats = service.Stats();
        Check(!stats.m_pending && !stats.m_queuedSends && !stats.m_sockets, "grouped stop has no queued or native resources");
        Check(stats.m_coalescedSends == 3 && stats.m_sendSubmissions == 12, "group replacement counters count logical attempts");
        uint64_t detailed = stats.m_errorDetailOverflow;
        bool fanout = false, canceledQueue = false, submission = false;
        for (const auto& row : stats.m_errorDetails)
        {
            detailed += row.m_count;
            fanout |= row.m_origin == IoErrorOrigin::BatchFanout;
            canceledQueue |= row.m_origin == IoErrorOrigin::QueuedCancel;
            submission |= row.m_origin == IoErrorOrigin::Submission;
            Check(row.m_frameType == 4 && row.m_count > 0 && row.m_firstEpochMs <= row.m_lastEpochMs, "bounded diagnostics preserve type/count/time");
            if (mode == 2)
                Check(row.m_code == ERROR_OPERATION_ABORTED && row.m_teardown && row.m_serviceStopping, "stop cancellation preserves teardown stage");
        }
        Check(detailed == stats.m_errors, "error detail and overflow conserve existing logical completion counter");
        Check(mode == 0 ? stats.m_errorDetails.empty() : fanout && (mode == 1 ? submission : canceledQueue), "native batch fanout and queued cancellations are distinct origins");
        Check(stats.ErrorDetailsJson().find("overflow") != std::string::npos, "error details serialize without payloads");
    }
}

void IoErrorDetailBounds()
{
    IocpService service;
    std::array<IoContext, 70> contexts;
    Completion completion;
    for (size_t index = 0; index < contexts.size(); ++index)
    {
        Check(service.Post(71, contexts[index]), "diagnostic accounting test event submitted");
        contexts[index].m_error = static_cast<DWORD>(50000 + index);
        Check(service.Poll(completion) && completion.m_error == 50000 + index, "diagnostic accounting test error delivered");
    }

    const auto stats = service.Stats();
    Check(stats.m_errors == 70 && stats.m_errorDetails.size() == 64 && stats.m_errorDetailOverflow == 6, "error diagnostic cardinality stays bounded and overflow is conserved");
    Check(stats.m_errorDetails.front().m_operation == IoOperation::AppEvent && stats.m_errorDetails.front().m_frameType == -1, "non-send diagnostics never inspect payload");
    contexts[0].m_errorOrigin = IoErrorOrigin::BatchFanout;
    contexts[0].Reset();
    Check(contexts[0].m_errorOrigin == IoErrorOrigin::Native, "pooled context resets diagnostic provenance");
    completion.Clear();
    service.RequestStop(1);
    service.Drain();
    service.Finish();
}

void AppEventCompletions()
{
    IocpService service;
    IoContext first, second, third;
    Check(service.Post(41, first) && service.Post(41, second) && service.Post(42, third), "app events submitted without sockets");
    Completion completion;
    Check(service.Poll(completion) && completion.m_context == &first && completion.m_key == 41 && completion.m_bytes == 1 && !completion.m_error && !first.m_pending && service.Stats().m_pending == 2,
          "app event delivers key and bytes and retires once");
    auto firstDispatch = completion.m_dispatchMutex;
    Check(completion.m_dispatchLock.owns_lock(), "app event retains callback execution guard");
    Check(service.Poll(completion) && completion.m_context == &second && completion.m_dispatchMutex == firstDispatch, "app events with same key reuse callback serialization");
    Check(service.Poll(completion) && completion.m_context == &third && completion.m_key == 42 && completion.m_dispatchMutex != firstDispatch, "distinct app event keys have independent callback guards");
    const auto stats = service.Stats();
    Check(!stats.m_pending && !stats.m_received && !stats.m_sent && !stats.m_errors, "app event completion leaves network byte counters unchanged");
    service.RequestStop(1);
    Check(!service.Poll(completion) && !completion.m_context && !completion.m_dispatchLock.owns_lock() && !service.Post(41, first), "stop clears callback guard and rejects new app events");
    service.Finish();
}

void CallbackSerialization()
{
    IocpService* owner = nullptr;
    IocpService service([&](SOCKET, WSABUF* _data, OVERLAPPED* _over) {
        PostQueuedCompletionStatus(owner->Handle(), _data->len, 5, _over);
        WSASetLastError(WSA_IO_PENDING);

        return SOCKET_ERROR;
    });
    owner = &service;
    const auto socket = service.CreateSocket();
    service.Attach(socket, 5);
    service.Attach(socket, 5);
    ExpectThrow(
        [&] {
            service.Attach(socket, 6);
        },
        "immutable completion key");
    IoContext first, second;
    const char data[] = {2, 4};
    first.CopyPacket(data);
    second.CopyPacket(data);
    service.Send(socket, first);
    service.Send(socket, second);
    std::promise<void> entered, release;
    auto proceed = release.get_future();
    std::atomic_bool secondFinished = false;
    std::thread worker([&] {
        Completion completion;
        if (!service.Poll(completion) || completion.m_context != &first)
            std::terminate();

        entered.set_value();
        proceed.wait();
        completion.Clear();
    });
    entered.get_future().wait();
    std::thread next([&] {
        Completion completion;
        service.Poll(completion);
        secondFinished = true;
    });
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    const bool held = !secondFinished.load();
    release.set_value();
    worker.join();
    next.join();
    Check(held && secondFinished, "connection callbacks serialized across workers");
    service.RequestStop(2);
    service.Drain();
    service.Finish();
    Check(service.Stats().m_pending == 0, "multi-worker callback teardown");
}

void CanceledQueue()
{
    IocpService* owner = nullptr;
    IocpService service([&](SOCKET, WSABUF*, OVERLAPPED* _over) {
        PostQueuedCompletionStatus(owner->Handle(), 1, 6, _over);
        WSASetLastError(WSA_IO_PENDING);

        return SOCKET_ERROR;
    });
    owner = &service;
    auto socket = service.CreateSocket();
    service.Attach(socket, 6);
    IoContext first, second;
    const char data[] = {4, 4, 'a', 'b'};
    first.CopyPacket(data);
    second.CopyPacket(data);
    service.Send(socket, first);
    service.Send(socket, second);
    service.RequestStop(1);
    Completion completion;
    int canceled = 0;
    while (service.Poll(completion))
    {
        if (completion.m_error == ERROR_OPERATION_ABORTED)
            ++canceled;
    }

    Check(canceled == 2 && !first.m_pending && !second.m_pending, "active partial and queued send cancellation");
    service.Finish();
    Check(!service.Stats().m_pending && !service.Stats().m_sockets, "queued stop drain");
}

struct SessionContext : IoContext
{
    void SetTransportOperation(IoOperation _op)
    {
        m_operation = _op;
    }
};

void GroupedSessionOwnership()
{
    IocpService* owner = nullptr;
    IocpService service([&](SOCKET, WSABUF* _bytes, OVERLAPPED* _over) {
        PostQueuedCompletionStatus(owner->Handle(), _bytes->len, 29, _over);
        WSASetLastError(WSA_IO_PENDING);

        return SOCKET_ERROR;
    });
    owner = &service;
    const auto socket = service.CreateSocket();
    service.Attach(socket, 29);
    int acquired = 0, released = 0;
    BasicSession<SessionContext> session(
        service,
        [&] {
            ++acquired;

            return new SessionContext;
        },
        [&](SessionContext* _context) {
            ++released;
            delete _context;
        });
    session.SetSocket(socket);
    using Frame = BasicSession<SessionContext>::SendFrame;
    const char good[] = {3, 4, 1}, bad[] = {4, 4, 2};
    std::array<Frame, 2> invalid = {{{&session, good}, {&session, bad}}};
    ExpectThrow(
        [&] {
            session.SendMany(invalid);
        },
        "invalid grouped frame rejects before native submission");
    Check(acquired == released && !service.Stats().m_pending, "group preparation failure returns every acquired context");
    const char next[] = {3, 4, 2};
    std::array<Frame, 3> frames = {{{&session, good}, {&session, good, 1}, {&session, next, 1}}};
    session.SendMany(frames);
    Check(acquired == 5 && released == 3 && service.Stats().m_pending == 2, "only replaced group candidate returned by session");
    Completion completion;
    for (int index = 0; index < 2; ++index)
    {
        Check(service.Poll(completion) && !completion.m_error, "group accepted completion owned by worker");
        delete static_cast<SessionContext*>(completion.m_context);
        ++released;
        completion.Clear();
    }
    service.RequestStop(1);
    session.SendMany(frames);
    Check(acquired == released && !service.Stats().m_pending, "stopped group rejection returns all contexts");
    service.Drain();
    service.Finish();
}

void GenerationAndValidation()
{
    IocpService service;
    BasicSession<SessionContext> session(
        service,
        [] {
            return new SessionContext;
        },
        [](auto* _p) {
            delete _p;
        });
    int calls = 0;
    const auto old = session.Generation();
    session.WithGeneration(old, [&] {
        ++calls;
    });
    session.Invalidate();
    session.WithGeneration(old, [&] {
        ++calls;
    });
    Check(calls == 1, "stale generation skipped");
    session.WithGeneration(session.Generation(), [&] {
        ++calls;
    });
    Check(calls == 2, "current generation executes");
    CS_READY_PACKET ready{};
    ready.size = sizeof(ready);
    ready.type = CS_READY;
    ready.id = 3;
    ready.ready = true;
    const auto bytes = std::span(reinterpret_cast<const char*>(&ready), sizeof(ready));
    Check(wod::protocol::Validate(bytes, wod::protocol::Endpoint::GameClient), "game endpoint frame");
    Check(!wod::protocol::Validate(bytes, wod::protocol::Endpoint::LobbyClient), "wrong endpoint rejected");
    Check(!wod::protocol::Validate(bytes.first(2), wod::protocol::Endpoint::GameClient), "struct size rejected");
    const unsigned char expected[] = {7, CS_READY, 3, 0, 0, 0, 1};
    Check(sizeof(ready) == sizeof(expected) && std::memcmp(&ready, expected, sizeof(expected)) == 0, "packed representative packet bytes");
    const char unknown[] = {2, static_cast<char>(255)};
    Check(!wod::protocol::Validate(unknown, wod::protocol::Endpoint::GameClient), "unknown type rejected");
    CS_SKILL_SELECT_PACKET skill{};
    skill.size = sizeof(skill);
    skill.type = CS_SKILL_SELECT;
    skill.id = 0;
    skill.storage = MAX_SKILL;
    Check(!wod::protocol::Validate(std::span(reinterpret_cast<const char*>(&skill), sizeof(skill)), wod::protocol::Endpoint::GameClient), "skill storage bounds");
    CS_LOGIN_PACKET login{};
    login.size = sizeof(login);
    login.type = CS_LOGIN;
    std::memset(login.name, 'x', sizeof(login.name));
    Check(!wod::protocol::Validate(std::span(reinterpret_cast<const char*>(&login), sizeof(login)), wod::protocol::Endpoint::LobbyClient), "unterminated name rejected");
    static_assert(sizeof(SC_MATCH_ADMISSION_PACKET) == sizeof(SC_MATCH_PACKET) + sizeof(GameAdmissionTicket));
    static_assert(offsetof(SC_MATCH_ADMISSION_PACKET, ticket) == sizeof(SC_MATCH_PACKET));
    static_assert(sizeof(CS_GAME_ADMISSION_PACKET) == sizeof(BASE_PACKET) + NAME_SIZE + sizeof(GameAdmissionTicket));
    CS_GAME_ADMISSION_PACKET admission{};
    admission.size = sizeof(admission);
    admission.type = CS_GAME_ADMISSION;
    std::memcpy(admission.name, "hero", 5);
    const auto admissionBytes = std::span(reinterpret_cast<const char*>(&admission), sizeof(admission));
    Check(!wod::protocol::Validate(admissionBytes, wod::protocol::Endpoint::GameClient), "empty admission ticket rejected");
    admission.ticket[0] = 255;
    Check(wod::protocol::Validate(admissionBytes, wod::protocol::Endpoint::GameClient), "game admission preserves binary ticket");
    Check(!wod::protocol::Validate(admissionBytes, wod::protocol::Endpoint::LobbyClient), "game admission rejected by lobby endpoint");
    Check(!wod::protocol::Validate(admissionBytes.first(admissionBytes.size() - 1), wod::protocol::Endpoint::GameClient), "partial game admission rejected");
    LG_MATCH_START_PACKET start{};
    start.size = sizeof(start);
    start.type = LG_MATCH_START;
    start.match_num = -1;
    Check(!wod::protocol::Validate(std::span(reinterpret_cast<const char*>(&start), sizeof(start)), wod::protocol::Endpoint::LobbyToGame), "server match bounds");
    LG_MATCH_PACKET player{};
    player.size = sizeof(player);
    player.type = LG_MATCH_PLAYER;
    player.id = 4;
    Check(!wod::protocol::Validate(std::span(reinterpret_cast<const char*>(&player), sizeof(player)), wod::protocol::Endpoint::LobbyToGame), "server player bounds");
    const auto socket = service.CreateSocket();
    ExpectThrow(
        [&] {
            service.Connect(socket, "invalid", 1);
        },
        "connect failure cleanup");
    service.RequestStop(1);
    service.Drain();
    service.Finish();
    Check(!service.Stats().m_sockets, "partial initialization socket cleanup");
}

void MultiWorkerDisconnect()
{
    IocpService service;
    const auto listener = service.CreateSocket();
    service.Attach(listener, 1);
    service.Bind(listener, SockAddr(0));
    service.Listen(listener, 4);
    sockaddr_in address{};
    int length = sizeof(address);
    getsockname(listener, reinterpret_cast<sockaddr*>(&address), &length);
    const auto accepted = service.CreateSocket();
    service.Attach(accepted, 2);
    IoContext accept;
    service.Accept(listener, accepted, accept);
    const auto client = service.CreateSocket();
    service.Connect(client, "127.0.0.1", ntohs(address.sin_port));
    service.Attach(client, 3);
    Completion completion;
    service.Poll(completion);
    completion.Clear();
    IoContext receive, disconnect;
    service.Receive(accepted, receive);
    service.Close(client);
    service.Disconnect(accepted, disconnect);
    std::atomic_int finished = 0;
    std::vector<std::thread> workers;
    for (int i = 0; i < 4; ++i)
        workers.emplace_back([&] {
            Completion event;
            while (service.Poll(event))
                ++finished;
        });
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (finished < 2 && std::chrono::steady_clock::now() < deadline)
        std::this_thread::yield();

    const bool drained = finished == 2;
    service.RequestStop(workers.size());
    for (auto& worker : workers)
        worker.join();
    service.Finish();
    Check(drained && !receive.m_pending && !disconnect.m_pending, "DisconnectEx drains receive across workers");
    Check(!service.Stats().m_pending && !service.Stats().m_sockets, "multi-worker normal stop");
}

}

namespace
{
void Observations()
{
    Check(!JobMetrics::m_enabled.load(), "job metrics disabled by default");
    MetricHistogram histogram;
    histogram.Record(0);
    histogram.Record(3);
    histogram.Record(uint64_t{1} << 31);
    Check(histogram.Json().find("\"sum_us\":2147483651") != std::string::npos, "histogram includes zero and overflow sum");
    Check(histogram.Json().find("\"max_us\":2147483648") != std::string::npos, "histogram retains observed maximum");
    const auto submitted = JobMetrics::m_submitted.load();
    const auto completed = JobMetrics::m_completed.load();
    const auto cleared = JobMetrics::m_cleared.load();
    const auto failed = JobMetrics::m_failed.load();
    JobMetrics::m_enabled = true;
    const auto discarded = JobMetrics::m_packetsDiscarded.load();
    {
        auto pending = JobMetrics::TrackPacket();
        Check(JobMetrics::PendingPacketJson().find("\"count\":1,") != std::string::npos, "pending packet visible before execution");
        pending->Start();
        Check(JobMetrics::PendingPacketJson().find("\"count\":0,") != std::string::npos, "executed packet removed from pending");
    }
    {
        auto abandoned = JobMetrics::TrackPacket();
    }
    Check(JobMetrics::m_packetsDiscarded == discarded + 1, "unexecuted packet release recorded as discard");
    const auto stopCount = JobMetrics::m_stops.load();
    JobMetrics::Move(true);
    Check(JobMetrics::m_stops == stopCount + 1, "server stop handler count");
    JobQueue queue(JobBudget::Five);
    for (int i = 0; i < 6; ++i)
        queue.PushJob([] {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        });

    queue.ProcessJob();
    Check(JobMetrics::m_submitted == submitted + 6 && JobMetrics::m_completed == completed + 5, "metrics preserve five budget");
    Check(queue.HasJobs(), "observed queue retains budget remainder");
    queue.Clear();
    Check(JobMetrics::m_cleared == cleared + 1, "cleared jobs distinct from executed");
    queue.PushJob([] {
        throw std::runtime_error("observed failure");
    });
    ExpectThrow(
        [&] {
            queue.ProcessJob();
        },
        "job failure still propagates");
    Check(JobMetrics::m_failed == failed + 1 && JobMetrics::m_running == 0, "exception metrics settle running count");
    Check(JobMetrics::m_executeUs > 0 && JobMetrics::m_maxExecuteUs > 0, "job execution duration recorded");
    Check(JobMetrics::m_wait.Json().find("\"sum_us\":0,") == std::string::npos, "queued job wait recorded");
    JobMetrics::m_enabled = false;
    const auto disabledSubmitted = JobMetrics::m_submitted.load();
    queue.PushJob([] {
    });
    queue.ProcessJob();
    Check(JobMetrics::m_submitted == disabledSubmitted && JobMetrics::m_completed == completed + 5, "disabled metrics do not record");
}
}

int main(int argc, char** argv)
{
    ConfigureProcessDiagnostics();
    if (argc > 1 && std::string(argv[1]) == "--db-benchmark")
        return RunDatabaseBenchmark();
    if (argc > 1 && std::string(argv[1]) == "--jobqueue-benchmark")
    {
        return RunJobQueueBenchmark(argc, argv);
    }

    if (argc > 1 && std::string(argv[1]) == "--abi")
    {
        DumpAbi();

        return 0;
    }

    if (argc > 2 && std::string(argv[1]) == "--stop")
        return ProcessStopSignal::Request(static_cast<DWORD>(std::stoul(argv[2]))) ? 0 : 1;

    try
    {
        if (argc > 1 && std::string(argv[1]) == "--terrain-assets")
        {
            return RunTerrainAssetChecks();
        }

        WinsockRuntime runtime;
        Frames();
        MemoryPeerRewards();
        PeerOutputBudgets();
        Jobs();
        Pool();
        DeadlineWakeups();
        PackedFrames();
        SendFailureAndPartial();
        BatchedSends();
        IndependentSocketSends();
        GroupedLatestSends();
        GroupedSessionOwnership();
        ThreadLifetimes();
        DisconnectedSocketReuse();
        IoErrorDetailBounds();
        AppEventCompletions();
        CallbackSerialization();
        CanceledQueue();
        GenerationAndValidation();
        MultiWorkerDisconnect();
        checks += RunExtractionTests();
        checks += RunResourceTests();
        checks += RunGameObjectTests();
        checks += RunTerrainTests();
        checks += RunLobbyDispatcherTests();
        checks += RunDatabaseQueueTests();
        checks += RunVisibilityCellsTests();
        checks += RunPacketBatchTests();
        Observations();
        for (int i = 0; i < 5; ++i)
            Loopback();
        std::cout << "{\"ok\":true,\"checks\":" << checks << "}\n";

        return 0;
    }
    catch (const std::exception& ex)
    {
        std::cerr << ex.what() << '\n';

        return 1;
    }
}
