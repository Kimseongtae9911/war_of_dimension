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
    m_listener = INVALID_SOCKET;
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
    std::lock_guard lock(m_mutex);
    if (m_stopping)
        throw std::logic_error("socket after stop");

    SOCKET socket = WSASocketW(AF_INET, SOCK_STREAM, 0, nullptr, 0, WSA_FLAG_OVERLAPPED);
    if (socket == INVALID_SOCKET)
        throw SocketError("WSASocket", WSAGetLastError());

    if (auto old = m_sockets.find(socket); old != m_sockets.end())
    {
        if (old->second.m_pending)
        {
            closesocket(socket);
            throw std::logic_error("socket handle reused before drain");
        }

        m_sockets.erase(old);
    }

    m_sockets.try_emplace(socket);
    m_sockets.at(socket).m_socket = socket;

    return socket;
}

IocpService::SocketState& IocpService::State(SOCKET _socket)
{
    auto found = m_sockets.find(_socket);
    if (found == m_sockets.end())
        throw std::logic_error("unowned socket");

    return found->second;
}

void IocpService::Attach(SOCKET _socket, ULONG_PTR _key)
{
    std::lock_guard lock(m_mutex);
    auto& state = State(_socket);
    if (state.m_attached)
    {
        if (state.m_key != _key)
            throw std::logic_error("IOCP completion key is immutable");

        return;
    }

    if (!CreateIoCompletionPort(reinterpret_cast<HANDLE>(_socket), m_handle, _key, 0))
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

    if (WSAConnect(_socket, reinterpret_cast<sockaddr *>(&address), sizeof(address), nullptr, nullptr, nullptr, nullptr) == SOCKET_ERROR)
        throw SocketError("WSAConnect", WSAGetLastError());

    std::lock_guard lock(m_mutex);
    State(_socket).m_connectionEnded = false;
}

void IocpService::Bind(SOCKET _socket, const SockAddr& _address)
{
    if (bind(_socket, _address.Native(), sizeof(sockaddr_in)) == SOCKET_ERROR)
        throw SocketError("bind", WSAGetLastError());
}

void IocpService::Listen(SOCKET _socket, int _backlog)
{
    if (listen(_socket, _backlog) == SOCKET_ERROR)
        throw SocketError("listen", WSAGetLastError());
}

bool IocpService::Begin(SOCKET _socket, IoContext& _context, IoOperation _op)
{
    auto& state = State(_socket);
    if (m_stopping || state.m_socket == INVALID_SOCKET || _context.m_pending.exchange(true))
        return false;

    _context.m_operation = _op;
    _context.m_socket = _socket;
    _context.m_key = state.m_key;
    _context.m_error = 0;
    _context.m_errorOrigin = IoErrorOrigin::Native;
    _context.m_offset = 0;
    _context.m_deferred = false;
    _context.GetOver() = {};
    ++state.m_pending;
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
    std::lock_guard lock(m_mutex);
    auto& state = State(_socket);
    if (state.m_disconnecting || state.m_connectionEnded || !Begin(_socket, _context, IoOperation::Receive))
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

        ++m_sendBatches;
        m_batchedFrames += _state.m_sendBatch.size();
    }

    _context.GetOver() = {};
    _context.GetWSA().buf = _state.m_sendBytes.data() + _state.m_sendOffset;
    _context.GetWSA().len = static_cast<ULONG>(_state.m_sendBytes.size() - _state.m_sendOffset);
    ++m_sendCalls;
    if (m_sendCall(_state.m_socket, &_context.GetWSA(), &_context.GetOver()) == SOCKET_ERROR)
    {
        const int error = WSAGetLastError();
        if (error != WSA_IO_PENDING)
            Fail(_context, error);
    }
}

bool IocpService::Send(SOCKET _socket, IoContext& _context)
{
    std::unique_lock lock(m_mutex, std::defer_lock);
    {
        TickProfile::Scope waiting(TickProfile::Stage::SendLock);
        lock.lock();
    }
    TickProfile::Scope body(TickProfile::Stage::SendBody);
    ++m_sendLocks;

    return QueueSend(_socket, _context, std::nullopt);
}

void IocpService::SendMany(std::span<SendRequest> _requests)
{
    if (_requests.empty())
        return;

    std::unique_lock lock(m_mutex, std::defer_lock);
    {
        TickProfile::Scope waiting(TickProfile::Stage::SendLock);
        lock.lock();
    }
    TickProfile::Scope body(TickProfile::Stage::SendBody);
    body.Work(_requests.size());
    ++m_sendLocks;
    for (auto& request : _requests)
        request.m_submitted = QueueSend(request.m_socket, *request.m_context, request.m_latestKey);
}

