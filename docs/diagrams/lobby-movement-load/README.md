# 로비 이동 조회·주변 송신 부하 개선

> 이 문서와 동봉 그림은 최초 Cell 후보 캐시·개인별 합집합 구현 및 당시 측정 기록이다. 2026-10-23 후속 코드에서는 셀 쌍 직접 순회와 관찰자 참조 재사용을 적용했다. 현재 구현은 [후속 설계](../lobby-cell-process/README.md)를 따른다. 아래의 ‘현재’는 해당 기록 시점을 뜻한다.


[현재 구현](movement.html) · [JSON 원본](movement.architecture.json) · [결과와 실측 근거](../../development/LOBBY_MOVEMENT_LOAD.md)

2026-10-22 · Archify2.16 · `codex/lobby-movement-load`, 기준 `main@54bc0a32`. 설명은 한글이며 고정 Viewer UI·HTML lang은 영어 fallback이다. 현재 작업 트리의 구현을 나타낸다. 아직 공개 commit에 없는 코드를 기존 revision의 구현으로 연결하지 않도록 source badge 대신 아래의 로컬 근거를 사용한다.

## 최초 성능 측정 버전의 선택 이유

아래 표는 최초 전후 성능 측정의 구현 선택이다. 현재는 그 이후 시야 락 제거와 **채널별 Cell 배치**를 적용했다. 최신 코드의 시야 경로는 아래 Cell 절을 따른다. 기존 성능 수치를 후속 구현의 효과로 해석하지 않는다.

| 문제 | 선택 | 단순한 대안의 한계 | 보장하는 계약 | 비용·한계 |
|---|---|---|---|---|
| 매 갱신의 채널 목록 복사·잠금 | 채널/전역 소유 구간에서 `span`으로 빌린 목록 순회 | 복사만 빠르게 해도 매 수신자의 송신 잠금 횟수는 그대로다. | vector는 초기화 후 크기가 고정되며 소속 변경은 전역 배타 구간이다. span을 저장하거나 비동기 callback으로 넘기지 않는다. | 후보 슬롯의 전체 순회는 남는다. 별도 공간 분할은 아직 적용하지 않았다. |
| 이동당 near/old 집합 생성·제곱근/거듭제곱 | 현재 시야 집합을 재사용하고 3D 거리 제곱으로 판정 | 근거리 N명 모두에게 필요한 상태 전달은 공간 분할만으로 줄지 않는다. | 거리 기준30과 Y축을 유지한다. 시야 진입 시 ADD 뒤 좌표를 보내고, 이탈은 양쪽에 REMOVE를 보낸다. | 후속 변경에서 시야 집합 잠금도 제거했다. 채널/전역 실행 소유권에 의존한다. 경계의 부동소수점 표현은 비트 단위 동일 판정을 주장하지 않는다. |
| 관찰자마다 공용 Core 제출 잠금 재획득 | 패킷/context를 먼저 준비한 뒤 `SendMany`로 제출 | WSASend의 기존 배치는 native 호출을 줄여도 context마다 공용 큐에 들어가는 비용을 없애지 않는다. | 수신자별 시간 보정과 frame byte/packing을 유지한다. 받은 연결별 FIFO와 기존 native 배치는 유지한다. | 큰 묶음은 잠금을 더 오래 보유할 수 있다. 중간 배열과 준비 context 할당도 남는다. |
| 늦은 이동 좌표가 무제한 쌓일 가능성 | 같은 연결·같은 객체 key의 미제출 이동 상태만 최신 값으로 대체 | 이미 OS에 제출한 버퍼를 바꾸면 부분 송신·완료와 경쟁한다. 단순 WSASend 배치만으로 오래된 상태의 개수는 줄지 않는다. | native batch에 포함될 때 병합 색인에서 제거한다. 정상/오류/취소 완료는 제출 context마다 한 번이다. | 일반 패킷 사이에서만 병합되며 전체 송신 큐의 절대 상한은 아니다. 느린 수신자 정책은 후속이다. |
| 제어 순서·최종 정지 유실 위험 | 본인 입력 응답·방향0·ADD/REMOVE 등은 일반 송신 경계로 유지 | 모든 이동을 무조건 최신 하나로 덮으면 입력 응답이나 이탈/재등장 순서를 잃는다. 반대로 본인 주기 좌표를 일반 경계로 두면 매 tick마다 주변 병합까지 무효화된다. | 주기 본인 좌표도 주변과 같은 상태 묶음으로 제출한다. 입력 응답은 일반 송신으로 유지하고 generation·채널 FIFO는 기존 경로를 유지한다. | 일반 패킷이 자주 섞이면 병합 효과가 작아진다. 효과는 실제 `coalesced` 값으로 확인한다. |

