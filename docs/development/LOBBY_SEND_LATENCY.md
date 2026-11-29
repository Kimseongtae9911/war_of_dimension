# 로비 송신·이동 지연 개선 근거

최종 수치는 [기술별 탭 HTML](LOBBY_SEND_LATENCY.html)에 제시한다. 이 문서는 비교 조건·지표 의미·재현과 한계를 기록한다. [설계 의도](../diagrams/lobby-send-latency/README.md), [송신 비교도](../diagrams/lobby-send-latency/send.html).

## 비교 기준

기준은 셀 쌍 순회·관찰자 참조 재사용까지 적용한 직전 작업이다. 커밋만으로 재현되지 않는 미커밋 상태이므로 소스 snapshot, diff, EXE·도구·자산 hash를 함께 보존했다. 모든 실행은 Windows x64 Release, LOCAL_TEST, DB off, worker4, 동일 지형/프로토콜, 실행별 재시작, 5초 준비/20초 측정, 250ms 이동·정지 입력이다. 채널×정원을 설정하고 실제 채널 인원도 검사한다. 전체 동접만으로 채널 분포를 추정하지 않는다.

중요한 추가 발견: 기존 로비 Release x64는 초기 커밋부터 `/Od`였다. 이번 최종 버전은 `/O2`, 기존 `/fp:precise`, WholeProgramOptimization=false다. 기존 보고서의 Release 표기는 컴파일 최적화 활성화를 의미하지 않았다. 전체 패키지 전후에는 이 설정 수정이 포함되므로 알고리즘만의 개선률로 설명하지 않는다. 동일 코드의 `/Od`→`/O2` 탐색과, 양쪽 `/O2`인 분리 비교를 별도로 보존한다. 게임 서버의 `/Od`는 이번 작업 범위 밖이다.

반복 전후 비교에는 동일한 새 native 수신 도구·DLL을 사용한다. 이전 순수 Python 도구가 먼저 포화된 실행과 최종 서버 성능을 섞지 않는다. 다른 Java/Unity 작업의 호스트 CPU 경합이 관측되어 전체 PC CPU도 저장한다. 사용자 소유 프로세스는 종료하지 않았다. 이 로컬 동시 부하 결과는 운영 서버 수용량 보증이 아니다.

## 사전 판정 기준

| 항목 | 기본 4x32 / 1x128 / 4x64 기준 |
|---|---|
| 입력 작업 대기 p99 bucket 상한 | ≤16.384ms |
| 이동 갱신 간격 p99 bucket 상한 | ≤32.768ms |
| 송신 시작 대기 p99 bucket 상한 | ≤16.384ms |
| 생성기 | 예정 입력 대비 p99≤250ms, observer<0.9코어 |
| 기능 | 이동/최종 정지·주변 정지 전수 대조·채널 인원·소유권 위반0·작업 실패0 |
| 정리 | settlement PASS, 송신/패킷 대기0, 종료 pending/sockets/leased=0 |

기본 조건별 전후 교대5페어/30회를 수행했으나 마지막4x64 개선 후1회에서 입력 대기 p99 상한32.768ms로 목표를 넘었다. 호스트 CPU도77.0%로 상승했지만 결과를 제외하지 않았다. 이후 송신 대기량을 최대8개 수신자 단위로 일괄 조회하도록 수정했다. 2026-10-24 마무리 요청에 따라 최종 수정은 기본 세 조건 각1회로 확인하고 확대 결과와 함께 기록한다. 최종 수정 후5회 반복의 재확정은 후속 과제다. 실패 실행은 삭제하지 않는다. 기능/계측/생성기 실패와 실제 지연 목표 미달을 구분하며 정상 표본의 느린 결과를 임의로 제외하지 않는다.

## 지표를 읽는 방법

