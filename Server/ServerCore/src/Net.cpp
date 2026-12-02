#include <ServerCore/Net.h>
#include <ServerCore/TickProfile.h>
#include <ServerCore/Metrics.h>
#include <ServerCore/Diagnostics.h>
#include <algorithm>
#include <cstring>
#include <limits>
#include <sstream>

namespace wod::core
{
namespace detail
{
struct IocpSocketState
{
    std::mutex m_mutex;
    SOCKET m_socket = INVALID_SOCKET;
    ULONG_PTR m_key = 0;
    // 등록 테이블은 핸들 재사용 전에 이전 상태의 완료 수를 조회한다.
    std::atomic_size_t m_pending = 0;
    bool m_disconnecting = false;
    // DisconnectEx 뒤에도 핸들은 남는다. 재연결/수락 성공 전에는 I/O를 받지 않는다.
    bool m_connectionEnded = false;
    bool m_attached = false;
    const std::shared_ptr<std::recursive_mutex> m_dispatch = std::make_shared<std::recursive_mutex>();
    IoContext* m_disconnected = nullptr;
    std::deque<IoContext*> m_sends;
    std::unordered_map<uint64_t, IoContext*> m_latestSends;
    std::vector<IoContext*> m_sendBatch;
    std::vector<char> m_sendBytes;
    size_t m_sendOffset = 0;
    // 조회 경로는 송신 발행 중인 소켓을 기다리지 않는다. 변경은 m_mutex 안에서만 한다.
    std::atomic_uint64_t m_sendPendingBytes = 0;
};
}

namespace
{
std::unique_ptr<WinsockRuntime> runtimeWinsock;
std::unique_ptr<IocpService> runtimeService;
}

void NetworkRuntime::Start()
{
    if (runtimeService)
        return;

    runtimeWinsock = std::make_unique<WinsockRuntime>();
    try
    {
        runtimeService = std::make_unique<IocpService>();
    }
    catch (...)
    {
        runtimeWinsock.reset();
        throw;
    }
}

void NetworkRuntime::Stop()
{
    runtimeService.reset();
    runtimeWinsock.reset();
}

IocpService& NetworkRuntime::Get()
{
    if (!runtimeService)
        throw std::logic_error("network runtime not started");

    return *runtimeService;
}

SocketError::SocketError(const char *_operation, int _code) : std::runtime_error(std::string(_operation) + ": " + std::to_string(_code)), m_code(_code)
{
}

WinsockRuntime::WinsockRuntime()
{
    WSADATA data{};
    const int error = WSAStartup(MAKEWORD(2, 2), &data);
    if (error)
        throw SocketError("WSAStartup", error);
}

WinsockRuntime::~WinsockRuntime()
{
    WSACleanup();
}

SockAddr::SockAddr() : SockAddr(0)
{
}

SockAddr::SockAddr(unsigned short _port) : SockAddr(INADDR_ANY, _port)
{
}

SockAddr::SockAddr(unsigned int _addr, unsigned short _port)
{
    m_address.sin_family = AF_INET;
    m_address.sin_addr.s_addr = htonl(_addr);
    m_address.sin_port = htons(_port);
}

SockAddr::SockAddr(const sockaddr& _addr)
{
    std::memcpy(&m_address, &_addr, sizeof(m_address));
}

IoContext::IoContext() : m_native{{}, this}
{
    Reset();
}

IoContext *IoContext::FromOver(OVERLAPPED *_over)
{
    static_assert(offsetof(NativeRecord, m_over) == 0);

    return _over ? reinterpret_cast<NativeRecord *>(_over)->m_owner : nullptr;
}

void IoContext::ResetOver()
{
    if (m_pending.load())
        throw std::logic_error("reset pending OVERLAPPED");

    m_native.m_over = {};
}

void IoContext::Reset()
{
    ResetOver();
    m_sendStorage.clear();
    m_buffer.buf = m_bytes;
    m_buffer.len = static_cast<ULONG>(m_Capacity);
    m_operation = IoOperation::Receive;
    m_socket = INVALID_SOCKET;
    m_key = 0;
    m_offset = m_length = 0;
    m_error = 0;
    m_errorOrigin = IoErrorOrigin::Native;
    m_deferred = false;
    m_latestKey.reset();
    m_sendEnqueuedUs = 0;
    m_acceptTarget.reset();
}

void IoContext::CopyPacket(std::span<const char> _packet)
{
    if (_packet.size() < 2 || _packet.size() > 255 || static_cast<unsigned char>(_packet[0]) != _packet.size())
        throw std::invalid_argument("invalid send frame size");

    Reset();
    m_length = _packet.size();
    m_buffer.len = static_cast<ULONG>(m_length);
    std::memcpy(m_bytes, _packet.data(), m_length);
}

void IoContext::CopyPackets(std::span<const char> _packets)
{
    if (_packets.empty() || _packets.size() > m_SendCapacity)
        throw std::invalid_argument("invalid send block size");

    for (size_t offset = 0; offset < _packets.size();)
    {
        const auto length = static_cast<unsigned char>(_packets[offset]);
        if (length < 2 || length > _packets.size() - offset)
            throw std::invalid_argument("invalid send block frame");

        offset += length;
    }
    Reset();
    m_length = _packets.size();
    m_buffer.len = static_cast<ULONG>(m_length);
    if (m_length > m_Capacity)
        m_sendStorage.resize(m_length);

    m_buffer.buf = GetSendBuf();
    std::memcpy(m_buffer.buf, _packets.data(), m_length);
}

IocpService::IocpService(SendCall _sendCall) : m_sendCall(std::move(_sendCall))
{
    m_errorDetails.reserve(64);
    m_handle = CreateIoCompletionPort(INVALID_HANDLE_VALUE, nullptr, 0, 0);
    if (!m_handle)
        throw SocketError("CreateIoCompletionPort", GetLastError());

    if (!m_sendCall)
        m_sendCall = [](SOCKET _socket, WSABUF *_buffer, OVERLAPPED *_over) {
            return WSASend(_socket, _buffer, 1, nullptr, 0, _over, nullptr);
        };
}

IocpService::~IocpService()
{
    RequestStop(1);
    Drain();
    Finish();
    if (m_handle)
        CloseHandle(m_handle);
}

SOCKET IocpService::CreateSocket()
{
    auto state = std::make_shared<SocketState>();
    std::unique_lock lock(m_registryMutex);
    if (m_stopping)
        throw std::logic_error("socket after stop");

    SOCKET socket = WSASocketW(AF_INET, SOCK_STREAM, 0, nullptr, 0, WSA_FLAG_OVERLAPPED);
    if (socket == INVALID_SOCKET)
        throw SocketError("WSASocket", WSAGetLastError());

    state->m_socket = socket;
    auto [entry, inserted] = m_sockets.try_emplace(socket, state);
    if (!inserted)
    {
        if (entry->second->m_pending)
        {
            closesocket(socket);
            throw std::logic_error("socket handle reused before drain");
        }

        entry->second.swap(state);
    }

    return socket;
}

std::shared_ptr<IocpService::SocketState> IocpService::State(SOCKET _socket) const
{
    std::shared_lock lock(m_registryMutex);
    const auto found = m_sockets.find(_socket);
    if (found == m_sockets.end())
        throw std::logic_error("unowned socket");

    return found->second;
}

std::vector<std::shared_ptr<IocpService::SocketState>> IocpService::SocketSnapshot() const
{
    std::shared_lock lock(m_registryMutex);
    std::vector<std::shared_ptr<SocketState>> states;
    states.reserve(m_sockets.size());
    for (const auto& [socket, state] : m_sockets)
        states.push_back(state);

    return states;
}

void IocpService::Attach(SOCKET _socket, ULONG_PTR _key)
{
    auto owner = State(_socket);
    auto& state = *owner;
    std::lock_guard lock(state.m_mutex);
    if (state.m_attached)
    {
        if (state.m_key != _key)
            throw std::logic_error("IOCP completion key is immutable");

        return;
    }

    if (!CreateIoCompletionPort(reinterpret_cast<HANDLE>(state.m_socket), m_handle, _key, 0))
        throw SocketError("attach IOCP", GetLastError());

    state.m_key = _key;
    state.m_attached = true;
}

void IocpService::Connect(SOCKET _socket, const std::string& _ip, unsigned short _port)
{
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(_port);
    if (inet_pton(AF_INET, _ip.c_str(), &address.sin_addr) != 1)
        throw SocketError("IPv4 address", WSAEINVAL);

    auto state = State(_socket);
    std::lock_guard lock(state->m_mutex);
    if (WSAConnect(state->m_socket, reinterpret_cast<sockaddr *>(&address), sizeof(address), nullptr, nullptr, nullptr, nullptr) == SOCKET_ERROR)
        throw SocketError("WSAConnect", WSAGetLastError());

    state->m_connectionEnded = false;
}

void IocpService::Bind(SOCKET _socket, const SockAddr& _address)
{
    sockaddr_in address{};
    std::memcpy(&address, _address.Native(), sizeof(address));
    char loopbackOnly[2]{};
    if (address.sin_addr.s_addr == htonl(INADDR_ANY) && GetEnvironmentVariableA("WOD_LOOPBACK_ONLY", loopbackOnly, sizeof(loopbackOnly)) == 1 && loopbackOnly[0] == '1')
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);

