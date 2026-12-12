#include "pch.h"
#include "FighterDodgeHandler.h"
#include "CNetworkMgr.h"

namespace wod_server {

    FighterDodgeHandler::FighterDodgeHandler(std::shared_ptr<CClient> _client) : CSkillHandler(_client)
    {
        m_type = EPlayerSkill::FighterDodge;
    }

    CSkillHandler* FighterDodgeHandler::CreateHandler(std::shared_ptr<CClient> _client)
    {
        return new FighterDodgeHandler(_client);
    }

    void FighterDodgeHandler::Handle()
    {
        network::GetInstance()->RegisterSkillEvent(m_client->GetMatchNum(), { m_client->GetID(), SkillUseTime(), m_type, m_client->GetLook(), 0, 0, TimeUtil::CurTime() });
    }

}