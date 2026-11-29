#pragma once
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <mswsock.h>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <vector>

namespace wod::core
{
class SocketError : public std::runtime_error
{
  public:
    SocketError(const char *_operation, int _code);

    int Code() const
    {
        return m_code;
    }

  private:
    int m_code;
};

class WinsockRuntime
{
  public:
    WinsockRuntime();
    ~WinsockRuntime();
    WinsockRuntime(const WinsockRuntime&) = delete;
    WinsockRuntime& operator=(const WinsockRuntime&) = delete;
};

class SockAddr
{
  public:
    SockAddr();
    explicit SockAddr(unsigned short _port);
    SockAddr(unsigned int _addr, unsigned short _port);
    explicit SockAddr(const sockaddr& _addr);

    const sockaddr *Native() const
    {
        return reinterpret_cast<const sockaddr *>(&m_address);
    }

  private:
    sockaddr_in m_address{};
};
enum class IoOperation
{
    Receive,
    Send,
    Accept,
    Disconnect,
    AppEvent
};

enum class IoErrorOrigin : uint8_t
{
    Native,
    Submission,
    QueuedCancel,
    BatchFanout,
    LocalRule
};

class IoContext
{
  public:
    static constexpr size_t m_Capacity = 256;
    static constexpr size_t m_SendCapacity = 4096;

    struct NativeRecord
    {
        OVERLAPPED m_over{};
        IoContext *m_owner;
    };

    IoContext();
    virtual ~IoContext() = default;
    IoContext(const IoContext&) = delete;
    IoContext& operator=(const IoContext&) = delete;

    OVERLAPPED& GetOver()
    {
        return m_native.m_over;
    }

    WSABUF& GetWSA()
    {
        return m_buffer;
    }

    char *GetSendBuf()
    {
        return m_sendStorage.empty() ? m_bytes : m_sendStorage.data();
    }

    void ResetOver();
    void Reset();
    void CopyPacket(std::span<const char> _packet);
    void CopyPackets(std::span<const char> _packets);
    static IoContext *FromOver(OVERLAPPED *_over);
    IoOperation m_operation = IoOperation::Receive;
    SOCKET m_socket = INVALID_SOCKET;
    SOCKET m_listener = INVALID_SOCKET;
    ULONG_PTR m_key = 0;
    std::atomic_bool m_pending = false;
    size_t m_offset = 0;
    size_t m_length = 0;
    DWORD m_error = 0;
    IoErrorOrigin m_errorOrigin = IoErrorOrigin::Native;
    bool m_deferred = false;
    std::optional<uint64_t> m_latestKey;
    uint64_t m_sendEnqueuedUs = 0;

  private:
    NativeRecord m_native;
    WSABUF m_buffer{};
    char m_bytes[m_Capacity]{};
    std::vector<char> m_sendStorage;
};

// 서버별 OP_TYPE 값은 유지하고 공통 native 연산 매핑과 cookie를 공유한다.
template <class Operation> class TaggedIoContext final : public IoContext
{
  public:
    template <class Packet> void Intialize(Packet *_packet)
    {
        CopyPacket(std::span(reinterpret_cast<const char *>(_packet), _packet->size));
        SetOP(Operation::OP_SEND);
    }

    void Reset()
    {
        IoContext::Reset();
        m_op = Operation::OP_RECV;
        m_hasGeneration = false;
        m_dueEpochUs = 0;
        m_postedSteadyUs = 0;
        m_timerLatenessUs = 0;
    }

    Operation GetOP() const
    {
        return m_op;
    }

    void SetOP(Operation _op)
    {
        m_op = _op;
    }

    void SetTransportOperation(IoOperation _op)
    {
        switch (_op)
        {
        case IoOperation::Receive:
            m_op = Operation::OP_RECV;
            break;
        case IoOperation::Send:
            m_op = Operation::OP_SEND;
            break;
        case IoOperation::Accept:
            m_op = Operation::OP_ACCEPT;
            break;
        case IoOperation::Disconnect:
            m_op = Operation::OP_DISCONNECT;
            break;
        default:
            break;
        }
    }

    void SetSessionGeneration(uint64_t _generation)
    {
        m_generation = _generation;
        m_hasGeneration = true;
    }

    bool HasSessionGeneration() const
    {
        return m_hasGeneration;
    }

    uint64_t GetSessionGeneration() const
    {
        return m_generation;
    }

    int GetSocketID() const
    {
        return m_socketID;
    }

    int GetInfo() const
    {
        return m_info;
    }

    void SetSocketID(int _id)
    {
        m_socketID = _id;
    }

    void SetInfo(int _info)
    {
        m_info = _info;
    }

    // 측정용 예약 시각. wire에 포함되지 않으며 IOCP context 소유권으로 전달한다.
    int64_t m_dueEpochUs = 0;
    uint64_t m_postedSteadyUs = 0;
    uint64_t m_timerLatenessUs = 0;

  private:
    Operation m_op = Operation::OP_RECV;
    int m_socketID = -1;
    int m_info = 0;
    uint64_t m_generation = 0;
    bool m_hasGeneration = false;
};

// 다음 Poll 호출 또는 Completion 파괴까지 해당 연결의 callback 실행권을 보유한다.
struct Completion
{
    static constexpr size_t m_sendBatchCapacity = 64;
    IoContext *m_context = nullptr;
    ULONG_PTR m_key = 0;
    DWORD m_bytes = 0;
    DWORD m_error = 0;
    std::shared_ptr<std::recursive_mutex> m_dispatchMutex;
    std::unique_lock<std::recursive_mutex> m_dispatchLock;

