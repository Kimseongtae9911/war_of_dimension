# 셀 쌍 처리와 개인 시야 참조 재사용

[HTML 보고서](../../development/LOBBY_CELL_PROCESS.html) · [흐름도](process.html) · [Archify 원본](process.architecture.json)

## 개선 범위

비교 전은 최초 Cell·dirty 배치와 연결 종료 상태 수정까지 적용한 버전이다. 전후 모두 로비 이동 예약15ms, 실제3D 거리30, ST_LOBBY/ST_MATCHING 가시 조건, 본인 입력 ACK·최종 정지·wire·송신 병합 규칙은 같다. 전역 barrier/채널 직렬 큐와 별도 채널의 병렬 실행도 유지한다.

이전에도 dirty 쌍의 **실제 거리 판정은 한 번**이었다. 이번 변경은 그 앞의 개인별 후보 복사/합집합/중복 분기와 판정·송신의 socket→client 재조회를 없앤다. 거리 판정 자체를 절반으로 줄인 변경이라고 주장하지 않는다.

## 설계 선택 이유

| 해결할 문제 → 선택 | 단순한 대안으로 부족한 이유 | 계약 | 비용·한계 |
|---|---|---|---|
| 후보 벡터/해시를 flush마다 재생성 → 기존 Cell 멤버 배열에 dirty 구간 구성 | 후보 캐시만 유지하면 같은 후보를 유저마다 다시 합치는 비용이 남는다. | 멤버 순서만 바꾸고 Entry.offset도 함께 갱신한다. 위치/ID/채널은 바꾸지 않는다. | dirty별 Cell 해시 접근·swap, dirty Cell 목록의 최대 크기만큼 저장 공간 |
| 유저마다 중복 제거 후 쌍 판정 → Cell 구간 조합을 직접 순회 | Cell을 한 시야로 취급하면 경계/높이에서 실제 거리 계약을 깨뜨린다. | 같은 Cell D-D는 상삼각, 다른 Cell D-D는 좌표상 한 방향, D-S는 dirty 쪽에서 처리. S-S는 건너뛴다. | 밀집 시 실제 쌍 수는 여전히 O(N²) |
| 새 셀 주변만 보면 옛 상대가 남음 → 이전 개인 시야 중 이웃 셀 밖의 쌍 먼저 정리 | 전체 시야를 매번 비우면 ADD/REMOVE와 초기 좌표 송신이 폭증한다. | 멀리 이동한 쌍은 양쪽 REMOVE. 이웃 셀 안에서는 정확한3D 거리/상태로 갱신한다. | dirty 유저의 이전 시야 순회는 남는다. |
| 판정·송신·회전·모델 갱신 때 전역 map 조회 반복 → 개인 시야에 CClient* 함께 보관 | slot만 보관하면 재사용된 slot을 새 유저로 오인할 수 있다. 포인터도 수명 경계 없이 저장하면 안전하지 않다. | CClient 객체는 서버 종료 때 해제. 채널 전환/Reset 전에 양쪽 시야 제거, 직렬/배타 구간에서만 빌려 사용. | 기존 hash node에 포인터 한 개 추가. 객체를 접속마다 해제하는 구조로 바뀌면 재설계 필요 |
| 시야와 발행 순서 혼합 위험 → 정리→판정→발행 3단계 | 상대 ADD 전에 이동이 도착하면 클라이언트가 그 대상을 모른다. | dirty 이동은 전체 쌍 판정 이후. 새 정지 이웃은 해당 ADD 직후 초기 좌표를 보내는 기존 규칙 유지. | 배치 앞의 채널 큐 대기는 남음 |

D는 이번 flush의 dirty, S는 dirty가 아닌 유저다. S가 항상 실제로 정지했다는 뜻은 아니다. 입력에서 Move(false)로 위치만 적분한 유저도 S일 수 있으므로 위치 색인은 즉시 갱신한다.

## 순서·수명 예시

- A가 멀리 이동해 이전 B와 인접 Cell이 아니게 됨: A의 이전 시야에서 B를 먼저 제거하고 B에서도 A를 제거한다. 이후 새 주변 쌍을 계산한다. 같은 Cell 안에서 거리30을 넘거나 Y축만 달라진 경우는 정확한 거리 판정에서 처리한다.
- A만 dirty, B는 새 이웃: A가 양쪽 ADD를 처리하고 B의 현재 좌표를 A에게 초기화한다. A의 좌표는 최종 publish가 B에게 보낸다.
- 채널 이동/재접속: 이전 ID가 유효한 동안 RemoveFromViews → Cell.Remove/dirty 취소 → slot 변경 또는 Reset → 새 소속 등록. 새 slot 사용자에게 예전 관찰자 포인터가 이어지지 않는다.
- callback 예외: ProcessPairs가 dirty flag·Cell dirtyCount·dirty Cell 목록을 초기화한 뒤 예외를 상위 작업 처리기로 전달한다. 이미 전송한 패킷까지 되돌리는 트랜잭션은 아니다. 기존 실패 처리 계약과 같다.

`RemoveOutsideCells`는 현재 원소를 지우기 전에 다음 unordered_map iterator를 저장한다. UpdatePair는 현재 쌍의 원소만 지우며, 이 경로에서 새 원소를 추가하지 않는다(비인접 Cell이면 XZ 거리>30). 외부 GetView 순회자는 목록을 수정하지 않는다.

## 근거와 검증

- [VisibilityCells](../../../Server/Lobby_Server/VisibilityCells.h): ProcessPairs / AreNeighbors / offset·dirtyCount 정리
- [CUserMgr](../../../Server/Lobby_Server/CUserMgr.cpp): FlushVisibility / RemoveFromViews / ChangeChannel / ClientReset
- [CViewList](../../../Server/Lobby_Server/CViewList.cpp): RemoveOutsideCells / UpdatePair / SendMovement / CClient 참조
- [CPacketMgr](../../../Server/Lobby_Server/CPacketMgr.cpp): 회전·모델·로그인 완료의 같은 관찰자 참조 재사용
- [무작위 회귀](../../../Server/ServerCore/tests/VisibilityCellsTests.cpp): 128slot×120round, 부분 dirty·비발행 이동·제거/재사용·상태 변경을 전체 거리 모델과 대조. 중복 쌍0·발행 순서·좌표 경계·단계별 예외 검사
- [실제 TCP 시야](../../../tools/server_lab/tests/lobby_visibility.py), [채널](../../../tools/server_lab/tests/lobby_channels.py), [이동](../../../tools/server_lab/tests/lobby_movement.py): 정지 이웃·다중 Cell 이동·채널 이동·접속 재사용·분할 입력/정지

동일 조건의 실서버 수치와 해석은 HTML 보고서를 따른다. 원시 source/EXE hash·실행 로그·측정 실패까지 `artifacts/logs/lobby-cell-process-20261023/`에 보존한다. 기존 성능 보고서의 Cell 이전/이후 숫자를 이번 결과로 재사용하지 않는다.

Archify validate/deliver의 showcase9항목·오류/경고0을 확인했다. 고정 Viewer UI와 html lang은 스킬 지원 범위에 따라 영어이고 작성 내용은 한글이다. 기존 file:// 접근 정책 차단을 우회하지 않아 실제 HTML의 브라우저 배치·상호작용 검수는 미수행이며 정적 검사를 시각 검수로 간주하지 않는다.
