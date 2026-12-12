# 서버 간 연결 공통화 설계

## 게임 서버 크래시 후 경기 재접속 제안

[구현 전 설계안](../../development/GAME_CRASH_RECOVERY_DESIGN.html) · [복원과 재입장 순서도](game-crash.sequence.html) · [JSON 원본](game-crash.sequence.json)

원래 로비가 살아 있는 경우의 복구 기준

- **인계** · 로비는 인계 기록을 지우기 전 `Roster.id`와 계정별 자리를 등록한다. 클라이언트는 게임 접속 전에 원래 로비 주소와 경기 ID를 보관한다. [로비 인계](../../../Server/Lobby_Server/CMatchMgr.cpp) · [소켓 전환](../../../Client/WarOfDimension/NetworkManager.cpp)
- **사본** · 완료된 틱에서 불변 사본을 만들고 잠금을 푼 뒤 조각 단위로 보낸다. 로비는 길이·버전·순번·해시가 유효한 완전본만 채택한다. [전투 상태](../../../Server/Game_Server/CGameMgr.h) · [예약 이벤트](../../../Server/Game_Server/CNetworkMgr.cpp)
- **전송 예산** · 피어 프레임 상한은 16KiB, 업무 송신 한도는 256프레임·256KiB다. 플레이어 패킷은 1바이트 길이 필드에 맞춰 나눈다. [피어 프레임](../../../Shared/Protocol/Peer.h) · [플레이어 패킷](../../../Shared/Protocol/protocol.h)
- **복제 비용** · 경기 수 N, 사본 크기 S, 주기 T에서 평균 본문 송신량은 N×S/T 바이트/초다. 확정본과 조립 중인 후보를 한 개씩 둘 때 본문 메모리 예산은 약 2×N×S다.
- **소유권** · 인증된 감시자의 종료 통지를 인스턴스·boot ID와 대조해 세대를 한 번 올린다. 살아 있던 소유자와 연결만 회복되면 기존 경기를 유지한다.
- **복원** · 호환 빌드의 빈 슬롯을 예약한다. 동일 경기·세대·사본의 복원 재요청에는 같은 슬롯과 ACK를 돌려준다. 게임이 한 대면 재시작 후 Ready를 기다린다.
- **재입장** · 로비가 계정을 확인한 뒤 경기·세대·자리에 묶인 일회용 입장권을 발급한다. 복구 중 경기 시계는 멈추고 이전 세대 입력은 버린다.
- **종료** · 현재 소유 세대의 결과를 로비가 인수한 뒤 승패를 공개한다. 동일한 경기 ID·보상 원문으로 지급을 재시도하며, 결과 인수와 지급 완료는 별도 ACK로 구분한다. [보상 생성](../../../Server/Game_Server/CObjectMgr.cpp) · [로비 정산](../../../Server/Lobby_Server/CNetworkMgr.cpp)