    auto state = State(_socket);
    std::lock_guard lock(state->m_mutex);
    if (bind(state->m_socket, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) == SOCKET_ERROR)
        throw SocketError("bind", WSAGetLastError());
}

void IocpService::Listen(SOCKET _socket, int _backlog)
{
    auto state = State(_socket);
    std::lock_guard lock(state->m_mutex);
    if (listen(state->m_socket, _backlog) == SOCKET_ERROR)
        throw SocketError("listen", WSAGetLastError());
}

bool IocpService::Begin(SocketState& _state, IoContext& _context, IoOperation _op)
{
    if (m_stopping || _state.m_socket == INVALID_SOCKET || _context.m_pending.exchange(true))
        return false;

    _context.m_operation = _op;
    _context.m_socket = _state.m_socket;
    _context.m_key = _state.m_key;
    _context.m_error = 0;
    _context.m_errorOrigin = IoErrorOrigin::Native;
    _context.m_offset = 0;
    _context.m_deferred = false;
    _context.GetOver() = {};
    ++_state.m_pending;
    ++m_pending;

    return true;
}

void IocpService::Fail(IoContext& _context, DWORD _error)
{
    if (_context.m_errorOrigin == IoErrorOrigin::Native)
        _context.m_errorOrigin = IoErrorOrigin::Submission;

    _context.m_error = _error;
    if (!PostQueuedCompletionStatus(m_handle, 0, _context.m_key, &_context.GetOver()))
        throw SocketError("post failed I/O", GetLastError());
}

