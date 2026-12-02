import argparse
from pathlib import Path
from html import escape
import json
import math
import runpy

parser = argparse.ArgumentParser(description="Plot matched SPEC .text savings or relative build time.")
parser.add_argument("data", type=Path, help="Size plot JSON or matched results JSONL for --build-time")
parser.add_argument("output", type=Path, help="SVG output path")
parser.add_argument("--build-time", action="store_true")
args = parser.parse_args()

series = [('HyFM+HyBF','#71829a'),('Reference','#b57a19'),
          ('Reference + general','#007773'),('HyFM search + general','#4760bf')]
if args.build_time:
    def time_data(path):
        lto_dir = Path(__file__).resolve().parent
        source = runpy.run_path(str(lto_dir / 'update-spec2026-results.py'))
        queue = runpy.run_path(str(lto_dir / 'run-spec2026-remaining.py'))['QUEUE']
        records = {(row['benchmark'], row['variant']): row for row in source['read'](path)}
        archived = {(row['benchmark'], row['profile']): row for row in source['read'](source['ARCHIVE'])
                    if row['validated'] and row['size'] == 'test'}
        cases = source['ordered_cases'](list(dict.fromkeys(case for case, _ in records)), queue)
        archive_profiles = {'stock': 'baseline', 'hyfm-hybf': 'hyfm-hybf'}
        for case in cases:
            times, reused = [], []
            for column in source['COLUMNS']:
                row = records.get((case, column))
                from_archive = row is None
                if from_archive:
                    row = archived[case, archive_profiles[column]]
                assert row['validated'] and row['size'] == 'test' and row['build_seconds'] > 0
                times.append(row['build_seconds'])
                reused.append(from_archive or 'reused_from' in row)
            yield source['LABELS'][case], times, reused

    timings = list(time_data(args.data))
    width = max(2200, 218*(len(timings)+1)+133)
else:
    data = [(label, stock, [stock-size for size in texts])
            for label, (stock, *texts) in json.loads(args.data.read_text())]
    count = len(data)
    data.append((f'Total ({count})', sum(row[1] for row in data),
                 [sum(column) for column in zip(*(row[2] for row in data))]))
    width = max(2200, 193*len(data)+133)

parts = [f'<svg xmlns="http://www.w3.org/2000/svg" width="{width}" height="930" viewBox="0 0 {width} 930">',
         f'<rect width="{width}" height="930" fill="#ffffff"/>']
def text(x,y,label,size,fill='#172439',weight=400,anchor='start'):
    parts.append(f'<text x="{x}" y="{y}" fill="{fill}" font-size="{size}" font-weight="{weight}" text-anchor="{anchor}" font-family="DejaVu Sans, Arial, sans-serif">{escape(label)}</text>')
def line(x1,y1,x2,y2,color='#e1e7ef',width=1,dash=''):
    dash_attr = f' stroke-dasharray="{dash}"' if dash else ''
    parts.append(f'<line x1="{x1}" y1="{y1}" x2="{x2}" y2="{y2}" stroke="{color}" stroke-width="{width}"{dash_attr}/>')
def percent(value, digits=2):
    return f'{value:.{digits}f}%'.replace('-', '−')

text(78,58,'Compilation time on SPEC CPU 2026' if args.build_time else 'Code size savings on SPEC CPU 2026',36,weight=700)
subtitle = ('Wall-clock build time relative to stock Full LTO · logarithmic scale' if args.build_time
            else 'Linked .text reduction relative to stock Full LTO')
text(79,93,subtitle,21,'#45556c')
for x,(label,color) in zip((80,375,605,900),series):
    parts.append(f'<rect x="{x}" y="120" width="18" height="18" rx="3" fill="{color}"/>')
    text(x+27,135,label,18,'#26364d')

