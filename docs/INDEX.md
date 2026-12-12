# 문서 인덱스

## 작업 진입점

| 목적 | 문서 |
|---|---|
| 공통 에이전트 규칙 | [AGENTS.md](../AGENTS.md) |
| 테스트 편의성 개선·에이전트/메모리 최종 정리 | [최종 보고서](portfolio/FINAL_REFACTORING_REPORT.md), [수치·출처 근거](portfolio/evidence/final-report-20261006.json), [로딩 실측](portfolio/evidence/client-loading-20261007.json) |
| 작업별 필수 지침 | [작업 지침 인덱스](guides/INDEX.md) |
| 서버 코드 용어 찾기 | [서버 용어집](development/SERVER_GLOSSARY.html) · [경기 ID·슬롯·자리](development/SERVER_GLOSSARY.html#one) · [Redis 복구 범위](development/SERVER_GLOSSARY.html#restore) |
| 게임 서버 크래시 후 같은 경기로 재접속 | [구현 전 설계안](development/GAME_CRASH_RECOVERY_DESIGN.html), [복원·재입장 순서도](diagrams/server-peer/game-crash.sequence.html) |
| Redis 경기 세션 연결 | [구현·검증·코드 리뷰](development/REDIS_GAME_SESSION_DESIGN.html), [입장 전 기록 순서도](diagrams/redis-game-session/register.sequence.html) |
| 독립 매칭 서버 분리 | [서버 구조·통신 순서·다중 로비 입장 검증](development/MATCH_SERVER_DESIGN.html) |
| 서버 피어 공통화·상호 TLS·준비 및 재연결·입장 토큰 | [HTML 구현 보고서](development/SERVER_PEER_COMMON.html), [재연결 순서도](diagrams/server-peer/common-runtime.sequence.html) |
| 전원 입장 이후 경기·IOCP 회수와 슬롯 재사용 | [HTML 보고서](development/MATCH_LIFECYCLE.html), [종료 순서도](diagrams/server-peer/match-lifecycle.sequence.html) |
| 클라이언트 기동·재진입·CPU·메모리 일괄 비교 | [최적화 보고서](portfolio/CLIENT_TEST_OPTIMIZATION.html), [측정 근거](portfolio/evidence/client-test-optimization-20261129.json), [프레임 제출 순서](diagrams/client-frame/README.md) |
| 빌드·실행·중지 | [개발 환경](development/SETUP.md) |
| DB 준비 자동화·전용 FIFO·세션 결과 순서·실제 SQL 검증·추가 정합성 검토 | [HTML 개선 보고서](development/DATABASE_IMPROVEMENT.html), [측정·재현·추가 개선 검토](development/DATABASE_IMPROVEMENT.md), [소유권·설계 이유](diagrams/database-async/README.md) |
| DB 정합성 후속 수정·보상 복구·비밀번호 이전·실제 재시작 검증 | [최신 HTML 보고서](development/DATABASE_CONSISTENCY.html), [재현·남은 개선](development/DATABASE_CONSISTENCY.md), [복구 경계·선택 이유](diagrams/database-consistency/README.md) |
| DB 연결 장애·재접속·대기 작업 재개·정상 요청 probe 비용 제거 | [복구·비용 개선 HTML 보고서](development/DATABASE_RECONNECT.html), [정책·전후 측정·재현](development/DATABASE_RECONNECT.md), [상태 전이·선택 이유](diagrams/database-reconnect/README.md) |
| 시나리오 더미·실시간 로컬 웹 관측·지형/NPC/게임 일정 | [Server Lab 사용·계약](development/SERVER_LAB.md), [구현 구조도](diagrams/server-lab/README.md) |
| 서버 성능 검사·에이전트 조회·계측/시나리오 확장 | [성능 검사 지침](guides/SERVER_PERFORMANCE.md) |
| 캐시 적용 후 동접 증가·게임 tick/로비 패킷 병목·반복 경계 | [HTML 측정 보고서](development/SERVER_CAPACITY.html), [수치·원인·재현 근거](development/SERVER_CAPACITY.md), [동접 탐색 흐름도](diagrams/server-capacity/README.md) |
| 로비 단일 채널·지형 검색 비용·처리량 전후 비교 | [HTML 보고서](development/LOBBY_THROUGHPUT.html), [실측·검증 근거](development/LOBBY_THROUGHPUT.md), [검색 흐름도](diagrams/lobby-throughput/README.md) |
| 로비 이동 단일 예약·최종 정지·타이머 대기·전후 부하 | [HTML 보고서](development/LOBBY_MOVEMENT.html), [실측·검증 근거](development/LOBBY_MOVEMENT.md), [예약 흐름도](diagrams/lobby-movement/README.md) |
| 로비 이동 조회·Cell 시야 배치·시야 소유권/잠금 제거·송신 병합·전후 비교 | [HTML 개선 보고서](development/LOBBY_MOVEMENT_LOAD.html), [실측·검증 근거](development/LOBBY_MOVEMENT_LOAD.md), [설계 선택 이유와 구현도](diagrams/lobby-movement-load/README.md) |
| Cell 전후 동일 조건30회·연결 정리10057 원인/종료 소켓 재사용 수명 수정 | [결과·비용 비교](development/LOBBY_MOVEMENT_LOAD.html), [정리 오류 설계·재현](diagrams/lobby-io-cleanup/README.md), [이전 송신 개선 보고서](development/LOBBY_MOVEMENT_LOAD_INITIAL.html) |
| 송신 시작 대기·4KiB 결합·정밀 예약·높이 배열·Release 설정·채널 확장·기술별 실제 코드 설명 | [기술별 탭 보고서](development/LOBBY_SEND_LATENCY.html), [실측·검증 근거](development/LOBBY_SEND_LATENCY.md), [설계 이유·소유권](diagrams/lobby-send-latency/README.md) |
| 채널당200명 고정·채널 수 확대·입력 꼬리 지연과 증원 중단 | [HTML 측정 보고서](development/LOBBY_CHANNEL_200.html), [조건·재현·한계](development/LOBBY_CHANNEL_200.md), [실행별 수치·hash](development/evidence/lobby-channel-200-20261102/result.json) |
| 채널당100명 재측정·채널 수 확대·200명 자료 보존 | [HTML 측정 보고서](development/LOBBY_CHANNEL_100.html), [조건·재현·한계](development/LOBBY_CHANNEL_100.md), [실행별 수치·hash](development/evidence/lobby-channel-100-20261102/result.json) |
| IOCP 송신 배치의 추가 통지 제거·채널당100명 4채널 전후 비교 | [HTML 실측 보고서](development/LOBBY_SEND_BATCH_COMPLETION.html), [실행별 근거](development/evidence/lobby-send-batch-20261129/result.json), [완료 순서도와 소유권](diagrams/iocp-send-batch/README.md) |
| IOCP 소켓별 송신 잠금·4채널×100명 입력/송신 대기와 CPU 비교 | [HTML 실측 보고서](development/LOBBY_SOCKET_SEND_LOCK.html), [측정 근거](development/evidence/lobby-socket-lock-20261129/summary.json), [소켓별 완료 순서도](diagrams/iocp-send-batch/README.md) |
| Cell 후속: 셀 쌍 직접 순회·관찰자 참조 재사용·동일 조건 재측정 | [후속 개선 보고서](development/LOBBY_CELL_PROCESS.html), [현재 설계·소유권](diagrams/lobby-cell-process/README.md), [확대 흐름도](diagrams/lobby-cell-process/process.html) |
| 기존 전체 조회와 Cell 처리의 공간·dirty·쌍 판정·개인 시야 시각 비교 | [그림 중심 HTML 보고서](development/LOBBY_CELL_EXPLAIN.html), [확대 비교도](diagrams/lobby-cell-comparison/comparison.html), [설계 이유·코드 근거](diagrams/lobby-cell-comparison/README.md) |
| 로비 채널 병렬화 전 공유 데이터·수명·기존 제거 결함 | [동시성 검토·검증 계획](development/LOBBY_CHANNEL_CONCURRENCY.md), [미구현 소유권 제안도](diagrams/lobby-channel-parallelism/README.md) |
| 로비 세션 작업 큐·채널 직렬 큐·공통 worker·전역 barrier·밀집 재측정 | [수정 전후 보고서](development/LOBBY_CHANNEL_PARALLELISM.html), [설계 선택 이유](development/LOBBY_CHANNEL_PARALLELISM.md#설계-선택-이유), [구현·계측·검증](development/LOBBY_CHANNEL_PARALLELISM.md), [구현 구조도](diagrams/lobby-channel-parallelism/implementation.html) |
| JobQueue 개선 전 처리량·공정성·개선 방향 | [기준 측정/검토](development/JOBQUEUE_BASELINE.md), [측정 구조도](diagrams/jobqueue-baseline/README.md) |
| 실제 서버 이동/정지·다중 매치 기준 성능·입장 설정·tick/대기 계측 | [실제 서버 기준 측정](development/SERVER_BASELINE.md), [관측 구조도](diagrams/server-baseline/README.md) |
| 로비 패킷 기아·게임 응답 적체 원인·FIFO/전송 배치·전후 성능 | [HTML 요약 보고서](development/JOBQUEUE_IMPROVEMENT.html), [상세 실측·검증 근거](development/JOBQUEUE_IMPROVEMENT.md), [개선 흐름도](diagrams/jobqueue-improvement/README.md) |
| 과거 JobQueue 후보·추가 처리량 비교 (후보 제외) | [HTML 요약 보고서](development/JOBQUEUE_THROUGHPUT.html), [상세 실측·검증 근거](development/JOBQUEUE_THROUGHPUT.md), [소유권 흐름도](diagrams/jobqueue-throughput/README.md) |
| 과거 JobQueue 성능 악화 조사·교차 측정 (도구 보관) | [HTML 조사 보고서](development/JOBQUEUE_REGRESSION.html), [상세 실측·검증 한계](development/JOBQUEUE_REGRESSION.md), [측정 도구 흐름도](diagrams/jobqueue-regression/README.md) |
| IOCP Poll 책임 분리·m_deferred·이전 배치 완료 방식 | [이전 코드 근거와 흐름도](diagrams/iocp-completion-only/README.md) |
| 게임 tick 로직·이동/지형/NPC/송신의 wall·CPU cycle 분석 | [HTML 분석 보고서](development/GAME_TICK_PROFILE.html), [실제 측정 근거](development/GAME_TICK_PROFILE.md), [계측 계약/도구](development/SERVER_LAB.md#게임-tick-구간별-비용-분석), [계측 흐름도](diagrams/game-tick-profile/README.md) |
| NavMesh·HeightMesh 공간 검색·판정 호환성과 전후 성능 | [HTML 개선 보고서](development/TERRAIN_SPATIAL_INDEX.html), [실측·검증 근거](development/TERRAIN_SPATIAL_INDEX.md), [공간 검색 흐름도](diagrams/terrain-spatial-index/README.md) |
| 지형 정적 계산 캐시·Unity 메시 품질 진단 | [HTML 보고서](development/TERRAIN_CACHE.html), [실측·품질 근거](development/TERRAIN_CACHE.md), [캐시 흐름도](diagrams/terrain-cache/README.md) |
| 에이전트와 코드 탐색 | [에이전트 환경](development/AGENTS.md) |
| VS2026 이전 | [마이그레이션 기록](development/VS2026.md) |
| 현재 구성·연결 | [아키텍처](architecture/OVERVIEW.md) |
| 매칭 신청·취소 확인과 재신청 순번 | [여러 클라이언트 대기열 예시](diagrams/matchmaking-queue/queue-contention.html), [통신 순서와 검증](diagrams/matchmaking-queue/README.md), [대기열 변경 전후 실측](development/MATCHMAKING_QUEUE_PERFORMANCE.html) |
| 다중 서버 인스턴스의 C4 구조·배치, 연결 복구와 매치 인계 제안 | [HTML 설계 보고서](development/SERVER_PEER_DESIGN.html), [C4 모델·순서도와 설계 근거](diagrams/server-peer/README.md) |
| 서버 간 매치 등록·보상 ACK와 재연결 검증 | [HTML 구현 보고서](development/SERVER_PEER_ACK.html), [ACK 순서도](diagrams/server-peer/ack.sequence.html) |
| 입장 도중 중단된 경기 슬롯 회수 | [HTML 검증 보고서](development/SERVER_PARTIAL_ADMISSION.html), [회수 순서도](diagrams/server-peer/partial-admission.sequence.html) |
| 게임 슬롯 검색과 만료 검사 비용 | [효율 검토 보고서](development/MATCH_SLOT_ALLOCATION_REVIEW.html), [단독 측정 표본](development/evidence/match-slot-allocation-20261202.json) |
| 서버 공통 기반 구현·종료·회귀 검사 | [ServerCore 구현](architecture/SERVER_CORE.md), [구현 구조도](diagrams/server-core/README.md), [소스·검증 근거](architecture/evidence/server-core-implementation-20261007.json) |
| 서버 잔여 중복 추출·CClient/GameObject 기반·Job 스케줄러 | [현재 구현](architecture/SERVER_CORE.md#서버에-남은-공통-기반의-추가-추출-2026-10-10), [추가 추출 당시 검증 근거](architecture/evidence/server-core-extraction-20261010.json), [현재 작업·검증](../tasks/todo.md) |
| 서버 공통화·후속 테스트 도구 계획 | [1단계 ServerCore 구현 계획](architecture/SERVER_CORE_PLAN.md), [설계도·검증 근거](diagrams/server-core-plan/README.md), [중복 코드 조사](architecture/evidence/server-core-audit-20261007.json) |
| 메시 공유·자원 수명·검증 | [메시 공유 구현](architecture/MESH_SHARING.md), [구조도와 근거](diagrams/mesh-sharing/README.md) |
| 확정 외형·영웅 선택 파츠 최적화 | [구현·검증·실측](portfolio/HERO_SELECTED_PARTS.md), [로딩 흐름도](diagrams/hero-selection/README.md) |
| 선택 스킬의 파티클 버퍼 최적화 | [구현·실측·검증](portfolio/PARTICLE_SELECTED_SKILLS.md), [이전 5개 풀 필요성 검토](portfolio/PARTICLE_POOL_CAPACITY_REVIEW.md), [선택과 생성 흐름](diagrams/particle-selection/README.md) |
| 전체 파티클 공용 GPU 버퍼 풀 | [재사용·확장·종료 해제 및 실측](portfolio/PARTICLE_BUFFER_POOL.md), [현재 메모리 구성 비율](portfolio/PARTICLE_BUFFER_POOL.md#최적화-후-클라이언트-메모리-구성-비율), [수명 흐름도](diagrams/particle-buffer-pool/README.md) |
| 포트폴리오·메모리 실측·맵/영웅 비용 | [포트폴리오 인덱스](portfolio/README.md), [최초 전후 비교](portfolio/CLIENT_MEMORY_OPTIMIZATION.md), [현재 비용 분해와 구간별 전후 비교](portfolio/CLIENT_MEMORY_BREAKDOWN.md) |
| 미니언·몬스터 메모리 공통화 후보 | [현재 공유·텍스처/upload 비용·예상 효과 검토](portfolio/NPC_RESOURCE_SHARING_REVIEW.md) |
| 모델 사이 DDS 공용 자원 | [구현·GPU 검사·조기 해제/BC7/상수 arena 설명](portfolio/NPC_RESOURCE_SHARING_REVIEW.md#후속-적용-모델-dds-공유), [소유권 구조도](diagrams/dds-sharing/README.md) |
| NPC 메모리 최적화 적용 결과 | [임시 upload·BC7·상수 arena 및 3회 실측](portfolio/NPC_MEMORY_OPTIMIZATION.md), [9종 전후 스크린샷](portfolio/evidence/npc-memory-20261005/gallery.html), [상수 수명도](diagrams/npc-memory/README.md) |
| UI BC7 압축·사전 로딩과 UV 보존 | [최종 구현·실측·품질](portfolio/UI_TEXTURE_COMPRESSION.md), [전후 GPU 화면](portfolio/evidence/ui-bc7-20261005/gallery.html), [로딩·UV 흐름도](diagrams/ui-bc7/README.md) |
| 하늘 큐브맵·UI/dissolve 후속 후보 | [DDS 형식·72MiB 후보·upload 수명·GPU 비용 검토](portfolio/SKYBOX_DISSOLVE_OPTIMIZATION_REVIEW.md), [계산·기존 측정 근거](portfolio/evidence/skybox-dissolve-review-20261006.json) |
| 기동·Title·음원과 공통 렌더링 후속 최적화 | [장면별 수명·PCM 직접 조사·우선순위](portfolio/STARTUP_RESOURCE_OPTIMIZATION_REVIEW.md) |
| 코드 개선 후보 | [리팩토링 검토](REFACTORING_PLAN.md) |
| 파일 정리 근거 | [정리 기록](development/CLEANUP.md) |
| GitLab에서 로컬로 이전 | [이전 기록](MIGRATION.md) |
| 현재 작업과 검증 결과 | [작업 목록](../tasks/todo.md) |

확정 설정은 개발 환경 문서에, 구조는 아키텍처 문서에, 검증 기록은 작업 목록에 둔다. 과거 분석 결과와 현재 적용 결과를 구분한다.