bool IocpService::Receive(SOCKET _socket, IoContext& _context)
{
    auto state = State(_socket);
    std::lock_guard lock(state->m_mutex);
    if (state->m_disconnecting || state->m_connectionEnded || !Begin(*state, _context, IoOperation::Receive))
        return false;

    DWORD flags = 0;
    if (WSARecv(_socket, &_context.GetWSA(), 1, nullptr, &flags, &_context.GetOver(), nullptr) == SOCKET_ERROR)
    {
        const int error = WSAGetLastError();
        if (error != WSA_IO_PENDING)
            Fail(_context, error);
    }

    return true;
}

void IocpService::IssueSend(SocketState& _state, IoContext& _context)
{
    TickProfile::Scope profile(TickProfile::Stage::NativeSend);
    // 이미 대기 중인 프레임만 묶는다. 첫 프레임을 기다리거나 wire 순서를 바꾸지 않는다.
    if (_state.m_sendBatch.empty())
    {
        _state.m_sendBytes.clear();
        _state.m_sendOffset = 0;
        for (auto *queued : _state.m_sends)
        {
            if (queued->m_latestKey)
            {
                auto entry = _state.m_latestSends.find(*queued->m_latestKey);
                if (entry != _state.m_latestSends.end() && entry->second == queued)
                    _state.m_latestSends.erase(entry);
            }

            if (queued->m_sendEnqueuedUs)
                JobMetrics::m_sendWait.Record(JobMetrics::NowUs() - queued->m_sendEnqueuedUs);

            _state.m_sendBatch.push_back(queued);
            _state.m_sendBytes.insert(_state.m_sendBytes.end(), queued->GetSendBuf(), queued->GetSendBuf() + queued->m_length);
            if (_state.m_sendBatch.size() == Completion::m_sendBatchCapacity)
                break;
        }

        m_sendBatches.fetch_add(1, std::memory_order_relaxed);
        m_batchedFrames.fetch_add(_state.m_sendBatch.size(), std::memory_order_relaxed);
    }

    _context.GetOver() = {};
    _context.GetWSA().buf = _state.m_sendBytes.data() + _state.m_sendOffset;
    _context.GetWSA().len = static_cast<ULONG>(_state.m_sendBytes.size() - _state.m_sendOffset);
    m_sendCalls.fetch_add(1, std::memory_order_relaxed);
    if (m_sendCall(_state.m_socket, &_context.GetWSA(), &_context.GetOver()) == SOCKET_ERROR)
    {
        const int error = WSAGetLastError();
        if (error != WSA_IO_PENDING)
            Fail(_context, error);
    }
}

bool IocpService::Send(SOCKET _socket, IoContext& _context)
{
    std::shared_ptr<SocketState> state;
    std::unique_lock<std::mutex> lock;
    {
        TickProfile::Scope waiting(TickProfile::Stage::SendLock);
        state = State(_socket);
        lock = std::unique_lock(state->m_mutex);
    }
    TickProfile::Scope body(TickProfile::Stage::SendBody);
    m_sendLocks.fetch_add(1, std::memory_order_relaxed);

    return QueueSend(*state, _context, std::nullopt);
}

