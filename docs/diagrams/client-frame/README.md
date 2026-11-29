# 클라이언트 프레임 제출과 자원 재사용

[프레임 순서도](frame.html) · [Archify 원본](frame.sequence.json)

인게임은 프레임 동안 캐릭터를 한 번 갱신하고 그림자와 본 패스에서 계산된 상태를 함께 쓴다. 맵은 초기 배치 후 그리기 순서와 정적 객체·재질 상수를 확정한다. 정적 상수는 맵이 소유한 64KiB 페이지에 256바이트 단위로 들어가며 장면 teardown의 GPU 완료 이후 반환된다. [장면 렌더링](../../../Client/WarOfDimension/Scene.cpp) · [정적 페이지](../../../Client/WarOfDimension/ObjectConstantArena.cpp)

같은 D3D12 큐에 3D와 11On12 UI 작업을 순서대로 넣고, UI가 백 버퍼를 PRESENT 상태로 전이한 뒤 Flush한다. 프레임 종료 fence가 완료되면 CPU가 파티클 개수를 읽고 다음 프레임 데이터를 준비한다. 로딩과 메인 스레드가 같은 fence를 사용할 때는 신호값 발급과 제출을 묶어 순서를 보장한다. [프레임과 fence](../../../Client/WarOfDimension/GameFramework.cpp) · [UI 자원 반환](../../../Client/WarOfDimension/UILayer.cpp) · [Microsoft의 11On12 제출 순서](https://learn.microsoft.com/en-us/windows/win32/direct3d12/direct3d-11-on-12)

장면 전환에서는 메인 스레드가 GPU 업로드 완료를 확인하고 로딩 작업자에 종료를 요청한다. 로딩 작업자는 진행률을 읽어 표시하고, 메인 스레드는 합류 이후 목적지 프레임을 그린다. 로딩 진행률은 atomic 값으로 전달하며 진행 막대 보간과 장면 준비의 종료 조건을 분리했다.

## 재생성 및 검증

Archify 2.16으로 검증 9개를 통과했다. 네 화면 크기의 자동 배치 검사를 통과했고 1440×900 라이트, 2048×1320 다크 캡처에서 라벨과 연결선 가림을 확인했다. 고정 Viewer 조작부는 영어로 표시된다.

```powershell
node .agents/skills/archify/bin/archify.mjs validate sequence docs/diagrams/client-frame/frame.sequence.json --quality showcase --json
node .agents/skills/archify/bin/archify.mjs deliver sequence docs/diagrams/client-frame/frame.sequence.json docs/diagrams/client-frame/frame.html --quality showcase --json
node .agents/skills/archify/bin/archify.mjs visual-check docs/diagrams/client-frame/frame.html --json
```
