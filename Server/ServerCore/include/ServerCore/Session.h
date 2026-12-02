#pragma once
#include <ServerCore/Net.h>

namespace wod::core
{
template <class Context> class BasicSession
{
  public:
    using ContextType = Context;
    using Acquire = std::function<Context *()>;
    using Return = std::function<void(Context *)>;

    BasicSession(IocpService& _service, Acquire _acquire, Return _release, bool _socket = false) : m_service(_service), m_acquire(std::move(_acquire)), m_release(std::move(_release))
    {
        if (_socket)
            m_sock = m_service.CreateSocket();
    }

    virtual ~BasicSession() = default;

    struct SendFrame
    {
        BasicSession* m_session;
        std::span<const char> m_bytes;
        std::optional<uint64_t> m_latestKey = std::nullopt;
        bool m_packetBlock = false;
    };

    // frame은 호출 중에만 읽고 pooled context에 복사한다. 이후 수명은 기존 IOCP 완료가 소유한다.
    static void SendMany(std::span<const SendFrame> _frames)
    {
        struct Prepared
        {
            BasicSession* m_session;
            Context* m_context;
        };

        std::vector<Prepared> prepared;
        std::vector<IocpService::SendRequest> requests;
        prepared.reserve(_frames.size());
        requests.reserve(_frames.size());
        IocpService* service = nullptr;
        const auto release = [&] {
            for (size_t index = 0; index < prepared.size(); ++index)
            {
                // 완료 worker가 이미 pending을 내렸어도 제출된 context를 여기서 반환하지 않는다.
                if (index < requests.size() && requests[index].m_submitted)
                    continue;

                const auto& entry = prepared[index];
                if (!entry.m_context->m_pending.load())
                    entry.m_session->m_release(entry.m_context);
            }
        };
        try
        {
            for (const auto& frame : _frames)
            {
                auto* session = frame.m_session;
                if (!session || session->m_sock == INVALID_SOCKET)
                    continue;

                if (service && service != &session->m_service)
                    throw std::invalid_argument("send group uses different IOCP services");

                service = &session->m_service;
                auto* context = session->m_acquire();
                prepared.push_back({session, context});
                if (frame.m_packetBlock)
                {
                    if (frame.m_latestKey)
                        throw std::invalid_argument("packed frames cannot use entity coalescing");

                    context->CopyPackets(frame.m_bytes);
                }
                else
                {
                    context->CopyPacket(frame.m_bytes);
                }
                context->SetTransportOperation(IoOperation::Send);
                requests.push_back({session->m_sock, context, frame.m_latestKey});
            }

            if (service)
                service->SendMany(requests);
        }
        catch (...)
        {
            release();
            throw;
        }
        release();
    }

    void Send(void *_packet)
    {
        if (!_packet || m_sock == INVALID_SOCKET)
            return;

        auto *over = m_acquire();
        try
        {
            const auto size = *static_cast<unsigned char *>(_packet);
            over->CopyPacket(std::span(static_cast<const char *>(_packet), size));
            over->SetTransportOperation(IoOperation::Send);
            if (!m_service.Send(m_sock, *over))
                m_release(over);
        }
        catch (...)
        {
            m_release(over);
            throw;
        }
    }

    void Recv()
    {
        if (m_service.IsStopping() || m_sock == INVALID_SOCKET)
            return;

        if (m_remainData < 0 || m_remainData >= static_cast<int>(IoContext::m_Capacity))
            throw std::logic_error("receive capacity");

        m_over.ResetOver();
        m_over.SetTransportOperation(IoOperation::Receive);
        m_over.GetWSA().len = static_cast<ULONG>(IoContext::m_Capacity - m_remainData);
        m_over.GetWSA().buf = m_over.GetSendBuf() + m_remainData;
        m_service.Receive(m_sock, m_over);
    }

    bool Decode(size_t _bytes, Context& _over, std::vector<FrameDecoder::Frame>& _frames)
    {
        size_t remain = static_cast<size_t>(m_remainData);
        bool ok = FrameDecoder::Extract(_over.GetSendBuf(), _bytes, remain, _frames);
        m_remainData = static_cast<int>(remain);

        return ok;
    }

    void Connect(const std::string& _ip, unsigned short _port)
    {
        m_service.Connect(m_sock, _ip, _port);
    }

    void Disconnect()
    {
        Invalidate();
        auto *over = m_acquire();
        bool submitted;
        try
        {
            over->SetTransportOperation(IoOperation::Disconnect);
            submitted = m_service.Disconnect(m_sock, *over);
        }
        catch (...)
        {
            m_release(over);
            throw;
        }
        if (!submitted)
            m_release(over);
    }

    void SetSocket(SOCKET _socket)
    {
        std::lock_guard lock(m_generationMutex);
        m_sock = _socket;
        m_remainData = 0;
        m_generation = ++m_nextGeneration;
    }

    void Invalidate()
    {
        std::lock_guard lock(m_generationMutex);
        m_generation = ++m_nextGeneration;
        m_remainData = 0;
    }

    template <class Func> void WithGeneration(uint64_t _generation, Func&& _callback)
    {
        std::lock_guard lock(m_generationMutex);
        if (_generation == m_generation.load())
            std::invoke(std::forward<Func>(_callback));
    }

    uint64_t Generation() const
    {
        return m_generation.load();
    }

    const SOCKET& GetSocket() const
    {
        return m_sock;
    }

    Context& GetOverEx()
    {
        return m_over;
    }

    int GetRemainData() const
    {
        return m_remainData;
    }

    void SetRemainData(int _bytes)
    {
        m_remainData = _bytes;
    }

  protected:
    IocpService& m_service;
    Acquire m_acquire;
    Return m_release;
    Context m_over;
    SOCKET m_sock = INVALID_SOCKET;
    int m_remainData = 0;
    std::atomic_uint64_t m_generation = 0;
    std::recursive_mutex m_generationMutex;

  private:
    inline static std::atomic_uint64_t m_nextGeneration = 0;
};

template <class Context> class BasicListener : public BasicSession<Context>
{
  public:
    using Base = BasicSession<Context>;

    BasicListener(IocpService& _service, typename Base::Acquire _acquire, typename Base::Return _release) : Base(_service, std::move(_acquire), std::move(_release), true)
    {
        _service.Attach(this->m_sock, 9999);
        this->m_over.SetTransportOperation(IoOperation::Accept);
    }

    void Accept(SOCKET _socket)
    {
        m_clsock = _socket;
        this->m_over.Reset();
        this->m_over.SetTransportOperation(IoOperation::Accept);
        // Context::Reset은 서버별 accept cookie를 보존한다.
        this->m_service.Accept(this->m_sock, _socket, this->m_over);
    }

    template <class Session> void Accept(const std::shared_ptr<Session>& _session)
    {
        this->m_over.SetSocketID(_session->GetSocketID());
        Accept(_session->GetSocket());
    }

    int Bind(const SockAddr& _address)
    {
        this->m_service.Bind(this->m_sock, _address);

        return 0;
    }

    int Listen(int _backlog = SOMAXCONN)
    {
        this->m_service.Listen(this->m_sock, _backlog);

        return 0;
    }

    const HANDLE& GetHandle() const
    {
        return this->m_service.Handle();
    }

    const SOCKET& GetClientSocket() const
    {
        return m_clsock;
    }

    void SetClientSocket(SOCKET _socket)
    {
        m_clsock = _socket;
    }

  private:
    SOCKET m_clsock = INVALID_SOCKET;
};

// Pool 정책만 서버에서 주입한다. 콜백과 세션 메타데이터 구현은 공유한다.
template <class Context, class Pool, unsigned short Port> class PooledSession : public BasicSession<Context>
{
  public:
    explicit PooledSession(bool _socket = false)
        : BasicSession<Context>(
              NetworkRuntime::Get(),
              [] {
                  return Pool::GetOverObjectFromPool();
              },
              [](Context *_value) {
                  Pool::m_overExPool.push(_value);
              },
              _socket)
    {
    }

    using BasicSession<Context>::Connect;

    void Connect(const std::string& _ip)
    {
        BasicSession<Context>::Connect(_ip, Port);
    }

    int GetSocketID() const
    {
        return m_socketID;
    }

    void SetSocketID(int _id)
    {
        m_socketID = _id;
    }

    std::chrono::system_clock::time_point m_entryTime = std::chrono::system_clock::now();

  private:
    int m_socketID = -1;
};

template <class Context, class Pool> class PooledListener : public BasicListener<Context>
{
  public:
    PooledListener()
        : BasicListener<Context>(
              NetworkRuntime::Get(),
              [] {
                  return Pool::GetOverObjectFromPool();
              },
              [](Context *_value) {
                  Pool::m_overExPool.push(_value);
              })
    {
    }
};
}