void IocpService::SendMany(std::span<SendRequest> _requests)
{
    while (!_requests.empty())
    {
        const auto socket = _requests.front().m_socket;
        size_t count = 1;
        while (count < _requests.size() && _requests[count].m_socket == socket)
            ++count;

        std::shared_ptr<SocketState> state;
        std::unique_lock<std::mutex> lock;
        {
            TickProfile::Scope waiting(TickProfile::Stage::SendLock);
            state = State(socket);
            lock = std::unique_lock(state->m_mutex);
        }
        TickProfile::Scope body(TickProfile::Stage::SendBody);
        body.Work(count);
        m_sendLocks.fetch_add(1, std::memory_order_relaxed);
        for (auto& request : _requests.first(count))
            request.m_submitted = QueueSend(*state, *request.m_context, request.m_latestKey);

        _requests = _requests.subspan(count);
    }
}

bool IocpService::QueueSend(SocketState& _state, IoContext& _context, std::optional<uint64_t> _latestKey)
{
    if (_latestKey && (_context.m_length < 2 || _context.m_length > 255 || static_cast<unsigned char>(_context.GetSendBuf()[0]) != _context.m_length))
        throw std::invalid_argument("latest send requires a single frame");

    if (m_stopping || _state.m_disconnecting || _state.m_socket == INVALID_SOCKET || _context.m_pending.load())
        return false;

    if (_state.m_connectionEnded)
    {
        m_endedSendRejects.fetch_add(1, std::memory_order_relaxed);
        return false;
    }

    m_sendSubmissions.fetch_add(1, std::memory_order_relaxed);
    if (_latestKey)
    {
        const auto entry = _state.m_latestSends.find(*_latestKey);
        if (entry != _state.m_latestSends.end())
        {
            // 이 context는 아직 native batch에 포함되지 않았다. OVERLAPPED와 소유권은 보존한다.
            auto* queued = entry->second;
            const auto bytes = _state.m_sendPendingBytes.load(std::memory_order_relaxed) - queued->m_length + _context.m_length;
            queued->m_length = _context.m_length;
            std::memcpy(queued->GetSendBuf(), _context.GetSendBuf(), _context.m_length);
            _state.m_sendPendingBytes.store(bytes, std::memory_order_relaxed);
            m_coalescedSends.fetch_add(1, std::memory_order_relaxed);

            return false;
        }
    }
    else
    {
        // add/remove·최종 정지·본인 입력 응답 등 일반 패킷을 가로질러 병합하지 않는다.
        _state.m_latestSends.clear();
    }

    if (!Begin(_state, _context, IoOperation::Send))
        return false;

    _context.m_sendEnqueuedUs = JobMetrics::Enabled() ? JobMetrics::NowUs() : 0;
    _context.m_latestKey = _latestKey;
    _state.m_sends.push_back(&_context);
    const auto bytes = _state.m_sendPendingBytes.load(std::memory_order_relaxed) + _context.m_length;
    _state.m_sendPendingBytes.store(bytes, std::memory_order_relaxed);
    if (_state.m_sends.size() == 1)
    {
        IssueSend(_state, _context);
    }
    else if (_latestKey)
    {
        _state.m_latestSends[*_latestKey] = &_context;
    }

    return true;
}

bool IocpService::Accept(SOCKET _listener, SOCKET _socket, IoContext& _context)
{
    if (_listener == _socket)
        throw std::invalid_argument("accept target is listener");

    auto listener = State(_listener);
    auto target = State(_socket);
    std::scoped_lock lock(listener->m_mutex, target->m_mutex);
    // AcceptEx 완료 key는 listener의 key다. 피연결 socket은 별도로 소유한다.
    if (target->m_socket == INVALID_SOCKET || !Begin(*listener, _context, IoOperation::Accept))
        return false;

    _context.m_acceptTarget = target;
    const DWORD size = sizeof(sockaddr_in) + 16;
    if (!AcceptEx(_listener, _socket, _context.GetSendBuf(), 0, size, size, nullptr, &_context.GetOver()))
    {
        const int error = WSAGetLastError();
        if (error != WSA_IO_PENDING)
            Fail(_context, error);
    }

    return true;
}

bool IocpService::Disconnect(SOCKET _socket, IoContext& _context)
{
    auto owner = State(_socket);
    auto& state = *owner;
    std::lock_guard lock(state.m_mutex);
    if (state.m_disconnecting || state.m_connectionEnded || !Begin(state, _context, IoOperation::Disconnect))
        return false;

    state.m_disconnecting = true;
    state.m_connectionEnded = true;
    CancelIoEx(reinterpret_cast<HANDLE>(_socket), nullptr);
    CancelQueuedSends(state);

    GUID guid = WSAID_DISCONNECTEX;
    LPFN_DISCONNECTEX fn = nullptr;
    DWORD bytes = 0;
    if (WSAIoctl(_socket, SIO_GET_EXTENSION_FUNCTION_POINTER, &guid, sizeof(guid), &fn, sizeof(fn), &bytes, nullptr, nullptr) == SOCKET_ERROR)
    {
        Fail(_context, WSAGetLastError());
    }
    else if (!fn(_socket, &_context.GetOver(), TF_REUSE_SOCKET, 0))
    {
        const int error = WSAGetLastError();
        if (error != WSA_IO_PENDING)
            Fail(_context, error);
    }

    return true;
}

