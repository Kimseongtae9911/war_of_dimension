# 로비 연결 정리 I/O 오류의 원인과 수명 계약

[구현 흐름도](cleanup.html) · [Archify 원본](cleanup.architecture.json) · [실측 보고서](../../development/LOBBY_MOVEMENT_LOAD.html) · [상세 근거](../../development/LOBBY_MOVEMENT_LOAD.md)

## 발생한 결함과 설계 이유

`m_disconnecting`은 DisconnectEx가 진행 중임을 뜻한다. 완료 후 false로 돌아오지만 소켓 핸들은 다음 AcceptEx의 재사용을 위해 남는다. 이 사이 전역 작업의 시야 정리가 늦게 수행되면 이미 연결이 끝난 다른 사용자에게 REMOVE를 보내고 WSASend가10057로 즉시 실패했다. 유효한 핸들과 연결된 세션을 같은 상태로 판단한 것이 원인이다.

| 선택 | 이유·다른 대응의 한계 | 유지할 계약·비용 |
|---|---|---|
| `SocketState::m_connectionEnded` 별도 유지 | 진행 중 플래그를 계속 true로 두면 native 완료 상태와 혼동한다. 즉시 핸들을 없애면 기존 재사용 수명이 바뀐다. | Disconnect 시작/Close 때 설정, native 완료 뒤 유지, 성공한 Connect 또는 AcceptEx/accept-context 갱신 뒤에만 해제한다. 서비스 mutex로 보호한다. |
| OS 제출 전 종료 연결 거부 | 시야 정리를 생략하면 다른 사용자의 참조가 남고, 오류 계수만 지우면 불필요한 실제 WSASend를 숨긴다. | 기존 검사 뒤 QueueSend에서 거부하고 `rejected_ended`를 센다. 거부된 context는 호출자가 반환한다. Receive·중복 Disconnect도 새 연결 성공 전 거부한다. |
| 오류의 출처와 개별 완료를 함께 관측 | native 배치 실패·대기 취소·합성 완료를 같은 오류 하나로 생각하면 원인을 오판한다. | 기존 io_errors 합계를 보존한다. 상세 분류 최대64조합과 overflow로 메모리 상한을 둔다. 오류 경로에서만 추가 집계한다. |

오류 분류 필드는 `code/operation/origin/frame_type/teardown/service_stopping/count/first_epoch_ms/last_epoch_ms`다. origin은 native/submission/queued_cancel/batch_fanout/local_rule이다. frame_type은 Send 길이 prefix와 일치하는 공개 헤더만 읽으며 수신 payload와 사용자 식별자는 기록하지 않는다. teardown은 완료 집계 당시의 로컬 상태이며 원격 종료 시각이 아니다.

서버 raw JSON·Server Lab API/저장 결과의 선택적 `io_error_details`와 `send_queue.rejected_ended`에서 조회한다. 키가 없는 구버전을0건으로 취급하지 않는다. `rejected_ended`는 기존 stopping/disconnecting/핸들/pending 검사를 통과한 뒤 종료 상태 때문에 거부된 요청이며 진행 중 disconnect의 기존 거부는 포함하지 않는다. `io_errors = 상세 count 합 + overflow`를 유지한다.

## 확인한 결과

worker4·Release·LOCAL_TEST·DB 없이3개 clean reporter 표본을 확인한 뒤 실제 TCP 연결을 닫았다. 이는 Cell 전후30회 성능 측정 **이후의 별도 진단/수정 빌드**다.

| 조건 | 수정 전 | 수정 후 |
|---|---|---|
| 8명 중1명 퇴장 | 살아 있는7명 REMOVE 수신·오류0 | 살아 있는7명 REMOVE 수신·오류0 |
| 4채널×32명 동시 종료 | 오류1,952 = Send/REMOVE/제출10057이1,950 + native Receive64가2 | 오류0·종료 상태 Send 사전 거부1,966 |

비동기 종료 순서가 달라지므로1,966개 거부 요청과1,950개 실패가 같은 개별 프레임이라는 뜻은 아니다. 과거1,955건은 상세 기록이 없어 소급 분류할 수 없다. 취소와 배치 확대도 가능한 집계 경로지만 이번 재현의 주원인은10057이다.

- 코드: [소켓 상태·상세 자료](../../../Server/ServerCore/include/ServerCore/Net.h), [Send/Disconnect/Accept·완료 처리](../../../Server/ServerCore/src/Net.cpp), [raw JSON](../../../Server/ServerCore/src/Telemetry.cpp).
- [Core 회귀](../../../Server/ServerCore/tests/CoreTests.cpp): 실제 DisconnectEx 완료 뒤 Send/Receive/중복 Disconnect 거부, 같은 핸들의 AcceptEx 재사용 후 송수신, 원인 구분·상한·overflow·개별 완료 보존.
- [실제 재현 도구](../../../tools/server_lab/tests/lobby_cleanup.py): one-leave/bulk-close, 살아 있는 관찰자 REMOVE·오류 계수 일치·overflow0·소유권/작업 실패0 검사.

최종 Debug/Release Core 각13,586검사·ABI110종/106상수, Python54검사, Release 실제 시야4·이동3·채널11·네트워크12종·boss4/5 매칭/로딩·초기화 실패4종을 통과했다. 관련 서버 종료는 pending/sockets/leased=0이다. 상세 계측과 종료 상태 수정의 독립 CPU 비용·장시간·운영 DB·전체 GUI는 미검증이다.

## 재생성과 검증

```powershell
node .agents/skills/archify/bin/archify.mjs validate architecture docs/diagrams/lobby-io-cleanup/cleanup.architecture.json --quality showcase --json
node .agents/skills/archify/bin/archify.mjs deliver architecture docs/diagrams/lobby-io-cleanup/cleanup.architecture.json docs/diagrams/lobby-io-cleanup/cleanup.html --quality showcase --json
```

showcase9/9·composition 오류0/경고0으로 validate/deliver를 통과했다. 최종 원본은 이후 변경하지 않았다. 원본3,155bytes SHA256 `337c72504c66bb6c93e2f6aa567c47c3d45e27ecef71b01d83504a9d6e0e0649`, HTML706,821bytes SHA256 `27f186fcbe2f24f0ea3d598f070dd677b18d5b7283c0d903666a966a9fbc618f`다. 고정 Viewer UI/HTML lang은 영어 fallback이다. 기존 file:// 정책 차단을 우회하지 않아 전체 브라우저 배치 검수는 미수행이다. 자동 검증은 시각 검수의 대체가 아니다.

receipt·진단 전후 result.json·서버 raw·회귀·fingerprint는 Git 제외 `artifacts/logs/lobby-cell-comparison-20261022/`에 보존한다. 미커밋 코드에 과거 커밋 source badge를 붙이지 않았다.