- p99는 2배 간격 histogram의 bucket 상한이다. 0.001ms는 첫1μs bucket이며 정확히1μs 또는 네트워크 RTT라는 뜻이 아니다.
- 이동 간격은 서버 이동 계산에 사용한 경과 시간이며 입력 처리에서도 기준 시각이 갱신된다. 클라이언트 수신 간격을 직접 측정한 값은 아니다.
- 송신 대기는 context가 서비스 큐에 들어간 뒤 첫 native batch에 포함될 때까지다. 애플리케이션 계산/버퍼 준비·네트워크·클라이언트 파싱 시간은 포함하지 않는다. 기존 latest 병합 context는 새 payload가 들어와도 최초 enqueue 시각을 유지하므로 개별 최신 패킷의 age와 구분한다.
- `send_queue.frames`와 native batch의 frames는 context 수다. 4KiB 결합으로 protocol frame과 더 이상 같지 않다. `pending_bytes`와 대기 histogram을 함께 비교한다.
- 미완료 payload는 active/부분 전송 context도 전체 길이로 센다. 순수 큐 대기 bytes·실제로 남은 전송 bytes와 다르다. 1초 표본 최고는 순간 최고를 놓칠 수 있다.
- 서버 CPU는 전체 논리 코어 기준, observer CPU는 한 코어 기준이다. CPU 감소만으로 처리량 개선을 선언하지 않고 실제 이동 갱신/s를 함께 본다.
- 프로파일 ON의 wall 누적은 구간이 중첩되어 합산할 수 없다. ON 탐색 수치와 기본 OFF 반복 성능을 분리한다. 높이 판정은 `lobby_height` wall/call을 사용한다.

## 적용 기술과 유지한 계약

1. 수신자별 최대4KiB/제출8개 block으로 context 준비 전 패킷을 합친다. 같은 flush에서 모두 제출하며 다음 주기를 기다리지 않는다. 256B 수신 버퍼·wire·수신자별 순서·최종 정지는 유지한다.
2. 느린 수신자의 미완료 payload64KiB 이상에서는 기존 entity별 latest 병합 경로를 사용한다. 정지/일반 패킷은 barrier다. 64KiB는 전환 기준으로 전체 큐 메모리 상한이 아니다.
3. 고해상도 waitable timer와 알림 event로 예정 시각을 기다린다. 15ms 예약·단일 pending·generation·세션 FIFO·채널 직렬화는 유지한다.
4. 로비 전역 height 후보를 로드 시4개 단위 배열로 배치한다. 원본 첫 hit 순서·float 연산 순서와 높이 보정을 보존하며 예외 조건은 원래 경로로 돌아간다. OBJ와 게임 판정은 변경하지 않는다.
5. 로비 Release `/O2`를 활성화한다. 설정 효과를 별도 기술로 구분한다.
6. native observer는 모든 이동 frame을 검사·기록하면서 Python 호출 횟수를 줄인다. 최대32개마다 event loop에 양보한다. 서버 성능 향상으로 합산하지 않는다.
7. 송신 대기/bytes, 파일 발행 실패·제한 재시도, 호스트 CPU를 도구와 원시 결과에서 조회한다.

## 보존한 탐색과 폐기 후보

원시 근거 루트: Git 제외 `artifacts/logs/lobby-send-latency-20261023/`.

| 경로 | 용도/상태 |
|---|---|
| original / before | 직전 상태 / 공통 송신·발행 계측 기준 snapshot |
| explore-batch | 최초256B 결합이 단일 frame 검증에 걸린 실패; 보존 |
| explore-batch2 / explore-timer / explore-large | 256B 수정·고해상도 timer·4KiB 순차 탐색; 생성기 한계 중단 포함 |
| profile-timer | 큰 비용이 높이 판정과 native 송신에 남는지 분리 |
| explore-simd | 질의마다 gather한 SIMD가 악화되어 폐기한 근거 |
| explore-transposed / profile-transposed | 로드 시 전치 배열로 변경한 탐색·프로파일 |
| explore-optimized | 같은 최신 코드의 `/Od`→`/O2` 탐색 |
| before-optimized / large-optimized | 원본 작업 파일을 건드리지 않은 격리 `/O2` 비교 빌드 |
| profile-optimized / explore-common-o2 | 동일 `/O2`에서 높이 배열 및 전체 로직 기여 분리 |
| backpressure / telemetry-recovery | 실제 느린 수신자·metrics 파일 잠금 회복 재현 |

이 표의 초기 탐색은 대부분1페어이며 최종 반복의 신뢰도와 동일하게 보지 않는다. 생성기 CPU 한계·교체 실패·기능 오류로 중단한 실행을 서버 최대 처리량으로 해석하지 않는다.

## 2026-10-24 최종 조회 개선과 검증 범위