bool IocpService::Post(ULONG_PTR _key, IoContext& _context)
{
    {
        std::shared_lock lock(m_registryMutex);
        if (m_stopping || _context.m_pending.exchange(true))
            return false;

        _context.m_operation = IoOperation::AppEvent;
        _context.m_socket = INVALID_SOCKET;
        _context.m_key = _key;
        _context.GetOver() = {};
        _context.m_error = 0;
        _context.m_errorOrigin = IoErrorOrigin::Native;
        ++m_pending;
    }
    if (!PostQueuedCompletionStatus(m_handle, 1, _key, &_context.GetOver()))
    {
        const auto error = GetLastError();
        _context.m_pending.store(false);
        if (--m_pending == 0 && m_stopClosed)
            Wake();

        throw SocketError("post app event", error);
    }

    return true;
}

void IocpService::Complete(SocketState* _state, IoContext& _context, DWORD _error)
{
    if (_error)
        RecordError(_state, _context, _error);

    if (_state)
    {
        const auto pending = --_state->m_pending;
        if (_context.m_operation == IoOperation::Disconnect)
            _state->m_disconnecting = false;

        if (_state->m_disconnected && pending == 1)
        {
            auto* disconnected = _state->m_disconnected;
            _state->m_disconnected = nullptr;
            disconnected->m_deferred = true;
            PostQueuedCompletionStatus(m_handle, 0, disconnected->m_key, &disconnected->GetOver());
        }
    }

    _context.m_pending.store(false);
    if (--m_pending == 0 && m_stopClosed)
        Wake();
}

std::shared_ptr<std::recursive_mutex> IocpService::GetAppDispatchMutex(ULONG_PTR _key)
{
    {
        std::shared_lock lock(m_registryMutex);
        const auto found = m_appDispatch.find(_key);
        if (found != m_appDispatch.end())
            return found->second;
    }

    std::unique_lock lock(m_registryMutex);
    auto& slot = m_appDispatch[_key];
    if (!slot)
        slot = std::make_shared<std::recursive_mutex>();

    return slot;
}

IocpService::CompletionAction IocpService::HandleCompletion(SocketState& _state, SocketState* _acceptTarget, IoContext& _context, DWORD& _bytes, DWORD& _error, Completion& _completion)
{
    switch (_context.m_operation)
    {
    case IoOperation::Send:
        return HandleSendCompletion(_state, _context, _bytes, _error, _completion);
    case IoOperation::Disconnect:
        return HandleDisconnectCompletion(_state, _context, _error);
    case IoOperation::Receive:
        if (!_error)
            m_received.fetch_add(_bytes, std::memory_order_relaxed);

        break;
    case IoOperation::Accept:
        HandleAcceptCompletion(_state, *_acceptTarget, _error);
        break;
    case IoOperation::AppEvent:
        break;
    }

    return CompletionAction::Deliver;
}

IocpService::CompletionAction IocpService::HandleSendCompletion(SocketState& _state, IoContext& _context, DWORD& _bytes, DWORD& _error, Completion& _completion)
{
    // 미제출 전송의 취소는 활성 배치 처리 없이 완료를 전달한다.
    if (_context.m_deferred)
        return CompletionAction::Deliver;

    auto& state = _state;
    if (state.m_sendBatch.empty() || state.m_sendBatch.front() != &_context)
        throw std::logic_error("send completion without active batch");

    if (!_error && (!_bytes || _bytes > state.m_sendBytes.size() - state.m_sendOffset))
    {
        _error = WSAECONNRESET;
        _context.m_errorOrigin = IoErrorOrigin::LocalRule;
    }

    if (!_error)
    {
        m_sent.fetch_add(_bytes, std::memory_order_relaxed);
        state.m_sendOffset += _bytes;
        if (state.m_sendOffset < state.m_sendBytes.size())
        {
            if (!m_stopping && state.m_socket != INVALID_SOCKET && !state.m_disconnecting)
            {
                IssueSend(state, _context);

                return CompletionAction::ContinuePolling;
            }

            _error = ERROR_OPERATION_ABORTED;
            _context.m_errorOrigin = IoErrorOrigin::LocalRule;
        }
    }

    // 활성 배치의 전체 결과가 확정됐다. 구성원은 같은 Poll 결과로 전달한다.
    auto pendingBytes = state.m_sendPendingBytes.load(std::memory_order_relaxed);
    for (auto *sent : state.m_sendBatch)
    {
        state.m_sends.pop_front();
        pendingBytes -= sent->m_length;
        if (!_error)
            sent->m_offset = sent->m_length;

        if (sent != &_context)
        {
            sent->m_errorOrigin = IoErrorOrigin::BatchFanout;
            _completion.m_additionalSends[_completion.m_additionalSendCount++] = sent;
        }
    }

    state.m_sendPendingBytes.store(pendingBytes, std::memory_order_relaxed);
    state.m_sendBatch.clear();
    if (!state.m_sends.empty() && !m_stopping && state.m_socket != INVALID_SOCKET && !state.m_disconnecting)
        IssueSend(state, *state.m_sends.front());

    if (!_error)
        _bytes = static_cast<DWORD>(_context.m_length);

    return CompletionAction::Deliver;
}

