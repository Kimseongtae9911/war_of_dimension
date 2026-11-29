"""동일한 고정 시나리오에서 두 Release x64 클라이언트를 교대로 실행한다."""

import argparse
import hashlib
import json
import statistics
import subprocess
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
FIXTURE = ROOT / "scripts/client-benchmark/ClientBenchmark.cpp"
CLI = '''	if (arguments && argumentCount >= 2 && wcscmp(arguments[1], L"--benchmark-client-test") == 0)
	{
		if (argumentCount != 3) { LocalFree(arguments); return 2; }
		const std::wstring report = arguments[2];
		LocalFree(arguments);
		return gGameFramework.BenchmarkClientTest(report.c_str());
	}
'''
PHASES = (
    "startup_to_title", "title_idle", "title_to_lobby", "lobby_to_ready", "ready_to_ingame",
    "ingame_environment", "ingame_to_lobby", "lobby_to_ready_repeat", "ready_to_ingame_repeat",
)


def insert(path, anchor, block, marker):
    content = path.read_bytes()
    ending = b"\r\n" if b"\r\n" in content else b"\n"
    position = content.find(anchor.encode())
    if position < 0:
        raise RuntimeError(f"계측 삽입 위치를 찾을 수 없습니다. {path}")
    if marker.encode() not in content:
        addition = block.encode().replace(b"\n", ending)
        path.write_bytes(content[:position] + addition + content[position:])


def build(snapshot, msbuild, output, version):
    if snapshot.resolve() == ROOT:
        raise RuntimeError("기준·개선 각각에 격리된 클라이언트 복제본이 필요합니다.")
    client = snapshot / "Client/WarOfDimension"
    project = client / "WarOfDimension.vcxproj"
    (client / FIXTURE.name).write_bytes(FIXTURE.read_bytes())
    insert(client / "GameFramework.h", "\tint AuditHeroSelection(", "\tint BenchmarkClientTest(const wchar_t* reportPath);\n", "BenchmarkClientTest")
    insert(client / "WarOfDimension.cpp", '\tif (arguments && argumentCount >= 2 && wcscmp(arguments[1], L"--capture-ui")', CLI, "BenchmarkClientTest")
    insert(project, '    <ClCompile Include="GameFramework.cpp" />', '    <ClCompile Include="ClientBenchmark.cpp" />\n', "ClientBenchmark.cpp")
    network = client / "NetworkManager.cpp"
    data = network.read_bytes()
    original = b"if (ClientMemoryProfileActive()) return;"
    offline = b"if (ClientMemoryProfileActive() || ip.empty()) return;"
    if offline not in data:
        if data.count(original) != 1:
            raise RuntimeError("오프라인 계측 초기화 경계를 찾을 수 없습니다.")
        network.write_bytes(data.replace(original, offline))

    # 기준본에서도 초기화되지 않은 sampler 필드 때문에 장치 생성이 중단된다.
    # 같은 초기화로 두 버전의 성능을 비교한다.
    framework = client / "GameFramework.cpp"
    data = framework.read_bytes()
    for original, initialized in (
        (b"D3D12_STATIC_SAMPLER_DESC pd3dSamplerDescs[4];", b"D3D12_STATIC_SAMPLER_DESC pd3dSamplerDescs[4]{};"),
        (b"D3D12_ROOT_PARAMETER pd3dRootParameters[26];", b"D3D12_ROOT_PARAMETER pd3dRootParameters[26]{};"),
        (b"pd3dRootParameters[18].Constants.", b"pd3dRootParameters[18].Descriptor."),
    ):
        data = data.replace(original, initialized)
    framework.write_bytes(data)
    logfile = output / f"{version}.build.log"
    result = subprocess.run(
        [str(msbuild), str(project), "/m:1", "/p:Configuration=Release", "/p:Platform=x64", "/nologo",
         "/clp:ErrorsOnly", "/fl", f"/flp:logfile={logfile};verbosity=normal"],
        cwd=snapshot, check=False, creationflags=subprocess.CREATE_NO_WINDOW,
        stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
    )
    if result.returncode:
        (output / f"{version}.build-errors.txt").write_bytes(result.stdout)
        raise RuntimeError(f"Release x64 빌드 실패. {logfile}")
    executable = snapshot / "artifacts/bin/Release/Client/WarOfDimension.exe"
    return client, executable