예: `대기 이동 A1 → REMOVE A → ADD A → 대기 이동 A2`에서 마지막 A2가 A1을 덮어쓰면 REMOVE보다 먼저 새 위치가 전달된다. 일반 패킷을 병합 경계로 사용해 A1과 A2를 서로 다른 대기 항목으로 유지한다. 이미 전송 중인 A0도 수정하지 않는다. 본인 입력200개의 응답은 이 정책에 포함하지 않아 순서를 보존한다.

## 코드와 검사 근거

- [CUserMgr::GetChannelClients](../../../Server/Lobby_Server/CUserMgr.h), [CViewList::UpdatePair/SendMovement](../../../Server/Lobby_Server/CViewList.cpp), [CTransform::CheckDistance](../../../Server/Lobby_Server/CTransform.cpp).
- [CPacketSender::SendMovePackets](../../../Server/Lobby_Server/CPacketSender.cpp)는 수신자별 packet을 구성한다. [BasicSession::SendMany](../../../Server/ServerCore/include/ServerCore/Session.h)는 frame을 pooled context에 복사하고, 미제출 후보만 반환한다. 완료가 빨리 끝나도 제출 여부를 기준으로 소유권을 판단한다.
- [IocpService::SendMany/QueueSend/IssueSend](../../../Server/ServerCore/src/Net.cpp)는 잠금·병합·native 버퍼 경계를 소유한다. [Core 회귀](../../../Server/ServerCore/tests/CoreTests.cpp)의 GroupedLatestSends/GroupedSessionOwnership에서 부분 전송·일반 패킷 경계·진행 중 불변·오류/취소·준비 실패/중복 반환을 확인한다.
- [주변 정지 검사](../../../tools/server_lab/performance.py), [실제 이동 회귀](../../../tools/server_lab/tests/lobby_movement.py), [다중 채널 회귀](../../../tools/server_lab/tests/lobby_channels.py), [전후 비교 도구](../../../scripts/Measure-LobbyMovementLoad.py).

## 시야 잠금 제거 · 후속 변경

기존 이동 부하 측정 이후에 적용했다. **보고서의 CPU·대기·송신 큐 수치는 시야 락 제거 전 실행**이다. 이번 검증은 기능/소유권 회귀이며 락 제거의 성능 기여도를 새로 측정하지 않았다.

| 문제 → 선택 | 단순한 대안의 한계 | 보장 계약 | 비용·한계 |
|---|---|---|---|
| 채널 직렬 작업 안에서 시야마다 mutex 획득 → `m_viewLock` 제거 | atomic 집합이나 copy-on-write snapshot은 현재 불필요한 공유 읽기·갱신/할당을 추가한다. | 같은 채널의 모든 목록은 한 callback이 소유한다. 다른 채널 callback은 서로의 목록을 읽지 않는다. 채널 이동/종료는 전역 배타 구간에서 처리한다. | mutex 없는 시야 자료 접근이며 전체 로직의 lock-free 진행 보장은 아니다. 집합 할당, 송신 mutex, 작업 큐, 전역 barrier는 남는다. |
| `GetView()`의 집합 복사 → `const&` 반환 | 복사 제거만 하고 외부 스레드 읽기를 허용하면 목록 갱신과 경쟁한다. | callback 안에서만 빌린다. 참조/iterator를 보관·비동기 전달하지 않고 순회 중 같은 집합을 변경하지 않는다. | callback 밖에서 월드/시야 조회가 필요하면 소유자 작업을 통해 별도 snapshot을 발행해야 한다. |
| 락 제거 후 잘못된 사용 발견 지연 → `ExecutionScope`와 Debug assert | 물리 thread ID를 고정하면 공통 pool에서 다음 callback을 실행하는 다른 worker를 오판한다. | `CanAccessChannel`은 현재 dispatcher+채널 target을 thread-local로 확인한다. 전역 callback/외부 `GlobalGuard`는 전체 소유권을 표시한다. RAII로 예외에도 표식을 복구한다. | 표식은 진단용이며 동기화 수단이 아니다. Release는 CViewList assert가 제거되며, 실행 범위 표식의 소량 TLS 접근은 남는다. |

