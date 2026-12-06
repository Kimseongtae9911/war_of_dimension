"""송신/예약/계산 개선의 동결된 실측을 기술별 탭 보고서로 작성한다."""
import argparse
import base64
from collections import defaultdict
import html
import io
import json
import os
from pathlib import Path
import statistics

from lobby_send_technical import build_technical

ROOT = Path(__file__).resolve().parents[1]
LIMITS = {'packet': 16.384, 'gap': 32.768, 'send': 16.384}
FIELDS = {'packet': ('packet_job_wait_us', '입력 작업 대기 p99', 'ms'),
          'gap': ('lobby_movement_gap_us', '이동 갱신 간격 p99', 'ms'),
          'send': ('send_wait_us', '송신 시작 대기 p99', 'ms'),
          'cpu': ('cpu_percent', '서버 CPU', '% / 전체 논리 코어'),
          'native': ('send_native_calls_per_s', 'native 송신', 'calls/s'),
          'bytes': ('send_pending_bytes_peak', '미완료 payload 표본 최고', 'KiB'),
          'updates': ('lobby_movement_gap_us', '이동 갱신', 'updates/s'),
          'sent': ('sent_mib_per_s', '실제 송신 payload', 'MiB/s')}


def read(path):
    return json.loads(Path(path).read_text(encoding='utf-8-sig'))


def enrich(row, folder):
    run = read(folder / 'lab/runs' / (row['run_id'] + '.json'))
    phases = {p['phase']: p['timestamp_ms'] for p in run['phases']}
    samples = [server for sample in run['samples'] if phases['measure'] <= sample['timestamp_ms'] <= phases['verify']
               for server in sample['servers'] if server['role'] == 'LobbyServer' and phases['measure'] <= server['timestamp_ms'] <= phases['verify']]
    first, last = samples[0], samples[-1]
    row['servers']['LobbyServer']['sent_mib_per_s'] = (last['sent_bytes']-first['sent_bytes']) / ((last['uptime_ms']-first['uptime_ms'])/1000) / 1024**2


def value(row, key):
    server = row['servers']['LobbyServer']
    v = server[FIELDS[key][0]]
    if key in LIMITS:
        return v['p99_us_upper'] / 1000
    if key == 'updates':
        return v['samples'] / server['seconds']
    return v / 1024 if key == 'bytes' else v


def stat(rows, key):
    values = [value(r, key) for r in rows]
    return dict(median=statistics.median(values), min=min(values), max=max(values), n=len(values))


def fmt(v, key):
    return f'{v:,.3f}' if key in LIMITS else f'{v:,.2f}'


def table(groups, keys):
    headings = ''.join(f'<th>{FIELDS[k][1]}<br><small>{FIELDS[k][2]}</small></th>' for k in keys)
    body = ''
    for dist, stages in groups.items():
        cells = []
        for key in keys:
            texts = []
            for stage in ('before', 'after'):
                s = stat(stages[stage], key)
                texts.append(f'{fmt(s["median"], key)}<small>{fmt(s["min"], key)}–{fmt(s["max"], key)}</small>')
            cells.append('<td>' + ' → '.join(texts) + '</td>')
        body += f'<tr><th>{dist}<small>{len(stages["after"])}페어</small></th>' + ''.join(cells) + '</tr>'
    return '<div class="table"><table><thead><tr><th>채널×인원</th>' + headings + '</tr></thead><tbody>' + body + '</tbody></table></div>'