    // 같은 소켓의 배치 구성원은 대표 context와 같은 완료 오류를 공유한다.
    std::span<IoContext* const> AdditionalSends() const
    {
        return {m_additionalSends.data(), m_additionalSendCount};
    }

    void Clear()
    {
        m_dispatchLock = {};
        m_dispatchMutex.reset();
        m_context = nullptr;
        m_key = m_bytes = m_error = 0;
        m_additionalSendCount = 0;
    }

  private:
    friend class IocpService;
    std::array<IoContext*, m_sendBatchCapacity - 1> m_additionalSends{};
    size_t m_additionalSendCount = 0;
};

struct IoErrorDetail
{
    DWORD m_code;
    IoOperation m_operation;
    IoErrorOrigin m_origin;
    int m_frameType;
    bool m_teardown, m_serviceStopping;
    uint64_t m_count, m_firstEpochMs, m_lastEpochMs;
};

struct NetworkStats
{
    uint64_t m_pending, m_received, m_sent, m_errors, m_sockets;
    uint64_t m_queuedSends = 0;
    uint64_t m_maxSocketQueuedSends = 0;
    uint64_t m_sendCalls = 0, m_sendBatches = 0, m_batchedFrames = 0;
    uint64_t m_sendSubmissions = 0, m_sendLocks = 0, m_coalescedSends = 0;
    std::vector<IoErrorDetail> m_errorDetails;
    uint64_t m_errorDetailOverflow = 0;
    uint64_t m_endedSendRejects = 0;
    uint64_t m_sendPendingBytes = 0, m_sendOldestWaitUs = 0;
    std::string ErrorDetailsJson() const;
};

class IocpService
{
  public:
    struct SendRequest
    {
        SOCKET m_socket;
        IoContext* m_context;
        std::optional<uint64_t> m_latestKey;
        bool m_submitted = false;
    };
    using SendCall = std::function<int(SOCKET, WSABUF *, OVERLAPPED *)>;
    explicit IocpService(SendCall _sendCall = {});
    ~IocpService();
    IocpService(const IocpService&) = delete;
    IocpService& operator=(const IocpService&) = delete;
    SOCKET CreateSocket();
    void Attach(SOCKET _socket, ULONG_PTR _key);
    void Connect(SOCKET _socket, const std::string& _ip, unsigned short _port);
    void Bind(SOCKET _socket, const SockAddr& _address);
    void Listen(SOCKET _socket, int _backlog);
    bool Receive(SOCKET _socket, IoContext& _context);
    bool Send(SOCKET _socket, IoContext& _context);
    // 패킷 순서와 context별 완료를 유지하며 여러 연결의 제출 잠금을 한 번만 획득한다.
    // latestKey는 일반 패킷 사이의 미제출 상태에만 적용한다. submitted=false인 context는 호출자가 반환한다.
    void SendMany(std::span<SendRequest> _requests);
    bool Accept(SOCKET _listener, SOCKET _socket, IoContext& _context);
    bool Disconnect(SOCKET _socket, IoContext& _context);
    bool Post(ULONG_PTR _key, IoContext& _context);
    void Close(SOCKET _socket);
    bool Poll(Completion& _completion);
    void RequestStop(size_t _workers);
    void Drain();
    void Finish();

