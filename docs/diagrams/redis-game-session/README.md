# 경기 입장 전 Redis 등록

[단일 HTML 구현·리뷰 보고서](../../development/REDIS_GAME_SESSION_DESIGN.html) · [통신 순서도](register.sequence.html) · [편집 원본](register.sequence.json)

- [매칭 서비스](../../../Server/Match_Server/MatchService.cpp)가 예약 전 참가자 네 명을 등록한다. 게임 ACK 사이에 확정 의도와 입장 가능 상태를 기록한다.
- [Redis I/O와 원장](../../../Server/Match_Server/RedisMatchStore.cpp)이 게임·피어 처리 스레드 밖에서 명령을 수행한다. 완료 확인이 늦어지면 다음 인계 단계가 대기한다.
- 매칭 서버가 재시작하면 기존 [게임 서버](../../../Server/Game_Server/CNetworkMgr.cpp)의 명단으로 기록과 티켓을 대조한다. 전투 복구와 운영 Redis는 후속이다.
- 일시 오류(예시 `LOADING`)는 연결을 닫고 기존 재시도 경로에서 처리한다. 처리 결과가 불명확해도 같은 경기 ID와 단계로 재시도한다. 알 수 없는 Redis 오류와 손상된 원장은 배정을 중단한다.
- 계정 수만 같아도 소유자가 바뀔 수 있다. 복구 중 Lua가 같은 원장 스냅샷에서 네 이름을 소문자 키로 변환하고 각각의 경기 ID를 확인한다. 경기당 조회 4회가 추가되며 별도 네트워크 요청은 없다.
- [통합 테스트](../../../scripts/Test-RedisMatch.py)는 Redis 7.4 앞에서 조회·등록·확정·입장·종료에 각각 한 번씩 `LOADING` 응답을 주입한다. 경기·계정 개수를 유지하고 한 계정의 경기 ID만 바꿔 재시작 거부도 확인한다.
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
- JSON SHA-256 `874ec2cb1909550f7437edd7f8e303729f168598212340452b35163852ea4875`
- HTML SHA-256 `bf8366e01e32f8358a48311893748415d67598eec0a6566a47ec8e978866d5eb`