[시야 구현](../../../Server/Lobby_Server/CViewList.cpp)의 membership·Add·Delete·Clear·GetView 모두 Debug에서 소유권을 검사한다. 생성/소멸은 worker 시작 전/전체 join 뒤이고, `CViewList`의 복사는 계속 금지한다. [Dispatcher](../../../Server/Lobby_Server/LobbyDispatcher.h)는 채널 작업의 shared barrier, 전역 작업의 exclusive barrier를 유지한다. 외부 DB callback의 기존 `LockGlobal()`은 배타 잠금과 표식을 함께 소유하는 `GlobalGuard`를 반환한다. 호출자는 현재 `auto`로 받아 범위를 지키며 수동 unlock은 제공하지 않는다.

[GetView 호출부](../../../Server/Lobby_Server/CPacketMgr.cpp)의 회전·외형·로그인 완료는 순회 동안 송신만 수행한다. [RemoveFromViews](../../../Server/Lobby_Server/CUserMgr.cpp)는 본인 집합을 빌려 **다른 관찰자 집합**을 정리하고, 순회가 끝난 후 본인을 Clear한다. Send 실패 시에는 disconnect 작업이 큐에 예약되고 현재 순회 안에서 Reset하지 않는다. timer/IOCP 스레드는 작업을 등록하며 reporter는 원자 계수만 읽는다. 미확인 외부 reader를 위해 집합을 무방비로 공개한 설계가 아니다.

예: 채널0 callback이 A의 시야를 순회할 때 채널1 callback은 자기 목록만 다룬다. A의 채널 이동은 전역 exclusive barrier를 얻어 이 순회가 끝난 뒤 양쪽 시야/소속을 변경한다. 다른 스레드가 빌린 참조를 저장해 이 경계를 벗어나면 보호되지 않으므로 허용하지 않는다.

### 후속 검증

- Debug/Release 서버 빌드 및 Core 각1,774검사·Protocol110종/106상수 ABI 동일. 실행 소유권의 채널 격리·다른 dispatcher/스레드 거부·전역 callback/외부 guard·중첩 복구·worker 예외 복구를 검사했다.
- Debug/Release LOCAL_TEST·DB 없음·worker4·기본 정원4의 실제 TCP 검증: 시야3종, 이동3종, 채널10종(추가: 두 채널 회전/외형 방송 수신자 격리)을 통과했다. 각 실행 후 양쪽 서버 pending/sockets/leased=0으로 정상 종료했다.
- Release 네트워크12종·4인 매칭/로딩(boss4/5)·초기화 실패4종과 정적 환경 검사229소스도 통과했다. 원시 summary와 작업 목록에 결과를 보존했다.
- 운영 DB/WITH_DATABASE 실행, race detector, 전체 GUI, 장시간·밀집 부하 전후 성능은 이번에 검증하지 않았다. Debug 실제 경로와 통제된 소유권 검사는 전체 race freedom의 증명이 아니다.

원시 로그·수정 전 소스·검증 fingerprint: Git 제외 `artifacts/logs/lobby-view-owner-20261022/`.

## 채널별 Cell 배치 · 현재 구현

**시야 자료는 플레이어별로 유지하고, 후보 수집·가시 쌍 판정은 채널의 Cell 배치로 수행한다.** Cell 크기는 시야 거리와 같은30이며 `(floor(x/30), floor(z/30))`로 소속을 정한다. 음수 좌표도 floor를 사용한다. 현재 셀과 주변8셀에서 후보를 얻고 최종 판정은 기존3D 거리 제곱≤900을 유지한다. Cell은 원·구 형태 시야 자체가 아니다.

