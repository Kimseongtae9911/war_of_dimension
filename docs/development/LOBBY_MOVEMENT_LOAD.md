# 로비 Cell 전후 실측·I/O 정리 원인 근거

[HTML 보고서](LOBBY_MOVEMENT_LOAD.html) · [이전 송신 개선 수치](LOBBY_MOVEMENT_LOAD_INITIAL.md) · [Cell 구현 이유](../diagrams/lobby-movement-load/README.md) · [I/O 계측/정리 흐름](../diagrams/lobby-io-cleanup/README.md)

## 1. 결과

Cell 배치의 CPU 절감은 확인되지 않았다. 지연·실제 갱신량과 증가한 CPU·송신 비용을 함께 판단해야 한다.

Cell 전(before)은 시야 락 제거까지 반영한 보존 EXE, 후(after)는 Cell+dirty 배치 EXE다. 기존 초기 송신 개선 전후 수치와 별개다.

요청 30회 중 실행 30회 · 기능/종료 실패 0회 · 생성기 한계 0회 · 유효 비교 30회. 4x32: 5/5쌍 / 1x128: 5/5쌍 / 4x64: 5/5쌍.

## 2. 원인과 해석

Cell의 실제 CPU 비용은 후보 재사용·쌍 판정 감소만으로 결정되지 않는다. 전원 근거리인 이번 조건에서는 후보가 거의 줄지 않고 dirty 큐/셀 캐시/이전 시야 합치기 비용이 생긴다. 동시에 실제 갱신 수와 발행 프레임 수도 달라진다. 지연 감소·갱신 증가와 CPU 증가를 함께 표시하며, 특정 요소의 CPU 기여도를 분리했다고 주장하지 않는다. Cell 자체가 항상 느리거나 분산 배치에서도 항상 빠르다고 일반화하지 않는다.

정리 재현의 주원인은 완료된 DisconnectEx 소켓의 연결 상태 누락이다. `m_disconnecting`은 native 연산 완료 때 false가 되지만 핸들은 재사용용으로 유효하다. 기존 Send 검사는 이를 연결 가능한 상태로 오인해 REMOVE를 WSASend에 제출했고 10057로 즉시 실패했다. 코드·원인 계측·수정 후 대조와 실제 핸들 재수락 회귀로 확인했다.

관측 한계로는 `io_errors`가 오류 **개별 context 완료**를 세는 점도 있다. Disconnect/Close는 대기 중 Send를 ERROR_OPERATION_ABORTED로 완료시키고, native batch의 나머지도 개별 완료로 전달한다. 관찰자 정리의 REMOVE가 상대의 동시 종료와 겹치는지는 별도 계측의 frame_type/origin/시각으로 확인한다. 과거1,955건은 코드별 기록이 없어 소급 분류 불가다. 이번 재현의 실제 표를 근거로 원인을 설명한다. 모든 reset을 정상으로 분류하거나 기존 합계를 낮추지 않는다.

## 3. 구현·계측 계약

Cell은 채널 소유30크기 XZ 셀·주변8셀·최종3D≤30·이전 시야 합집합·dirty 쌍 한 번 판정이다. 추가 고정 타이머를 넣지 않고 채널 큐의 후속 flush 하나로 모은다. 상태 적분·입력 ACK·일반 패킷 경계·부분 Send·context 수명을 유지한다. 모든 유저가 가까우면 방송량 N²는 남는다.

I/O 분류는 성능 측정 종료 후 별도 진단 빌드에 추가했다. 새 `io_error_details`는 code/operation/origin/frame_type/teardown/service_stopping/count/first_epoch_ms/last_epoch_ms, 최대64조합과 overflow다. 오류 경로만 상세 집계하고 기존 `io_errors`는 유지한다. source origin은 native / submission / queued_cancel / batch_fanout / local_rule다. frame_type은 Send 길이 prefix가 맞는 공개 header byte만 읽고 수신 payload·이름·socket 식별자는 기록하지 않는다. teardown은 완료를 전달하는 시점의 로컬 상태로 원격 종료 시작 시각을 뜻하지 않는다.

수정은 `m_connectionEnded`를 Disconnect 시작에 설정하고 완료 뒤에도 유지한다. 새 Accept/Connect 성공 때만 해제하며, Send/Receive/중복 Disconnect는 그 전까지 거부한다. `send_queue.rejected_ended`는 기존 유효성 검사는 통과했지만 완료된 종료 연결이라 거부한 Send 수다. in-flight disconnect 때의 기존 거부는 여기에 포함하지 않는다. context의 완료/풀 반환과 wire는 유지한다.

