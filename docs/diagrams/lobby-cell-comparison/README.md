# 기존 전체 조회와 Cell 배치의 비교

> 이 문서와 동봉 그림은 최초 Cell 후보 캐시·개인별 합집합 구현 및 당시 측정 기록이다. 2026-10-23 후속 코드에서는 셀 쌍 직접 순회와 관찰자 참조 재사용을 적용했다. 현재 구현은 [후속 설계](../lobby-cell-process/README.md)를 따른다. 아래의 ‘현재’는 해당 기록 시점을 뜻한다.


[그림 중심 HTML 보고서](../../development/LOBBY_CELL_EXPLAIN.html) · [확대 흐름도](comparison.html) · [Archify 원본](comparison.architecture.json) · [실측 근거](../../development/LOBBY_MOVEMENT_LOAD.md)

## 비교 기준과 구현 의도

기존 방식은 Cell 직전의 시야 잠금 제거·송신 제출 묶음까지 반영한 버전이다. 보존 source-snapshot의 `CViewList::CheckViewList`가 같은 채널 전체 슬롯을 순회해 양쪽 ADD/REMOVE를 처리하고 해당 유저의 이동을 발행한다. A와 B가 각각 갱신되면 A→B와 B→A의 거리 판정을 반복한다. 이전에도 양쪽 시야 정리·정지한 이웃의 초기 좌표 발행은 있었으며 이번 구조 변경으로 처음 생긴 기능인 것처럼 설명하지 않는다.

현재는 채널별 VisibilityCells와 dirty 목록을 이용한다. 보고서의 공간 좌표·4인 행렬·A/B/A/C 요청 순서는 알고리즘을 설명하는 예시이고 서버의 특정 실행을 재생한 화면은 아니다.

| 문제 → 선택 | 단순한 대안의 한계 | 보장 계약 | 비용·한계 |
|---|---|---|---|
| 각 이동마다 전체 슬롯 조회 → 채널별 동적 XZ Cell | 기존 정적 지형 Section과 시야의 동적 사용자 소속은 다르다. | 빈 색인에서 시작하고 접속/이동마다 floor(좌표/30)으로 등록한다. 같은 채널만 조회한다. | 해시 조회·소속 변경·빈 셀 제거 비용 |
| 같은 출발 셀의 반복 검색 → flush 안의 후보 캐시 | 셀만 붙여도 각 유저가 같은 후보를 다시 모으면 중복 수집이 남는다. | 현재 셀+인접8셀을 배치 내 출발 셀별 한 번 수집한다. 다음 배치는 다시 만든다. | 후보 벡터 할당·순회, 밀집 시 후보 축소 없음 |
| 잦은 요청 → dirty 중복 방지+채널 flush 한 번 예약 | 고정 타이머를 추가하면 별도 시간 지연과 관리 대상이 생긴다. | 큐에 예약된 flush가 있으면 추가 예약하지 않는다. 입력 ACK·이동 적분·15ms 이동 예약은 유지한다. | 큐 앞의 작업과 실제 입력 시점에 따라 배치 크기/대기 변동 |
| 양방향 중복 판정 → 둘 다 dirty인 쌍 한 번 평가 | Cell 전체를 한 시야로 취급하면 셀 모서리·높이에서 과도하게 보인다. | 작은 slot이 양쪽 목록을 갱신한다. 한쪽만 dirty이면 dirty 쪽에서 검사한다. 최종3D 거리≤30 유지 | 개인별 목록·각 수신자의 패킷은 계속 필요 |
| 멀리 이동한 옛 관찰자 누락 → 후보∪이전 시야 | 새 주변 셀만 확인하면 옛 상대에게 REMOVE를 보내지 못한다. | 집합 수정 전 scratch에 합쳐 중복 제거, 양쪽 ADD/REMOVE 뒤 dirty 전체 이동 발행 | 이전 시야 크기만큼 추가 검사 |

각 플레이어의 실제 가시 집합은 CViewList에 남는다. Cell은 후보 색인이며 게임 방·채널·서버 worker나 모두 같은 시야를 공유하는 그룹이 아니다. 채널 직렬 작업/전역 배타 구간에서 Cell과 개인 시야를 수정한다. 다른 채널은 별도 색인을 사용한다. 슬롯 재사용 전 소속/dirty를 제거하고 배치 callback은 채널 번호를 통해 현재 등록자를 찾는다.