`PendingSendBytes(span<SOCKET>, span<uint64_t>)`는 결과 순서를 유지하며 공통 서비스 잠금을 한 번 획득한다. 기존 수신자별 조회와 동일한 payload 정의다. 잘못된 결과 span 크기·알 수 없는/중복 socket·부분 송신 후 대기0을 추가 검사했다. 최신 Release Core는231,770검사·ABI110종/106상수 PASS다. 이전 Debug231,767검사는 마지막 일괄 조회 변경 이전 결과이므로 구성별 검증을 혼동하지 않는다.

## 검증과 남은 범위

Debug/Release Core 각231,767검사·프로토콜110종/106상수, 실제 로비 시야4/이동3/채널11종을 두 구성에서 통과했다. Release 네트워크12종·boss4/5 매칭/로딩·초기화 실패4종, 실제4개 지형65,840 bit 일치, Python56검사를 통과했다. 느린 수신자 재현은 이동 병합7,748건과 주변16명 최종 정지를 확인했고, 파일 잠금 재현은 Windows 오류5·실패8시도 후 정상 발행 회복을 확인했다. 자원 회수 결과와 누적 I/O 오류는 별개로 기록한다.

Archify는 showcase9/9·오류/경고0으로 validate/deliver했다. 한글 본문과 별개로 고정 Viewer UI는 English 기본값이다. 기존 파일 접근 차단을 우회하지 않아 전체 HTML 브라우저 배치/탭 조작 검수는 미수행이다. 정적 HTML/JS/SVG·수치/링크 검사와 독립 그래프 확인을 구분한다.

운영 DB·원격망·장시간 soak·전체 GUI·race detector·정상 패킷의 hard backpressure cap은 검증/구현 범위 밖이다. 동시 부하와 생성기 한계가 있는 로컬 결과를 절대 최대 동접으로 확장하지 않는다.

## 재현

```powershell
./scripts/Build.ps1 -Configuration Release -Module Servers
./scripts/Build-ServerLabDecoder.ps1
./scripts/Test-ServerCore.ps1 -Configuration Release
./scripts/Test-ServerCoreIntegration.ps1 -Configuration Release -Python <python-path>
python scripts/Measure-LobbyMovementLoad.py capture --stage after --output <new-snapshot>
python scripts/Measure-LobbyMovementLoad.py compare --before <before> --after <after> --output <new-results> --distributions 4x32 1x128 4x64 --repeats 5
python scripts/Measure-LobbyMovementLoad.py compare --before <after> --after <after> --output <new-scale-results> --after-only --distributions 8x32 --repeats 3
```

측정 중에는 snapshot에 포함된 서버/도구/스크립트를 수정하지 않는다. 기존 로그 디렉터리를 덮어쓰지 않는다. 실행 파일 전환은 도구가 수행하고 마지막에는 after EXE를 복구한다. 빌드 설정의 차이도 manifest/source에서 확인한다.

마무리 시점의 마지막 수정본 성능은 `finish/` snapshot과 `finish-checks/`에, 앞선30회는 `final-comparison/`과 `final/`에 구분한다. 전자의1회 확인을 후자의5회 반복 결과로 표현하지 않는다.

### 최종 확인과 반복 확정의 차이

마지막 일괄 조회 수정 후 기본4x32/1x128/4x64 각1회는 모두 기능/생성기/지연 기준을 통과했다. 입력 p99 상한은4.096ms, 서버 이동 간격은32.768ms, 송신 대기는 각각2.048/0.256/8.192ms다. 이때 host CPU는10.1/12.1/18.6%로, 직전4x64 반복의57.3~77.0%보다 낮다. 따라서 마지막 잠금 변경이 미달을 완전히 해결했다고 확정하지 않는다. 동일 동시 부하에서5회 반복 재확정과 계측 ON/OFF 비용 비교는 남겨 둔다.

### 8채널·512명 확대 확인

마지막 수정의8x64 각1회는 기능/생성기/최종 정지32,256건/종료를 통과했다. CPU19.23%(전체12논리코어 기준), 입력 p99 상한2.048ms·서버 이동32.768ms·송신 context 대기1,048.576ms였다. 송신 기준 미달이므로512명을 적정 수용량으로 인정하지 않는다. observer60.18%/한 코어·입력 지각 p99 16ms·host29.26%였으며 생성기 제한으로 중단한 결과는 아니다. `finish-expansion/`에 원시 결과를 보존했다.