두 EXE는 새 상세 계측과 종료 상태 수정 이전의 보존본이다. 새 계측의 독립 CPU 비용은 이 성능 표에 포함하지 않았다. 비교 중 코드/관측 도구/자산 hash를 매 실행 후 확인하고 이후 변경과 섞지 않았다.

## 4. 실제 측정

Release x64 LOCAL_TEST·DB off·worker4·headless·5초 warmup/20초 measure/250ms 입력·매회 재시작·seed1~5·전후 교대. CPU는 전체 논리 코어 정규화%, 지연은 각 실행 histogram p99 bucket 상한ms, peak는 reporter 표본 최고이며 절대 최고가 아니다. 표는 실행별 중앙값[최소,최대]이며 percentile 자체를 합성한 전체 percentile이 아니다. 실제 집계 구간은 reporter uptime 차분으로20초와 약간 다를 수 있다.

실측 호스트는 AMD Ryzen 5 7500F 6코어/12논리 프로세서·Windows다. `cpu.json`과 metadata의 platform을 보존했다. 전원 계획은 측정 후 관측만 보존했으며 전체 구간 고정을 증명하지 않는다. 외부 부하 발생기로 분리한 결과가 아니다.

실제 동작 분포·입력 처리·final stop/nearby·3개 clean reporter 표본·종료 자원을 검사한다. 생성기 p99>250ms 또는 한 코어90% 이상이면 중단하며 실패/미실행을 숨기지 않는다. 같은 PC의 생성기/관측기 영향을 완전히 분리한 최대 처리량 측정이 아니다. 동일 입력/seed라도 시간 적분 때문에 실제 좌표·최종 근거리 쌍·발행량은 다를 수 있다.

