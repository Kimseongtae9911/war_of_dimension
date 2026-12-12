# 에이전트 개발 환경

이 디렉터리의 설명은 VAFK Server의 `AGENTS.md` → 작업 지침 인덱스 → 영역 문서 구조를 이 C++ 프로젝트에 맞춰 적용한 결과다.

## 공통 지침

- Codex·Claude Code·Gemini/Antigravity는 저장소 루트의 `AGENTS.md`를 공유한다.
- `CLAUDE.md`와 `GEMINI.md`에서 공통 지침으로 연결한다.

## C++ 코드 탐색

```powershell
./scripts/New-CompilationDatabase.ps1
./scripts/Test-AgentEnvironment.ps1
```

`rg`로 파일과 참조를 찾는다. `compile_commands.json`은 프로젝트의 `ClCompile` 목록, C++20, 빌드 구성, MSVC·Windows SDK include 경로를 사용한다. 컴퓨터별 절대 경로가 포함돼 Git에서 제외한다.

기존 일부 클라이언트 소스는 CP949였고 서버·다른 클라이언트 소스는 UTF-8이었다. VS2026 이전 단계에서 핵심 모듈의 비 UTF-8 텍스트 파일을 엄격하게 변환·검증하여 에이전트와 컴파일러의 해석을 맞췄다.

## 코드 리뷰 절차

같은 코드 버전과 요청 범위에 대해 자체 리뷰와 OCR 리뷰를 각각 진행한다. OCR 위임 모드에서 에이전트가 규칙을 적용한 검토는 OCR 리뷰 한 번으로만 집계한다.

- 일반 리뷰에서는 정적 검토와 필요한 기능 확인만 한다. 부하 시험, 처리량·지연 측정, 개선 전후 성능 비교는 사용자가 별도로 요청할 때만 진행한다.

### 1. 자체 리뷰

- OCR 규칙과 결과를 보기 전에 요구사항과 실제 실행 흐름을 따라 코드를 직접 검토한다. 정상 동작과 실패 경로를 확인하고 발견 사항과 근거를 먼저 기록한다.
- 변경 전후의 호출부·프로토콜·테스트와 관련 다이어그램을 대조한다. 서버는 신청 순서, 중복 메시지, 연결 단절, 재시작, 자원 수명과 실패 후 정리까지 확인한다.

### 2. OCR 리뷰

- [OpenCodeReview](https://github.com/alibaba/open-code-review)의 `open-code-review-delegate` 스킬을 기본으로 사용한다. OCR이 대상과 규칙을 정하고 현재 에이전트가 코드를 검토한다. 별도 모델로 실행하는 `open-code-review`는 해당 모델 사용이 승인되고 연결 설정이 준비된 경우에 사용한다.
- OCR 설치 여부는 `ocr --version`으로 확인한다. 새 개발 환경에서는 `npm install -g @alibaba-group/open-code-review`로 CLI를 설치하고 공식 저장소의 `skills/open-code-review-delegate`와 `skills/open-code-review`를 에이전트 스킬 경로에 설치한다.

```powershell
# 작업 트리 전체는 빈 배열, 단일 커밋은 @('--commit', 'HEAD')를 사용한다.
$reviewRange = @('--from', 'main', '--to', 'HEAD')
$preview = ocr delegate preview --format json @reviewRange | ConvertFrom-Json
if ($LASTEXITCODE -ne 0) { throw 'OCR 대상 조회 실패' }
$paths = @($preview.reviewable_files | ForEach-Object { $_.path })
if ($paths.Count -gt 0) {
    ocr delegate rule --format json @reviewRange @paths
    if ($LASTEXITCODE -ne 0) { throw 'OCR 규칙 조회 실패' }
}
```

- 범위 비교는 실제 기준 커밋과 대상 커밋을 지정한다. 브랜치 비교에는 미커밋 변경이 포함되지 않는다. 특정 모듈만 요청받으면 해당 경로를 기준으로 범위를 좁히고 제외 항목을 확인한다.
- 같은 범위의 실제 diff를 파일별로 읽고 규칙과 대조한다. 변경이 없는 파일도 전체 구현 검토 대상이면 직접 읽는다. 자동 제외 파일, 미검토 파일과 이유를 구분한다.

### 3. 교차 검증과 보고

- 두 리뷰의 결과를 대조해 중복은 합치고, 한쪽에서만 발견한 문제도 코드와 필요한 기능 테스트로 확인한다. 각 항목에 발견 경로를 자체·OCR·공통으로 표시한다.
- 두 단계의 수행 여부를 각각 명시한다. 한 단계가 막히면 가능한 검토를 계속하고 진행하지 못한 범위와 사유를 남긴다.
- 결과에는 심각도, 경로·줄 번호, 발생 조건, 사용자 영향, 수정 방향과 검증 근거를 적는다. OCR 모드와 검토한 파일 수를 기록하고 코드 추론과 재현 결과를 구분한다.
- 리뷰만 요청받으면 결함을 보고한다. 수정까지 요청받으면 관련 기능을 검증하고 수정된 범위에 자체 리뷰와 OCR 리뷰를 다시 수행한다.

## 구조 문서 도구

VAFK의 프로젝트 Archify 2.16 패키지를 `.agents/skills/archify`에 같은 버전으로 복사했다. 갱신은 별도 요청으로 수행한다.

```powershell
node .agents/skills/archify/bin/archify.mjs doctor
```

구조·흐름 변경은 [Archify 지침](../guides/archify.md)을 따른다. 현재 로컬 구성은 [런타임 다이어그램](../diagrams/local-runtime/runtime.architecture.html)에 있다. 설명은 한글이고 고정 Viewer UI는 영어다.
