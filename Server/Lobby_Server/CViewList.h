#pragma once
#include "CPacketSender.h"

namespace wod_server
{
class CClient;
class CPacketSender;
class VisibilityCells;

// 모든 메서드는 해당 채널 callback 또는 전역 배타 구간에서만 호출한다.
// reporter/IOCP/timer는 이 집합을 직접 읽거나 변경하지 않는다.
class CViewList
{
  public:
    explicit CViewList(CClient* _client);
    CViewList(const CViewList&) = delete;
    CViewList& operator=(const CViewList&) = delete;

    void UpdatePair(CClient* _other, bool _otherDirty);
    void SendMovement(CPacketSender::MovementBatch& _batch);
    uint64_t RemoveOutsideCells(const VisibilityCells& _cells);
    void ClearViewList();
    void AddToView(CClient* _other);
    void DeleteFromView(int _id, int _socketNum, CPacketSender* _sendTarget);
    // 소속 채널 callback 또는 전역 배타 구간에서만 빌린다.
    // 참조를 저장/비동기 전달하거나 순회 중 이 목록을 수정하지 않는다.
    const std::unordered_map<int, CClient*>& GetView() const;

  private:
    void AssertOwner() const;
    bool CheckViewList(int _id) const;

  private:
    // 같은 채널은 직렬 실행되고 소속 변경/종료는 전역 배타 실행된다.
    std::unordered_map<int, CClient*> m_viewList;
    CClient* m_myClient;
};
}