| 조건 | 지표 | before 중앙값 [최소,최대] | after 중앙값 [최소,최대] |
|---|---|---|---|
| 4x32 | cpu_percent | 10.5696701 [10.1232547, 11.5404407] n=5 | 14.1676721 [12.6032121, 14.6381266] n=5 |
| 4x32 | packet_p99 | 16.384 [16.384, 16.384] n=5 | 16.384 [16.384, 131.072] n=5 |
| 4x32 | gap_p99 | 65.536 [65.536, 65.536] n=5 | 65.536 [65.536, 131.072] n=5 |
| 4x32 | tick_delay_p99_ms | 32.768 [32.768, 32.768] n=5 | 32.768 [32.768, 65.536] n=5 |
| 4x32 | movement_updates_per_s | 2163.05837 [2060.05086, 2225.42085] n=5 | 2940.82483 [2902.21806, 3053.48427] n=5 |
| 4x32 | send_frames_per_s | 69716.7443 [66388.6957, 71565.5535] n=5 | 93552.0131 [90709.411, 97879.0113] n=5 |
| 4x32 | send_queue_peak | 2747 [2319, 2947] n=5 | 4589 [3583, 5073] n=5 |
| 4x32 | private_mib | 38.9648438 [37.2773438, 39.7617188] n=5 | 39.9414062 [39.8671875, 40.140625] n=5 |
| 4x32 | packets_per_s | 512.140312 [511.442063, 512.364972] n=5 | 511.893632 [511.787309, 513.172967] n=5 |
| 4x32 | jobs_per_s | 2675.19868 [2571.54721, 2737.56649] n=5 | 3888.88889 [3796.97725, 4025.75553] n=5 |
| 4x32 | coalesced_per_s | 4.11071526 [0, 153.259856] n=5 | 958.762887 [319.347804, 3359.3539] n=5 |
| 4x32 | observer | 34.5653529 [31.9954784, 37.5987475] n=5 | 37.0360744 [34.4148659, 39.7252633] n=5 |
| 1x128 | cpu_percent | 11.8267269 [11.5504516, 14.1956992] n=5 | 18.4054421 [18.0390401, 20.1276513] n=5 |
| 1x128 | packet_p99 | 262.144 [262.144, 524.288] n=5 | 65.536 [65.536, 131.072] n=5 |
| 1x128 | gap_p99 | 262.144 [262.144, 524.288] n=5 | 131.072 [65.536, 131.072] n=5 |
| 1x128 | tick_delay_p99_ms | 262.144 [262.144, 262.144] n=5 | 131.072 [65.536, 131.072] n=5 |
| 1x128 | movement_updates_per_s | 921.081496 [784.918501, 1069.90534] n=5 | 1741.76965 [1704.2941, 1769.99451] n=5 |
| 1x128 | send_frames_per_s | 112944.719 [101037.484, 126281.754] n=5 | 190612.233 [188860.525, 195356.536] n=5 |
| 1x128 | send_queue_peak | 18674 [8434, 21841] n=5 | 23226 [19470, 23486] n=5 |
| 1x128 | private_mib | 56.2734375 [54.5859375, 59.5859375] n=5 | 60.3476562 [59.2734375, 60.8789062] n=5 |
| 1x128 | packets_per_s | 511.971947 [505.981483, 512.924647] n=5 | 511.760735 [505.540318, 519.155933] n=5 |
| 1x128 | jobs_per_s | 1433.85982 [1297.84315, 1575.88682] n=5 | 2271.83508 [2234.43585, 2292.70433] n=5 |
| 1x128 | coalesced_per_s | 5863.33224 [0, 11741.9497] n=5 | 32317.8953 [28659.1723, 35318.4312] n=5 |
| 1x128 | observer | 67.666684 [57.3737453, 68.2779948] n=5 | 54.4916706 [52.4514134, 57.371462] n=5 |
| 4x64 | cpu_percent | 35.6866226 [34.9146049, 37.8609838] n=5 | 36.0082305 [34.6102612, 36.3235685] n=5 |
| 4x64 | packet_p99 | 32.768 [16.384, 32.768] n=5 | 32.768 [32.768, 32.768] n=5 |
| 4x64 | gap_p99 | 65.536 [65.536, 65.536] n=5 | 65.536 [65.536, 65.536] n=5 |
| 4x64 | tick_delay_p99_ms | 32.768 [32.768, 32.768] n=5 | 32.768 [32.768, 32.768] n=5 |
| 4x64 | movement_updates_per_s | 9179.93744 [8437.70267, 9432.93653] n=5 | 7946.16272 [7574.99863, 8337.28135] n=5 |
| 4x64 | send_frames_per_s | 171933.238 [118505.133, 193940.899] n=5 | 181664.945 [172643.951, 194551.352] n=5 |
| 4x64 | send_queue_peak | 33887 [31690, 36767] n=5 | 37451 [28756, 42674] n=5 |
| 4x64 | private_mib | 72.4882812 [72.1679688, 73.2304688] n=5 | 74.2539062 [73.0625, 74.6992188] n=5 |
| 4x64 | packets_per_s | 1025.17966 [1011.80216, 1038.8243] n=5 | 1025.68606 [1024.72994, 1033.44867] n=5 |
| 4x64 | jobs_per_s | 10199.3193 [9450.72822, 10457.8419] n=5 | 9308.85019 [8894.37586, 9818.33635] n=5 |
| 4x64 | coalesced_per_s | 417404.983 [406350.57, 470549.102] n=5 | 342088.832 [305175.317, 360596.918] n=5 |
| 4x64 | observer | 47.5752095 [40.0949228, 50.0369803] n=5 | 51.662822 [50.4661414, 51.7663962] n=5 |

