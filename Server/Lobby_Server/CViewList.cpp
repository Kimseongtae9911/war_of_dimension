#include "pch.h"
#include "CViewList.h"
#include "CUserMgr.h"
#include <cassert>

namespace wod_server
{
CViewList::CViewList(CClient* _client)
{
    m_myClient = _client;
}

void CViewList::UpdatePair(CClient* _other, bool _otherDirty)
{
    AssertOwner();
    auto* otherView = _other->GetViewList();
    otherView->AssertOwner();
    assert(_other != m_myClient && _other->GetChannel() == m_myClient->GetChannel());
    const auto eligible = [](const CClient* _client) {
        return !_client->IsDisconnected() && (_client->GetState() == CL_STATE::ST_LOBBY || _client->GetState() == CL_STATE::ST_MATCHING);
    };
    const int socket = m_myClient->GetSocketID();
    const int otherSocket = _other->GetSocketID();
    const bool visible = eligible(m_myClient) && eligible(_other) && m_myClient->GetTransform()->CheckDistance(_other->GetTransform()->GetPos());
    if (visible)
    {
        if (!otherView->CheckViewList(socket))
            otherView->AddToView(m_myClient);

        if (!CheckViewList(otherSocket))
        {
            AddToView(_other);
            // dirty 유저 좌표는 배치의 publish 단계에서 보낸다. 정지한 이웃은 여기서 초기화한다.
            if (!_otherDirty)
                m_myClient->GetPacketSender()->SendMovePacket(_other->GetID(), _other->GetTransform()->GetPos(), _other->GetTransform()->GetDir());
        }
    }
    else
    {
        if (CheckViewList(otherSocket))
            DeleteFromView(_other->GetID(), otherSocket, m_myClient->GetPacketSender());

        if (otherView->CheckViewList(socket))
            otherView->DeleteFromView(m_myClient->GetID(), socket, _other->GetPacketSender());
    }
}

void CViewList::SendMovement(CPacketSender::MovementBatch& _batch)
{
    AssertOwner();
    const auto time = std::chrono::high_resolution_clock::now().time_since_epoch().count();
    const auto id = m_myClient->GetID();
    const auto& position = m_myClient->GetTransform()->GetPos();
    const auto direction = m_myClient->GetTransform()->GetDir();
    m_myClient->GetPacketSender()->AppendMovement(_batch, id % LOBBY_CHANNEL_CAPACITY, id, position, direction, time);
    for (const auto& [socket, observer] : m_viewList)
    {
        if (!observer->IsDisconnected())
            observer->GetPacketSender()->AppendMovement(_batch, observer->GetID() % LOBBY_CHANNEL_CAPACITY, id, position, direction, time);
    }
}

void CViewList::ClearViewList()
{
    AssertOwner();
    m_viewList.clear();
}

void CViewList::AddToView(CClient* _other)
{
    AssertOwner();
    m_myClient->GetPacketSender()->SendAddPlayerPacket(_other->GetID(), _other->GetSocketID(), _other->GetTransform()->GetLook(), _other->GetTransform()->GetRight(), _other->GetModelCustomize());
    // CClient는 서버 수명 동안 유지된다. 채널 이탈/소켓 재사용 전에 양쪽 시야에서 제거한다.
    m_viewList.emplace(_other->GetSocketID(), _other);
}

uint64_t CViewList::RemoveOutsideCells(const VisibilityCells& _cells)
{
    AssertOwner();
    uint64_t removed = 0;
    const int slot = m_myClient->GetID() % LOBBY_CHANNEL_CAPACITY;
    for (auto it = m_viewList.begin(); it != m_viewList.end();)
    {
        auto* other = (it++)->second;
        const int otherSlot = other->GetID() % LOBBY_CHANNEL_CAPACITY;
        if (!_cells.AreNeighbors(slot, otherSlot))
        {
            // 다음 iterator를 먼저 저장한다. UpdatePair는 현재 쌍만 양쪽 목록에서 지운다.
            UpdatePair(other, _cells.IsDirty(otherSlot));
            ++removed;
        }
    }

    return removed;
}

void CViewList::AssertOwner() const
{
    assert(m_myClient && GLobbyDispatcher->CanAccessChannel(m_myClient->GetChannel()));
}

bool CViewList::CheckViewList(int _id) const
{
    AssertOwner();

    return m_viewList.contains(_id);
}

void CViewList::DeleteFromView(int _id, int _socketNum, CPacketSender* _sendTarget)
{
    AssertOwner();
    _sendTarget->SendRemovePlayerPacket(_id, _socketNum);
    m_viewList.erase(_socketNum);
}

const std::unordered_map<int, CClient*>& CViewList::GetView() const
{
    AssertOwner();

    return m_viewList;
}

}