    bool IsStopping() const
    {
        return m_stopping.load();
    }

    const HANDLE& Handle() const
    {
        return m_handle;
    }

    NetworkStats Stats() const;
    void PendingSendBytes(std::span<const SOCKET> _sockets, std::span<uint64_t> _bytes) const;

  private:
    enum class CompletionAction
    {
        Deliver,
        ContinuePolling
    };

    struct SocketState
    {
        SOCKET m_socket = INVALID_SOCKET;
        ULONG_PTR m_key = 0;
        size_t m_pending = 0;
        bool m_disconnecting = false;
        // DisconnectEx가 끝나도 핸들은 재사용을 위해 남는다. 재연결/수락 성공 전에는 I/O를 받지 않는다.
        bool m_connectionEnded = false;
        bool m_attached = false;
        std::shared_ptr<std::recursive_mutex> m_dispatch = std::make_shared<std::recursive_mutex>();
        IoContext *m_disconnected = nullptr;
        std::deque<IoContext *> m_sends;
        std::unordered_map<uint64_t, IoContext*> m_latestSends;
        std::vector<IoContext *> m_sendBatch;
        std::vector<char> m_sendBytes;
        size_t m_sendOffset = 0;
    };

    bool Begin(SOCKET _socket, IoContext& _context, IoOperation _op);
    bool QueueSend(SOCKET _socket, IoContext& _context, std::optional<uint64_t> _latestKey);
    void IssueSend(SocketState& _state, IoContext& _context);
    void Fail(IoContext& _context, DWORD _error);
    void Complete(IoContext& _context, DWORD _error);
    void RecordError(IoContext& _context, DWORD _error);
    std::shared_ptr<std::recursive_mutex> GetDispatchMutex(const IoContext& _context, ULONG_PTR _key);
    // 호출자는 연결 callback 잠금과 m_mutex를 이 순서로 보유한다.
    CompletionAction HandleCompletion(IoContext& _context, DWORD& _bytes, DWORD& _error, Completion& _completion);
    CompletionAction HandleSendCompletion(IoContext& _context, DWORD& _bytes, DWORD& _error, Completion& _completion);
    CompletionAction HandleDisconnectCompletion(IoContext& _context, DWORD _error);
    void HandleAcceptCompletion(const IoContext& _context, DWORD& _error);
    void Wake();
    SocketState& State(SOCKET _socket);
    HANDLE m_handle = nullptr;
    mutable std::recursive_mutex m_mutex;
    std::unordered_map<SOCKET, SocketState> m_sockets;
    std::unordered_map<ULONG_PTR, std::shared_ptr<std::recursive_mutex>> m_appDispatch;
    std::atomic_bool m_stopping = false;
    std::atomic_uint64_t m_pending = 0, m_received = 0, m_sent = 0, m_errors = 0;
    size_t m_workers = 1;
    SendCall m_sendCall;
    uint64_t m_sendCalls = 0, m_sendBatches = 0, m_batchedFrames = 0;
    uint64_t m_sendSubmissions = 0, m_sendLocks = 0, m_coalescedSends = 0;
    // 오류 경로만 집계하며 조합 수를64개로 제한한다. m_mutex가 보호한다.
    std::vector<IoErrorDetail> m_errorDetails;
    uint64_t m_errorDetailOverflow = 0;
    uint64_t m_endedSendRejects = 0;
};

// 프로세스 공용 Winsock과 IOCP의 수명을 관리한다.
class NetworkRuntime
{
  public:
    static void Start();
    static void Stop();
    static IocpService& Get();
};

// 수신된 영역만 분리하며 출력 프레임이 패킷 bytes를 소유한다.
class FrameDecoder
{
  public:
    using Frame = std::vector<char>;
    static bool Extract(char *_buffer, size_t _bytes, size_t& _remain, std::vector<Frame>& _frames);
};

class ProcessStopSignal
{
  public:
    ProcessStopSignal();
    ~ProcessStopSignal();
    void Wait(std::chrono::milliseconds _timeout = (std::chrono::milliseconds::max)());
    static bool Request(DWORD _pid);

  private:
    HANDLE m_event = nullptr;
};
}