[다중 로비 운영 대안](../../development/GAME_CRASH_RECOVERY_DESIGN.html#storage)

- **공유할 정보** · 게임 서버가 경기 ID·소유 세대·틱으로 사본을 비동기 기록한다. 어느 로비에서든 참가 명단, 현재 게임 서버, 확정 사본, 결과 인수 여부를 조회해야 한다.
- **재접속** · 공통 주소로 접속한 참가자를 인증한다. 기존 게임이 정상이면 같은 서버로 연결하고, 교체가 필요하면 이미 확정된 배정을 모든 로비가 재사용한다.
- **경기당 한 번의 승계** · 종료 확인 후 현재 소유 세대를 조건부로 교체하고, 새 세대를 받은 게임만 실행한다. 소유권 기록의 최신성을 확인할 수 없으면 배정을 보류한다. Redis 사본 복제와 소유권 보장은 별도로 검증한다.

Archify 2.16의 아래 재생성 명령에서 `recovery.sequence`를 `game-crash.sequence`로 대체한다. Showcase 9/9, 오류·경고 0, 네 화면 크기 자동 검사 통과. 1440×900 양쪽 테마를 시각 검토했다. 수정 0회. JSON SHA-256은 `fc66774bd7ebecdce925391e6945fbbed0f4a92d671a900d427b8ba96f38bd42`, HTML은 `8cc4549c319cf39124b2bb586e741dae8e5dfb617b327135663f5a7004dd7e84`이다.

## 서버 연결과 배정

[HTML 설계 보고서](../../development/SERVER_PEER_DESIGN.html) · [실행 구조도](runtime-structure.svg) · [2×2 배치도](deployment-2x2.svg) · [연결 및 재접속 순서도](recovery.sequence.html)

[서버 간 연결 공통화 구현 보고서](../../development/SERVER_PEER_COMMON.html) · [현재 재연결 순서도](common-runtime.sequence.html) · [JSON 원본](common-runtime.sequence.json)

[ACK 구현 보고서](../../development/SERVER_PEER_ACK.html) · [ACK 순서도](ack.sequence.html) · [JSON 원본](ack.sequence.json)

[일부 입장 슬롯 회수 보고서](../../development/SERVER_PARTIAL_ADMISSION.html) · [회수 순서도](partial-admission.sequence.html) · [JSON 원본](partial-admission.sequence.json)

[전원 입장 이후 슬롯 회수 보고서](../../development/MATCH_LIFECYCLE.html) · [종료 순서도](match-lifecycle.sequence.html) · [JSON 원본](match-lifecycle.sequence.json)

2026-12-01 기준 코드 `a5b9a8fd`를 검토했다. 문서와 다이어그램은 구현 제안이다. 하나의 [Structurizr DSL 모델](workspace.dsl)에서 실행 단위, 2×2 배치, [로비 내부](lobby-components.svg), [게임 내부](game-components.svg)를 내보낸다. 연결과 복구의 시간 순서는 Archify 2.16 순서도로 보여준다. 순서도의 그림 본문은 한글이고 뷰어의 고정 UI는 영어다.

## 현행 코드

| 확인한 경계 | 코드 |
|---|---|
| 첫 accept로 상대 역할 분류, 소켓 키 연결, 오류 로그 | [로비 CNetworkMgr.cpp](../../../Server/Lobby_Server/CNetworkMgr.cpp#L153) · [ServerConnect](../../../Server/Lobby_Server/CNetworkMgr.cpp#L257) |
| 단일 로비 동기 접속과 고정 키, 장애 로그 | [게임 CNetworkMgr.cpp](../../../Server/Game_Server/CNetworkMgr.cpp#L53) · [오류 분기](../../../Server/Game_Server/CNetworkMgr.cpp#L117) · [WSAConnect](../../../Server/ServerCore/src/Net.cpp#L283) |
| listener 시작과 게임 준비의 시점 차이 | [게임 CServer.cpp](../../../Server/Game_Server/CServer.cpp#L88) · [Start-Local.ps1](../../../scripts/Start-Local.ps1#L33) |
| 명단 송신과 클라이언트 안내 사이에 업무 응답 부재 | [로비 CPacketMgr.cpp](../../../Server/Lobby_Server/CPacketMgr.cpp#L256) · [게임 명단 처리](../../../Server/Game_Server/CNetworkMgr.cpp#L436) |
| 로비→게임 2종·게임→로비 1종과 필드 | [방향별 검증](../../../Shared/Protocol/Validation.h#L68) · [패킷 정의](../../../Shared/Protocol/protocol.h#L810) · [단일 명단 전환 테스트](../../../Server/Lobby_Server/CPacketMgr.cpp#L758) |
| 게임 주소 고정, 이동 패킷 및 클라이언트 소비 | [로비 CPacketSender.cpp](../../../Server/Lobby_Server/CPacketSender.cpp#L145) · [SC_MATCH_PACKET](../../../Shared/Protocol/protocol.h#L523) · [클라이언트 MatchPacket](../../../Client/WarOfDimension/NetworkManager.cpp#L880) |
| 역방향 정산 패킷, DB 작업 등록과 P2P 전달 | [게임 CMatch.cpp](../../../Server/Game_Server/CMatch.cpp#L308) · [로비 GL_TRANSACTIONS 처리](../../../Server/Lobby_Server/CNetworkMgr.cpp#L365) |
| 게임 종료 후 클라이언트의 로비 복귀 | [게임 MatchFinish](../../../Server/Game_Server/CNetworkMgr.cpp#L393) · [클라이언트 MatchEndPacket](../../../Client/WarOfDimension/NetworkManager.cpp#L922) |
| 기존 프레임의 1바이트 길이와 IOCP 세션 송신 | [FrameDecoder](../../../Server/ServerCore/src/Net.cpp#L980) · [Session::SendMany](../../../Server/ServerCore/include/ServerCore/Session.h#L30) |

## 설계 선택

| 문제 | 선택과 대안 검토 | 계약과 비용 |
|---|---|---|
| 첫 연결과 공유 listener만으로 역할을 구분 | 내부 전용 listener와 역할·인스턴스별 인증을 사용한다. 공유 포트의 첫 바이트로 프로토콜을 분기하면 기존 클라이언트 프레이밍과 준비 정책이 같은 수신 경로에 섞인다. | 내부에서만 업무 메시지를 받는다. 사설 포트와 인증서 운영이 필요하다. |
| 서버가 늘어날 때 상대 위치와 발신 방향 결정 | 초기에는 설정 기반 `PeerDirectory`를 두고 기존 방향인 게임→로비를 사용한다. 양쪽이 발신하면 두 방향에서 접속 경합이 생긴다. 중앙 릴레이는 모든 업무 요청에 중간 경로와 추가 장애 지점을 만든다. | 허용된 연결 쌍마다 한 양방향 세션을 사용한다. 초기 설정 방식은 주소·대수 변경을 배포 설정에 반영해야 한다. |
| 미준비 또는 무응답 상태에서 잘못 배정 | 연결과 준비를 분리하고 주기적 애플리케이션 핑과 만료되는 용량 스냅샷을 둔다. 매 요청 전에 연결을 검사해도 검사 직후 단절은 가능하고 요청 수에 비례해 왕복이 늘어난다. | 로비는 확인한 최신 상태로 후보를 고르며, 게임이 예약 시 최종 상태를 다시 검사한다. 핑 간격·기한·상태 대기는 실제 혼합 부하에서 조정한다. |
| 재접속 후 옛 연결의 종료가 늦게 전달 | 상대 ID로 세션을 찾고 로컬 연결 세대로 이벤트를 보호한다. 소켓 값이나 `PeerKey`만 비교하면 이미 닫힌 연결의 이벤트가 새 연결을 대상으로 처리될 수 있다. | 한 세대의 상태 전이는 직렬화한다. 연결별 큐·타이머가 필요하며 한 프로세스의 중복 검사가 전체 배포의 소유권을 보증하지는 않는다. |
| 여러 로비가 동시에 같은 게임에 배정 | 게임의 슬롯 할당 큐에서 예약과 명단 등록을 한 번에 확정하고, 로비에 업무 ACK를 보낸다. 로비가 번호를 독립 발급하거나 용량을 소유하면 같은 슬롯을 두 곳에서 선점할 수 있다. | 등록 요청이 한 번 더 왕복하고 응답 보관·입장 만료 정책이 필요하다. 이동 안내 전 ACK 유실은 동일 `handoffId`에 대한 결과 조회로 처리한다. |

## 구성과 메시지

- 예시에서 두 로비는 각각 내부 수신 주소를 갖는다. `game-01`과 `game-02`의 대상 설정에 두 로비를 추가하면 4개 연결이 성립한다. 게임의 클라이언트용 주소·포트는 내부 수신 주소와 별도로 공급한다.
- 역할 규칙은 발신 역할, 허용할 상대 역할, 필수·선택 기능과 버전 범위로 구성한다. 기능 이름과 메시지 등록에는 배포 간에 안정적인 식별자를 사용한다. 예를 들어 배치 작업 서버가 로비에만 상태를 전달한다면 배치→로비 규칙과 처리기를 추가한다.
- 제어 영역은 `HELLO` / `HELLO_ACK`, `STATUS`, `PING` / `PONG`으로 구성한다. `STATUS`는 연결별 증가 순번과 서비스 준비 상태를 보내고, 게임은 배정 용량도 포함한다. 첫 유효 PONG 전에는 협상 종료 시각을 핑 기한의 시작으로 사용한다.
- 업무 영역의 매치 등록·결과 조회·취소는 `handoffId`로 묶는다. `requestId`는 연결 내 요청과 응답을 짝짓고 `handoffId`는 새 연결에서도 같은 업무를 식별한다. 중복 등록 결과의 보존 기간은 등록의 최장 재시도·조회 기간보다 길어야 한다.
- 동일 ID의 재시작을 확인하면 미확정 인계를 재검토한다. 새 프로세스와 연결이 성공했다는 사실만으로 이전 프로세스의 상태가 사라진 것으로 간주할 수 있는 조건은 배포가 단일 소유권을 보장하고 등록이 메모리에만 있는 경우다. 이 조건을 충족하지 않으면 이전 처리 결과나 예약 만료가 확인될 때까지 미확정 상태를 유지한다.
- 초기 설계의 단절 대응은 [일시 단절 대응](../../development/SERVER_PEER_DESIGN.html#outage)에 있다. 현재 보상 재전송은 게임의 메모리 큐와 결과 ID를 사용한다. 로비의 DB 반영이 확정되면 ACK를 발행한다. [현재 구현 보고서](../../development/SERVER_PEER_ACK.html)

게임 프로세스가 살아 있는 동안 로비 연결 단절이나 ACK 유실에 대응할 수 있도록 `PeerRewardQueue`가 결과 ID별 보상을 보관한다. 같은 ID로 재전송하며, 원래 로비의 ACK를 받으면 메모리 항목을 제거한다. 경기 종료 경로에서 파일 쓰기를 제거했고, 게임 프로세스가 종료되면 미확인 신규 항목은 복원되지 않는다. 전환 전의 대기 파일은 시작 시 읽어 ACK를 받은 뒤 정리한다. [보상 큐 구현](../../../Server/ServerCore/src/PeerRewards.cpp)

## 재생성과 검증

C4 구조도는 Java 21과 Structurizr 2026.09.19의 Playwright 포함 WAR를 사용한다. 스크립트가 모델을 검증한 뒤 실행 구조와 2×2 배치의 좌표를 설정하고 SVG 네 개를 내보낸다. 배치도에서 각 접속선은 교차 없이 읽을 수 있다. [공식 바이너리](https://docs.structurizr.com/binaries) · [Structurizr SVG 내보내기](https://docs.structurizr.com/export/png-and-svg)

```powershell
pwsh -File docs/diagrams/server-peer/Export-Structure.ps1 -StructurizrWar '경로/structurizr-2026.09.19-playwright.war'
```

연결 순서도를 재생성할 때는 저장소 루트에서 다음 명령을 사용한다.

```powershell
node .agents/skills/archify/bin/archify.mjs validate sequence docs/diagrams/server-peer/recovery.sequence.json --quality showcase --json
node .agents/skills/archify/bin/archify.mjs deliver sequence docs/diagrams/server-peer/recovery.sequence.json docs/diagrams/server-peer/recovery.sequence.html --quality showcase --json
node .agents/skills/archify/bin/archify.mjs visual-check docs/diagrams/server-peer/recovery.sequence.html --json
```

- C4 모델은 실행 1개, 배치 1개, 프로세스 내부 2개 뷰를 생성한다. 배치에는 게임 인스턴스별로 두 로비에 연결하는 관계가 하나씩 있으며 총 4개다.
- Chrome에서 1440×900, 1600×1000, 1920×1080, 2048×1320, 390×844로 열어 SVG 네 개와 순서도 표시, 목차 이동, 모바일 가로 이동을 확인했다. SVG 원본 네 개의 텍스트 잘림과 보고서 로컬 링크 19개, 이 문서 로컬 링크 24개를 검사했다.
- 기존 Archify 순서도는 showcase 9/9, 오류·경고 0을 통과했다. 현재 보고서에서도 동일한 HTML을 사용한다. 원본 SHA-256은 `82ea1e674f9ac800c8d35e6a2fc2e36cdb22ef5d9f9a087b58773ef483fd49d6`, HTML SHA-256은 `f85cc23cca81b67ea491be14d4c79d69d4c8930c21609e73d3246adc38c44e91`이다.
- 보고서의 시간·큐 한도는 초기 제안값이다. 구현 후 검증 조건은 [검증 계획](../../development/SERVER_PEER_DESIGN.html#validation)에 정리했다.
- ACK 순서도는 위 명령의 `recovery.sequence`를 `ack.sequence`로 바꿔 재생성한다. Archify showcase 9/9, 오류·경고 0을 통과했다. 1440×900부터 2048×1320까지 네 화면 크기에서 렌더링을 검사했고, 1440×900의 밝은 화면과 2048×1320의 어두운 화면을 확인했다. 시각 검토 통과, 수정 0회다. JSON SHA-256은 `db548b5ff9a28ccd71ed59c8393a6ef2876afe62579ee42eda9e6b2dd0869bc1`, HTML SHA-256은 `35f5a06d73d45684984cb30d108667b7d395528c9e73f68b5b2da3c9a2199884`다.
- 일부 입장 회수 순서도는 같은 명령에서 `partial-admission.sequence`를 사용한다. 종료 완료를 기다리는 동안 예약을 유지하고, 마지막 완료 뒤 기존 입장 작업을 버린다. 적용 경계와 검증은 [일부 입장 슬롯 회수 보고서](../../development/SERVER_PARTIAL_ADMISSION.html)에 있다. Showcase 9/9와 네 화면 크기 검사를 통과했고, 밝은 화면 1440×900과 어두운 화면 2048×1320을 확인했다. 시각 수정은 1회 진행했다. JSON SHA-256은 `ffcc6b4e3031f89ecc11d04e21e22fe98c753de508f8d04cc2dbba3a52e18dc6`, HTML SHA-256은 `143921e909338c111f2090188acbedda5d5cdea02086305b35350b9efabe1621`다.

내부 연결은 `WSAPoll`을 사용하며, 동일 호스트의 매치 등록 기한은 `GetTickCount64`로 계산한다. 보상 DB 호출은 `SQLMoreResults`로 결과를 모두 읽은 뒤 출력 매개변수에서 커밋 결과를 확인한다. [WSAPoll](https://learn.microsoft.com/en-us/windows/win32/api/winsock2/nf-winsock2-wsapoll) · [GetTickCount64](https://learn.microsoft.com/en-us/windows/win32/api/sysinfoapi/nf-sysinfoapi-gettickcount64) · [SQLMoreResults](https://learn.microsoft.com/en-us/sql/odbc/reference/syntax/sqlmoreresults-function)