```text
개별 이동 적분 → Cell 소속 갱신 → 주기 Publish에서 dirty 표시
                    ↓
채널 큐의 배치 작업 하나 → dirty 셀별 후보 목록 한 번 수집
                    ↓
셀 후보 ∪ 이전 개인 시야 → 같은 dirty 쌍은 한 번 판정
                    ↓
양쪽 ADD/REMOVE 완료 → dirty 유저의 최신 이동 발행
```

| 문제 → 선택 | 단순한 대안의 한계 | 보장 계약 | 비용·한계 |
|---|---|---|---|
| 플레이어마다 채널 전체 순회 → 채널별 동적 Cell | 기존 GameUtil Section은 전 채널이 공유하고 시야 조회에 쓰이지 않았다. | 채널 owner만 Cell과 개인 시야를 수정한다. 입력 처리에서 Move(false)한 위치도 즉시 색인에 반영한다. | 해시 조회·멤버십 관리 비용은 생긴다. 모두 같은 셀이면 후보는 줄지 않는다. |
| 같은 셀의 반복 후보 조회 → dirty 배치와 셀별 캐시 | Cell을 붙여도 각 플레이어가 후보를 다시 만들면 같은 계산을 반복한다. | 채널별 SessionWorkQueue 하나에 flush를 한 번 예약한다. 배치 안에서 같은 출발 셀의 후보 목록을 재사용한다. | 추가 타이머는 없지만 기존 ready 작업 뒤에서 실행되는 큐 지연은 있다. 업데이트 시각이 분산되면 작은 배치가 많아질 수 있다. |
| A→B·B→A 중복 판정 → unordered pair 한 번 | 셀 단위 가시 여부만 사용하면 모서리/대각선·높이 차이에서 과도하게 보인다. | 둘 다 dirty인 쌍은 작은 slot의 순회에서만 판정하고 양쪽 시야를 함께 수정한다. 한쪽만 dirty이면 그쪽이 판정한다. | 개인별 실제 가시 목록과 수신자별 패킷은 계속 필요하다. 밀집 방송량 N²는 줄지 않는다. |
| 여러 셀 이동 후 옛 대상 누락 → 이전 개인 시야와 후보 합집합 | 현재 주변 셀만 보면 멀리 남은 관찰자에게 REMOVE를 보낼 수 없다. | 집합을 수정하기 전에 후보를 scratch vector로 합친 뒤 양쪽 REMOVE를 보낸다. | 옛 시야 크기만큼의 확인 비용은 남는다. |
| 종료/채널 이동 후 slot 재사용 → 이전 Cell/dirty 제거 | 포인터만 dirty에 넣으면 재사용된 유저에게 예전 작업이 적용될 수 있다. | 전역 배타 구간에서 기존 ID/관찰자를 정리하고 Cell/dirty를 제거한 뒤 슬롯을 변경한다. 배치 callback은 채널 번호만 보관하고 현재 등록자를 사용한다. | 전역 barrier를 유지한다. Cell/시야 callback은 비동기 span/iterator 보관을 허용하지 않는다. |

기존 `Section.m_clients/m_clientLock`·플레이어 section 좌표·동적 등록 API는 사용처를 확인한 뒤 새 Cell 소속 관리로 대체했다. 정적 맵 bounding box/NPC 데이터의 Section과 지형 OBJ는 유지한다. Cell은 채널별 `CUserMgr::ChannelVisibility`가 소유하고, 모든 producer/worker join 뒤 큐를 정리하고 해제한다.

일괄 판정은 양쪽 상태를 동일 기준으로 처리한다. `ST_LOBBY`와 로비에 남아 있는 `ST_MATCHING`은 가시 대상이고, disconnected/`ST_INGAME`은 제외한다. 이전의 상대 상태만 ST_LOBBY로 확인하던 방향별 불일치를 제거했다. 매칭 완료로 ST_INGAME이 되면 dirty로 표시해 기존 시야를 정리한다. 매칭 대기자를 유지하는 실제 회귀도 추가했다.

### 코드·계측·검증