IocpService::CompletionAction IocpService::HandleDisconnectCompletion(SocketState& _state, IoContext& _context, DWORD _error)
{
    if (!_context.m_deferred && _state.m_pending > 1)
    {
        _context.m_error = _error;
        _state.m_disconnected = &_context;

        return CompletionAction::ContinuePolling;
    }

    return CompletionAction::Deliver;
}

void IocpService::HandleAcceptCompletion(const SocketState& _listener, SocketState& _target, DWORD& _error)
{
    if (!_error && !m_stopping)
    {
        if (_listener.m_socket == INVALID_SOCKET || _target.m_socket == INVALID_SOCKET)
        {
            _error = ERROR_OPERATION_ABORTED;
        }
        else if (setsockopt(_target.m_socket, SOL_SOCKET, SO_UPDATE_ACCEPT_CONTEXT, reinterpret_cast<const char*>(&_listener.m_socket), sizeof(_listener.m_socket)) == SOCKET_ERROR)
        {
            _error = WSAGetLastError();
        }

        if (!_error)
            _target.m_connectionEnded = false;
    }
}

bool IocpService::Poll(Completion& _completion)
{
    _completion.Clear();
    for (;;)
    {
        DWORD bytes = 0;
        ULONG_PTR key = 0;
        OVERLAPPED *over = nullptr;
        BOOL ok = GetQueuedCompletionStatus(m_handle, &bytes, &key, &over, INFINITE);
        DWORD error = ok ? 0 : GetLastError();
        if (!over)
        {
            if (m_stopClosed && m_pending == 0)
                return false;

            if (!ok)
                throw SocketError("GQCS", error);

            continue;
        }

        auto *context = IoContext::FromOver(over);
        auto state = context->m_socket != INVALID_SOCKET ? State(context->m_socket) : nullptr;
        auto dispatch = state ? state->m_dispatch : GetAppDispatchMutex(key);
        std::unique_lock dispatchLock(*dispatch);
        std::unique_lock<std::mutex> lock;
        auto acceptTarget = context->m_operation == IoOperation::Accept ? std::move(context->m_acceptTarget) : nullptr;
        std::unique_lock<std::mutex> targetLock;
        if (acceptTarget)
        {
            lock = std::unique_lock(state->m_mutex, std::defer_lock);
            targetLock = std::unique_lock(acceptTarget->m_mutex, std::defer_lock);
            std::lock(lock, targetLock);
        }
        else if (state)
        {
            lock = std::unique_lock(state->m_mutex);
        }

        if (context->m_error)
            error = context->m_error;

        if (state && HandleCompletion(*state, acceptTarget.get(), *context, bytes, error, _completion) == CompletionAction::ContinuePolling)
            continue;

        Complete(state.get(), *context, error);
        for (auto* sent : _completion.AdditionalSends())
            Complete(state.get(), *sent, error);

        _completion.m_context = context;
        _completion.m_key = key;
        _completion.m_bytes = bytes;
        _completion.m_error = error;
        _completion.m_dispatchMutex = std::move(dispatch);
        _completion.m_dispatchLock = std::move(dispatchLock);

        return true;
    }
}