def chart(groups, keys):
    import matplotlib
    matplotlib.use('Agg')
    import matplotlib.pyplot as plt
    from matplotlib import font_manager
    font_manager.fontManager.addfont('C:/Windows/Fonts/malgun.ttf')
    plt.rcParams.update({'font.family': 'Malgun Gothic', 'axes.unicode_minus': False})
    fig, axes = plt.subplots(1, len(keys), figsize=(13, 4), layout='constrained', squeeze=False)
    fig.suptitle('직전 후보 비교 · /Od → /O2 포함 · 5페어 중앙값 (오차선: 최소–최대)', fontsize=11)
    for ax, key in zip(axes.flat, keys):
        for i, dist in enumerate(groups):
            for stage, offset, color, label in [('before', -.19, '#8b9bb0', '수정 전'), ('after', .19, '#11887d', '수정 후')]:
                s = stat(groups[dist][stage], key)
                bar = ax.bar(i+offset, s['median'], .34, color=color, label=label if i == 0 else None)
                ax.errorbar(i+offset, s['median'], yerr=[[s['median']-s['min']], [s['max']-s['median']]], fmt='none', capsize=3, color='#243b53')
                ax.bar_label(bar, labels=[fmt(s['median'], key) if key in LIMITS and s['median'] < 1 else f'{s["median"]:.1f}'], padding=5, fontsize=8)
        if key in LIMITS:
            ax.axhline(LIMITS[key], linestyle='--', color='#b24b27', linewidth=1, label='사전 목표')
        maximum = max(stat(groups[d][s], key)['max'] for d in groups for s in groups[d])
        ax.set_ylim(0, max(maximum, LIMITS.get(key, 0)) * 1.3)
        ax.set_xticks(range(len(groups)), list(groups))
        ax.set_title(FIELDS[key][1], loc='left', fontsize=12, pad=16)
        ax.set_ylabel(FIELDS[key][2])
        ax.spines[['top', 'right']].set_visible(False)
        ax.grid(axis='y', alpha=.16)
        ax.set_axisbelow(True)
        ax.legend(frameon=False, fontsize=8)
    buffer = io.BytesIO()
    fig.savefig(buffer, format='png', dpi=150)
    plt.close(fig)
    return buffer.getvalue()


def flow(before, after, prefix):
    def row(labels, y, fill):
        out = ''
        for i, label in enumerate(labels):
            x = 20 + i*310
            out += f'<rect x="{x}" y="{y}" width="270" height="70" rx="12" fill="{fill}"/><text x="{x+135}" y="{y+41}" text-anchor="middle">{html.escape(label)}</text>'
            if i < len(labels)-1:
                out += f'<path d="M{x+276} {y+35}h28" stroke="#627d98" stroke-width="2" marker-end="url(#{prefix}-arrow)"/>'
        return out
    return f'<svg viewBox="0 0 940 200" role="img" aria-label="개선 전후 흐름"><defs><marker id="{prefix}-arrow" markerWidth="6" markerHeight="6" refX="5" refY="3" orient="auto"><path d="M0 0L6 3L0 6" fill="#627d98"/></marker></defs>' + row(before, 15, '#e4eaf2') + row(after, 115, '#d8f0e9') + '</svg>'


def panel(name, title, content, active=False):
    return f'<section id="{name}" role="tabpanel" aria-labelledby="tab-{name}"{ "" if active else " hidden"}><h2>{title}</h2>{content}</section>'


