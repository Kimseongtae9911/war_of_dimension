# 로비 Cell 쌍 처리 개선 · 근거

반복 후보 구성·사용자 재조회를 제거했다. CPU 중앙값은 0.9~7.0% 낮아졌지만 실질 이득은 제한적이다.

- 실행 32회(목표 유효30회) · 기능/종료 실패 0회 · 계측 실패 1회 · 생성기 한계 0회 · 유효 전후 15페어 · 최초 중단 기록: functional-or-shutdown-failure
- [HTML 보고서](LOBBY_CELL_PROCESS.html), [설계 이유](../diagrams/lobby-cell-process/README.md)
- 원시 자료: `artifacts/logs/lobby-cell-process-20261023` (Git 제외)
- 비교: 최초 Cell + 연결 종료 수정 → 셀 쌍 직접 순회 + 관찰자 참조 재사용
- 정확한 거리/시간/wire·동시성 경계 유지. 기존 관찰자 순회와 밀집 방송은 남는다.

| 조건 | CPU % | 패킷 대기 p99 ms | 이동 간격 p99 ms | 이동 갱신/s | native 프레임/s |
|---|---|---|---|---|---|
| 4x32 | 12.17 → 11.32 | 16.38 → 16.38 | 65.54 → 65.54 | 2,997.81 → 2,870.31 | 96,421.39 → 92,322.13 |
| 1x128 | 18.25 → 17.89 | 65.54 → 65.54 | 131.07 → 65.54 | 2,024.80 → 2,207.75 | 208,893.51 → 200,850.58 |
| 4x64 | 36.34 → 35.99 | 16.38 → 16.38 | 65.54 → 65.54 | 8,792.75 → 9,101.44 | 203,756.11 → 197,325.37 |

표는 실행별 중앙값이다. p99는 bucket 상한. 실제 갱신량은 고정되지 않으므로 CPU 단독 절감률을 처리 효율/최대 동접으로 해석하지 않는다. 원시 JSON에는 실패와 생성기 제한도 남는다.

재생성: `.runtime/report-venv/Scripts/python.exe scripts/Build-LobbyCellProcessReport.py --results artifacts/logs/lobby-cell-process-20261023/comparison --supplement artifacts/logs/lobby-cell-process-20261023/comparison-4x64-retry --profile artifacts/logs/lobby-cell-process-20261023/profile`

정적 HTML/SVG/수치·링크/독립 PNG를 검사하되 전체 HTML 브라우저 검수는 기존 정책 차단으로 미수행이다. 회귀 로그·소스/EXE hash·검증 manifest는 위 근거 디렉터리에 보존한다. 새 빌드 경고는 빌드 로그에서 구분하며 운영 DB·전체 GUI·장시간·race detector를 검증했다고 주장하지 않는다.
