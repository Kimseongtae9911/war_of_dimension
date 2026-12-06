# 채널당 200명·채널 수 확대 측정

2026-11-02 · [HTML 보고서](LOBBY_CHANNEL_200.html) · [수치·환경·소스 근거](evidence/lobby-channel-200-20261102/result.json)

채널당 200명의 안정 수용량은 미확정이다. 2x200까지 측정했으며 생성기 한계로 종료했다.

## 조건과 판정

- 복구된 `codex/lobby-movement-load` 소스의 Release x64 LOCAL_TEST·DB off, worker4, 프로파일 OFF·기존 계측 ON.
- 1/2/4/8채널×200명, 조건별 5회·seed1~5를 계획. 매회 재시작·5초 warmup/20초 measure/250ms 입력.
- 입력/이동/송신 p99 histogram bucket 상한 ≤16.384/32.768/16.384ms. 누락·빈 표본·overflow는 실패.
- 기준 확인에서는 지연 미달도 중단 조건이다. 단일 채널 미달 후, 사용자 요청인 채널 증가의 영향을 확인하기 위해 별도 확대 진단을 수행했다. 지연 미달은 기록하고 수용량 판정에는 사용하지 않는다.
- 두 검사 모두 생성기 p99>250ms 또는 observer 한 코어90% 이상, 기능/계측/종료 실패에서는 해당 실행을 보존하고 반복·증원을 중단한다.
- 각 실행의 실제 채널 인원·native decoder·주변 최종 정지·settlement·소유권 위반·종료 pending/sockets/leased를 확인한다.
- 이전256명은 4×64명이다. 1×200명과 동등한 부하가 아니며 기존 수치를 새 결과에 합치지 않았다.

## 결과와 범위

총 5회 실행, 기능/정리 5/5회, 지연 3/5회 통과. 주변 정지 238,800건.

입력 대기가 가장 나쁜 실행 2x200 #1은 27,600표본 중 8,316개(30.13%)가 16.384ms를 넘었다. 평균 입력 대기는 10.374ms로, 평균만 보면 이 꼬리 지연이 드러나지 않는다.

측정 구간 I/O 오류·작업 실패는 0건. 종료 포함 I/O 오류 579건은 각 서버의 code/operation/first/last 시각을 보존하고 모두 cleanup 시작 이후임을 대조했다. 실행별 최종 pending/sockets/leased=0과 stopped=true를 확인했다.

기준 확인 중단: `latency-limit`. 확대 진단 중단: `generator-limit`. 5회 통과 구성: `없음`.
실행별 원시 report/시계열/서버 로그와 소스 snapshot은 Git 제외 `artifacts/logs/lobby-channel-200-20261102`에 보존했다. source/EXE/tool/asset hash와 commit·미커밋 diff hash는 근거 JSON에 포함한다. 확대 진단에서는 생성기 한계가 나타났으므로 해당 지연을 서버 단독 한계로 확정하지 않는다.

이동 간격은 서버 계산 간격, 송신 대기는 context 최초 enqueue→첫 native batch이며 RTT/화면 지연과 다르다. latest 병합은 최초 시각을 유지한다. 표는 실행별 p99 상한의 중앙값/범위이며 전체 통합 p99가 아니다. 계측 ON/OFF 비용, 원격망/운영 DB/GUI/장시간/최대 처리량은 검증하지 않았다. 서버 알고리즘과 운영 상한은 변경하지 않았으며 원인별 기여도·성능 개선률은 주장하지 않는다.

## 재현

```powershell
./scripts/Build.ps1 -Module Servers -Configuration Release
./scripts/Build-ServerLabDecoder.ps1
python scripts/Measure-LobbyMovementLoad.py capture --stage after --output <new-snapshot>
python scripts/Measure-LobbyMovementLoad.py compare --before <new-snapshot> --after <new-snapshot> --output <new-results> --distributions 1x200 2x200 4x200 8x200 --repeats 5 --after-only --latency-gates
# 별도 확대 진단: 지연 미달은 보존하고 기능/생성기 한계에서 중단
python scripts/Measure-LobbyMovementLoad.py compare --before <new-snapshot> --after <new-snapshot> --output <new-diagnostic> --distributions 2x200 4x200 8x200 --repeats 5 --after-only
python scripts/Build-LobbyChannelScaleReport.py --input artifacts/logs/lobby-channel-200-20261102
```

기존 출력을 덮어쓰지 않고 snapshot 이후 측정 중 소스/도구를 변경하지 않는다. 보고서 도구는 근거 루트의 snapshot, machine.json, scale, expansion-diagnostic를 읽는다. 보고서 생성에는 matplotlib가 필요하며 이번에는 기존 `.runtime/report-venv/Scripts/python.exe`를 재사용했다. HTML 브라우저 검수 결과는 작업 목록에 기록한다.
