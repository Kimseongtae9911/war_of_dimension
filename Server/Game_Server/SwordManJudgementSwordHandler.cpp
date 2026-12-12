#include "pch.h"
#include "SwordManJudgementSwordHandler.h"
#include "CNetworkMgr.h"
#include "GameUtil.h"

namespace wod_server {
    SwordManJudgementSwordHandler::SwordManJudgementSwordHandler(std::shared_ptr<CClient> _client) : CSkillHandler(_client)
    {
        m_type = EPlayerSkill::SwordManJudgementSword;
        SetSkillInfo();
    }

    CSkillHandler* SwordManJudgementSwordHandler::CreateHandler(std::shared_ptr<CClient> _client)
    {
        return new SwordManJudgementSwordHandler(_client);
    }

    void SwordManJudgementSwordHandler::Handle()
    {
		network::GetInstance()->RegisterSkillEvent(m_client->GetMatchNum(), SKILL_EVENT(m_client->GetID(), SkillUseTime(), m_type, m_client->GetPos(), SkillDamage(), 0, {}));
    }

}