if args.build_time:
    total_times = [sum(column) for column in zip(*(row[1] for row in timings))]
    rows = timings + [(f'Total ({len(timings)})', total_times, [False]*len(total_times))]
    ratios = [elapsed/times[0] for _, times, _ in rows for elapsed in times[1:]]
    low = min(0.85, min(ratios)*0.85)
    high = max(2, max(ratios)*1.30)
    left, right, top, bottom = 83, width-50, 190, 770
    group_width = (right-left)/len(rows)
    total_left = right-group_width

    def y_ratio(ratio):
        return bottom-math.log(ratio/low)*(bottom-top)/math.log(high/low)

    def ratio_label(ratio):
        return f'{ratio:.2f}×' if ratio < 10 else f'{ratio:.1f}×'

    parts.append(f'<rect x="{total_left+7}" y="{top-5}" width="{group_width-7}" height="{bottom-top+5}" rx="10" fill="#f3f6fb"/>')
    ticks = sorted(factor*10**exponent
                   for exponent in range(math.floor(math.log10(low)), math.ceil(math.log10(high)))
                   for factor in (1, 2, 5))
    for tick in ticks:
        if low <= tick <= high:
            y = y_ratio(tick)
            line(left,y,right,y,'#8292a8' if tick == 1 else '#dce4ee',1.5 if tick == 1 else 1)
            text(68,y+5,f'{tick:g}×',16,'#45556c',anchor='end')
    line(total_left,top,total_left,bottom,'#b6c3d4',1,'5 5')
    baseline_y = y_ratio(1)
    for group,(name,times,reused) in enumerate(rows):
        center = left+group_width*(group+0.5)
        for index,((_,color),elapsed,archived) in enumerate(zip(series,times[1:],reused[1:])):
            ratio = elapsed/times[0]
            x, end = center+(index-1.5)*50, y_ratio(ratio)
            height = max(2, abs(baseline_y-end))
            parts.append(f'<rect x="{x-17}" y="{min(baseline_y,end)}" width="34" height="{height}" fill="{color}"/>')
            label = ratio_label(ratio) + ('*' if archived else '')
            text(x,end-9 if ratio>=1 else end+16,label,13,anchor='middle')
        text(center,bottom+34,name,18,weight=700,anchor='middle')
        text(center,bottom+59,f'{times[0]:.1f} s stock' + ('*' if reused[0] else ''),15,'#45556c',anchor='middle')
    text(79,875,'1× is stock. The total divides summed build time by summed stock time. An asterisk marks an archived or reused timing.',17,'#45556c')
    text(79,903,'AArch64 Linux · LLVM 23.1.6 · SPEC test workload · Wall times include compilation and linking and were recorded across sessions.',17,'#45556c')
    parts.append('</svg>')
    args.output.write_text('\n'.join(parts))
    raise SystemExit

values = [100*n/stock for _,stock,saved in data for n in saved if n is not None]
step = max(0.5, math.ceil((max(values)-min(values))/6*2)/2)
high = max(step, math.ceil((max(values)+0.12)/step)*step)
low = min(0, math.floor((min(values)-0.05)/step)*step)
left,right = 83,width-50
def panel(rows, heading, title_y, top, bottom, shade=False):
    def y(value): return bottom - (value-low)*(bottom-top)/(high-low)
    group_width = (right-left)/len(rows)
    if shade:
        x0 = left+group_width*(len(rows)-1)
        parts.append(f'<rect x="{x0+7}" y="{top-5}" width="{right-x0-7}" height="{bottom-top+5}" rx="10" fill="#f3f6fb"/>')
    for index in range(round(low/step),round(high/step)+1):
        tick=index*step
        line(left,y(tick),right,y(tick),'#8292a8' if not tick else '#dce4ee',1.5 if not tick else 1)
        text(68,y(tick)+5,percent(tick,1),16,'#45556c',anchor='end')
    if shade:
        line(x0,top,x0,bottom,'#b6c3d4',1,'5 5')
    for group,(name,stock,saved) in enumerate(rows):
        center=left+group_width*(group+0.5)
        heights=[None if n is None else 100*n/stock for n in saved]
        best=max(v for v in heights if v is not None)
        for i,(value,(_,color)) in enumerate(zip(heights,series)):
            x=center+(i-1.5)*40
            if value is None:
                text(x,y(0)-10,'—',14,'#64748b',anchor='middle')
                continue
            end=y(value)
            parts.append(f'<rect x="{x-16}" y="{min(y(0),end)}" width="32" height="{abs(y(0)-end)}" fill="{color}"/>')
            text(x,end-9 if value>=0 else end+17,percent(value),14,weight=700 if value==best else 400,anchor='middle')
        text(center,bottom+34,name,18,weight=700,anchor='middle')
        text(center,bottom+59,f'{stock:,} stock bytes',15,'#45556c',anchor='middle')
panel(data,'',0,190,770,True)
text(79,875,'Negative values indicate growth. The total uses pooled bytes across all benchmarks.',17,'#45556c')
text(79,903,'AArch64 Linux · LLVM 23.1.6 · SPEC test workload',17,'#45556c')
parts.append('</svg>')
args.output.write_text('\n'.join(parts))