bool IocpService::QueueSend(SOCKET _socket, IoContext& _context, std::optional<uint64_t> _latestKey)
{
    if (_latestKey && (_context.m_length < 2 || _context.m_length > 255 || static_cast<unsigned char>(_context.GetSendBuf()[0]) != _context.m_length))
        throw std::invalid_argument("latest send requires a single frame");

    auto& state = State(_socket);
    if (m_stopping || state.m_disconnecting || state.m_socket == INVALID_SOCKET || _context.m_pending.load())
        return false;

    if (state.m_connectionEnded)
    {
        ++m_endedSendRejects;
        return false;
    }

    ++m_sendSubmissions;
    if (_latestKey)
    {
        const auto entry = state.m_latestSends.find(*_latestKey);
        if (entry != state.m_latestSends.end())
        {
            // 이 context는 아직 native batch에 포함되지 않았다. OVERLAPPED와 소유권은 보존한다.
            auto* queued = entry->second;
            queued->m_length = _context.m_length;
            std::memcpy(queued->GetSendBuf(), _context.GetSendBuf(), _context.m_length);
            ++m_coalescedSends;

            return false;
        }
    }
    else
    {
        // add/remove·최종 정지·본인 입력 응답 등 일반 패킷을 가로질러 병합하지 않는다.
        state.m_latestSends.clear();
    }

    if (!Begin(_socket, _context, IoOperation::Send))
        return false;

    _context.m_sendEnqueuedUs = JobMetrics::Enabled() ? JobMetrics::NowUs() : 0;
    _context.m_latestKey = _latestKey;
    state.m_sends.push_back(&_context);
    if (state.m_sends.size() == 1)
    {
        IssueSend(state, _context);
    }
    else if (_latestKey)
    {
        state.m_latestSends[*_latestKey] = &_context;
    }

    return true;
}

bool IocpService::Accept(SOCKET _listener, SOCKET _socket, IoContext& _context)
{
    std::lock_guard lock(m_mutex);
    // AcceptEx 완료 key는 listener의 key다. 피연결 socket은 별도로 소유한다.
    if (!Begin(_listener, _context, IoOperation::Accept))
        return false;

    _context.m_listener = _socket;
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
    std::lock_guard lock(m_mutex);
    auto& state = State(_socket);
    if (state.m_disconnecting || state.m_connectionEnded || !Begin(_socket, _context, IoOperation::Disconnect))
        return false;

    state.m_disconnecting = true;
    state.m_connectionEnded = true;
    state.m_latestSends.clear();
    CancelIoEx(reinterpret_cast<HANDLE>(_socket), nullptr);
    while (state.m_sends.size() > state.m_sendBatch.size())
    {
        auto *queued = state.m_sends.back();
        state.m_sends.pop_back();
        queued->m_deferred = true;
        queued->m_errorOrigin = IoErrorOrigin::QueuedCancel;
        Fail(*queued, ERROR_OPERATION_ABORTED);
    }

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
    std::lock_guard lock(m_mutex);
    if (m_stopping || _context.m_pending.exchange(true))
        return false;

    _context.m_operation = IoOperation::AppEvent;
    _context.m_socket = INVALID_SOCKET;
    _context.m_key = _key;
    _context.GetOver() = {};
    _context.m_error = 0;
    _context.m_errorOrigin = IoErrorOrigin::Native;
    ++m_pending;
    if (!PostQueuedCompletionStatus(m_handle, 1, _key, &_context.GetOver()))
        throw SocketError("post app event", GetLastError());

    return true;
}

void IocpService::Complete(IoContext& _context, DWORD _error)
{
    if (_error)
    {
        ++m_errors;
        RecordError(_context, _error);
    }

    if (_context.m_socket != INVALID_SOCKET)
    {
        auto& state = State(_context.m_socket);
        --state.m_pending;
        if (_context.m_operation == IoOperation::Disconnect)
            state.m_disconnecting = false;

        if (state.m_disconnected && state.m_pending == 1)
        {
            auto *disconnected = state.m_disconnected;
            state.m_disconnected = nullptr;
            disconnected->m_deferred = true;
            PostQueuedCompletionStatus(m_handle, 0, disconnected->m_key, &disconnected->GetOver());
        }
    }

    _context.m_pending.store(false);
    if (--m_pending == 0 && m_stopping)
        Wake();
}