| 조건 | seed | stage | 유효 페어 | 기능/종료 | 생성기 한계 | CPU % | 패킷 p99 ms | 주변 정지 대조 | 최종 raw io_errors |
|---|---|---|---|---|---|---|---|---|---|
| 4x32 | 1 | before | True | True | False | 10.38 | 16.384 | 3968 | 1915 |
| 4x32 | 1 | after | True | True | False | 14.17 | 16.384 | 3968 | 1975 |
| 4x32 | 2 | after | True | True | False | 12.86 | 131.072 | 3968 | 1930 |
| 4x32 | 2 | before | True | True | False | 11.34 | 16.384 | 3968 | 1962 |
| 4x32 | 3 | before | True | True | False | 11.54 | 16.384 | 3968 | 1955 |
| 4x32 | 3 | after | True | True | False | 12.60 | 16.384 | 3968 | 1939 |
| 4x32 | 4 | after | True | True | False | 14.34 | 16.384 | 3968 | 1935 |
| 4x32 | 4 | before | True | True | False | 10.12 | 16.384 | 3968 | 1972 |
| 4x32 | 5 | before | True | True | False | 10.57 | 16.384 | 3968 | 1985 |
| 4x32 | 5 | after | True | True | False | 14.64 | 16.384 | 3968 | 1985 |
| 1x128 | 1 | before | True | True | False | 14.20 | 524.288 | 16256 | 8058 |
| 1x128 | 1 | after | True | True | False | 19.08 | 65.536 | 16256 | 7946 |
| 1x128 | 2 | after | True | True | False | 20.13 | 131.072 | 16256 | 7992 |
| 1x128 | 2 | before | True | True | False | 11.83 | 262.144 | 16256 | 7947 |
| 1x128 | 3 | before | True | True | False | 12.49 | 262.144 | 16256 | 7976 |
| 1x128 | 3 | after | True | True | False | 18.34 | 65.536 | 16256 | 8009 |
| 1x128 | 4 | after | True | True | False | 18.41 | 65.536 | 16256 | 8038 |
| 1x128 | 4 | before | True | True | False | 11.55 | 262.144 | 16256 | 7902 |
| 1x128 | 5 | before | True | True | False | 11.67 | 262.144 | 16256 | 7962 |
| 1x128 | 5 | after | True | True | False | 18.04 | 131.072 | 16256 | 8059 |
| 4x64 | 1 | before | True | True | False | 35.87 | 16.384 | 16128 | 8026 |
| 4x64 | 1 | after | True | True | False | 36.01 | 32.768 | 16128 | 8036 |
| 4x64 | 2 | after | True | True | False | 36.04 | 32.768 | 16128 | 8065 |
| 4x64 | 2 | before | True | True | False | 35.69 | 16.384 | 16128 | 8016 |
| 4x64 | 3 | before | True | True | False | 34.91 | 32.768 | 16128 | 8030 |
| 4x64 | 3 | after | True | True | False | 34.61 | 32.768 | 16128 | 8020 |
| 4x64 | 4 | after | True | True | False | 36.32 | 32.768 | 16128 | 8050 |
| 4x64 | 4 | before | True | True | False | 35.09 | 32.768 | 16128 | 8055 |
| 4x64 | 5 | before | True | True | False | 37.86 | 32.768 | 16128 | 8025 |
| 4x64 | 5 | after | True | True | False | 35.28 | 32.768 | 16128 | 8018 |

원시 실행/실패/phase/자산/도구/source snapshot은 Git 제외 `artifacts\logs\lobby-cell-comparison-20261022\comparison`에 보존했다. before의 보존 EXE와 변경 전 원본 파일은 시야 락 제거 단계 fingerprint로 검증했다. 테스트/프로젝트의 Cell 전용 선언만 제거해 snapshot을 복원했고 해당 변경은 서버 성능 로직이 아니다. 원래 전체 Git diff를 재구성했다고 주장하지 않는다.

```json
{
  "before": {
    "Lobby_Server.exe": "550ad2fba95c3b09cc77c9e0fe9b9cc33efae995c88715a067c8d5b04c2a94c6",
    "Game_Server.exe": "0c399b1f5ae05924c5ab3f81906a2c37984821ad197bb2e3cb7530298cfb554c"
  },
  "after": {
    "Lobby_Server.exe": "f7192337e7670cbc9bd47e223a042b30b6051f6878b5e0430ff2c20eec514b29",
    "Game_Server.exe": "0c399b1f5ae05924c5ab3f81906a2c37984821ad197bb2e3cb7530298cfb554c"
  }
}
```

재현:

```powershell
python scripts/Measure-LobbyMovementLoad.py compare --before artifacts/logs/lobby-cell-comparison-20261022/before --after artifacts/logs/lobby-cell-comparison-20261022/after --output <새 결과 폴더> --distributions 4x32 1x128 4x64 --repeats 5
python scripts/Build-LobbyCellReport.py --results artifacts/logs/lobby-cell-comparison-20261022/comparison --diagnostics artifacts/logs/lobby-cell-comparison-20261022/diagnostics
```

### 별도 I/O 원인 재현

one-leave: 참가자8명, 살아 있는 관찰자7명 REMOVE 검증, 해당 구간 오류 완료0건.

bulk-close: 참가자128명, 수정 전 오류 완료1952건(10057 Send/REMOVE=1950), 수정 후 오류 완료0건(10057 Send/REMOVE=0), 종료 연결 Send 사전 거부1966건. 원본 pre/post snapshot과 클라이언트 종료 시작 시각은 `artifacts\logs\lobby-cell-comparison-20261022\diagnostics`의 각 result.json에 있다. 이 진단 빌드는 Cell A/B 성능 수치에 합산하지 않는다.

비동기 종료 순서에 따라 발생 수가 달라지므로 사전 거부1966개와 수정 전 실패1950개가 같은 개별 프레임이라는 뜻은 아니다. 전후 one-leave는 모두7명의 살아 있는 관찰자가 REMOVE를 받고 오류0이었다.

