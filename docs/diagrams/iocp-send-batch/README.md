# IOCP 소켓별 송신과 배치 회수

[송신 완료 순서도](iocp-send-batch.sequence.html) · [원본 JSON](iocp-send-batch.sequence.json) · [소켓별 잠금 측정](../../development/LOBBY_SOCKET_SEND_LOCK.html)

같은 소켓의 프레임 A·B·C를 하나의 버퍼로 묶으면 `WSASend`는 A의 `OVERLAPPED`로 발행한다. 전체 송신 결과가 확정되면 `Poll`은 A를 대표 결과로, B·C를 `AdditionalSends()`로 반환한다. 기존에는 B·C의 객체마다 `PostQueuedCompletionStatus`를 호출하고 worker가 후속 `Poll`을 해야 했다.

| 경계 | 선택 이유와 보장 | 비용 |
|---|---|---|
| 전체 완료까지 활성 배치 유지 | 1차 완료로 전체 바이트가 송신되지 않으면 같은 버퍼의 남은 범위를 재발행한다. 전송 중인 버퍼나 작업 객체를 먼저 반환하면 재사용된 메모리를 I/O가 참조할 수 있다. | 부분 송신마다 실제 완료 처리를 기다린다. |
| 소켓 등록과 송신 발행의 잠금 분리 | 등록 락에서 소켓 상태 참조를 얻고 해당 락을 놓는다. 같은 소켓의 큐·배치·완료·닫기는 해당 상태 락에서 직렬화한다. A의 송신 발행이 지연돼도 B의 독립 송신은 진행할 수 있다. | 소켓별 상태 락과 공유 참조가 필요하다. 같은 소켓의 다음 작업은 상태 락을 기다릴 수 있다. |
| 배치 완료 및 재사용 | 배치 제거, 다음 송신 발행, 소켓 pending 감소는 해당 소켓의 락에서 처리한다. 먼저 도착한 Disconnect 완료는 남은 I/O가 정리될 때까지 재게시를 미룬다. | 객체당 pending 정리 비용이 남는다. 오류 세부 집계는 전용 락을 사용한다. |
| worker가 같은 결과에서 풀 반환 | 로비·게임의 worker 및 종료 처리기가 각각 대표와 나머지 객체를 한 번씩 반환한다. 소켓 상태 락을 풀고 나서 풀에 접근하며, 반환까지 연결의 callback 실행권을 유지한다. | 기존 풀의 객체별 반환을 사용한다. 결과는 배치 상한 64개에 맞춘 추가 포인터 63개를 고정 배열로 보관한다. |

아직 발행되지 않은 송신의 취소, 즉시 송신 발행 실패의 전달, 보류된 Disconnect와 worker 깨우기는 기존 별도 게시 경로를 사용한다. 순서도는 최종 성공 경로를 그린다. 부분 송신이나 실패가 있으면 프레임 객체들의 공통 최종 결과까지 같은 배치 수명이 유지된다.

`IndependentSocketSends`는 소켓 A의 다음 송신 발행 지점에서 IOCP worker를 멈추고, 소켓 B의 응답 등록과 두 소켓의 대기 바이트 조회가 먼저 끝나는지 검사한다. 이후 두 완료를 각각 한 번씩 배출한다.

- [배치 수집·최종 완료·pending 처리](../../../Server/ServerCore/src/Net.cpp)
- [결과 객체와 고정 배열](../../../Server/ServerCore/include/ServerCore/Net.h)
- [로비 결과 소비](../../../Server/Lobby_Server/CNetworkMgr.cpp) · [게임 결과 소비](../../../Server/Game_Server/CNetworkMgr.cpp)
- [부분 송신·오류·취소·추가 IOCP 통지 검증](../../../Server/ServerCore/tests/CoreTests.cpp)

## 생성과 검증

Archify 2.16 · sequence · showcase. 그림 내용은 한글이고 고정 Viewer UI는 영어 fallback이다.

```powershell
node .agents/skills/archify/bin/archify.mjs validate sequence docs/diagrams/iocp-send-batch/iocp-send-batch.sequence.json --quality showcase --json
node .agents/skills/archify/bin/archify.mjs deliver sequence docs/diagrams/iocp-send-batch/iocp-send-batch.sequence.json docs/diagrams/iocp-send-batch/iocp-send-batch.sequence.html --quality showcase --json
node .agents/skills/archify/bin/archify.mjs visual-check docs/diagrams/iocp-send-batch/iocp-send-batch.sequence.html --json
```

자동 검증 9/9 통과, 구성 오류와 경고 0건. JSON SHA-256 `eeb3ceab59b694cb6a1ad6b43903955ca1b800f8b026a1c10c6f481abda38557` (2,568 bytes), HTML SHA-256 `a875c7f4c2cc682405a6896595b2e83ef994a56fbb4483566201514eac6d9bff` (704,794 bytes).

1440×900, 1600×1000, 1920×1080, 2048×1320에서 화면 넘침 없이 표시됐다. 1440×900과 2048×1320의 밝은 테마·어두운 테마 화면을 확인했다 (`visual_review: passed`, `correction_rounds: 0`).