void IocpService::RecordError(const SocketState* _state, IoContext& _context, DWORD _error)
{
    // 기존 io_errors와 같은 개별 완료 단위다. native 실패 횟수와 동일하지 않다.
    const bool stopping = m_stopping.load();
    const bool teardown = stopping || (_state && (_state->m_disconnecting || _state->m_connectionEnded || _state->m_socket == INVALID_SOCKET));
    // Send의 길이 prefix가 일치할 때 공개 packet type 한 byte만 기록한다. 수신 payload는 읽지 않는다.
    const auto* bytes = _context.GetSendBuf();
    const int type = _context.m_operation == IoOperation::Send && _context.m_length >= 2 && static_cast<unsigned char>(bytes[0]) == _context.m_length ? static_cast<unsigned char>(bytes[1]) : -1;
    std::lock_guard lock(m_errorMutex);
    ++m_errors;
    const auto now = static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count());
    for (auto& row : m_errorDetails)
    {
        if (row.m_code == _error && row.m_operation == _context.m_operation && row.m_origin == _context.m_errorOrigin && row.m_frameType == type && row.m_teardown == teardown && row.m_serviceStopping == stopping)
        {
            ++row.m_count;
            row.m_lastEpochMs = now;
            return;
        }
    }
    if (m_errorDetails.size() == 64)
    {
        ++m_errorDetailOverflow;
        return;
    }

    m_errorDetails.push_back({_error, _context.m_operation, _context.m_errorOrigin, type, teardown, stopping, 1, now, now});
}

std::string NetworkStats::ErrorDetailsJson() const
{
    static constexpr const char* operations[] = {"receive", "send", "accept", "disconnect", "app_event"};
    static constexpr const char* origins[] = {"native", "submission", "queued_cancel", "batch_fanout", "local_rule"};
    std::ostringstream out;
    out << "{\"schema_version\":1,\"overflow\":" << m_errorDetailOverflow << ",\"counts\":[";
    bool comma = false;
    for (const auto& row : m_errorDetails)
    {
        if (comma)
            out << ',';

        comma = true;
        out << "{\"code\":" << row.m_code << ",\"operation\":\"" << operations[static_cast<size_t>(row.m_operation)] << "\",\"origin\":\"" << origins[static_cast<size_t>(row.m_origin)] << "\",\"frame_type\":" << row.m_frameType
            << ",\"teardown\":" << (row.m_teardown ? "true" : "false") << ",\"service_stopping\":" << (row.m_serviceStopping ? "true" : "false") << ",\"count\":" << row.m_count << ",\"first_epoch_ms\":" << row.m_firstEpochMs
            << ",\"last_epoch_ms\":" << row.m_lastEpochMs << '}';
    }
    out << "]}";

    return out.str();
}

void IocpService::Wake()
{
    const auto workers = m_workers.load(std::memory_order_relaxed);
    for (size_t i = 0; i < workers; ++i)
        PostQueuedCompletionStatus(m_handle, 0, 0, nullptr);
}

void IocpService::CancelQueuedSends(SocketState& _state)
{
    _state.m_latestSends.clear();
    while (_state.m_sends.size() > _state.m_sendBatch.size())
    {
        auto* context = _state.m_sends.back();
        _state.m_sends.pop_back();
        const auto bytes = _state.m_sendPendingBytes.load(std::memory_order_relaxed) - context->m_length;
        _state.m_sendPendingBytes.store(bytes, std::memory_order_relaxed);
        context->m_deferred = true;
        context->m_errorOrigin = IoErrorOrigin::QueuedCancel;
        Fail(*context, ERROR_OPERATION_ABORTED);
    }
}

void IocpService::CloseSocket(SocketState& _state)
{
    std::lock_guard lock(_state.m_mutex);
    _state.m_connectionEnded = true;
    if (_state.m_socket != INVALID_SOCKET)
    {
        CancelIoEx(reinterpret_cast<HANDLE>(_state.m_socket), nullptr);
        closesocket(_state.m_socket);
        _state.m_socket = INVALID_SOCKET;
    }

    CancelQueuedSends(_state);
}

void IocpService::Close(SOCKET _socket)
{
    CloseSocket(*State(_socket));
}

void IocpService::CloseDrained(SOCKET _socket)
{
    std::unique_lock registry(m_registryMutex);
    const auto found = m_sockets.find(_socket);
    if (found == m_sockets.end() || found->second->m_pending)
        throw std::logic_error("retiring a socket with outstanding I/O");

    CloseSocket(*found->second);
    m_sockets.erase(found);
}

void IocpService::RequestStop(size_t _workers)
{
    std::lock_guard lifecycle(m_lifecycleMutex);
    m_workers = (std::max)(_workers, size_t{1});
    bool alreadyStopping;
    {
        // 등록·앱 완료 게시의 pending 예약을 막은 뒤 소켓 락을 하나씩 획득한다.
        std::unique_lock registry(m_registryMutex);
        alreadyStopping = m_stopping.exchange(true);
    }

    if (!alreadyStopping)
    {
        for (const auto& state : SocketSnapshot())
            CloseSocket(*state);

        m_stopClosed = true;
    }

    if (m_pending == 0)
        Wake();
}

void IocpService::Drain()
{
    while (m_pending != 0)
    {
        Completion completion;
        Poll(completion);
    }
}

