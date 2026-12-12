# 매칭 신청·취소 확인

[통신 순서도](queue.sequence.html) · [Archify JSON](queue.sequence.json)

## 독립 매칭 서버

[구현과 검증](../../development/MATCH_SERVER_DESIGN.html#validation) · [로비 두 곳의 통신 순서도](match-service.sequence.html) · [Archify 원본](match-service.sequence.json)

- 각 로비가 로그인 세션과 신청 ID를 연결하고, 매칭 서버가 계정별 중복 신청을 검사해 역할별 대기열에서 네 명을 선발한다. [대기열](../../../Server/Match_Server/MatchQueue.h)
- 게임 서버가 같은 경기 ID로 명단 등록과 배정 확정을 확인한 뒤 매칭 서버가 소속 로비마다 입장권을 전달한다. 재연결 시 확정 기록으로 같은 안내를 재전송한다. [매칭 서비스](../../../Server/Match_Server/MatchService.cpp)
- 게임은 네 자리의 복귀 주소를 각각 보관한다. 첫 영웅의 로비 한 곳이 보상을 정산하고 매칭 서버는 종료 통지에 ACK한 뒤 계정 점유를 해제한다. [게임 예약](../../../Server/Game_Server/CObjectMgr.cpp)
- 로비 A·B가 2명씩 맡는 실제 프로세스 회귀는 [Test-CrossLobbyMatch.py](../../../scripts/Test-CrossLobbyMatch.py)로 실행한다. 아래 단일 로비 자료는 분리 전 구현과 격리 프로필의 기록이다.

### 입장 안내가 만료된 경우

- 게임의 종료가 확정되면 [매칭 서버](../../../Server/Match_Server/MatchService.cpp)는 입장 안내 확인이 없는 자리의 로비에 해당 신청 ID·수정 번호로 대기 해제를 보낸다. 송신 큐에 넣지 못하면 기존 정리 작업에서 재시도한다.
- [로비](../../../Server/Lobby_Server/CMatchMgr.cpp)는 이미 안내한 자리와 오래된 응답을 무시한다. 아직 대기 중인 클라이언트에는 `SC_MATCH_QUEUE(waiting=0)`을 보낸다. 취소가 엇갈리면 같은 해제 응답을 중복 전송하지 않는다.
- [클라이언트](../../../Client/WarOfDimension/NetworkManager.cpp)는 대기 중에도 해제를 받아 재신청할 수 있다. 패킷 크기와 값은 유지하지만 기존 클라이언트에는 이 상태 처리가 없어 함께 업데이트해야 한다.
- 로비 두 곳의 회귀 시험에서 네 명 모두의 안내를 차단하고 경기 종료 후 각자 첫 신청으로 다시 대기하는지 확인한다.

Archify 2.16의 아래 명령에서 이름을 `match-service.sequence`로 바꿔 재생성한다. 저장소의 LF 기준 JSON SHA-256은 `9c80db4d95e4d61c307ce4ca6cf00346206341d0b0865189fc0251370790460f`, HTML은 `e9779216b33b3802850e5130dd98ffbd6790effd53a8b6ccf41725250d74c539`이다. Showcase 검사 9/9와 데스크톱 크기 4종의 자동 레이아웃 검사를 통과했다.

## 사용자 동작

역할을 고르고 매칭 버튼을 누르면 신청 확인을 기다린다. 로비가 대기 상태를 확인하면 같은 버튼으로 취소할 수 있다. 취소 확인을 받은 뒤 역할 선택과 재신청이 가능하다. 응답을 기다리는 동안에는 신청·취소가 중복 전송되지 않는다. 먼저 매치가 확정되면 서버가 보낸 `SC_MATCH_PLAYER`에 따라 게임 서버로 이동한다. [로비 UI](../../../Client/WarOfDimension/UILayer.cpp#L98) · [클라이언트 상태 처리](../../../Client/WarOfDimension/NetworkManager.cpp#L909)

## 여러 세션이 동시에 요청하는 경우

[대기열 예시와 경합 비교](queue-contention.html)에서 영웅 네 명과 보스 한 명의 요청을 단계별로 볼 수 있다. [서버 처리 흐름도](dispatch.workflow.html) · [흐름도 JSON](dispatch.workflow.json)

4채널×100명에서 연결 수를 고정하고 매칭 대기열 16명과 400명의 신청·취소를 비교했다. [변경 전후 실측 보고서](../../development/MATCHMAKING_QUEUE_PERFORMANCE.html)

단일 스레드에서 `CMatchMgr` 함수만 직접 호출했다. 400명 대기에서는 취소와 재신청 비용이 모두 감소했고, 16명 대기에서는 기존 `vector`가 더 빨랐다. 각 값은 7회 실행에서 얻은 건당 평균의 중앙값이다. [큐 단독 측정과 소스 해시](../../development/evidence/matchmaking-index-20261129/queue-only.json)

세션 작업 큐는 한 클라이언트의 입력 순서를 지킨다. 매칭 작업은 채널 공용인 영웅·보스 대기열을 전역 배타 구간에서 갱신한다. 취소와 선발 중 먼저 실행된 작업이 결과를 결정하며, 배타 구간이 실행되는 동안 채널 작업은 기다린다. [세션 FIFO 등록](../../../Server/Lobby_Server/LobbyDispatcher.h#L89) · [전역 실행](../../../Server/Lobby_Server/LobbyDispatcher.h#L235)

역할마다 `std::list`로 FIFO를 유지하고, `unordered_map`에 소켓 ID별 역할과 목록 반복자를 저장한다. 기존 벡터의 전체 탐색과 뒤 항목 이동을 줄이기 위해 취소는 인덱스에서 찾은 노드만 지운다. 중복 신청은 평균 `O(1)` 조회로 확인하고 역할 변경은 `splice`로 기존 노드를 해당 목록의 끝으로 옮긴다. 새 참가자 등록에는 목록과 인덱스의 노드 할당이 필요하다. [취소와 등록](../../../Server/Lobby_Server/CMatchMgr.cpp#L26)

영웅 3명과 보스 1명의 수가 채워지면 각 목록의 앞쪽에서 후보를 확인한다. 연결이 끊겼거나 상태·세대가 바뀐 항목은 발견 즉시 두 자료구조에서 제거한다. 유효한 네 자리를 모두 찾으면 해당 참가자를 한 번에 빼고, 인원이 모자라면 확인을 마친 유효한 참가자의 순번도 유지한다. [후보 검사와 선발](../../../Server/Lobby_Server/CMatchMgr.cpp#L66)

흐름도는 Archify 2.16의 `validate workflow`, `deliver workflow`, `visual-check`로 생성했다. 아래 재생성 명령에서 유형을 `workflow`, 경로를 `docs/diagrams/matchmaking-queue/dispatch.workflow`로 바꿔 실행한다. Showcase 9/9, 오류·경고 0건. 데스크톱 4개 크기에서 넘침이 없었고, 1440×900 및 2048×1320의 밝고 어두운 테마 화면을 직접 확인했다. `visual_review: passed`, `correction_rounds: 0`.

| 흐름도 산출물 | SHA-256 |
|---|---|
| JSON | `576d94ffb98902d613fca6ad02ea91fb8c946689c2c8c1aa29d0d1b116ab1773` |
| HTML | `0d32ceffc8fe28f54c7a021bbf35f025b183edaf37a8be861f2304bf9feff459` |

HTML 예시에서는 Chrome 화면 크기 4종으로 단계 8개, 경합 결과 2개, 이전·다음 버튼, 목차와 링크 12개를 검사했다. 설명의 동작 근거에는 아래 실행 검증 기록을 사용했다.

## 대기열과 통신 계약

| 상황 | 구현과 이유 |
|---|---|
| 신청 또는 취소 응답 대기 | 클라이언트 UI와 네트워크 수신 스레드가 원자적으로 같은 상태를 갱신한다. 한 번에 대기 상태 변경 요청 하나만 보내므로, 이전 응답이 다음 요청의 결과로 표시되는 일이 없다. |
| 순번과 역할 변경 | 역할별 대기열의 서버 처리 순서를 사용한다. 같은 세션이 같은 역할로 다시 신청하면 원래 순번을 유지한다. 취소 후 재신청하거나 역할을 변경하면 해당 대기열 뒤에 들어간다. 세션 세대가 다른 항목은 선발 대상에서 빠진다. |
| 취소와 매치 확정의 경합 | 기존 로비 전역 작업 큐에서 취소와 선발을 처리한다. 취소가 먼저 처리되면 참가자를 제거한 후 `waiting=0`을 보낸다. 먼저 선발되면 상태가 `ST_INGAME`으로 바뀌고, 이후 취소는 그 매치를 되돌리지 않는다. |
| 일반 매치 인계 | 매치 번호와 4명의 명단을 한 송신 블록으로 게임 서버에 발행한 뒤 클라이언트에 전환을 알린다. 기존 개별 패킷 형식과 게임 서버의 프레임 분할 처리를 유지한다. |
| 테스트용 서버 전환 | 로비는 전환 응답을 큐에 넣고 클라이언트가 받은 뒤 연결을 끊도록 한다. 응답 직후 서버가 소켓을 닫으면 완료 전 송신이 취소될 수 있다. 영웅·보스 슬롯은 각 테스트 요청에서 정한다. |

[대기열 등록·취소 코드](../../../Server/Lobby_Server/CMatchMgr.cpp#L26) · [서버의 신청·취소 처리](../../../Server/Lobby_Server/CPacketMgr.cpp#L217) · [테스트 전환 처리](../../../Server/Lobby_Server/CPacketMgr.cpp#L758)

| 패킷 | 방향 | 크기 | 필드 |
|---|---|---|---|
| `CS_MATCH_QUEUE` (`43`) | 클라이언트 → 로비 | 4바이트 | `match` 1 신청·0 취소, `character` 0 영웅·1 보스 |
| `SC_MATCH_QUEUE` (`61`) | 로비 → 클라이언트 | 3바이트 | `waiting` 1 대기 중·0 취소 확인 |
| `SC_MATCH_PLAYER` (`5`) | 로비 → 클라이언트 | 30바이트 | 기존 매치 확정 응답. 참가자 슬롯과 게임 서버 주소를 전달한다. |

구형 클라이언트는 기존 `CS_MATCH`와 `SC_MATCH_PLAYER`로 계속 매칭할 수 있다. 새 확인 응답은 `CS_MATCH_QUEUE` 요청을 한 연결로 보낸다. 새 클라이언트의 신청·취소 UI에는 새 로비 서버가 필요하다. 네트워크는 요청마다 최대 3바이트의 대기 상태 응답을 하나 추가한다. 먼저 매치가 확정되면 기존 확정 패킷을 전송한다. [와이어 구조](../../../Shared/Protocol/protocol.h#L311) · [수신 필드 검사](../../../Shared/Protocol/Validation.h#L52)

## 재생성

Archify 2.16. 도면 내용은 한국어이며 고정 뷰어의 메뉴와 HTML 언어 설정은 영어다.

```powershell
$archify = '.agents/skills/archify/bin/archify.mjs'
$diagram = 'docs/diagrams/matchmaking-queue/queue.sequence'
node $archify validate sequence "$diagram.json" --quality showcase --json
node $archify deliver sequence "$diagram.json" "$diagram.html" --quality showcase --json
node $archify visual-check "$diagram.html" --json
```

Showcase 검사 9/9 통과. 구성 오류·경고 0건. 데스크톱 1440×900, 1600×1000, 1920×1080, 2048×1320에서 넘침 없이 표시됐다. 1440×900 및 2048×1320의 밝은·어두운 테마를 직접 확인했다.

| 산출물 | SHA-256 |
|---|---|
| JSON | `7c8bd7881b4091b2fc0fc7b54ddc114a1bc2b295a6e21db75497c4dd13ba5cb4` |
| HTML | `8dab530ba8a4299e9959f1f2cbda491e13224275304be62ddb572530083b29b9` |

## 실행 검증

- 대기열 인덱스 적용 후 Release x64 로비 빌드, ServerCore 231,787건, Protocol ABI 112종·상수 108개, 교차 채널 회귀 13개, 서버 통합 7개를 통과했다. 역할을 영웅에서 보스로 바꾼 뒤 영웅으로 복귀하면 새 순번을 얻고, 취소 패킷의 역할 값이 현재 역할과 달라도 인덱스로 해당 노드를 제거하는 경로를 검사했다.
- 별도 LOCAL_TEST에서 4채널×100명의 영웅 대기를 채웠다. 참여자 16명이 각 64회 취소·재신청한 응답 2,048개를 세션별로 순서대로 받았다. 마지막 대기자가 보스로 역할을 바꿨을 때 최초 영웅 3명과 보스가 슬롯 0~3으로 배정됐다. 이 실행은 처리 순서를 확인하는 부하 회귀다. 두 서버 모두 종료 시 pending·socket·lease가 0이었다.
- Release x64 전체 빌드와 후속 LobbyServer 빌드를 통과했다. ServerCore 검사는 231,787건, Protocol ABI는 112종과 상수 108개를 확인했다. 기존 패킷 110종과 상수 106개의 값은 기준 파일과 일치했다.
- LOCAL_TEST, DB 미사용, loopback에서 신청→취소 32회와 마지막 분할 재신청의 응답 65개를 모두 순서대로 받았다. 교차 채널에서 이전 클라이언트 방식과 새 방식을 섞었으며, 중복 신청·재신청 순서, 취소 우선·매치 확정 우선, 연결 종료 후 정리, 잘못된 요청 3종 거부를 검사했다.
- 테스트용 서버 전환 응답 누락을 기준 바이너리에서 4회 중 1회 재현했다. 수정 후 영웅·보스 요청을 교대한 네 번의 실행에서 네트워크 회귀 12개씩 모두 통과했다.
- 일반 4인 매칭에서는 중간 빌드의 구형 요청 경로에서 게임 서버 로그인 응답 전에 연결이 닫히는 경우가 있었다. 명단 4건을 하나의 송신 블록으로 앞서 발행하게 바꿨다. 서버 간 등록 완료 응답은 후속 작업 범위다.
- 명단 묶음 송신을 적용한 뒤 신규 대기 확인 경로의 4인 매치와 구형 요청 경로의 4인 매치에서 모두 게임 서버 로그인, 역할·스킬 응답, 준비·로딩, 초기 NPC 수신을 확인했다. 네트워크·초기화 실패를 포함한 Release 통합 7개 사례에서 서버 종료 자원이 남지 않았다.
- 실제 게임 창의 버튼 조작과 운영 DB는 이번 검사 범위 밖이다.