def collect(client, executable, output, run, version):
    report = output / f"{version}-{run}.jsonl"
    with (output / f"{version}-{run}.log").open("wb") as log:
        result = subprocess.run(
            [str(executable), "--benchmark-client-test", str(report)],
            cwd=client, stdout=log, stderr=subprocess.STDOUT, timeout=150,
            check=False, creationflags=subprocess.CREATE_NO_WINDOW,
        )
    if result.returncode or not report.exists():
        raise RuntimeError(f"실행 실패 {version} {run}, 종료 코드 {result.returncode}. {output}")
    rows = [json.loads(line) for line in report.read_text("utf-8").splitlines()]
    if rows[-1] != {"ok": True} or tuple(row["phase"] for row in rows[:-1]) != PHASES:
        raise RuntimeError(f"측정 구간이 누락됐습니다. {report}")
    log = (output / f"{version}-{run}.log").read_bytes()
    if b"Err:" in log or b"Loading Render err:" in log:
        raise RuntimeError(f"프레임 또는 로딩 예외가 있습니다. {report}")
    print(f"{version} {run} 완료", flush=True)
    return {row["phase"]: row for row in rows[:-1]}


def summarize(runs):
    result = {}
    for phase in PHASES:
        fields = runs[0][phase].keys() - {"phase"}
        result[phase] = {
            key: {
                "median": statistics.median(run[phase][key] for run in runs),
                "min": min(run[phase][key] for run in runs),
                "max": max(run[phase][key] for run in runs),
            }
            for key in sorted(fields)
        }

    for name, ready, ingame in (
        ("lobby_to_ingame", "lobby_to_ready", "ready_to_ingame"),
        ("lobby_to_ingame_repeat", "lobby_to_ready_repeat", "ready_to_ingame_repeat"),
    ):
        times = [item[ready]["wallMs"] + item[ingame]["wallMs"] for item in runs]
        result[name] = {"wallMs": {"median": statistics.median(times), "min": min(times), "max": max(times)}}
    return result


def sha(path):
    with path.open("rb") as file:
        return hashlib.file_digest(file, "sha256").hexdigest()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--before", type=Path, required=True)
    parser.add_argument("--after", type=Path, required=True)
    parser.add_argument("--msbuild", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--runs", type=int, default=3)
    args = parser.parse_args()
    if args.runs < 1 or args.before.resolve() == args.after.resolve():
        parser.error("서로 다른 복제본과 1회 이상의 실행이 필요합니다.")
    output = args.output.resolve()
    output.mkdir(parents=True, exist_ok=False)
    variants = {
        name: build(snapshot.resolve(), args.msbuild.resolve(), output, name)
        for name, snapshot in (("before", args.before), ("after", args.after))
    }
    runs = {name: [] for name in variants}
    for run in range(args.runs + 1):
        order = ("after", "before") if run % 2 else ("before", "after")
        for name in order:
            result = collect(*variants[name], output, run, name)
            if run:
                runs[name].append(result)
    report = {
        "configuration": "Release x64",
        "resolution": [1920, 1080],
        "freshProcesses": True,
        "warmupRunsPerVersion": 1,
        "runsPerVersion": args.runs,
        "memorySamplePeriodMs": 25,
        "fixtureSha256": sha(FIXTURE),
        "evidence": {},
    }
    for name, (client, executable) in variants.items():
        report["evidence"][name] = {
            "executableSha256": sha(executable),
            "skyboxSha256": sha(client / "Skybox/Space.dds"),
            "phases": summarize(runs[name]),
        }
    (output / "comparison.json").write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")


if __name__ == "__main__":
    main()
