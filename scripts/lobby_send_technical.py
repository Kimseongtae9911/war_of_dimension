"""송신 지연 보고서의 기술 설명과 측정 snapshot 기반 코드 발췌."""
import hashlib
from pathlib import Path
import textwrap


def build_technical(evidence: Path):
    receipts = []

    def code(title, stage, path, anchor, needle, count):
        source = evidence / stage / 'source-snapshot' / path
        raw = source.read_bytes()
        lines = raw.decode('utf-8-sig').splitlines()
        begin = next(i for i, line in enumerate(lines) if anchor in line)
        begin = next(i for i in range(begin, len(lines)) if needle in lines[i])
        excerpt = textwrap.dedent('\n'.join(lines[begin:begin + count])).rstrip()
        item = dict(title=title, stage=stage, path=path, line=begin + 1,
                    code=excerpt, snapshot=str(source), source_sha256=hashlib.sha256(raw).hexdigest())
        receipts.append(item)
        return item

    packet = 'Server/ServerCore/include/ServerCore/PacketBatch.h'
    net = 'Server/ServerCore/src/Net.cpp'
    sender = 'Server/Lobby_Server/CPacketSender.cpp'
    height = 'Server/Lobby_Server/LobbyHeightQuery.h'
    deadline = 'Server/ServerCore/include/ServerCore/DeadlineWait.h'
    project = 'Server/Lobby_Server/Lobby_Server.vcxproj'
    technical = {
        'packing': {
            'codes': [
                code('이전 · 이동 패킷 하나씩 context로 제출', 'before', sender,
                     'void CPacketSender::SendMovePackets', 'packet.direction =', 6),
                code('변경 · 수신자 slot에 완전한 패킷을 이어 붙임', 'finish', packet,
                     'void Append(', 'if (block.m_length +', 5),
                code('변경 · 묶음 전용 복사 경로와 단일 패킷 경로 분리', 'finish',
                     'Server/ServerCore/include/ServerCore/Session.h', 'static void SendMany',
                     'if (frame.m_packetBlock)', 11),
            ],
            'notes': [
                ('묶는 기준은 수신자',
                 'CUserMgr::FlushVisibility가 채널의 ADD/REMOVE 판정을 마친 뒤, CViewList::SendMovement → '
                 'CPacketSender::AppendMovement를 호출한다. PacketBatch::m_slots는 받는 사람별 버퍼다. '
                 'm_touched는 이번 flush에서 사용한 slot만, m_ready는 제출할 block만 관리한다.'),
                ('4KiB와 8개의 의미',
                 '로비의 Capacity=4096, SubmitCount=8이다. 버퍼가 차거나 flush가 끝나면 제출하며 다음15ms를 기다리지 않는다. '
                 '같은 flush에서64명의 좌표를 한 수신자에게 보낼 때 64×27=1,728B이므로 정상 경로에서는64개의 이동 frame을 '
                 'context 하나에 담을 수 있다. wire의 개별27B 패킷 형식은 유지한다.'),
                ('SendMany와 WSASend는 다른 단계',
                 'SendMany는 여러 socket의 제출을 서비스 잠금 한 번으로 처리한다. 서로 다른 수신자를 WSASend 한 번으로 '
                 '보내는 기능은 아니다. 기존 IssueSend는 같은 socket의 대기 context를 최대64개 모아 '
                 'm_sendBytes에 복사한 뒤 WSASend를 호출한다. 부분 완료 시 m_sendOffset 뒤의 남은 bytes를 재제출한다.'),
                ('수명과 느린 수신자',
                 'PacketBatch는 채널 직렬 실행에서만 수정하고, CopyPackets가 pool context의 송신 저장소로 복사한다. '
                 '256B를 넘는 송신만 별도 vector를 사용하고 수신 버퍼256B는 유지한다. vector capacity는 pool 재사용 동안 남으므로 재할당 비용과 상주 메모리를 교환한다. '
                 'native 송신 중 socket 배치 bytes는 유지되며 완료 후 context를 반환한다. 미완료 payload64KiB 이상이면 '
                 '개별 frame으로 풀어 entity별 latest 병합을 사용한다. direction==0은 latestKey가 없어 정지/FIFO barrier가 된다. '
                 '64KiB는 전환 기준이며 메모리의 hard cap이 아니다.'),
            ],
        },
        'query': {
            'codes': [
                code('직전 후보 · 수신자마다 서비스 잠금을 획득', 'final', sender,
                     'void CPacketSender::SubmitMovement', 'for (const auto& block', 5),
                code('최종 · socket 배열 전체를 한 잠금 안에서 순회', 'finish', net,
                     'void IocpService::PendingSendBytes', 'std::lock_guard lock(m_mutex)', 11),
            ],
            'notes': [
                ('span은 복사 없이 목록을 전달',
                 'SubmitMovement가 최대8개 SOCKET과 결과 uint64_t를 stack의 std::array에 준비한다. '
                 'std::span은 이 배열의 범위만 전달하며 소유권을 넘기지 않는다. 동기 조회가 반환된 뒤 같은 순서의 '
                 'pendingBytes[index]로64KiB 정책을 선택한다. 두 span의 길이가 다르면 조회 전에 예외를 낸다.'),
                ('조회 잠금 8회 → 1회',
                 '8개 수신자 묶음 기준으로 대기량 조회의 서비스 mutex 획득이8회에서1회로 줄었다. '
                 '별도의 SendMany 제출 잠금1회까지 세면 해당 두 단계는9회→2회다. '
                 'pool 등의 다른 잠금까지 모두 사라진다는 의미는 아니며, 조회 자체도 lock-free는 아니다.'),
                ('일관된 조회와 제출의 원자성은 다름',
                 '하나의 잠금 안에서 목록을 읽지만 잠금을 해제한 뒤 IOCP 완료나 다른 제출이 발생할 수 있다. '
                 '따라서 조회+송신 전체가 하나의 원자적 연산은 아니다. unknown socket은0, 중복 socket은 같은 순서로 '
                 '결과를 반환한다. 합계는 active/부분 전송 context도 전체 m_length로 센다.'),
            ],
        },
        'timer': {
            'codes': [
                code('이전 · condition_variable의 마감 대기', 'before',
                     'Server/Lobby_Server/CNetworkMgr.cpp', 'void CNetworkMgr::TimerFunc',
                     'const auto deadline =', 6),
                code('변경 · 상대 마감을 설정하고 알림/타이머를 함께 대기', 'finish', deadline,
                     'void Wait(', 'LARGE_INTEGER due{};', 9),
            ],
            'notes': [
                ('마감은 유지하고 대기 수단을 변경',
                 'DeadlineWait 생성자가 CREATE_WAITABLE_TIMER_HIGH_RESOLUTION으로 timer를 만든다. '
                 'Wait는 steady_clock의 남은 시간을100ns 단위로 올림하고 음수 상대 마감으로 설정한다. '
                 'SetWaitableTimerEx의 반복 period는0이므로 매번 다음 마감을 직접 지정한다. '
                 '기존 ScheduleMovementUpdate의 실행 완료 후 now+15ms·단일 pending 정책은 유지했다.'),
                ('깨움 유실을 피하는 알림 event',
                 'HANDLE[0]은 auto-reset event, HANDLE[1]은 timer다. RegisterEvent는 더 이른 예약이 들어오면 '
                 'SetEvent로 깨운다. timer thread는 m_timerMutex를 풀고 기다리므로 producer가 예약을 추가할 수 있다. '
                 'unlock과 Wait 사이에 온 알림도 event에 남으며, 깨어난 뒤 queue·종료 조건·현재 시각을 다시 검사한다.'),
                ('timer는 게임 상태를 실행하지 않음',
                 '마감이 되면 event.m_dispatch가 유저 작업 큐에 갱신을 게시한다. '
                 '실제 이동은 채널 직렬 큐에서 generation 검사 후 수행한다. '
                 '따라서 timer 지각과 channel dispatch 대기는 별도 비용이며, 이 변경이15ms 실행을 보장하지는 않는다. '
                 '미지원 오류에서는 일반 timer로 돌아가고 스레드 join 후 HANDLE을 닫는다.'),
            ],
        },
        'height': {
            'codes': [
                code('변경 · 한 필드의 삼각형4개 값을 연속 저장', 'finish', height,
                     'struct alignas(16) Block', 'struct alignas(16) Block', 6),
                code('변경 · 로드 시 candidate ID를 block/lane으로 배치', 'finish', height,
                     'void Build(', 'const auto id = globals[offset];', 11),
                code('변경 · local hit보다 앞선 global ID만 검사', 'finish', height,
                     'bool Cast(', 'if (block.m_ids[0] >= limit)', 9),
            ],
            'notes': [
                ('AoS 조회를 질의용 SoA 배치로 변경',
                 '원래 geometry/Prepared 캐시를 그대로 두고, 전역 후보만 별도 배열로 전치했다. '
                 'm_values[field][lane]에서 field는 정점xyz·법선xyz·두 변xyz·내적3개·역수의16개 값, '
                 'lane은 삼각형4개 중 하나다. 같은 field의4개 float가 붙어 있어 _mm_load_ps로 한 번에 읽는다. '
                 'alignas(16)은 이 aligned load의 정렬 조건이다.'),
                ('SIMD는 스레드4개가 아님',
                 '한 스레드가 SSE의4-lane float 명령으로 삼각형4개를 병렬 계산한다. '
                 '모델 로드 때 준비하고 이후 읽기 전용이므로 채널들이 공유한다. '
                 'm_ids는 원본 후보 ID, m_mask는 높이 필터/유효 lane을 나타낸다. '
                 '기존 spatial index의 셀/후보를 다시 나누거나 OBJ를 수정한 작업은 아니다.'),
                ('빠르게 검사해도 기존 첫 hit를 선택',
                 'local 후보의 첫 hit ID를 limit에 두고 그보다 앞선 global 후보만 검사한다. '
                 '예를 들어 local hit가900, global hit가140이면140을 선택하고, global ID1000은 검사할 필요가 없다. '
                 'block은 원본 ID 순서이며 유효 hit mask의 가장 낮은 bit를 선택한다. '
                 '가장 가까운 면을 새로 선택하는 알고리즘으로 바꾼 것이 아니다.'),
                ('판정과 fallback',
                 '기존 float 연산 순서와 높이 보정 규칙을 보존한다. 비수직 ray, 비정상/범위 밖 높이, '
                 'source count/index 불일치 등은 원래 RayCast로 돌아간다. '
                 '같은 개수의 모델을 다시 로드해도 내용이 바뀌면 Build를 다시 해야 한다. '
                 '65,840 bit 일치 검사는 실제 수행한 표본 범위의 근거다.'),
            ],
        },
        'compiler': {
            'codes': [
                code('이전 · Release x64에도 Optimization=Disabled', 'before', project,
                     "'Release|x64'\">", '<WholeProgramOptimization>false', 2),
                code('변경 · 같은 구성의 Optimization=MaxSpeed', 'finish', project,
                     "'Release|x64'\">", '<WholeProgramOptimization>false', 2),
            ],
            'notes': [
                ('프로젝트 구성 이름과 실제 옵션을 구분',
                 '변경 위치는 Lobby_Server.vcxproj의 Release|x64 ItemDefinitionGroup이다. '
                 'Optimization=MaxSpeed가 /O2로 연결되어 인라인·불필요 연산 제거 등 컴파일러 최적화를 허용한다. '
                 '기존 Release도 NDEBUG와 Release runtime을 사용했으므로 /Od 상태를 Debug 빌드와 동일하다고 볼 수는 없다.'),
                ('알고리즘 수정과 별도로 해석',
                 'WholeProgramOptimization=false를 유지했으며 /fp:fast를 새로 사용하지 않았다. '
                 '실제 컴파일 기록의 /fp:precise를 확인했다. /O2 적용은 전체 프로그램 /GL 활성화와 다른 설정이다. '
                 '전체 전후에는 설정 효과도 포함하므로, 양쪽 /O2인 별도1페어를 함께 제시했다.'),
            ],
        },
        'observer': {
            'references': [('Python ctypes.CDLL 호출·GIL 규약', 'https://docs.python.org/3/library/ctypes.html#ctypes.CDLL')],
            'codes': [
                code('변경 · Python은 native 결과를 묶어서 반영', 'finish', 'tools/server_lab/runner.py',
                     'async def receive(self):', 'if isinstance(self.moves, NativeMoves)', 8),
                code('변경 · 연속 이동 frame만 최대32개 검사', 'finish', 'tools/server_lab/native/Decoder.cpp',
                     'void DecodeMoves(', 'for (uint32_t offset =', 6),
            ],
            'notes': [
                ('TCP chunk와 frame을 구분',
                 'reader가 받은 bytes를 pending에 보존하고 decoder는 완전한27B 이동 frame만 최대32개 소비한다. '
                 '다른 종류·불완전한 frame·범위 밖 ID에서는 멈춰 기존 Python 경로로 넘긴다. '
                 '처리한 개수만큼 offset과 sequence를 증가시키고 await asyncio.sleep(0)으로 입력/취소 task에 양보한다.'),
                ('검증을 줄이지 않고 호출 비용을 줄임',
                 'C++이 frame 길이·종류·유한xyz를 검사하고 ID별 최신 body/sequence 및 본인 이동 거리·정지를 기록한다. '
                 'Python은 결과 개수와 최종 위치를 한 번에 반영한다. 엔트리는4,096×34B=136KiB이며 '
                 'Python 객체/키 목록의 추가 비용은 이 계산에 포함하지 않았다.'),
                ('ABI와 메모리 수명',
                 'ctypes 구조체 크기는34B/177B이며 DecoderLayout() 값도 대조한다. '
                 'bytearray의 from_buffer view와 엔트리 배열은 동기 C 호출 동안 유지하고 반환 뒤에만 입력 버퍼를 정리한다. '
                 'ctypes.CDLL 호출 중에는 GIL이 해제되지만 이 event loop의 다른 coroutine은 C 호출이 반환되고 await에서 양보한 뒤 실행된다. '
                 '게임 로직을 별도 worker로 병렬 처리한 변경은 아니다. '
                 'headless 로비 경로에만 선택 적용하고 같은 DLL을 양쪽 서버 측정에 사용한다.'),
            ],
        },
        'telemetry': {
            'codes': [
                code('변경 · native batch를 처음 만들 때만 대기를 기록', 'finish', net,
                     'void IocpService::IssueSend', 'if (queued->m_sendEnqueuedUs)', 7),
                code('변경 · 교체 실패 이유를 저장하고 제한 재시도', 'finish',
                     'Server/ServerCore/src/Telemetry.cpp', 'void TelemetryReporter::Sample',
                     'for (int attempt = 0; attempt < 4;', 12),
            ],
            'notes': [
                ('측정 시작·끝의 정확한 위치',
                 'QueueSend가 Begin 성공 후 enqueue 시각을 기록한다. IssueSend에서 m_sendBatch가 비었을 때 '
                 '첫 native 배치 대상으로 선정하며 차이를 histogram에 넣는다. 부분 전송 재시도는 기존 batch를 사용하므로 '
                 '중복 기록하지 않는다. WSASend 내부 시간·애플리케이션 준비·원격 수신 시간은 포함하지 않는다.'),
                ('작아 보이는 context 수를 bytes로 보완',
                 'Stats는 서비스 잠금 안에서 각 m_sends의 m_length를 더한다. '
                 '이미 일부를 보낸 active context도 전체 길이로 포함하므로 kernel TCP 큐나 남은 bytes와 다르다. '
                 'oldest_wait_us는 active batch 밖의 가장 오래된 항목이다. '
                 'latest 병합으로 payload를 바꿔도 최초 enqueue age를 유지하므로 최신 좌표의 나이와 구분한다.'),
                ('파일 교체의 실패 경로',
                 '.tmp를 완성한 뒤 MoveFileExW로 snapshot을 교체한다. 공유/접근 오류만 최초 시도 외 최대3회 재시도하며 '
                 'Sleep(1)은 reporter thread에만 적용한다. OS 스케줄링 때문에 실제 경과 시간이3ms 이내라고 보장하지 않는다. '
                 '실패 누계와 마지막 오류는 다음 성공 snapshot에 반영되고 회복 뒤에도 과거 오류를 유지한다.'),
            ],
        },
    }
    return technical, receipts
