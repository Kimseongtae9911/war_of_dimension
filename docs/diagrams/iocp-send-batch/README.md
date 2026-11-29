# IOCP 송신 배치 완료와 객체 회수

[송신 완료 순서도](iocp-send-batch.sequence.html) · [원본 JSON](iocp-send-batch.sequence.json) · [4채널×100명 실측](../../development/LOBBY_SEND_BATCH_COMPLETION.html)

같은 소켓의 프레임 A·B·C를 하나의 버퍼로 묶으면 `WSASend`는 A의 `OVERLAPPED`로 발행한다. 전체 송신 결과가 확정되면 `Poll`은 A를 대표 결과로, B·C를 `AdditionalSends()`로 반환한다. 기존에는 B·C의 객체마다 `PostQueuedCompletionStatus`를 호출하고 worker가 후속 `Poll`을 해야 했다.

| 경계 | 선택 이유와 보장 | 비용 |
|---|---|---|
| 전체 완료까지 활성 배치 유지 | 1차 완료로 전체 바이트가 송신되지 않으면 같은 버퍼의 남은 범위를 재발행한다. 전송 중인 버퍼나 작업 객체를 먼저 반환하면 재사용된 메모리를 I/O가 참조할 수 있다. | 부분 송신마다 실제 완료 처리를 기다린다. |
| 코어 상태 잠금에서 구성원별 완료 | 배치 제거, 다음 송신 발행, 오류 기록, 소켓 및 서비스 pending 감소가 같은 상태 잠금 안에서 진행된다. 이미 받은 Disconnect 완료는 pending 상태가 맞춰진 뒤 재게시한다. | 객체당 pending 처리와 오류 계측 비용은 남는다. |
| worker가 같은 결과에서 풀 반환 | 로비·게임의 worker 및 종료 처리기가 각각 대표와 나머지 객체를 한 번씩 반환한다. 코어 상태 잠금을 해제한 뒤 풀에 접근하고, 반환이 끝날 때까지 같은 연결의 callback 실행권을 유지한다. | 기존 풀의 객체별 반환을 사용한다. 결과는 배치 상한 64개에 맞춘 추가 포인터 63개를 고정 배열로 보관한다. |

아직 발행되지 않은 송신의 취소, 즉시 송신 발행 실패의 전달, 보류된 Disconnect와 worker 깨우기는 기존 별도 게시 경로를 사용한다. 순서도는 최종 성공 경로를 그린다. 부분 송신이나 실패가 있으면 프레임 객체들의 공통 최종 결과까지 같은 배치 수명이 유지된다.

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

자동 검증 9/9 통과, 구성 오류와 경고 0건. JSON SHA-256 `95dbcc041b79aad2a4385c876a84171285f03d1e186343ce72d0591ed3060330` (2,550 bytes), HTML SHA-256 `7f0945c385accde920db9a5481c98af640f70d49d9586380858e863ed5fca17c` (704,802 bytes).

1440×900, 1600×1000, 1920×1080, 2048×1320에서 화면 넘침 없이 표시됐다. 1440×900과 2048×1320의 밝은 테마·어두운 테마 화면을 확인했다. 참가자를 가로로 펼쳐 배치한 뒤 최종 검증을 다시 수행했다 (`visual_review: passed`, `correction_rounds: 1`).
