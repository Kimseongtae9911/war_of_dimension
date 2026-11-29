# 로비 송신·예약 지연 개선의 설계 의도

현재 구현 후보의 이유와 계약이다. 성능 채택 여부는 [최종 보고서](../../development/LOBBY_SEND_LATENCY.html)의 실측 결과를 따른다.

## 수신자별 제출 전 패킷 결합

- 문제: 한 번의 시야 flush에서 여러 캐릭터 좌표를 같은 수신자에게 보내도, 이전에는 작은 패킷마다 context·풀·송신 큐·완료 처리가 필요했다. 기존 native 묶음은 이 준비 비용 뒤에서 동작했다.
- 선택: `PacketBatch`가 수신자 slot별 4KiB 안에 완전한 패킷을 이어 붙이고 최대8 block씩 `Session::SendMany`로 제출한다. 같은 flush 끝에서 잔여분을 보내므로 다음15ms까지 기다리지 않는다.
- 대안: 기존 `WSASend` 배치만 늘리면 제출 이전 비용은 남는다. 거대한 채널 전체 임시 버퍼는 사용량이 인원 제곱으로 증가하므로 선택하지 않았다.
- 계약: 채널 직렬 소유자가 임시 버퍼를 수정한다. 먼저 ADD/REMOVE·거리 판정을 마치고 이동을 발행한다. 개인별 시간 보정과 수신자별 frame 순서, 즉시 본인 입력 ACK, 최종 정지를 유지한다. 외부 wire는 바뀌지 않는다.
- 수명: `SendMany`가 pooled context에 복사한다. native 부분 송신 중 해당 bytes는 불변이다. 완료가 context를 한 번 반환한다. 임시 참조는 flush 밖으로 넘어가지 않는다. 채널 이동·재사용은 전역 배타 구간이라 flush와 겹치지 않는다.
- 검증: `CopyPackets`는 전체4KiB 상한과 모든 frame의 길이를 검사한다. 단일패킷 경로를 잘못 재사용한 첫 탐색 실패를 보존했다. 부분 송신, 잘린 frame, 여러 수신자 순서, submit 예외 이후 재사용, 슬롯 재사용, 실제 시야/정지/채널 이동을 검사했다.
- 비용: 추가 복사와 slot별 버퍼가 필요하다. 묶음은 여러 entity를 담기 때문에 이전 entity별 latestKey 병합을 적용하지 않는다. 미완료 송신 payload가64KiB 이상인 수신자는 개별 이동 frame으로 제출하여 기존 entity별 latest 병합을 유지한다. 정지는 latest 병합 대상이 아니며 FIFO barrier를 유지한다. 이 값은 전환 기준이며 전체 큐 메모리 상한이 아니다. `send_queue.frames`는 protocol frame 수가 아닌 context 수이므로 pending bytes·실제 wait도 함께 읽는다.

코드: [PacketBatch](../../../Server/ServerCore/include/ServerCore/PacketBatch.h), [패킷 생성·제출](../../../Server/Lobby_Server/CPacketSender.cpp), [채널 flush](../../../Server/Lobby_Server/CUserMgr.cpp), [부분 완료](../../../Server/ServerCore/src/Net.cpp). [확대 그림](send.html), [수정 원본](send.architecture.json).

## 예정 시각 대기

- 문제: 기존 `condition_variable::wait_until`의 timer 깨움 지연이 누적된다. 깨운 뒤의 채널 큐 대기와 구분해 계측한다.
- 선택: `DeadlineWait`는 high resolution waitable timer와 auto-reset 알림 event를 함께 기다린다. 더 이른 예약과 종료만 event로 깨운다. 기본15ms 간격·유저별 FIFO·generation 검사는 유지한다.
- 이유: busy spin이나 전역 timer 해상도 변경 없이 해당 timer 스레드의 대기를 바꾼다. 알림을 임의 Reset하지 않아 잠금 해제와 Wait 사이의 알림도 남는다. 깨어나면 queue와 현재 시각을 다시 확인한다.
- 비용/한계: kernel handle 두 개와 예약 호출 비용이 든다. CPU 경합·채널 실행 비용을 해결하지는 않는다. Windows 지원이 없으면 일반 waitable timer를 사용하고 `high_resolution_timer=false`를 공개한다. 실제 활성 여부를 결과에 기록한다. join 후에만 handle을 닫는다.