std::shared_ptr<std::recursive_mutex> IocpService::GetDispatchMutex(const IoContext& _context, ULONG_PTR _key)
{
    std::lock_guard lock(m_mutex);
    if (_context.m_socket != INVALID_SOCKET)
        return State(_context.m_socket).m_dispatch;

    auto& slot = m_appDispatch[_key];
    if (!slot)
        slot = std::make_shared<std::recursive_mutex>();

    return slot;
}

IocpService::CompletionAction IocpService::HandleCompletion(IoContext& _context, DWORD& _bytes, DWORD& _error, Completion& _completion)
{
    switch (_context.m_operation)
    {
    case IoOperation::Send:
        return HandleSendCompletion(_context, _bytes, _error, _completion);
    case IoOperation::Disconnect:
        return HandleDisconnectCompletion(_context, _error);
    case IoOperation::Receive:
        if (!_error)
            m_received += _bytes;

        break;
    case IoOperation::Accept:
        HandleAcceptCompletion(_context, _error);
        break;
    case IoOperation::AppEvent:
        break;
    }

    return CompletionAction::Deliver;
}

IocpService::CompletionAction IocpService::HandleSendCompletion(IoContext& _context, DWORD& _bytes, DWORD& _error, Completion& _completion)
{
    // 미제출 전송의 취소는 활성 배치 처리 없이 완료를 전달한다.
    if (_context.m_deferred)
        return CompletionAction::Deliver;

    auto& state = State(_context.m_socket);
    if (state.m_sendBatch.empty() || state.m_sendBatch.front() != &_context)
        throw std::logic_error("send completion without active batch");

    if (!_error && (!_bytes || _bytes > state.m_sendBytes.size() - state.m_sendOffset))
    {
        _error = WSAECONNRESET;
        _context.m_errorOrigin = IoErrorOrigin::LocalRule;
    }

    if (!_error)
    {
        m_sent += _bytes;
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
    for (auto *sent : state.m_sendBatch)
    {
        state.m_sends.pop_front();
        if (!_error)
            sent->m_offset = sent->m_length;

        if (sent != &_context)
        {
            sent->m_errorOrigin = IoErrorOrigin::BatchFanout;
            _completion.m_additionalSends[_completion.m_additionalSendCount++] = sent;
        }
    }

    state.m_sendBatch.clear();
    if (!state.m_sends.empty() && !m_stopping && state.m_socket != INVALID_SOCKET && !state.m_disconnecting)
        IssueSend(state, *state.m_sends.front());

    if (!_error)
        _bytes = static_cast<DWORD>(_context.m_length);

    return CompletionAction::Deliver;
}

IocpService::CompletionAction IocpService::HandleDisconnectCompletion(IoContext& _context, DWORD _error)
{
    if (!_context.m_deferred && State(_context.m_socket).m_pending > 1)
    {
        _context.m_error = _error;
        State(_context.m_socket).m_disconnected = &_context;

        return CompletionAction::ContinuePolling;
    }

    return CompletionAction::Deliver;
}

void IocpService::HandleAcceptCompletion(const IoContext& _context, DWORD& _error)
{
    if (!_error && !m_stopping)
    {
        SOCKET listener = _context.m_socket;
        if (setsockopt(_context.m_listener, SOL_SOCKET, SO_UPDATE_ACCEPT_CONTEXT, reinterpret_cast<const char *>(&listener), sizeof(listener)) == SOCKET_ERROR)
            _error = WSAGetLastError();

        if (!_error)
            State(_context.m_listener).m_connectionEnded = false;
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
            if (m_stopping && m_pending == 0)
                return false;

            if (!ok)
                throw SocketError("GQCS", error);

            continue;
        }

        auto *context = IoContext::FromOver(over);
        auto dispatch = GetDispatchMutex(*context, key);
        // 코어 상태 잠금을 해제한 뒤 callback 실행권을 기다려 잠금 순환을 막는다.
        std::unique_lock<std::recursive_mutex> dispatchLock;
        if (dispatch)
            dispatchLock = std::unique_lock(*dispatch);

        std::lock_guard lock(m_mutex);
        if (context->m_error)
            error = context->m_error;

        if (HandleCompletion(*context, bytes, error, _completion) == CompletionAction::ContinuePolling)
            continue;

        Complete(*context, error);
        for (auto* sent : _completion.AdditionalSends())
            Complete(*sent, error);

        _completion.m_context = context;
        _completion.m_key = key;
        _completion.m_bytes = bytes;
        _completion.m_error = error;
        _completion.m_dispatchMutex = std::move(dispatch);
        _completion.m_dispatchLock = std::move(dispatchLock);

        return true;
    }
}

