"""보존 코드·실측 근거에서 Cell 처리의 그림 중심 HTML 설명서를 생성한다."""
import argparse
import base64
import hashlib
import html
import io
import json
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


def svg(title, body, width=780, height=300):
    return f'<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 {width} {height}" role="img" aria-label="{html.escape(title)}"><title>{html.escape(title)}</title>{body}</svg>'


def text(x, y, value, cls='label', anchor='start'):
    return f'<text x="{x}" y="{y}" class="{cls}" text-anchor="{anchor}">{html.escape(str(value))}</text>'


def box(x, y, width, height, title, note='', cls='node'):
    return f'<rect x="{x}" y="{y}" width="{width}" height="{height}" rx="12" class="{cls}"/>' + text(x+16, y+30, title, 'strong') + (text(x+16, y+56, note, 'small') if note else '')


def arrow(x1, y1, x2, y2):
    # marker ID 중복 없이 동일한 path로 선과 화살표 끝을 그린다.
    return f'<path d="M{x1},{y1} L{x2},{y2} m-7,-5 l7,5 l-7,5" class="arrow"/>'


def spatial(before):
    players = [('A',15,15,0), ('B',35,15,0), ('C',50,20,0), ('D',-8,5,0),
               ('E',75,75,0), ('F',-40,-40,0), ('G',18,42,0), ('H',72,-35,0), ('K',12,28,50)]
    project = lambda x,z: (55+(x+60)/30*50, 45+(z+60)/30*50)
    body = ''
    for z in range(-2,3):
        for x in range(-2,3):
            cls = 'candidate-cell' if not before and abs(x)<=1 and abs(z)<=1 else 'map-cell'
            body += f'<rect x="{55+(x+2)*50}" y="{45+(z+2)*50}" width="50" height="50" class="{cls}"/>'
    ax, az = project(15,15)
    body += f'<circle cx="{ax}" cy="{az}" r="50" class="radius"/>'
    candidates, visible = [], []
    for name,x,z,y in players[1:]:
        px,pz = project(x,z)
        candidate = before or (-1<=x//30<=1 and -1<=z//30<=1)
        near = (x-15)**2+(z-15)**2+y**2<=30**2
        if candidate:
            candidates.append(name)
            body += f'<path d="M{ax},{az} L{px},{pz}" class="candidate-line"/>'
        if near:
            visible.append(name)
        cls = 'visible-point' if near else ('tested-point' if candidate else 'far-point')
        dx,dz=(-20,9) if name=='K' else (12,-9)
        body += f'<circle cx="{px}" cy="{pz}" r="8" class="{cls}"/>'+text(px+dx,pz+dz,name,'point-label')
    body += f'<circle cx="{ax}" cy="{az}" r="10" class="focus-point"/>'+text(ax-18,az-13,'A','point-label')
    body += text(55,22,'같은 9명 · XZ 투영 · Z↓','small')
    body += text(55,323,f'거리 검사 후보 {len(candidates)}명','strong')
    body += text(55,350,'최종 개인 시야 = {B, D, G}','small')
    assert len(candidates)==(8 if before else 5) and visible==['B','D','G']
    return svg('전체 조회' if before else '주변 셀 후보 조회',body,360,372)


def matrix(before):
    body = text(36,26,'4명 모두 dirty · 서로 가까운 개념 예시','small')
    for i,name in enumerate('ABCD'):
        body += text(101+i*48,62,name,'strong','middle')+text(50,96+i*48,name,'strong','middle')
        for j in range(4):
            x,y=78+j*48,73+i*48
            cls='matrix-on' if i!=j and (before or i<j) else 'matrix-off'
            body += f'<rect x="{x}" y="{y}" width="44" height="44" rx="6" class="{cls}"/>'
            body += text(x+22,y+28,'✓' if cls=='matrix-on' else '—','matrix-text','middle')
    body += text(36,297,'12회: A→B와 B→A 각각' if before else '6쌍: A↔B를 한 번 판정','strong')
    return svg('쌍 중복 판정 비교',body,360,325)


def batch():
    body=text(22,26,'채널 직렬 큐 안의 개념 예시 · 실제 실행 순서는 입력 시점에 따라 달라진다','small')
    body+=box(22,55,220,88,'A · B · A · C 요청','A 재요청은 dirty 중복 생략')+arrow(250,98,290,98)
    body+=box(302,55,200,88,'dirty = [A, B, C]','예약 중이면 추가 예약 X')+arrow(512,98,550,98)
    body+=box(562,55,190,88,'채널 flush 하나','추가 고정 타이머 없음','node-teal')
    body+=box(22,195,340,82,'① 전체 쌍의 시야부터 갱신','ADD/REMOVE · 양쪽 개인 목록 수정','node-teal')+arrow(374,236,404,236)
    body+=box(417,195,335,82,'② dirty 유저의 최신 이동 발행','A → B → C 순서로 각 수신자에게 전송')
    body+=text(25,310,'셀 후보 캐시는 이 flush 안에서만 재사용한다. 다음 배치는 현재 위치로 다시 만든다.','small')
    return svg('dirty 중복 제거와 전체 판정 후 발행의 두 단계',body,780,338)


def departure():
    body=box(20,25,224,112,'이동 전','A(0) 근처 B(10) · 시야 {B}')+arrow(254,80,278,80)
    body+=box(290,25,208,112,'A가 120으로 이동','새 주변 후보 {C}','node-teal')+arrow(508,80,532,80)
    body+=box(544,25,214,112,'최종 검사 대상','{C} ∪ 이전 시야 {B}')
    body+=box(20,176,352,84,'B는 멀어짐 → 양쪽 REMOVE','이전 목록을 합쳐야 B를 잊지 않는다','node-amber')
    body+=box(402,176,356,84,'C는 가까워짐 → 양쪽 ADD','C(130) · A의 새 개인 시야 = {C}','node-teal')
    body+=text(22,293,'멀티 셀 이동을 설명하는 1차원 위치 예시. Cell 경계만으로 가시 여부를 결정하지 않는다.','small')
    return svg('이전 개인 시야를 합쳐 이탈한 B를 제거',body,780,320)


def membership():
    body=box(20,25,220,95,'빈 채널 색인 생성','정적 지형 로드와 별개')+arrow(250,72,280,72)
    body+=box(292,25,220,95,'접속 · 이동 때 등록','cell = floor(좌표 / 30)','node-teal')+arrow(522,72,550,72)
    body+=box(562,25,196,95,'셀 경계 통과','옛 소속 제거 → 새 소속')
    body+=text(26,165,'X = −1 → 셀 −1','strong')+text(286,165,'X = 29 → 셀 0','strong')+text(536,165,'X = 30 → 셀 1','strong')
    body+=text(26,204,'채널마다 별도 소속을 유지한다. 빈 셀은 삭제하고, 종료·채널 이동 때 dirty와 소속을 제거한다.','small')
    return svg('위치 좌표에서 Cell 소속을 결정하는 방법',body,780,232)


def plot(analysis):
    import matplotlib
    matplotlib.use('Agg')
    import matplotlib.pyplot as plt
    from matplotlib import font_manager
    font=Path('C:/Windows/Fonts/malgun.ttf')
    font_manager.fontManager.addfont(str(font))
    plt.rcParams['font.family']=font_manager.FontProperties(fname=str(font)).get_name()
    fig,axes=plt.subplots(1,2,figsize=(11.5,3.5),layout='constrained')
    fig.set_facecolor('#f5f8fc')
    for ax,field,title,unit in zip(axes,('cpu_percent','packet_p99'),('서버 CPU','패킷 대기 p99 bucket 상한'),('% · 전체 논리 코어 정규화','ms · RTT 아님')):
        for offset,stage,color,label in ((-.19,'before','#66768c','Cell 직전'),(.19,'after','#087d7a','Cell 적용')):
            for i,dist in enumerate(('4x32','1x128','4x64')):
                v=analysis['groups'][dist][field][stage]
                bar=ax.bar(i+offset,v['median'],width=.34,color=color,label=label if i==0 else None)
                ax.errorbar(i+offset,v['median'],yerr=[[v['median']-v['min']],[v['max']-v['median']]],fmt='none',color='#34425a',capsize=3)
                ax.bar_label(bar,labels=[f"{v['median']:.1f}"],padding=4,fontsize=9,bbox={'facecolor':'white','edgecolor':'none','alpha':.9,'pad':1})
        ax.set_title(title,loc='left',fontsize=13,weight='bold',pad=17)
        ax.set_ylabel(unit,fontsize=10)
        ax.set_xticks(range(3),['4채널×32명','1채널×128명','4채널×64명'])
        high=max(analysis['groups'][d][field][s]['max'] for d in analysis['groups'] for s in ('before','after'))
        ax.set_ylim(0,high*1.27)
        ax.spines[['top','right']].set_visible(False)
        ax.grid(axis='y',alpha=.15)
        ax.set_axisbelow(True)
        ax.legend(frameon=False,fontsize=9)
    stream=io.BytesIO()
    fig.savefig(stream,format='png',dpi=170,facecolor=fig.get_facecolor())
    plt.close(fig)
    return stream.getvalue()


def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--analysis',type=Path,default=ROOT/'artifacts/logs/lobby-cell-comparison-20261022/cell-report-analysis.json')
    args=parser.parse_args()
    data=json.loads(args.analysis.read_text(encoding='utf-8-sig'))
    assert data['runs']==data['comparable_runs']==30 and data['failures']==data['generator_limits']==0
    image=plot(data)
    diagram=(ROOT/'docs/diagrams/lobby-cell-comparison/comparison.html').read_bytes()
    metric_rows=''
    for dist in ('4x32','1x128','4x64'):
        values=[' → '.join(f"{data['groups'][dist][key][s]['median']:,.{digits}f}" for s in ('before','after')) for key,digits in (('cpu_percent',2),('packet_p99',3),('send_queue_peak',0))]
        metric_rows+='<tr><th>'+dist+'</th>'+''.join(f'<td>{v}</td>' for v in values)+'</tr>'
    css='''*{box-sizing:border-box}body{margin:0;background:#f1f5fa;color:#1e3048;font:16px/1.7 "Segoe UI","Malgun Gothic",sans-serif}main{max-width:1160px;margin:auto;padding:36px 24px 70px}h1{font-size:36px;line-height:1.35;margin:8px 0 18px}h2{font-size:26px;margin:0 0 14px}h3{font-size:20px;line-height:1.5;margin:4px 0 12px}.eyebrow{font-size:13px;font-weight:700;letter-spacing:.12em;color:#087d7a}section{background:#fff;border:1px solid #d9e2ee;padding:26px;border-radius:18px;margin:24px 0}p{margin:8px 0 15px}.lead{font-size:20px;max-width:900px}.small,.caption{font-size:14px;color:#53667e}.cards{display:grid;grid-template-columns:repeat(3,minmax(0,1fr));gap:14px}.card{padding:18px;border-radius:12px;background:#f2f6fb}.card b{display:block;font-size:20px;color:#087d7a;margin:4px 0}.compare{display:grid;grid-template-columns:repeat(2,minmax(0,1fr));gap:20px}.panel{border:1px solid #dce4ef;border-radius:14px;padding:18px;min-width:0}.badge{font-size:13px;font-weight:700;color:#53667e}.note{background:#fff5e6;border-left:4px solid #b97522;padding:13px 16px;border-radius:4px;font-size:14px;margin-top:18px}figure{margin:18px 0 24px}figcaption{font-size:14px;color:#53667e;margin-top:8px}svg{display:block;width:100%;height:auto}svg text{font-family:"Segoe UI","Malgun Gothic",sans-serif;fill:#22364e}.label{font-size:16px}.strong{font-size:17px;font-weight:700}.small{font-size:14px}.node{fill:#f3f6fb;stroke:#bfcde0}.node-teal{fill:#e9f7f4;stroke:#73b3a9}.node-amber{fill:#fff4e5;stroke:#d8ac71}.arrow{fill:none;stroke:#53667e;stroke-width:2;stroke-linecap:round;stroke-linejoin:round}.map-cell{fill:#f8fafd;stroke:#c8d5e4}.candidate-cell{fill:#dff1ee;stroke:#9fc5bd}.radius{fill:none;stroke:#087d7a;stroke-width:2;stroke-dasharray:5 4}.candidate-line{stroke:#9aaabc;stroke-width:1;stroke-dasharray:3 3}.visible-point{fill:#087d7a;stroke:#fff;stroke-width:2}.tested-point{fill:#dc9c32;stroke:#fff;stroke-width:2}.far-point{fill:#9da9b7;stroke:#fff;stroke-width:2}.focus-point{fill:#223b65;stroke:#fff;stroke-width:2}.point-label{font-size:15px;font-weight:700}.matrix-on{fill:#d8eeea;stroke:#9bc4bb}.matrix-off{fill:#f2f5f9;stroke:#d5deea}.matrix-text{font-size:17px;fill:#21675f}.legend{display:flex;flex-wrap:wrap;gap:16px;font-size:14px}.dot{display:inline-block;width:10px;height:10px;border-radius:50%;margin-right:6px;background:#087d7a}.dot.amber{background:#dc9c32}.dot.gray{background:#9da9b7}code,pre{font-family:Consolas,monospace;font-size:14px}pre{white-space:pre-wrap;overflow-wrap:anywhere;background:#f2f6fb;padding:16px;border-radius:10px}details{border:1px solid #dbe3ee;border-radius:10px;padding:13px 16px;margin:18px 0}summary{cursor:pointer;font-weight:600}iframe{width:100%;height:850px;border:0;margin-top:14px;border-radius:12px}img{display:block;width:100%;height:auto}.table{overflow-x:auto}table{border-collapse:collapse;width:100%;font-size:14px}th,td{text-align:left;padding:12px 10px;border-bottom:1px solid #dce4ee;vertical-align:top}a{color:#086f86;text-underline-offset:3px}.formula{font-size:21px;font-weight:700;color:#087d7a;padding:13px 0}.subsection{margin-top:30px}@media(max-width:780px){main{padding:22px 12px}.compare,.cards{grid-template-columns:1fr}h1{font-size:29px}section{padding:18px}iframe{height:720px}}@media print{body{background:#fff}main{padding:0}section{break-inside:avoid;border-color:#ddd}.compare{grid-template-columns:1fr 1fr}iframe{display:none}a{color:inherit}}'''
    page=f'''<!doctype html><html lang="ko"><head><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1"><title>Cell 시야 처리 · 기존 방식과 그림으로 비교</title><style>{css}</style></head><body><main>
<div class="eyebrow">로비 시야 · 구현 비교</div><h1>Cell은 무엇을 묶어서 처리하는가?</h1><p class="caption">이 보고서는 최초 Cell 후보 캐시·개인별 합집합 구현의 기록이다. 현재 코드는 <a href="LOBBY_CELL_PROCESS.html">셀 쌍 직접 순회·관찰자 참조 재사용</a>으로 후속 개선했다. 아래의 ‘현재’는 최초 Cell 도입 시점을 뜻한다.</p>
<section id="result"><h2>1. 결과 · 조회와 판정을 모으고, 개인 시야는 유지</h2><p class="lead">각 유저가 채널 전체를 다시 보던 방식에서, <b>주변 Cell 후보와 변경 유저를 배치로 처리</b>하는 방식으로 바뀌었다.</p>
<div class="cards"><div class="card">조회 단위<b>전체 슬롯 → 주변 9셀</b>같은 출발 셀의 후보 목록 재사용</div><div class="card">판정 단위<b>A→B / B→A → A↔B</b>둘 다 dirty인 쌍의 거리 판정 한 번</div><div class="card">발행 순서<b>전체 시야 → 최신 이동</b>ADD/REMOVE 이후 dirty 좌표 발행</div></div>
<div class="note"><b>CPU 개선을 보장하는 구조는 아니다.</b> 앞선 밀집 실측30회에서 CPU 절감은 확인되지 않았고 송신 큐는 증가했다. 1채널128명의 패킷 대기 p99 상한은262.144→65.536ms로 줄었다.</div></section>
<section id="cause"><h2>2. 기존 방식 · 이동할 때마다 같은 채널을 다시 조회</h2><div class="compare"><div class="panel"><div class="badge">기존 · Cell 직전 / 시야 락 제거 포함</div><h3>A의 이동 갱신</h3><pre>채널의 전체 슬롯 조회
→ 자신·빈 슬롯 제외
→ 각 상대와 거리/시야 갱신
→ A의 이동을 수신자들에게 발행</pre></div><div class="panel"><div class="badge">같은 채널에서 B도 갱신되면</div><h3>B가 다시 같은 작업을 수행</h3><pre>채널의 전체 슬롯 재조회
→ B와 A의 거리도 다시 판정
→ B의 개인 시야 갱신
→ B의 이동을 수신자들에게 발행</pre></div></div><p class="caption">기존에도 양쪽 ADD/REMOVE와 송신 제출 묶음은 있었다. 이번 비교의 핵심은 잠금 제거가 아니라 후보 검색과 판정/발행을 모은 범위다.</p>
<div class="compare"><figure class="panel"><h3>기존 · A가 모든 상대를 검사</h3>{spatial(True)}</figure><figure class="panel"><h3>Cell · A 주변 셀만 새 후보</h3>{spatial(False)}</figure></div><div class="legend"><span><i class="dot"></i>실제 가시 B·D·G</span><span><i class="dot amber"></i>검사했지만 가시 아님</span><span><i class="dot gray"></i>Cell에서 후보 제외 E·F·H</span></div><p class="caption">설명용9명 배치다. 원은 XZ 반경30. C는 평면 거리 초과, K는 주변 셀에 있어도 높이 차50으로 최종3D 검사에서 제외된다. 새 후보 축소 그림이며 이전 시야 합집합은 뒤에서 별도로 설명한다.</p></section>
<section id="solution"><h2>3. Cell 방식 · 소속 갱신 → dirty 배치 → 개인 시야 → 발행</h2>
<h3>① 셀은 정적 지형 분할이 아니라 동적 위치 색인</h3><figure>{membership()}<figcaption>각 채널에 빈 색인을 만들고 유저의 현재 위치로 등록한다. 바닥 함수 floor를 쓰므로 음수도 올바른 셀로 들어간다.</figcaption></figure>
<div class="compare"><div class="card"><b>크기30을 선택한 이유</b>가시 반경30 안의 상대는 현재 XZ 셀 또는 인접8셀 안에 있다. 이9개 셀은 누락 방지용 후보 범위다.</div><div class="card"><b>최종 판단은 플레이어별</b>후보를 얻은 뒤 기존과 같은3D 거리≤30을 검사한다. Cell 전체를 같은 시야로 취급하지 않는다.</div></div>
<h3 class="subsection">② 후보를 재사용하고, 갱신과 발행을 두 단계로 처리</h3><figure>{batch()}<figcaption>dirty는 “시야/이동 발행이 필요한 유저”라는 표시다. 같은 유저가 여러 번 요청해도 목록에는 한 번 들어간다. 배치 작업은 채널 큐 뒤에서 실행되므로 대기는 남는다.</figcaption></figure>
<h3 class="subsection">③ 둘 다 dirty이면 한 쌍을 한 번만 판정</h3><div class="compare"><figure class="panel"><h3>기존 · 방향별 재평가</h3>{matrix(True)}</figure><figure class="panel"><h3>Cell · 한쪽이 양쪽 목록 갱신</h3>{matrix(False)}</figure></div><p class="caption">거리 판정을 함께 할 뿐, A와 B의 시야 목록이나 각자 받을 패킷을 하나로 합치는 것은 아니다. 한쪽만 dirty인 쌍은 dirty 쪽에서 반드시 검사한다.</p>
<details><summary>실제 코드의 중복 제거 조건 보기</summary><pre>// CUserMgr::FlushVisibility · 실제 조건
if (visibility.m_cells.IsDirty(_otherSlot) &amp;&amp; _slot &gt; _otherSlot)
    continue;

client-&gt;GetViewList()-&gt;UpdatePair(
    clients[_otherSlot], visibility.m_cells.IsDirty(_otherSlot));</pre><p class="caption">둘 다 dirty일 때 작은 slot 쪽이 판정한다. UpdatePair가 양쪽 목록을 바꾸므로 반대 방향의 중복 검사가 필요 없다.</p></details>
<h3 class="subsection">④ 이전 개인 시야를 합쳐 이탈도 정리</h3><figure>{departure()}</figure><p class="formula">검사 대상 = 주변 Cell 후보 ∪ 이전 개인 시야 − 자기 자신</p>
<div class="compare"><div class="card"><b>ADD 뒤 좌표가 필요한 이유</b>ADD에는 좌표가 없다. 새 이웃이 정지 중이면 초기 좌표를 즉시 보내고, dirty 이웃은 뒤의 배치 발행 단계에서 좌표를 보낸다.</div><div class="card"><b>개인 시야의 소유자</b>각 CClient의 CViewList가 실제 가시 socket 집합을 유지한다. Cell/시야 수정은 해당 채널 직렬 작업 또는 전역 배타 구간에서 수행한다.</div></div>
<details><summary>전체 처리 흐름을 확대해서 보기 · Archify</summary><iframe title="전체 조회와 Cell 배치의 처리 흐름 비교" src="data:text/html;base64,{base64.b64encode(diagram).decode()}"></iframe><p class="caption">독립 원본: <a href="../diagrams/lobby-cell-comparison/comparison.html">비교 흐름도</a> · <a href="../diagrams/lobby-cell-comparison/README.md">설계 이유·코드 근거</a>. 고정 Viewer UI는 영어다.</p></details></section>
<section id="measurement"><h2>4. 연산 수와 실제 성능 · 서로 다른 근거</h2><h3>통제된 연산량 · 128명 모두 dirty</h3><div class="table"><table><thead><tr><th>조건</th><th>기존 거리 후보</th><th>Cell 후보 방문</th><th>Cell 쌍 평가</th><th>셀 주변 조회</th></tr></thead><tbody><tr><th>한 셀에128명</th><td>16,256</td><td>16,384</td><td>8,128</td><td>1</td></tr><tr><th>120거리로 떨어진4셀×32명</th><td>16,256</td><td>4,096</td><td>1,984</td><td>4</td></tr></tbody></table></div><p class="caption">기존 후보=N×(N−1), Cell 후보 방문은 자기 자신을 포함한다. 이전 시야가 비어 있고 전원 dirty인 테스트 연산 수이며, CPU 실측이나 일반적인 배치 크기 보장은 아니다.</p>
<h3 class="subsection">실제 서버 · 로그인 주변 밀집 이동 / 조건별5쌍</h3><figure><img alt="Cell 직전과 적용 이후 CPU 및 패킷 대기 p99 비교, 중앙값과 최소 최대 범위" src="data:image/png;base64,{base64.b64encode(image).decode()}"><figcaption>Ryzen7500F·6코어/12스레드·Release x64·LOCAL_TEST·DB 없음·worker4. 5초 warmup/20초 측정/250ms 입력, seed1~5·전후 순서 교대. 막대는 중앙값, 오차선은 최소~최대다.</figcaption></figure>
<div class="table"><table><thead><tr><th>채널×명</th><th>CPU % 전→후</th><th>패킷 대기 p99 ms 전→후</th><th>송신 큐 표본 최고 전→후</th></tr></thead><tbody>{metric_rows}</tbody></table></div><p class="caption">30회 모두 기능/정상 종료 통과·생성기 중단0, 주변 최종 정지363,520건 대조. 같은 입력이어도 실제 이동 갱신·발행량은 달랐다. CPU 원인별 기여도를 분리한 profile 결과는 아니다. 추가 오류 계측/종료 상태 수정 이전 EXE 비교다.</p><p><a href="LOBBY_MOVEMENT_LOAD.html">전체 성능·I/O 원인 보고서</a> · <a href="LOBBY_MOVEMENT_LOAD.md">원시 근거·수치·EXE hash·검증 범위</a></p></section>
<section id="followup"><h2>5. 남는 비용과 확인할 점</h2><div class="table"><table><thead><tr><th>항목</th><th>현재 상태·이유</th><th>다음 확인</th></tr></thead><tbody><tr><th>밀집 후보·송신</th><td>전원이 가까우면 후보는 거의 줄지 않고 개인별 방송량은 N²로 남는다.</td><td>이동 적분·시야 갱신·상태 발행 주기 분리</td></tr><tr><th>작은 배치·추가 큐</th><td>dirty/후보 합치기·해시/벡터 비용과 flush 대기가 생긴다.</td><td>배치 크기·구간별 CPU/대기 분리 계측</td></tr><tr><th>분산 위치의 효과</th><td>연산 수 테스트는 있으나 실제 서버의 분산 위치 A/B는 미측정이다.</td><td>검증된 지형 경로로 별도 비교</td></tr><tr><th>연결 정리 I/O 결함</th><td>재사용 대기 종료 소켓의 늦은 Send10057을 별도 수정·재현했다.</td><td><a href="../diagrams/lobby-io-cleanup/README.md">종료 상태·원인별 관측 계약</a></td></tr></tbody></table></div>
<p class="small">문서 작성 과정에서 서버 구현과 실측값은 변경하지 않았다. 그림의 위치·dirty 순서·4인 쌍은 설명용 예시이며 실제 전투/클라이언트 화면이 아니다. 새 부하 검사는 수행하지 않았다.</p><p class="small">SVG 구조·수치·링크·그래프를 검사했다. 기존 file:// 접근 정책 차단을 우회하지 않아 전체 HTML의 실제 브라우저 배치 검수는 미수행이다.</p></section>
</main></body></html>'''
    output=ROOT/'docs/development/LOBBY_CELL_EXPLAIN.html'
    output.write_text(page,encoding='utf-8')
    evidence=ROOT/'artifacts/logs/lobby-cell-explanation-20261023'
    evidence.mkdir(parents=True,exist_ok=True)
    (evidence/'performance.png').write_bytes(image)
    (evidence/'generation.json').write_text(json.dumps({'html_sha256':hashlib.sha256(page.encode()).hexdigest(),'analysis_sha256':hashlib.sha256(args.analysis.read_bytes()).hexdigest(),'diagram_sha256':hashlib.sha256(diagram).hexdigest(),'new_benchmark':False},indent=2)+'\n',encoding='utf-8')
    print(output)


if __name__=='__main__':
    main()