- [VisibilityCells](../../../Server/Lobby_Server/VisibilityCells.h): XZ Cell·slot 소속·dirty 중복 제거·배치 후보 캐시·전체 pair 단계 이후 publish. 소속 삭제는 swap/pop이며 빈 셀은 지운다. 후보 캐시는 배치 수명이고 셀마다 임시 vector 할당은 남는다.
- [CUserMgr](../../../Server/Lobby_Server/CUserMgr.cpp): 채널 flush 한 번 예약, 후보/이전 시야 합집합과 쌍 중복 제거, 소속 이전/종료 정리. [CViewList](../../../Server/Lobby_Server/CViewList.cpp): 양쪽 가시 목록·ADD/REMOVE·현재 좌표 송신. [CClient](../../../Server/Lobby_Server/CClient.cpp): 적분/입력 ACK/15ms 예약을 유지하며 Cell에 갱신 요청한다.
- [Core 회귀](../../../Server/ServerCore/tests/VisibilityCellsTests.cpp): 임의128개3D 위치를30회 전체 순회 기준과 비교, 음수/셀 경계·정확한 거리30·높이·이동·dirty slot 삭제/재사용·비정상 좌표·예외 정리를 검사한다. CPU benchmark가 아니다.
- 계측 raw `content.visibility`, Server Lab API/저장 결과 `servers[].admission.visibility`: `cell_size`, 누적 `batches/players/cell_queries/candidates/pair_checks`. reporter는 Cell을 읽지 않는다. 서로 독립된 원자 snapshot이므로 갱신 중 필드가 한 순간의 트랜잭션 값이라고 가정하지 않는다.
- `players`는 배치에 든 dirty 유저 수의 누적이며 동접이 아니다. `cell_queries`는 배치별 서로 다른 dirty 출발 셀의 주변 조회 횟수, `candidates`는 dirty별 순회한 후보 slot 수(자기 자신 포함), `pair_checks`는 기존 시야를 합친 뒤 중복을 제거한 실제 쌍 평가 수다. 비활성 대상은 거리 연산 전에 제외될 수 있다. `batches`에는 취소 후 빈 배치도 포함된다.
- TickProfile의 `lobby_view`는 이제 `CUserMgr::FlushVisibility`의 별도 Frame에서 수집한다. 이전 Move frame 내부 구간과 프레임/합계 귀속이 다르므로 과거 profile과 그대로 비교하지 않는다.

다음은 **단일 채널128명 전원이 dirty**인 통제된 검사에서 확인한 연산 수다. 기존 시야가 빈 상태이며 셀 분리는120거리 간격이다. 전후 서버 CPU 실측이나 최대 동접이 아니다.

| 배치 조건 | 이전 전체 순회의 거리 후보(자기 제외) | Cell 후보 방문(자기 포함) | 배치 내 쌍 평가 | 셀 주변 조회 |
|---|---:|---:|---:|---:|
| 한 셀에128명 | 16,256 | 16,384 | 8,128 | 1 |
| 서로 떨어진4셀에32명씩 | 16,256 | 4,096 | 1,984 | 4 |

Debug/Release 서버 빌드·Core 각13,410검사·ABI110종/106상수, Python54검사와 정적 환경230소스를 확인했다. 실제 두 구성의 worker4 서버에서 시야4종(추가: 다중 셀 위치 변경 후 옛 시야 제거), 이동3종, 채널11종(추가: 매칭 대기 시야 유지)을 통과했다. Release 네트워크12종·매칭/로딩(boss4/5)·초기화 실패4종도 통과했다. 양쪽 서버는 pending/sockets/leased=0으로 정상 종료했다. 이전 절의 검사는 시야 락 제거 단계의 별도 이력이다.

4채널×32명·worker4·Release·perf-lobby-load(5초 워밍업/20초 측정/250ms 입력)1회 기능 부하 검사를 통과했다. 실제 각 채널32명·assertion385/385·주변 최종 정지3,968건·소유권 위반0·3개 clean reporter 표본과 정상 종료를 확인했다. 발행 p99≈16ms·생성기0.379코어이며 생성기 중단 기준을 넘지 않았다. 전체 실행의 누적 dirty 처리78,212건/배치12,646개/셀 조회12,646회/후보2,500,800건/쌍 평가1,899,632건이다. 결과는 `artifacts/logs/lobby-visibility-cells-20261022/load-4x32/`에 보존한다. 기존 수치와 합산하거나 Cell 전후 개선율로 제시하지 않는다. 운영 DB·전체 GUI·race detector·장시간/독립 부하 발생기 및 Cell의 CPU A/B 기여도는 미검증이다.

