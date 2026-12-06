# 경기 입장 전 Redis 등록

[단일 HTML 구현·리뷰 보고서](../../development/REDIS_GAME_SESSION_DESIGN.html) · [통신 순서도](register.sequence.html) · [편집 원본](register.sequence.json)

- [매칭 서비스](../../../Server/Match_Server/MatchService.cpp)가 예약 전 참가자 네 명을 등록한다. 게임 ACK 사이에 확정 의도와 입장 가능 상태를 기록한다.
- [Redis I/O와 원장](../../../Server/Match_Server/RedisMatchStore.cpp)이 게임·피어 처리 스레드 밖에서 명령을 수행한다. 완료 확인이 늦어지면 다음 인계 단계가 대기한다.
- 매칭 서버가 재시작하면 기존 [게임 서버](../../../Server/Game_Server/CNetworkMgr.cpp)의 명단으로 기록과 티켓을 대조한다. 전투 복구와 운영 Redis는 후속이다.
- 보고서의 기록 순서와 모바일 단계 목록은 JSON의 10개 메시지와 대응한다.

## 재생성

저장소 루트에서 프로젝트의 Archify 2.16을 사용한다.

```powershell
$spec = 'docs/diagrams/redis-game-session/register.sequence.json'
$page = 'docs/diagrams/redis-game-session/register.sequence.html'
node .agents/skills/archify/bin/archify.mjs validate sequence $spec --quality showcase --json
node .agents/skills/archify/bin/archify.mjs deliver sequence $spec $page --quality showcase --json
node .agents/skills/archify/bin/archify.mjs visual-check $page --json
```

## 검증

- Showcase 9/9, 구성 오류·경고 0건. 첫 메시지의 세로 위치를 스키마 범위로 한 번 조정했다.
- 1440×900·1600×1000·1920×1080·2048×1320에서 화면 넘침이 없었다. 가장 작은 크기와 큰 크기의 밝은·어두운 테마 캡처에서 순서와 화살표를 점검했다. 고정 Viewer UI는 영어다.
- JSON SHA-256 `53614d83ba982ad894db289cbd52e54674006778034c68f51f0a67cde36c2bad`
- HTML SHA-256 `94f7b5dbccf96723720c5abbe8e55916b9f89cd72e71c9d69650b687bd249970`