def technical_section(data):
    cards = []
    for snippet in data['codes']:
        href = Path(os.path.relpath(snippet['snapshot'], ROOT / 'docs/development')).as_posix()
        source = f'{snippet["path"]}:{snippet["line"]} · {snippet["stage"]} snapshot'
        cards.append('<figure class="code-card"><figcaption>' + html.escape(snippet['title']) + '</figcaption>'
                     + '<pre><code data-source-sha256="' + snippet['source_sha256'] + '">'
                     + html.escape(snippet['code']) + '</code></pre><p class="source"><a href="' + html.escape(href, quote=True)
                     + '">' + html.escape(source) + '</a></p></figure>')
    notes = ''.join('<div class="technical-note"><h4>' + html.escape(title) + '</h4><p>' + html.escape(body) + '</p></div>'
                    for title, body in data['notes'])
    references = ' · '.join('<a href="' + html.escape(url, quote=True) + '">' + html.escape(title) + '</a>'
                            for title, url in data.get('references', []))
    return ('<h3>코드에서 바뀐 부분</h3><p class="note">실제 측정 snapshot에서 발췌했다. '
            '함수 일부이므로 독립 컴파일용 예제가 아니며, before는 기존 기준·final은 마지막 조회 변경 전·finish는 최종 수정본이다.</p>'
            + '<div class="code-grid">' + ''.join(cards) + '</div><h3>기술적 동작과 보장 범위</h3>'
            + '<div class="technical-grid">' + notes + '</div>'
            + ('<p class="note">규약 근거: ' + references + '</p>' if references else ''))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--results', type=Path, required=True)
    parser.add_argument('--expansion', type=Path, required=True)
    parser.add_argument('--final-checks', type=Path, required=True)
    parser.add_argument('--content', type=Path, required=True, help='기술별 확정 설명/검증 JSON')
    args = parser.parse_args()
    runs = read(args.results / 'summary.json')['runs']
    groups = defaultdict(lambda: defaultdict(list))
    assert len(runs) == 30 and all(r['ok'] and not r['generator_limit'] for r in runs)
    for r in runs:
        assert r['native_move_decoder'] and r['population_ok'] and r['owner_violations'] == 0
        enrich(r, args.results / f'{r["distribution"]}-{r["repeat"]:02d}-{r["stage"]}')
        groups[r['distribution']][r['stage']].append(r)
    assert all(len(g[s]) == 5 for g in groups.values() for s in ('before', 'after'))
    analysis = {d: {k: {s: stat(g[s], k) for s in g} for k in FIELDS} for d, g in groups.items()}
    passed = all(value(r, k) <= limit for r in runs if r['stage'] == 'after' for k, limit in LIMITS.items())
    details = read(args.content)
    technical, code_receipts = build_technical(args.results.parent)
    assert set(technical) == {tab['id'] for tab in details['technologies']}
    expansion = read(args.expansion / 'summary.json')['runs']
    final_checks = read(args.final_checks / 'summary.json')['runs']
    latest_pass = len(final_checks) == 3 and all(r['ok'] and not r['generator_limit'] and all(value(r, k) <= limit for k, limit in LIMITS.items()) for r in final_checks)
    graph = chart(groups, ['packet', 'gap', 'send'])
    cpu = chart(groups, ['cpu', 'updates', 'native'])
    evidence = args.results.parent
    (evidence / 'latency.png').write_bytes(graph)
    (evidence / 'throughput.png').write_bytes(cpu)
    (evidence / 'final-analysis.json').write_text(json.dumps(analysis, ensure_ascii=False, indent=2)+'\n', encoding='utf-8')
    (evidence / 'technical-code-evidence.json').write_text(json.dumps(code_receipts, ensure_ascii=False, indent=2)+'\n', encoding='utf-8')
    picture = lambda data, text: f'<img alt="{text}" src="data:image/png;base64,{base64.b64encode(data).decode()}">'
    conclusion = '<p class="lead">' + html.escape(details['conclusion']) + '</p>'
    conclusion += f'<p class="badge">최종 수정본 · 기본 세 분포 각1회 목표 {"PASS" if latest_pass else "미달 포함"}</p>'
    conclusion += '<div class="table"><table><tr><th>채널×인원</th><th>입력 p99 ms</th><th>서버 이동 p99 ms</th><th>송신 p99 ms</th><th>CPU %</th></tr>'
    for r in final_checks:
        conclusion += '<tr><th>' + r['distribution'] + '</th>' + ''.join(f'<td>{fmt(value(r,k),k)}</td>' for k in ['packet','gap','send','cpu']) + '</tr>'
    conclusion += '</table></div><p class="note">p99는 histogram bucket 상한. 최종 수정 후 5회 반복은 후속 과제이며, 직전 후보의 1회 미달 결과도 실측 탭에 포함했다.</p>'
    conclusion += '<p class="lead">' + html.escape(details['expansion_conclusion']) + '</p>'
    tabs = [('conclusion', '결론', conclusion)]
    for tab in details['technologies']:
        content = f'<p class="lead">{html.escape(tab["result"])}</p>' + flow(tab['before'], tab['after'], tab['id'])
        for label, key in [('원인', 'cause'), ('해결', 'solution')]:
            content += f'<h3>{label}</h3><p>{tab[key]}</p>'
        content += technical_section(technical[tab['id']])
        for label, key in [('실측·검증', 'measurement'), ('비용·남은 요소', 'limits')]:
            content += f'<h3>{label}</h3><p>{tab[key]}</p>'
        tabs.append((tab['id'], tab['title'], content))
    evidence_content = '<p>아래 전후 그래프는 마지막 잠금 일괄 조회를 적용하기 전 후보의 30회 비교다. 4x64의 개선 후 5회 중1회에서 입력 p99 상한32.768ms로 목표를 넘었다. 해당 실행의 host CPU는77.0%, 나머지는57~58%였으며 제외하지 않았다.</p><p>Release x64 · 로비 수정 전 /Od → 후 /O2 · LOCAL_TEST·DB off · worker4 · 5초 준비/20초 측정 · 250ms 입력 · 동일 native observer · 전후 교대5페어.</p>'
    evidence_content += table(groups, ['packet', 'gap', 'send', 'cpu'])
    evidence_content += picture(graph, '전후 지연과 사전 목표') + picture(cpu, 'CPU 실제 갱신량 native 송신 비교') + table(groups, ['updates', 'native', 'sent', 'bytes'])
    evidence_content += '<h3>추가 채널 측정</h3><div class="table"><table><tr><th>분포</th><th>반복</th><th>기능</th><th>입력/이동/송신 p99(ms)</th><th>서버 CPU</th><th>생성기</th></tr>'
    for r in expansion:
        if not r.get('servers', {}).get('LobbyServer') or any(r['servers']['LobbyServer'].get(FIELDS[k][0], {}).get('p99_us_upper') is None for k in LIMITS):
            evidence_content += f'<tr><td>{r["distribution"]}</td><td>{r["repeat"]}</td><td colspan="4">실행 실패: {html.escape(str(r.get("error")))}</td></tr>'
            continue
        evidence_content += f'<tr><td>{r["distribution"]}</td><td>{r["repeat"]}</td><td>{r["ok"]}</td><td>' + ' / '.join(fmt(value(r,k),k) for k in LIMITS) + f'</td><td>{value(r,"cpu"):.2f}%</td><td>{"한계" if r["generator_limit"] else "유효"}</td></tr>'
    evidence_content += '</table></div>' + details['verification_html']
    evidence_content += '<p><a href="LOBBY_SEND_LATENCY.md">조건·재현·raw evidence</a> · <a href="../diagrams/lobby-send-latency/README.md">설계 의도와 소유권</a> · <a href="../diagrams/lobby-send-latency/send.html">확대 흐름도</a></p>'
    tabs.append(('measurements', '실측·검증', evidence_content))
    nav = ''.join(f'<button id="tab-{id}" role="tab" aria-controls="{id}" aria-selected="{str(i==0).lower()}" tabindex="{0 if i==0 else -1}">{title}</button>' for i,(id,title,_) in enumerate(tabs))
    sections = ''.join(panel(id,title,content,i==0) for i,(id,title,content) in enumerate(tabs))
    document = '''<!doctype html><html lang="ko"><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1"><title>로비 송신·이동 지연 개선</title><style>
body{margin:0;background:#eef3f7;color:#183046;font:16px/1.6 "Malgun Gothic",sans-serif}main{max-width:1280px;margin:auto;padding:32px}header p{color:#52677e}h1{margin:0;font-size:30px}nav{display:flex;gap:8px;flex-wrap:wrap;margin:24px 0}button{border:1px solid #b8c8d6;padding:10px 16px;border-radius:8px;background:white;color:inherit;font:inherit;cursor:pointer}button[aria-selected=true]{background:#175a64;color:white}section{background:white;border:1px solid #d9e3eb;border-radius:16px;padding:28px}section[hidden]{display:none}h2{font-size:24px;margin-top:0}h3{font-size:18px;margin-bottom:8px}.lead{font-size:19px;font-weight:600}.badge{display:inline-block;background:#e0efe9;padding:6px 12px;border-radius:8px}.table{overflow-x:auto}table{border-collapse:collapse;width:100%;font-size:14px}th,td{text-align:left;padding:12px;border-bottom:1px solid #d9e3eb;vertical-align:top}th{background:#f3f6fa}small{display:block;font-size:11px;color:#65768a}img,svg{width:100%;height:auto;margin:12px 0}svg text{font-size:17px;fill:#183046}.note{font-size:13px;color:#52677e}a{color:#146b83}code{background:#edf3f7;padding:2px 5px}section p{max-width:100ch}*:focus-visible{outline:3px solid #dd8b22;outline-offset:3px}@media(max-width:700px){main{padding:14px}section{padding:16px}h1{font-size:24px}}@media print{nav{display:none}section[hidden]{display:block}section{break-before:page}}
.code-grid,.technical-grid{display:grid;grid-template-columns:repeat(2,minmax(0,1fr));gap:16px;margin:16px 0}.code-card{margin:0;min-width:0;border:1px solid #cbd9e3;border-radius:10px;overflow-wrap:anywhere}.code-card figcaption{padding:12px 14px;font-weight:700;background:#edf3f7;border-radius:10px 10px 0 0}.code-card pre{margin:0;padding:16px;background:#13283b;color:#e5eff8;border-radius:0;overflow-x:auto;font:13px/1.65 Consolas,monospace}.code-card pre code{background:none;padding:0;white-space:pre-wrap;overflow-wrap:anywhere}.code-card .source{margin:0;padding:10px 14px;font-size:12px}.technical-note{padding:16px;background:#f2f7f9;border-left:3px solid #11887d;border-radius:4px}.technical-note h4{margin:0 0 8px;font-size:16px}.technical-note p{margin:0;font-size:14px}@media(max-width:800px){.code-grid,.technical-grid{grid-template-columns:1fr}}@media print{.code-card,.technical-note{break-inside:avoid}}
</style><main><header><h1>로비 송신·이동 지연 개선</h1><p>2026-10-24 마무리 · Cell 쌍 처리 이후의 추가 개선</p></header><nav role="tablist" aria-label="적용 기술">''' + nav + '</nav>' + sections + '''</main><script>
const tabs=[...document.querySelectorAll('[role=tab]')];
function select(tab,focus=false){for(const t of tabs){const on=t===tab;t.setAttribute('aria-selected',String(on));t.tabIndex=on?0:-1;document.getElementById(t.getAttribute('aria-controls')).hidden=!on;}if(focus)tab.focus();}
for(const [i,t] of tabs.entries()){t.addEventListener('click',()=>select(t));t.addEventListener('keydown',e=>{let n;if(e.key==='ArrowRight')n=(i+1)%tabs.length;else if(e.key==='ArrowLeft')n=(i+tabs.length-1)%tabs.length;else if(e.key==='Home')n=0;else if(e.key==='End')n=tabs.length-1;else return;e.preventDefault();select(tabs[n],true);});}
</script></html>'''
    (ROOT / 'docs/development/LOBBY_SEND_LATENCY.html').write_text(document, encoding='utf-8')
    print(json.dumps({'previous_candidate_all_pass': passed, 'final_check_pass': latest_pass, 'runs': len(runs), 'final_checks': len(final_checks), 'expansion_runs': len(expansion), 'tabs': len(tabs)}))


if __name__ == '__main__':
    main()