void IocpService::Finish()
{
    std::lock_guard lifecycle(m_lifecycleMutex);
    if (m_pending != 0)
        throw std::logic_error("finish with pending I/O");

    SocketMap closed;
    {
        std::unique_lock registry(m_registryMutex);
        closed.swap(m_sockets);
        m_appDispatch.clear();
    }
    for (const auto& [socket, state] : closed)
        CloseSocket(*state);
}

void IocpService::PendingSendBytes(std::span<const SOCKET> _sockets, std::span<uint64_t> _bytes) const
{
    if (_sockets.size() != _bytes.size())
        throw std::invalid_argument("send byte query size mismatch");

    std::shared_lock lock(m_registryMutex);
    for (size_t index = 0; index < _sockets.size(); ++index)
    {
        const auto found = m_sockets.find(_sockets[index]);
        _bytes[index] = found == m_sockets.end() ? 0 : found->second->m_sendPendingBytes.load(std::memory_order_relaxed);
    }
}

NetworkStats IocpService::Stats() const
{
    uint64_t count = 0;
    uint64_t queuedSends = 0;
    uint64_t maxSocketQueuedSends = 0;
    uint64_t pendingBytes = 0, oldestWaitUs = 0;
    for (const auto& owner : SocketSnapshot())
    {
        const auto& state = *owner;
        std::lock_guard lock(owner->m_mutex);
        if (state.m_socket != INVALID_SOCKET)
            ++count;

        pendingBytes += state.m_sendPendingBytes.load(std::memory_order_relaxed);
        if (state.m_sends.size() > state.m_sendBatch.size())
        {
            // FIFO의 첫 미제출 context가 가장 오래 기다렸다.
            const auto enqueued = state.m_sends[state.m_sendBatch.size()]->m_sendEnqueuedUs;
            if (enqueued)
                oldestWaitUs = (std::max)(oldestWaitUs, JobMetrics::NowUs() - enqueued);
        }
        queuedSends += state.m_sends.size();
        maxSocketQueuedSends = (std::max)(maxSocketQueuedSends, static_cast<uint64_t>(state.m_sends.size()));
    }

    std::lock_guard errors(m_errorMutex);
    return {m_pending.load(), m_received.load(), m_sent.load(), m_errors.load(), count, queuedSends, maxSocketQueuedSends, m_sendCalls.load(), m_sendBatches.load(),
            m_batchedFrames.load(), m_sendSubmissions.load(), m_sendLocks.load(), m_coalescedSends.load(), m_errorDetails, m_errorDetailOverflow, m_endedSendRejects.load(), pendingBytes, oldestWaitUs};
}

bool FrameDecoder::Extract(char *_buffer, size_t _bytes, size_t& _remain, std::vector<Frame>& _frames)
{
    if (_remain > 255 || _bytes > IoContext::m_Capacity - _remain)
    {
        _remain = 0;

        return false;
    }

    const size_t available = _remain + _bytes;
    size_t offset = 0;
    while (offset < available)
    {
        const auto length = static_cast<unsigned char>(_buffer[offset]);
        if (length < 2)
        {
            _remain = 0;
            _frames.clear();

            return false;
        }

        if (available - offset < 2 || length > available - offset)
            break;

        _frames.emplace_back(_buffer + offset, _buffer + offset + length);
        offset += length;
    }

    _remain = available - offset;
    if (_remain)
        std::memmove(_buffer, _buffer + offset, _remain);

    return true;
}

namespace
{
std::wstring StopName(DWORD _pid)
{
    return L"Local\\Wod.Server.Stop." + std::to_wstring(_pid);
}
}

ProcessStopSignal::ProcessStopSignal()
{
    m_event = CreateEventW(nullptr, TRUE, FALSE, StopName(GetCurrentProcessId()).c_str());
    if (!m_event)
        throw SocketError("stop event", GetLastError());
}

ProcessStopSignal::~ProcessStopSignal()
{
    if (m_event)
        CloseHandle(m_event);
}

void ProcessStopSignal::Wait(std::chrono::milliseconds _timeout)
{
    const DWORD value = _timeout == (std::chrono::milliseconds::max)() ? INFINITE : static_cast<DWORD>((std::min)(_timeout.count(), int64_t{MAXDWORD - 1}));
    if (WaitForSingleObject(m_event, value) == WAIT_FAILED)
        throw SocketError("wait stop", GetLastError());
}

bool ProcessStopSignal::Request(DWORD _pid)
{
    HANDLE event = OpenEventW(EVENT_MODIFY_STATE, FALSE, StopName(_pid).c_str());
    if (!event)
        return false;

    const bool ok = SetEvent(event) != FALSE;
    CloseHandle(event);

    return ok;
}
}