void IocpService::RecordError(IoContext& _context, DWORD _error)
{
    // 기존 io_errors와 같은 개별 완료 단위다. native 실패 횟수와 동일하지 않다.
    const bool stopping = m_stopping.load();
    const auto found = m_sockets.find(_context.m_socket);
    const bool teardown = stopping || (found != m_sockets.end() && (found->second.m_disconnecting || found->second.m_connectionEnded || found->second.m_socket == INVALID_SOCKET));
    // Send의 길이 prefix가 일치할 때 공개 packet type 한 byte만 기록한다. 수신 payload는 읽지 않는다.
    const auto* bytes = _context.GetSendBuf();
    const int type = _context.m_operation == IoOperation::Send && _context.m_length >= 2 && static_cast<unsigned char>(bytes[0]) == _context.m_length ? static_cast<unsigned char>(bytes[1]) : -1;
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
    for (size_t i = 0; i < m_workers; ++i)
        PostQueuedCompletionStatus(m_handle, 0, 0, nullptr);
}

void IocpService::Close(SOCKET _socket)
{
    std::lock_guard lock(m_mutex);
    auto& state = State(_socket);
    state.m_connectionEnded = true;
    state.m_latestSends.clear();
    if (state.m_socket != INVALID_SOCKET)
    {
        CancelIoEx(reinterpret_cast<HANDLE>(_socket), nullptr);
        closesocket(_socket);
        state.m_socket = INVALID_SOCKET;
    }

    while (state.m_sends.size() > state.m_sendBatch.size())
    {
        auto *context = state.m_sends.back();
        state.m_sends.pop_back();
        context->m_deferred = true;
        context->m_errorOrigin = IoErrorOrigin::QueuedCancel;
        Fail(*context, ERROR_OPERATION_ABORTED);
    }
}

void IocpService::RequestStop(size_t _workers)
{
    std::lock_guard lock(m_mutex);
    m_workers = (std::max)(_workers, size_t{1});
    if (m_stopping.exchange(true))
    {
        if (m_pending == 0)
            Wake();

        return;
    }

    for (auto& [socket, state] : m_sockets)
        Close(socket);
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
    std::lock_guard lock(m_mutex);
    if (m_pending != 0)
        throw std::logic_error("finish with pending I/O");

    for (auto& [socket, state] : m_sockets)
        if (state.m_socket != INVALID_SOCKET)
            closesocket(socket);

    m_sockets.clear();
    m_appDispatch.clear();
}

void IocpService::PendingSendBytes(std::span<const SOCKET> _sockets, std::span<uint64_t> _bytes) const
{
    if (_sockets.size() != _bytes.size())
        throw std::invalid_argument("send byte query size mismatch");

    std::lock_guard lock(m_mutex);
    for (size_t index = 0; index < _sockets.size(); ++index)
    {
        _bytes[index] = 0;
        const auto found = m_sockets.find(_sockets[index]);
        if (found != m_sockets.end())
        {
            for (const auto* context : found->second.m_sends)
                _bytes[index] += context->m_length;
        }
    }
}

NetworkStats IocpService::Stats() const
{
    std::lock_guard lock(m_mutex);
    uint64_t count = 0;
    uint64_t queuedSends = 0;
    uint64_t maxSocketQueuedSends = 0;
    uint64_t pendingBytes = 0, oldestWaitUs = 0;
    const auto now = JobMetrics::NowUs();
    for (const auto& [socket, state] : m_sockets)
    {
        if (state.m_socket != INVALID_SOCKET)
            ++count;

        size_t index = 0;
        for (auto* context : state.m_sends)
        {
            pendingBytes += context->m_length;
            if (index++ >= state.m_sendBatch.size() && context->m_sendEnqueuedUs)
                oldestWaitUs = (std::max)(oldestWaitUs, now - context->m_sendEnqueuedUs);
        }

        queuedSends += state.m_sends.size();
        maxSocketQueuedSends = (std::max)(maxSocketQueuedSends, static_cast<uint64_t>(state.m_sends.size()));
    }

    return {m_pending.load(), m_received.load(), m_sent.load(), m_errors.load(),  count,          queuedSends,          maxSocketQueuedSends, m_sendCalls, m_sendBatches,
            m_batchedFrames,  m_sendSubmissions, m_sendLocks,   m_coalescedSends, m_errorDetails, m_errorDetailOverflow, m_endedSendRejects, pendingBytes, oldestWaitUs};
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