현재 UpdatePair는 ST_LOBBY·ST_MATCHING을 로비 가시 대상으로 통일하고 disconnected·ST_INGAME을 제외한다. 새로 들어온 정지 이웃은 ADD 뒤 즉시 초기 좌표를 보내며, dirty 이웃의 좌표는 배치 발행 단계에서 보낸다. 기존 ACK·최종 정지·일반 패킷 송신 경계와 IOCP context 수명을 바꾸는 설명이 아니다.

## 코드·실측 근거

- [VisibilityCells](../../../Server/Lobby_Server/VisibilityCells.h): Update/Coordinate·MarkDirty·ProcessDirty/Collect·Remove.
- [CUserMgr](../../../Server/Lobby_Server/CUserMgr.cpp): UpdateVisibilityPosition·QueueVisibilityUpdate·FlushVisibility·ClientReset/ChangeChannel.
- [CClient](../../../Server/Lobby_Server/CClient.cpp): Move(false)도 소속 반영, PublishMovement는 dirty 요청, ApplyMovementInput은 즉시 본인 응답.
- [CViewList](../../../Server/Lobby_Server/CViewList.cpp): UpdatePair의 양쪽 시야·정지 이웃 좌표, SendMovement의 수신자별 발행.
- [통제 연산량 회귀](../../../Server/ServerCore/tests/VisibilityCellsTests.cpp): CandidateCost. 전원 dirty·빈 이전 시야의128명 기준이며 CPU benchmark가 아니다.
- 실서버30회:4x32/1x128/4x64 각5페어, 기능/정상 종료 통과·주변 최종 정지363,520건. CPU 중앙값은10.57→14.17%,11.83→18.41%,35.69→36.01%이며,1x128 패킷 대기 p99 상한262.144→65.536ms다. 밀집에서 CPU 절감은 미확인이고 세 조건 모두 송신 큐 표본 최고가 증가했다. 분산 위치의 CPU A/B는 미측정이다.

원시 값·before/after EXE/source/tool hash는 Git 제외 `artifacts/logs/lobby-cell-comparison-20261022/`에 보존돼 있다. 성능 보고서와 숫자를 재사용했으며 이번 문서 작업에서는 새 부하 검사·서버 코드 변경을 하지 않았다. CPU 표는 후속 오류 계측/종료 상태 수정 이전 빌드 기준이다.

## 재생성과 검증

```powershell
node .agents/skills/archify/bin/archify.mjs validate architecture docs/diagrams/lobby-cell-comparison/comparison.architecture.json --quality showcase --json
node .agents/skills/archify/bin/archify.mjs deliver architecture docs/diagrams/lobby-cell-comparison/comparison.architecture.json docs/diagrams/lobby-cell-comparison/comparison.html --quality showcase --json
python scripts/Build-LobbyCellExplanation.py --analysis artifacts/logs/lobby-cell-comparison-20261022/cell-report-analysis.json
```

그래프 생성은 Matplotlib와 Windows 맑은 고딕이 필요하다. 보고서는 공간 SVG7개·실측 PNG·독립 Archify HTML을 내부에 포함해 네트워크 없이 읽을 수 있다. 코드/상세 근거 링크는 저장소 상대 경로다. 전체 비교도는 native details를 펼쳐 읽으며 원본 HTML도 별도로 제공한다.

Archify는 showcase9/9·composition 오류0/경고0으로 validate/deliver를 통과했다. JSON4,077bytes SHA256 `dbe9470fd5fa8607c084dcb17b9c5395a8ff8dcfeefa451b6ccf53c99b456167`, HTML711,793bytes SHA256 `956270582ac8393ae4b04ed962445b0ee94a0e0b68f464403bbf62e242791527`다. 최종 JSON은 이후 수정하지 않았다. 한국어 설명이며 고정 Viewer UI/HTML lang은 영어 fallback이다.

기존 file:// 접근 정책 차단을 우회하지 않아 전체 HTML/Archify의 브라우저 배치·details/iframe 실제 작동 검수는 미수행이다. 자동 검사와 정적 SVG geometry/수치/링크 검사, 별도 실측 그래프의 PNG 확인만 수행한다. receipt·생성/검증 기록은 Git 제외 `artifacts/logs/lobby-cell-explanation-20261023/`에 보존한다.
