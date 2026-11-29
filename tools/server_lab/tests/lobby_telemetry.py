"""자체 LOCAL_TEST 서버의 metrics 파일 교체 실패와 회복 검증. 서버 실행 후 --metrics 지정."""
import argparse, ctypes, json, time
from ctypes import wintypes as w
from pathlib import Path


def check(path):
    kernel = ctypes.WinDLL('kernel32', use_last_error=True)
    kernel.CreateFileW.argtypes = [w.LPCWSTR, w.DWORD, w.DWORD, w.LPVOID, w.DWORD, w.DWORD, w.HANDLE]
    kernel.CreateFileW.restype = w.HANDLE
    kernel.CloseHandle.argtypes = [w.HANDLE]
    before = json.loads(path.read_text())
    handle = kernel.CreateFileW(str(path), 0x80000000, 1, None, 3, 0, None)
    if handle == w.HANDLE(-1).value:
        raise ctypes.WinError(ctypes.get_last_error())
    try:
        time.sleep(2.2)
        assert json.loads(path.read_text())['sequence'] == before['sequence'], 'replace should be blocked'
    finally:
        kernel.CloseHandle(handle)
    deadline = time.monotonic() + 5
    while time.monotonic() < deadline:
        after = json.loads(path.read_text())
        if after['sequence'] > before['sequence']:
            break
        time.sleep(.1)
    assert after['telemetry_export']['replace_failures'] >= 4
    assert after['telemetry_export']['last_error'] in (5, 32)
    assert not after['stopped'] and after['jobs_failed'] == 0
    return {'passed': True, 'case': 'blocked-replace-and-recovery', 'export': after['telemetry_export'], 'sequence_before': before['sequence'], 'sequence_after': after['sequence']}

if __name__ == '__main__':
    parser = argparse.ArgumentParser()
    parser.add_argument('--metrics', type=Path, required=True)
    parser.add_argument('--output', type=Path, required=True)
    args = parser.parse_args()
    result = check(args.metrics.resolve())
    args.output.write_text(json.dumps(result, indent=2), encoding='utf-8')
    print(json.dumps(result))
