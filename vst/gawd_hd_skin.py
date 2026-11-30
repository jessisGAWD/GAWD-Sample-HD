#!/usr/bin/env python3
"""Add the WaveLab-tested native meters and transparent marker-only layer.
Runs after normal skin generation, before packaging. No shared-tool modification.
"""
import json,sys
from pathlib import Path
from PIL import Image,ImageDraw

X,Y,W,H=245,75,790,182

def entry(name,typ,data,rect):
    return {'version':2,'componentData':{'version':1,'name':name,'type':typ,'data':data},'handle remapping':{'version':1,'map':[]},'bounds':{'version':1,'acceptsHWFocus':'No','showWhenDataModelInvalid':'Show','whenVisible':'Always','boundsType':'Absolute','bounds':' '.join(map(str,rect))}}

def build(skin,params):
    keys={p['key']:i for i,p in enumerate(params)}
    assert len(keys)==1680 and all(f'hd_{i:03d}' in keys for i in range(1024)), 'Wrong GAWD HD parameters'
    path=skin/'TUI.json';j=json.loads(path.read_text());tabs=j['pageData']['tabs'];play=[t for t in tabs if t['tabName']=='PLAY'];assert len(play)==1,'PLAY tab not found'
    page=play[0]
    if 'componentDefinition' in page:
        definition=page['componentDefinition']
    else:
        definitions={d['key']:d['value'] for d in j['pageData']['componentDefinitions']['localComponentDefinitions']}
        definition=definitions[page['componentName']]
    comps=definition['componentsData'];assert not any(c.get('componentData',{}).get('name','').startswith('gawd_hd_') for c in comps),'HD controls already present'
    # Two independent native Meter V3 widgets per H512 column.
    Image.new('RGBA',(8,H//2),(16,24,21,255)).save(skin/'gawd-hd-off.png')
    Image.new('RGBA',(8,H//2),(54,105,83,255)).save(skin/'gawd-hd-gold.png')
    for i in range(512):
        a=X+W*i//512;b=X+W*(i+1)//512
        for half in (0,1):
            handle=f'Parameter {keys[f"hd_{i+half*512:03d}"]}'
            data={'version':3,'direction':'Down' if half else 'Up','invert':False,'inactiveImage':'gawd-hd-off.png','peakImage':'gawd-hd-gold.png','rmsImage':'gawd-hd-gold.png','peakHandle':handle,'rmsHandle':handle,'peakHoldHandle':'Invalid','peakHoldSize':0,'peakHoldColour':'00000000'}
            comps.append(entry(f'gawd_hd_meter_{half}_{i:03d}','Meter',data,(a,Y+half*(H//2),b-a,H//2)))
    # Marker-only frames are tiny compared to the previous combined filmstrip.
    strip=Image.new('RGBA',(5,H*7));d=ImageDraw.Draw(strip)
    for n,c in enumerate(['#f04b89','#ffd044','#44e4af','#45bbff','#ff9d3d','#ffffff'],1):
        y=n*H;d.rectangle((2 if n==6 else 1,y,2 if n==6 else 3,y+H-1),fill=c)
        if n!=6:d.rectangle((0,y,4,y+5),fill=c)
        else:d.polygon([(1,y),(3,y),(2,y+6)],fill=c)
    strip.save(skin/'gawd-hd-markers.png')
    for i in range(384):
        a=X+W*i//384;b=X+W*(i+1)//384;handle=f'Parameter {keys[f"w_{i:02d}"]}'
        comps.append(entry(f'gawd_hd_marker_{i:03d}','Image',{'version':2,'imageType':'FilmStrip','colour':'0','image':'gawd-hd-markers.png','numFrames':7,'handleName':handle},(max(X,min(X+W-5,(a+b)//2-2)),Y,5,H)))
    chop=[t for t in tabs if t['tabName']=='CHOP']
    if chop:
        import copy
        cp=chop[0]
        cd=cp['componentDefinition'] if 'componentDefinition' in cp else definitions[cp['componentName']]
        cd['componentsData'].extend(copy.deepcopy(c) for c in comps if c['componentData']['name'].startswith('gawd_hd_'))
    path.write_text(json.dumps(j,indent=2)+'\n')
    print('GAWD HD: 512 signed columns / 1024 native meters + 384 marker overlays; PLAY and CHOP (when present)')

if __name__=='__main__':
    base=Path(sys.argv[1]);params=json.loads((Path(__file__).parent/'params.json').read_text())['params']
    paths=list(base.rglob('TUI.json'));assert len(paths)==1,f'Expected one generated TUI.json, found {paths}'
    build(paths[0].parent,params)