## 재생성과 검증

```powershell
node .agents/skills/archify/bin/archify.mjs validate architecture docs/diagrams/lobby-movement-load/movement.architecture.json --quality showcase --json
node .agents/skills/archify/bin/archify.mjs deliver architecture docs/diagrams/lobby-movement-load/movement.architecture.json docs/diagrams/lobby-movement-load/movement.html --quality showcase --json
node .agents/skills/archify/bin/archify.mjs visual-check docs/diagrams/lobby-movement-load/movement.html --json
```

현재 JSON3193bytes·SHA256 `52c66f829997648defeb1ac948ac8321439ab9ddea9a8fb2b150d52d01f6cde2`, HTML706675bytes·SHA256 `2461623bfa465f899a551415d9231b978a26faeca01764f570f84b153206b7bc`. showcase9검사·composition 오류/경고0으로 validate/deliver를 통과했다. 최종 원본은 이후 변경하지 않았다. 고정 Viewer UI·HTML lang은 영어 fallback이다.

이전 측정 및 시야 락 제거 버전의 hash/receipt는 각각 `artifacts/logs/lobby-load-20261022/`, `artifacts/logs/lobby-view-owner-20261022/`에 보존한다. 최초 버전은4개 viewport containment와 최종 light/dark PNG4장을 검사했다. **현재 Cell 변경 버전의 브라우저 배치/가독성은 미검증**이다. 기존 file:// 정책 차단을 우회하지 않고 정적 validate/deliver만 수행했다. 자동9항목 검사는 시각 검수의 대체가 아니다. 현재 receipt는 `artifacts/logs/lobby-visibility-cells-20261022/diagram-{validation,delivery}.json`이다.

당시 부하 검사의 측정 구간 I/O 오류 차분은0이나, 연결 정리 뒤 최종 raw io_errors는1,955였다. 이 과거 실행은 원인 코드별 기록이 없어 소급 분류할 수 없다. 양쪽 pending/sockets/leased=0과 정상 종료는 별도로 확인했다. Release/metrics는 통합 검사에서 재사용된 경로이므로 해당 최종 파일은 마지막 통합 실행의 snapshot이며, 개별 기능 회귀는 각각의 JSON/종료 로그로 확인한다.

## 동일 조건 실측과 정리 오류 후속 확인 (2026-10-23)

[현재 보고서](../../development/LOBBY_MOVEMENT_LOAD.html)는 Cell 직전(시야 락 제거 포함)과 Cell 이후를4x32·1x128·4x64 각각5페어·총30회 교대로 비교한다. 같은 worker4/도구/자산·5초 warmup/20초 measure/250ms 입력이며 전 실행 기능/종료와 주변 최종 정지363,520건을 통과했다. 전 조건의 CPU 중앙값·송신 큐 표본 최고가 증가했고,1x128 패킷 대기 p99 상한은262.144→65.536ms로 줄었다. 실제 갱신량은128명에서 증가하고256명에서 감소했다. 밀집 로그인 주변 조건이므로 공간 분산의 이득이나 최대 동접으로 확대하지 않는다. 기존 초기 송신 개선 보고서는 INITIAL로 보존했다.

별도 계측으로4x32 동시 종료를 재현하자1,952오류 중1,950이10057 Send/REMOVE/제출 실패였다. DisconnectEx 완료 뒤 재사용 핸들의 연결 종료 상태가 사라져 늦은 정리 Send를 허용한 결함이다. 종료 표식을 새 Accept/Connect 성공까지 유지하도록 수정한 후 오류0·사전 거부1,966건을 확인했다. 전후8명 중1명 퇴장 때 살아 있는7명의 REMOVE도 통과했다. [원인·선택 이유·수명 계약](../lobby-io-cleanup/README.md)을 따른다. 이는 과거1,955건 전체를 분류한 결과가 아니며 성능30회 이후 추가한 계측/수정이다. 최종 Debug/Release Core는 각13,586검사, Release 실제 기능/네트워크/매칭 회귀와 종료 자원0을 확인했다. 최종 빌드의 독립 성능 비용은 별도 미측정이다.
