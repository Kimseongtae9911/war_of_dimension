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

## 구조 문서 도구

VAFK의 프로젝트 Archify 2.16 패키지를 `.agents/skills/archify`에 같은 버전으로 복사했다. 갱신은 별도 요청으로 수행한다.

```powershell
node .agents/skills/archify/bin/archify.mjs doctor
```

구조·흐름 변경은 [Archify 지침](../guides/archify.md)을 따른다. 현재 로컬 구성은 [런타임 다이어그램](../diagrams/local-runtime/runtime.architecture.html)에 있다. 설명은 한글이고 고정 Viewer UI는 영어다.