| code | operation | origin | frame_type | teardown | service_stopping | count | first_epoch_ms | last_epoch_ms |
|---|---|---|---|---|---|---|---|---|
| 10057 | send | submission | 3 | False | False | 1950 | 1792682182252 | 1792682182287 |
| 64 | receive | native | -1 | False | False | 2 | 1792682182252 | 1792682182252 |

오류 의미의 공식 근거: [Microsoft CancelIoEx](https://learn.microsoft.com/en-us/windows/win32/api/ioapiset/nf-ioapiset-cancelioex), [Winsock 오류 정의](https://learn.microsoft.com/en-us/windows/win32/winsock/windows-sockets-error-codes-2), [Win32 64 정의](https://learn.microsoft.com/en-us/windows/win32/debug/system-error-codes--0-499-). 취소 요청은 완료가 아니며 취소·성공·다른 실패를 실제 완료 결과로 구분한다.

재현은 DB 없는 실제 서버를 시작한 뒤 `python tools/server_lab/tests/lobby_cleanup.py --mode one-leave --output <결과 경로>` 또는 `--mode bulk-close`로 실행한다. 상세 계측이 없는 서버를0으로 처리하지 않고 실패한다. worker4·4채널×32명 bulk-close,8명 one-leave에서3개 clean reporter 표본을 확인한 후 종료한다. 두 단계 EXE의 실제 진단 로그·서버 최종 raw·원본 snapshot을 보존했다.

### 최종 수정 빌드와 회귀

- Debug/Release 서버 빌드·Core 각각13,586검사·Protocol ABI110종/106상수 PASS. 종료 후 소켓 재수락·송수신, 오류 원인 구분·64조합 상한과 overflow·기존 개별 완료 합계 보존을 포함한다.
- Release 실제 TCP 시야4종·이동3종·채널11종, 네트워크12종·boss4/5 매칭/로딩·초기화 실패4종 PASS. 관련 실행 모두 pending/sockets/leased=0이다.
- Python54검사·정적 에이전트 환경230소스 PASS. 로그는 상위 경로의 final-*와 checks-*.json에 보존했다.
- 새 재사용 회귀의 최초 구성은 상대 소켓을 열린 채 DisconnectEx 완료를 기다려30초 timeout이었다. 실제 로비 종료 순서대로 상대 Close를 먼저 수행하도록 테스트를 고쳤고 기존 제한시간에서 통과했다. 임시 추적은 제거했다. 런타임 timeout을 완화하거나 실패를 성능 표에서 제외한 것이 아니다.
- 이번 증분 빌드 로그에 새 경고가 없지만, 기존 프로젝트/외부 코드 경고를 모두 해소했다고 주장하지 않는다. Debug 실제 서버 기능 회귀는 앞선 Cell 단계 이력이며, 최종 종료 상태 수정은 Debug Core와 Release 실제 TCP로 확인했다.

Cell 후(after)의 visibility_delta는 배치/dirty 처리/셀 주변 조회/후보 방문/쌍 평가의 측정 구간 누적 차분이며 각 report.json에 보존했다. before에는 이 키가 없으며0으로 보정하지 않는다. 실제 tick_delay_p99_ms는15ms 목표 대비 초과 분포이고 gap_p99는 갱신 간격이다. 개별 클라이언트의 상태 도착 지연이나 별도 flush 대기는 직접 계측하지 않았으므로 tick 지연을 종단 응답 지연으로 해석하지 않는다.

## 5. 추가 발견·검증 제한

밀집 구간의 CPU/발행 증가, 큰 송신 묶음의 공정성·큐 상한, 적분/관측/발행 주기 분리, 분산 위치의 별도 실제 서버 조건을 후속 검토한다. 현재 측정만으로 Cell rollback/채택을 자동 실행하지 않는다. 최대 동접·장시간·GUI·운영 DB·클라이언트 보간 품질·원인 계측의 독립 오버헤드는 미검증이다.

Cell의 TickProfile.lobby_view는 독립 flush Frame이므로 이전 Move 안의 total frame 수와 귀속을 섞지 않는다. 본 비교는 profile OFF다. 추가 profile 진단이 있으면 별도 조건으로 기록한다.

기존 file:// 접근 정책 차단을 우회하지 않아 최신 HTML/구조도의 전체 브라우저 배치 검수는 미수행이다. 그림/수치/단위/로컬 링크/HTML 구조는 별도 정적 검사한다. 커밋/push는 요청받지 않았다.
