# 로비 이동 부하 개선 · 구현과 실측 근거

2026-10-22 · `codex/lobby-movement-load` · 기준 `main@54bc0a32` · [HTML 요약](LOBBY_MOVEMENT_LOAD.html) · [구현도와 설계 이유](../diagrams/lobby-movement-load/README.md)

후속 변경으로 시야 락·`GetView()` 복사를 제거한 뒤 채널별 Cell 배치를 적용했다. **이 문서의 성능 수치는 두 후속 변경 전 실행**이며, Cell/락 제거 효과를 재측정한 결과가 아니다. 현재 소유권 계약과 Cell 배치의 후속 기능 회귀는 [현재 구현 문서](../diagrams/lobby-movement-load/README.md#시야-잠금-제거--후속-변경)에 구분한다.

## 결과와 비교 계약

4채널×32명에서 CPU와 패킷 대기를 줄였다. 선택한 실행25회 중 기능/종료 실패0회, 생성기 한계1회다. 유효 전후 비교24회와 중단 진단1회를 구분한다. 주변 최종 정지 좌표 대조는276,710건이다. 단위는 CPU=전체 논리 코어 정규화%, 대기 p99=histogram bucket 상한ms다. 각 실행의20초 측정 구간 안 reporter 표본의 누적 차분을 사용한다. 샘플 양끝의 간격은 정확히20초가 아닐 수 있으며 각 report의 seconds/sample_count를 보존한다. 성공 실행만 조용히 걸러 통계를 만들지 않는다.

| 분포 | 단계 | seed | 기능·정상 종료 | CPU % | 대기 p99 ms | packets/s | 송신 큐 표본 최고 | 주변 좌표 검사 | 생성기 한계 | 비교에 사용 |
|---|---|---:|---|---:|---:|---:|---:|---:|---|---|
| 4x32 | before | 1 | True | 13.87 | 131.072 | 512.7 | 156 | 3968 | False | True |
| 4x32 | after | 1 | True | 11.16 | 16.384 | 507.1 | 0 | 3968 | False | True |
| 4x32 | after | 2 | True | 10.82 | 16.384 | 513.4 | 0 | 3968 | False | True |
| 4x32 | before | 2 | True | 14.36 | 131.072 | 513.4 | 335 | 3968 | False | True |
| 4x32 | before | 3 | True | 14.89 | 131.072 | 512.4 | 172 | 3968 | False | True |
| 4x32 | after | 3 | True | 11.85 | 16.384 | 513.6 | 6,135 | 3968 | False | True |
| 4x32 | after | 4 | True | 10.71 | 16.384 | 513.3 | 1,432 | 3968 | False | True |
| 4x32 | before | 4 | True | 14.01 | 131.072 | 513.2 | 296 | 3968 | False | True |
| 4x32 | before | 5 | True | 14.28 | 131.072 | 513.2 | 178 | 3968 | False | True |
| 4x32 | after | 5 | True | 10.75 | 16.384 | 513.7 | 4,543 | 3968 | False | True |
| 1x128 | before | 1 | True | 12.14 | 524.288 | 519.5 | 124 | 14772 | False | True |
| 1x128 | after | 1 | True | 12.91 | 524.288 | 512.0 | 16,525 | 16256 | False | True |
| 1x128 | after | 2 | True | 12.91 | 262.144 | 513.4 | 22,086 | 16256 | False | True |
| 1x128 | before | 2 | True | 12.23 | 524.288 | 506.4 | 119 | 16256 | False | True |
| 1x128 | before | 3 | True | 12.73 | 524.288 | 506.5 | 133 | 16256 | False | True |
| 1x128 | after | 3 | True | 12.01 | 262.144 | 512.5 | 20,368 | 16256 | False | True |
| 1x128 | after | 4 | True | 12.94 | 524.288 | 513.8 | 18,906 | 16256 | False | True |
| 1x128 | before | 4 | True | 12.28 | 524.288 | 513.1 | 155 | 13070 | False | True |
| 1x128 | before | 5 | True | 13.10 | 524.288 | 513.2 | 126 | 14756 | False | True |
| 1x128 | after | 5 | True | 12.62 | 262.144 | 513.0 | 123 | 16256 | False | True |
| 4x64 | before | 1 | True | 25.74 | 131.072 | 1,023.1 | 1,616,439 | 16128 | False | True |
| 4x64 | after | 1 | True | 32.15 | 65.536 | 1,023.9 | 43,309 | 16128 | False | True |
| 4x64 | after | 2 | True | 33.68 | 65.536 | 1,022.4 | 41,927 | 16128 | False | True |
| 4x64 | before | 2 | True | 26.42 | 131.072 | 1,021.8 | 1,874,055 | 16128 | False | True |
| 4x64 | before | 3 | True | 22.05 | 262.144 | 849.6 | 953,385 | 16128 | True | False |

| 분포 | 단계 | 서버 이동 갱신/s | native 배치 포함 frames/s | 병합/s | Private 최고 MiB | pending I/O 최고 | 최종 근거리 검사쌍 범위 |
|---|---|---:|---:|---:|---:|---:|---:|
| 4x32 | before | 1,138.0 | 36,924.9 | 미수집 | 35.7 | 364 | 3,968~3,968 |
| 4x32 | after | 2,226.4 | 71,696.8 | 55.4 | 39.4 | 2,988 | 3,968~3,968 |
| 1x128 | before | 503.3 | 63,822.7 | 미수집 | 36.3 | 256 | 13,070~16,256 |
| 1x128 | after | 896.2 | 111,802.6 | 3,453.2 | 56.8 | 27,094 | 16,256~16,256 |
| 4x64 | before | 3,454.2 | 145,311.6 | 미수집 | 963.0 | 1,761,618 | 16,128~16,128 |
| 4x64 | after | 7,330.9 | 100,679.4 | 369,631.9 | 70.0 | 58,986 | 16,128~16,128 |

이 표의 수치는 실행별 중앙값이며 최종 근거리 검사쌍은 최솟값~최댓값이다. 이동 갱신/s는 lobby_movement_gap_us의 표본 수를 측정 초로 나눈 서버 측 지표이며 수신 화면 갱신율이 아니다. 구버전에는 병합 계수가 없으므로0으로 만들지 않았다. Native에 포함된 frame 수도 성공한 애플리케이션 상태 처리의 ACK와 다르다.

128명 두 분포는 각각5페어다. 256명은 수신기 한계 실행3회를 별도 보존한 뒤 chunk 수신·compact 진행 조회로 재검사했으나 발행 지연으로 중단해2페어만 비교한다. 각 행의 전후 도구는 동일하며 행간 절대값은 직접 비교하지 않는다. 제외된 예비 결과도 원본 summary에 남아 있으며 실패를 숨기기 위한 제외가 아니다. 256명은3번째 before에서 발행 p99=4.64초로 중단했다. 유효 비교는2페어이며 최대 동접은 미확정이다.

별도 예비 실행 `comparison/`21회는 초기 도구/후보이며64명/채널의 첫 before에서 관측기0.903코어 한계를 기록하고 중단했다. 수신 카운터의 동일 시점 두 잠금을 하나로 합치고 유한 좌표 검사에서 중간 generator 할당을 제거한 현재 도구를 전후에 동일 적용해 최종 반복을 새로 실행했다. packet/bytes 카운트·유한 좌표/실패 검사·32frame마다 실행권 양보는 유지했으며 Python54검사를 통과했다. `receiver-probe/`2회 중 before의 실제 시나리오는 통과했지만 주변 인원을 정원²로 가정한 도구가15118건을16128건과 비교해 잘못 실패로 분류했다. 최종 도구는 실제 좌표/채널의 근거리 쌍 수로 분모를 계산한다. 이 잘못된 판정도 원본에 그대로 남겼다.

`comparison-final/`의128명 두 분포는 기존 readexactly 기반 수신기로 전후 각5회 완료했다. 256명에서는 after 두 번째 실행의 생성기 한계로 멈춰 해당 분포의3회는 진단으로만 보존했다. `comparison-64-buffered/`는64KiB chunk 수신으로 바꾼7회 진단이며 마지막 after4의 발행 p99=422ms로 중단했다. `comparison-64-compact/`는 같은 서버 EXE/데이터/시나리오/worker/seed에서 chunk 수신과 compact /api/progress 조회를 양쪽에 동일 적용한 독립 비교다. 2페어 완료 뒤 before3의 발행 p50=3.468초·p99/max=4.640초·관측기 CPU0.412코어로 중단했다. 해당5회 중4회만 유효하게 짝지어 비교하며 마지막1회는 실패 게이트 진단으로 표에 남긴다. 뒤의5회와 추가 증원은 실행하지 않았다.

수신기 변경은 미완성 frame 하나 이월·byte/packet 계수·길이·유한 좌표 검사·32frame 실행권 양보를 유지한다. progress 조회는 매초 전체시계열을 CLI에 직렬화하는 불필요한 비용을 없앤다. 이 조치가 발행 지연의 단일 원인을 입증했다는 뜻은 아니다. 마지막 중단은 낮은 프로세스 CPU에서도 발생해 GIL/잠금·socket drain·OS 스케줄링/외부 부하별 원인 분해가 남는다. 다른 버전의256명 실행을 섞어5회를 채우거나 같은 단계의 실패를 숨기지 않는다. 표본2페어의 중앙값·범위는 제한된 진단이며 안정적인256명 수용이나 최대 동접의 입증이 아니다. 128명과256명의 도구 버전이 다르므로 행간 절대 CPU를 하나의 확장 곡선으로 해석하지 않는다.

초기 후보의 64명/채널 실행은 송신 큐 표본 최고4,729,451건·private bytes2.85GB·20초 정리 실패였다. 해당 후보는 최종 결과와 합산하지 않았다. 원본 after report의 coalesced=0으로 본인 주기 송신이 병합을 끊는 것을 확인하고 CClient::PublishMovement의 주기 본인 상태를 주변과 같은 SendMany로 옮겼다. 입력 즉시 ACK는 변경하지 않았다. `probe-final/`은 이 수정의 별도 사전 검사이며 최종5회 반복에 합산하지 않는다. 초기 후보와 최종 후보, 수신기 변경 전후의 수치를 하나의 성능 집단으로 합치지 않는다.

## 원인과 구현 경계

초기 기준 단독 진단(1회): 이동 profile 내 시야 87.3%, 송신 잠금 대기 80.3%. 잠금 대기는 시야 안에 포함되므로 합산하지 않는다. 개선 후 동일 조건의 profile 비교로 해석하지 않는다.

구간 분해의 근거는 별도 `diagnostic-before/`의 유효1회다. 후속 `profile-final/`은 before부터 발행 한계를 넘어 중단했고 개선 효과 비교에 사용하지 않았다. 새 Core 누적 계수는 기본 송신 경로에 포함된 비용이며 독립 enable/disable A/B로 분리하지 않았다. 계측 비용을0으로 가정하지 않으며 새 계수의 비용도 전후 CPU에 포함된다.

`CUserMgr::GetChannelClients`는 같은 채널 callback 또는 전역 배타 구간에서만 span을 빌린다. 소속 변경은 기존 전역 배타 구간, 슬롯 구조의 크기는 초기화 후 고정이다. 호출5곳의 로그인/채널 채팅/채널 이동/부가 전역 기능과 시야 갱신 경계를 검토했다. span을 다른 작업에 저장하지 않는다. `CViewList`는 임시 near/old 집합 대신 기존 membership을 읽고 바꾸며 재사용 수신자 vector를 구성한다. 거리30·3D 판정을 유지하고 불필요한 pow/sqrt를 제거했다. 별도 공간 분할과 전체 후보 순회의 제거를 완료한 것은 아니다.

`CPacketSender::SendMovePackets`는 관찰자별 move_time을 유지한 frame 목록을 준비한다. `BasicSession::SendMany`는 pool에서 context를 준비한 뒤 `IocpService::SendMany`에 한 묶음으로 넘긴다. 제출된 context는 worker만 반환하고, 거부/병합 후보만 호출자가 반환한다. pending이 이미false가 되었더라도 명시적 submitted 상태를 기준으로 중복 반환을 피한다.

`QueueSend`는 같은 연결·key의 아직 native 배치에 들어가지 않은 이동만 대체한다. 주기 본인·주변 좌표는 같은 상태 묶음이며, 입력 즉시 응답·방향0·일반 송신은 병합 색인을 비우는 경계다. `IssueSend`는 native 배치에 포함되는 context를 색인에서 제거하고 기존 부분 송신·배치 완료·실패·취소를 유지한다. `move A1 → REMOVE → ADD → move A2`는 서로 병합하지 않는다. 현재 게임 서버는 일반 Send 경로를 유지하며 최신 상태 병합을 사용하지 않는다. wire layout·서버 권위·기존15ms 예약/입력 FIFO·generation 정책은 유지한다.

추가 Core 관측 `send_queue.submissions/submit_locks/coalesced`는 각각 거부 전의 유효 논리 제출 시도/실제 제출 잠금 획득/미제출 상태 대체의 프로세스 누적 수다. context count와 별개이고 native 완료 bytes/frames와도 다르다. reporter→API→저장 원시 snapshot의 기존 선택 필드로 전달한다. 재시작 시0으로 시작하며 구버전의 누락은 미수집으로 남긴다. `coalesced=0`인 구간의 개선을 병합 효과로 설명하지 않는다. 결합 변경의 각 요소에 대한 독립 A/B 기여도는 미측정이다.

## 조건·재현·식별

Release x64 LOCAL_TEST·DB 없음·worker4·headless·매회 서버 재시작·5초 워밍업/20초 측정·250ms 고정 입력·seed1~5의 전후 교대다. 실제 channel_population과 소유권 위반을 확인한다. `perf-lobby-load`의 입력은 기존 perf-lobby와 같고, 측정 구간 뒤 기존20초 settle 한도와 주변 최종 좌표 대조만 추가한다. 대기열 정리는 입력 처리 수·미실행 패킷0·송신 큐0인 서로 다른 reporter3표본을 요구한다. 전체 중간 상태에 대한 애플리케이션 ACK나 GUI 렌더링 확인은 아니다.

동일한 입력/배정/seed가 동일한 실제 월드 좌표·방송 프레임 수를 뜻하지 않는다. 현재 이동은 실행 시각의 경과 시간으로 적분하므로 지연에 따라 최종 근거리 쌍 수가 달라질 수 있다. 실제 nearby_stop_checks와 전송 frames/s를 함께 보존한다. 낮은 CPU만으로 동일한 시뮬레이션 작업량이 더 빨라졌다고 해석하지 않는다. 입력 sequence/timestamp·클라이언트 예측/보간과 네트워크 상태 발행 주기 분리는 후속이다.

더미 p99 발행 지연>250ms 또는 CPU≥0.9코어는 발생기 한계다. 기능/종료 실패 시 상위 부하 증원을 멈추고 실패 원본을 보존한다. 운영 입장 상한은 기존 LOCAL_TEST 설정으로 풀고 측정용 채널 수/정원으로 실제 분포를 고정한다. 더 많은 인원과 장시간의 최대 수용량을 이번 고정 부하 검사로 확정하지 않는다.

```powershell
python scripts/Measure-LobbyMovementLoad.py capture --stage before --output artifacts/logs/<새 경로>/before
# 구현 후 Release 빌드와 기능 검사
python scripts/Measure-LobbyMovementLoad.py capture --stage after --output artifacts/logs/<새 경로>/after
python scripts/Measure-LobbyMovementLoad.py compare --before artifacts/logs/<새 경로>/before --after artifacts/logs/<새 경로>/after --output artifacts/logs/<새 경로>/comparison --distributions 4x32 1x128 4x64 --repeats 5
```

현재 근거는 Git 제외 `artifacts\logs\lobby-load-20261022\comparison-final`와 선택한 supplement/profile 경로다. metadata에 입력 데이터35파일·코드/도구 snapshot·EXE SHA256·기준 commit·diff를 보존하고 실행 중 변화를 검사했다. before는 변경 전 별도 보존 실행 파일이며 동일한 현재 관측 도구/시나리오로 실행했다. before manifest의 과거 Python 소스를 실행했다는 뜻은 아니다. 비교용 tool-snapshot이 양쪽에 공통이다.

| 실행 파일 | before SHA256 | after SHA256 |
|---|---|---|
| Lobby_Server.exe | `48f73df40a3e7dc4f0b57cfaa40fb7fcc7612852851258a2c89613400d557e80` | `ce3f0fde5b676db0a150abd224dd95fcd728430e89f93dc6030a287cfbf0157c` |
| Game_Server.exe | `90fdbc521a0788e185602fd7d8570d3957c2917f4b403ffa732788b57b56d890` | `0c399b1f5ae05924c5ab3f81906a2c37984821ad197bb2e3cb7530298cfb554c` |

## 검증과 남은 문제

실제 환경은 Ryzen5 7500F(6코어/12논리 코어), Windows11 Home10.0.26200, 균형 전원, 물리 RAM 약32GiB이며 `machine.json`에 보존한다. 외부 프로세스 부하를 전용 장비로 격리한 측정은 아니다. 발행 지연을 특정 잠금/OS/외부 부하 하나로 단정하지 않는다.

Debug/Release 서버 증분 빌드와 각 Core1764검사·Protocol110종/106상수 ABI, Python54검사, 에이전트 환경 정적229소스 검사를 통과했다. 증분 빌드 결과를 전체 rebuild의 경고0이나 전체 GUI 플레이 검증으로 확대하지 않는다. Release 실제 통합은 기존 네트워크12종·4인 매칭/로딩 전환(보스4/5)·초기화 실패4종을 통과했다. 로그는 `lobby-load-final-{build,core,debug-build,debug-core,integration,python}-20261022.log` 및 관련 통합 요약에 보존한다.

`final-functional/`의 이동 회귀는 분할 입력·본인/관찰자 최종 정지·200개 입력 응답 순서·이동 중 재접속10회, 시야 회귀는 정지 이웃 초기 좌표·정지 관찰자 이탈 REMOVE·재진입 ADD/위치/정지를 통과했다. `final-channels/`의9종 회귀는 채널 경계/정원·종료·이동 중 채널 전환13회·두 채널 동시200입력·전체 채팅·DB 없는 요청·교차 채널 매칭/취소·잘못된 역할·legacy dummy 정책을 확인했다. 레거시 dummy 추가 frame은 기존 일반 송신을 유지한다.

`before-visibility/visibility.json`은 보존 before EXE에서 정지 이웃 초기 좌표 누락을 실제 재현한 의도된 실패다. 새 시야 회귀를 준비할 때의 `new-functional/`·`new-functional-retry/` 실패는 X축 경로가 지형에 막힌 것과 테스트 subclass의 배정 조회 누락이었다. NavMesh의 통행 가능한 Z축 경로와 실제 SC_CHANGE_CHANNEL 응답을 사용해 수정한 뒤 최종 회귀에 통과했고 원본도 보존했다. 서버 timeout이나 거리 기준을 완화하지 않았다.

`final-functional/backpressure.json`의17명 검사에서 관찰자 한 명의 수신을15초 멈췄다. 전체 Core coalesced가3177건 증가했고 송신 대기 표본 최고17건·socket별 최고17건, 재개 후 가까운16명의 최종 좌표/정지가 일치했다. 이는 제한된 실패 경로 회귀이며 실제 최대 동접이나 느린 모든 연결의 안전한 상한을 입증하지 않는다.

정상 종료는 로그의 pending=0/sockets=0/leased=0과 프로세스 종료 성공을 함께 검사했다. 레이스 검출기로 전체 공유 데이터의 무경합을 증명한 검사는 아니다. 현재 채택한25회는 기능/종료 모두 통과했지만, 중단된1회는 성능 비교에 포함하지 않는다. 개선 요소들의 독립 A/B 기여도는 측정하지 않았다.

측정 당시 Archify 구현도는 showcase9/9·오류/경고0,4개 viewport containment와 작은/큰 화면의 light/dark PNG4장을 직접 확인했다. 후속 시야 잠금 제거를 반영한 현재 구현도는 별도 validate/deliver를 수행하며 최신 receipt와 시각 검수 범위를 README에 기록한다. HTML 보고서의 전체 브라우저 검수는 browser URL 보안 정책이 file://를 차단해 미수행이다. 우회 접속은 하지 않았다. 보고서의 생성 그래프는 직접 확인했고 HTML 구조·로컬 링크·그림 byte와 원시 수치의 일치를 별도 정적 검사한다. GUI 가로 넘침/배치 검수를 통과했다고 주장하지 않는다.

정지 관찰자 REMOVE 누락과 정지 이웃 초기 좌표 미전달은 기존 코드에서 확인해 수정하고 실제 회귀로 확인한다. 전체 슬롯 순회는 후속 Cell 변경에서 대체했다. 밀집 N² 방송·큰 묶음의 공정성·일반 제어 패킷을 포함한 전체 송신 bytes 상한/느린 연결 정책은 후속이다. 프로파일 켬/끔 비교는 별도 조건으로 구분하며 전용 부하 발생기·장시간 안정성·운영 DB/블록체인·클라이언트 보간/화면 품질은 미검증이다.
