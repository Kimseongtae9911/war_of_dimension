#pragma once
#include <ServerCore/Session.h>

namespace wod_server
{
class Session : public wod::core::PooledSession<OverlapEx, Resource, LOBBY_PORT>
{
  public:
    using PooledSession::PooledSession;

    void Send(void* _packet)
    {
        std::lock_guard lock(m_generationMutex);
        PooledSession::Send(_packet);
    }

    void Recv()
    {
        std::lock_guard lock(m_generationMutex);
        PooledSession::Recv();
    }

    bool Decode(size_t _bytes, OverlapEx& _context, std::vector<wod::core::FrameDecoder::Frame>& _frames)
    {
        std::lock_guard lock(m_generationMutex);

        return PooledSession::Decode(_bytes, _context, _frames);
    }

    void Disconnect()
    {
        std::lock_guard lock(m_generationMutex);
        if (m_sock != INVALID_SOCKET)
            PooledSession::Disconnect();
    }

};

class TCPSocket : public wod::core::PooledListener<OverlapEx, Resource>
{
};
}