[코드](../../../Server/ServerCore/include/ServerCore/DeadlineWait.h), [timer 큐](../../../Server/Lobby_Server/CNetworkMgr.cpp), [Microsoft timer 생성](https://learn.microsoft.com/en-us/windows/win32/api/synchapi/nf-synchapi-createwaitabletimerexw), [상대 시각·재예약 계약](https://learn.microsoft.com/en-us/windows/win32/api/synchapi/nf-synchapi-setwaitabletimerex).

## 계측과 비교

`send_wait_us`는 context enqueue→최초 native batch 포함까지이며, 네트워크 RTT나 클라이언트 수신 시간은 아니다. 부분 전송 재시도에는 다시 세지 않는다. `pending_bytes`는 완료되지 않은 context의 전체 payload 길이(부분 송신의 남은 bytes 아님), `oldest_wait_us`는 native batch 밖의 가장 오래된 queue 항목이다. coalescing된 기준 버전의 항목은 최초 enqueue age를 유지한다.

파일 발행은 공유/접근 오류에만 최대3회 재시도한다. `telemetry_export.replace_failures`는 실패한 시도 수, `last_error`는 마지막 Windows 오류(회복 후에도 유지)다. 자체 테스트에서 접근 오류5·실패8회와 발행 회복을 확인했다. 이전 단발 로그만으로 원인을 확정하지 않았으며, 이 재현과 실제 부하 중 오류를 구분한다.

호스트 전체 CPU 누적값도 API/저장 결과에 넣었다. 같은 PC의 다른 작업 및 더미 생성기 병목으로 무효가 된 실행을 삭제하거나 서버 한계로 처리하지 않는다.

Archify의 고정 Viewer UI와 `<html lang>`는 English 기본값이다. 저작한 설명은 한글이다. 기존 파일 접근 차단을 우회하지 않으므로 전체 HTML 브라우저 시각 검수는 미수행이며 정적 검증 결과를 별도 기록한다.

## 높이 판정의 정적 배열 배치

- 문제: 로비 height 전역 후보2,838개를 이동마다 조회한다. 질의 중4개씩 모으던 첫 SIMD 후보는 정확도 검사를 통과했지만 실서버 탐색에서 지연이 악화되어 제외했다.
- 선택: 로드 시 전역 후보의 정점·법선·변·내적·역수를4개 단위 연속 배열로 배치한다. 채널들은 완성된 불변 데이터를 공유한다. local 후보는 첫 hit까지 scalar 판정하고, 그보다 앞선 원본 ID의 global 후보만4개씩 판정한다.
- 계약: 기존 첫 hit의 원본 순서와 float 연산 순서·높이 보정 규칙을 보존한다. 비수직 ray·비정상 높이·인덱스 미사용은 원래 경로로 돌아간다. OBJ와 게임 서버의 판정 경로는 변경하지 않는다.
- 비용: 로비 서버에 전역 후보용 정적 배열이 추가된다. 정확한 크기는 terrain_index.height_query_bytes로 조회한다. 정적 모델/인덱스 재로드 뒤에는 Build를 다시 실행해야 한다.
- 근거: [LobbyHeightCache](../../../Server/Lobby_Server/LobbyHeightQuery.h), [원본/캐시 일치 검사](../../../Server/ServerCore/tests/TerrainTests.cpp). 실제 자산 네 개의65,840검사를 통과했으며 성능 채택은 별도 실측으로 판단한다.

## 더미 수신 도구의 검증 비용

- 문제: 밀집 방송을 Python이 frame별로 해석할 때 생성기 CPU 한계가 먼저 도달했다. 이 실행을 서버 최대 처리량으로 간주하지 않는다.
- 선택: 선택적 native decoder가 연속 이동 frame을 최대32개씩 검사·기록한다. 모든 frame의 길이·유한 좌표·sequence·최신 body·본인 이동 거리와 최종 정지를 보존한다. GUI/다른 종류 패킷/범위 밖 ID는 기존 경로를 유지한다.
- 계약: Python이 소유한 버퍼/배열은 동기 C 호출 동안 살아 있다. frame32개마다 이벤트 루프에 양보한다. DLL ABI 크기 확인 후만 활성화한다. 동일 DLL·도구 hash를 전후 서버에 공통 사용한다.
- 비용: peer별 고정4,096개 엔트리 약136KiB와 DLL 빌드가 필요하다. 도구 CPU 감소를 서버 최적화 성과로 합산하지 않는다.
- 근거: [decoder](../../../tools/server_lab/native/Decoder.cpp), [adapter](../../../tools/server_lab/native_moves.py), [분할/순서/정지 검사](../../../tools/server_lab/tests/test_native_moves.py).

## Release 컴파일 최적화

로비 Release x64의 `Optimization=Disabled`는 초기 커밋부터 남아 있었다. `/O2`(MaxSpeed)로 변경하고 `/fp:precise` 및 기존 WholeProgramOptimization=false를 유지한다. 이 변경은 컴파일된 코드의 수행 비용을 줄이는 별도 기술이며 패킷 결합·예약·지형 계산 알고리즘의 효과로 합산 설명하지 않는다. 동일 소스에서 설정만 바꾼 비교, 동일 `/O2`에서 기존/개선 코드를 비교한 결과를 전체 패키지 전후와 구분한다. 게임 프로젝트 `/Od`는 이번 작업에서 변경하지 않았다.

## 대기량 조회의 잠금 횟수 (2026-10-24)

제출 묶음의 최대8개 수신자를 span으로 조회하여 공통 IOCP 서비스 mutex를 한 번 획득한다. 각 수신자별 payload 합계·결과 순서와64KiB 전환 정책은 유지한다. 동일 socket의 중복 조회와 존재하지 않는 socket의0값도 유지한다. 조회와 실제 제출 사이의 상태 변화는 기존에도 가능했으며 이 변경은 hard backpressure cap을 제공하지 않는다. Core231,770검사·ABI에서 부분 송신/종료 후 합계와 span 크기 오류를 확인했다. 앞선30회 중 한 번의 입력 지연 미달에는 호스트 부하 상승도 함께 관측되어 이 잠금만을 원인으로 확정하지 않는다. 최종 수정 후5회 반복은 후속 검증이다.