표에 집계한 반복30회+마지막3회+확대1회는 기능/종료34/34 PASS, 주변 최종 정지432,128건, 측정 구간 I/O 오류/작업 실패/소유권 위반0이다. 종료 포함 오류344건은 모두cleanup 이후이며995 accept/receive·64 receive·10054 send로 분류했다. 10057은0이다. 파일 교체는GameServer에서1시도 실패 후 회복했고계측 유효성 검사를 통과했다. `final-verification.json`에 그룹별 raw 시각과 자원 회수를 보존했다.

후속: 마지막 조회 수정 후 동일 동시 부하의5회 반복, 마지막 변경의Debug 재검사, 계측 ON/OFF 비용,512명 밀집 송신/완료 비용과context 최초age를 분리한 분석, 게임Release /Od 검토, 원격망/장시간 검증이다. 2026-10-24 사용자의 마무리 요청에 따라 추가 최적화 반복은 종료한다.

최신 서버Release 빌드에는 기존C4305/C4309/C4244/C4101 경고가 남아 있다. Core 최신 검사 로그에는 해당 컴파일 경고가 없었지만 전체 서버가 warning-free라는 의미는 아니다. 운영 DB·전체 게임 플레이와 경고 전체 해소를 검증했다고 주장하지 않는다.

보고서 재생성(원시 근거와 matplotlib 환경 필요):

```powershell
python scripts/Build-LobbySendLatencyReport.py --results artifacts/logs/lobby-send-latency-20261023/final-comparison --final-checks artifacts/logs/lobby-send-latency-20261023/finish-checks --expansion artifacts/logs/lobby-send-latency-20261023/finish-expansion --content artifacts/logs/lobby-send-latency-20261023/report-content.json
```

마지막 서버/도구 소스와Release EXE의hash가 `finish/manifest.json`과 일치함을 확인했다. 보고서는9개 탭·SVG7개·실측PNG2개, 로컬 링크·고유ID·JS문법·모의DOM탭선택/키보드 검사를 통과했다. 두 독립PNG를 확인했고 실제 브라우저 조작 검수는 수행하지 않았다. 소유한 Server Lab/서버는 모두 종료했다.

## 실제 코드와 기술 설명 보강 (2026-10-24)

기술7개 탭에 측정 snapshot 기준 실제 코드16개(발췌별최대12줄)와 실행/동시성/수명/비용 설명을 추가했다. before는 공통 계측 기준, final은 마지막 조회 변경 전 후보, finish는 마지막 수정본이다. 각 코드의 파일/시작줄/snapshot을 표시하며 생략한 함수 전체나 독립 컴파일용 예제라고 표현하지 않는다.

재생성기는 `scripts/lobby_send_technical.py`에서 설명·발췌 위치를 관리하고 원시 snapshot에서 코드를 읽는다. `technical-code-evidence.json`에 source SHA-256·줄·발췌를 남겨 HTML과 원문을 대조한다. 서버 구현·측정 수치·결론은 변경하지 않았다.

- 패킷: 수신자 slot별4KiB, m_touched/m_ready, 제출8개, CopyPackets/pool/native 배치의 복사·소유권, WSASend/socket 경계, 느린 수신자 latest/정지 barrier.
- 조회: span/stack 배열·결과 순서, 조회8→1회와 별도 제출 잠금, 조회-제출 사이의 상태 변화.
- timer: 상대100ns 마감·auto-reset event·알림 보존·queue 재검사·generation/채널 실행 경계.
- 높이:16필드×4lane SoA·16B 정렬·SSE·m_ids/m_mask·기존 첫 hit 순서·fallback/재로드.
- 빌드: Release|x64의 Disabled→MaxSpeed, /O2와/GL 구분, precise 유지·설정/로직 효과의 분리.
- 더미: TCP 경계·32개 native 검사·ABI34/177B·136KiB 배열·Python 버퍼 수명·event loop 양보. [ctypes.CDLL 규약](https://docs.python.org/3/library/ctypes.html#ctypes.CDLL)을 확인했다.
- 계측: enqueue→최초 batch 선정 경계·부분 재전송 제외·payload 정의·파일 교체 제한 재시도.

문서/재생성 코드만 수정하여 새 서버 빌드나 부하 측정은 실행하지 않았다. 결론/실측 section의 byte hash와 측정 서버/도구 hash 불변, 실제 코드 발췌/HTML 대조 및 탭 handler/링크 검사를 수행했다. 실제 브라우저 배치 검수는 이전과 같이 미수행이다.
