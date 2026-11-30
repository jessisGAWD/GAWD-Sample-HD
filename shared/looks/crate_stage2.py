"""Stage 2 native print-layout preparation; development-only, not a release installer."""
from pathlib import Path
from PIL import Image, ImageDraw, ImageFont
import json,sys

def prepare(vst):
    vst=Path(vst); art=vst/'skin/looks/gawd-red'; layout=vst/'layout.conf'; text=layout.read_text(); start=text.index('[tab LOAD]'); end=text.find('\n[tab ',start+1); end=len(text) if end<0 else end
    bg=Image.open(art/'load-v081.png').convert('RGB'); assert bg.size==(1280,628)
    approved=Image.open(Path(__file__).with_name('crate-stage2-approved.png')).convert('RGB'); assert approved.size==bg.size
    # Preserve original approved header; construct only static background/labels.
    bg.paste(approved.crop((0,0,1280,65)),(0,0)); d=ImageDraw.Draw(bg)
    for y in range(65,628):
        q=(y-65)/563;d.line((0,y,1279,y),fill=(round(184-45*q),round(18-7*q),round(35-13*q)))
    panel=(28,32,39)
    for r in [(12,77,191,555),(203,77,839,555),(851,77,1268,555)]:d.rounded_rectangle(r, radius=6,fill=panel,outline=(55,61,70))
    def txt(x,y,t,n=18,bold=True):
        f=ImageFont.truetype('DejaVuSans-Bold.ttf' if bold else 'DejaVuSans.ttf',n);d.text((x,y),t,font=f,fill=(246,245,246),anchor='lm')
    txt(25,98,'LOCATIONS');txt(215,98,'FOLDERS / FILES');txt(864,98,'SELECTED SAMPLE');txt(983,319,'PREVIEW VOLUME',16);txt(983,373,'Preview audio only',14,False);txt(865,413,'TEMPO',15);txt(865,482,'CURRENTLY LOADED',15);txt(865,532,'LOAD replaces current sample and chops.',13,False)
    for y in (174,398):d.line((864,y,1255,y),fill=(64,70,81))
    bg.save(art/'crate-stage2-bg.png')
    # Use native per-state card assets, not flattened labels/values.
    for state in ('off','on'):
        im=Image.new('RGB',(611,40)); p=ImageDraw.Draw(im)
        for y in range(40):
            t=y/39; a,b=((60,65,73),(26,30,36)) if state=='off' else ((218,37,55),(168,15,32));p.line((0,y,610,y),fill=tuple(round(x*(1-t)+z*t) for x,z in zip(a,b)))
        p.rectangle((0,0,610,39),outline=(100,105,115) if state=='off' else (235,65,78));p.line((2,38,608,38),fill=(13,15,18));im.save(art/f'crate-row-{state}.png')
    lines=['[tab LOAD]','art file=skin/looks/gawd-red/crate-stage2-bg.png']
    def button(key,x,y,w,h,label,on=None,color=None,when=None):
        lines.append(f'button cx={x+w//2} cy={y+h//2+86} w={w} h={h} label="{label}" key={key}'+(f' label_on="{on}"' if on else '')+(f' color={color}' if color else '')+(f' when=crate_search_mode:{when}' if when else ''))
    def read(key,x,y,w,h,size,when=None):
        lines.append(f'readout cx={x+w//2} cy={y+h//2+86} w={w} h={h} label="" key={key} tsize={size} talign=left tcolor=f6f5f6'+(f' when=crate_search_mode:{when}' if when else ''))
    # Direct mount shortcuts await verified device mapping. DRIVES exposes all storage.
    for key,y,label in [(key,112+43*i,label) for i,(key,label) in enumerate([('lib_next','DRIVES'),('browse_lib','UP FOLDER'),('rescan','REFRESH'),('crate_favorites','FAVORITES'),('crate_recent','RECENT'),('crate_shortcuts','SHORTCUTS'),('crate_pin_toggle','PIN / UNPIN'),('beat_chop','BEAT CHOP'),('learn','MAP BANK A'),('learn_b','MAP BANK B')])]:button(key,24,y,155,38,label)
    read('browse_info',215,113,611,31,22)
    button('crate_search_open',485,80,133,30,'SEARCH',when='Off')
    lines.append('enum_h cx=728 cy=181 label="" key=crate_sort sw=63 sh=30 rows=1')
    read('crate_search_text',215,151,611,40,21,when='On')
    for r,letters in enumerate(('1234567890','QWERTYUIOP','ASDFGHJKL','ZXCVBNM')):
        for c,ch in enumerate(letters):button('crate_key_'+ch.lower(),215+(10-len(letters))*30+c*61,203+r*62,55,53,ch,when='On')
    for k,x,w,l in [('space',215,237,'SPACE'),('back',458,115,'BACK'),('clear',579,115,'CLEAR'),('done',700,126,'DONE')]:button('crate_key_'+k,x,451,w,43,l,when='On')
    lines.append('list x=215 y=237 w=611 h=341 cols=1 rows=8 th=40 gap=3 key=crate tsize=26 tweight=semibold tcolor=f6f5f6 img=skin/looks/gawd-red/crate-row-off.png img_on=skin/looks/gawd-red/crate-row-on.png when=crate_search_mode:Off')
    button('page_up',215,504,300,40,'PAGE UP',when='Off');button('page_down',525,504,301,40,'PAGE DOWN',when='Off')
    read('crate_selected',864,115,392,31,25);read('crate_format',864,146,65,23,16);read('crate_fav_state',936,146,145,23,14);button('crate_fav_toggle',1089,147,166,26,'FAVORITE +/-')
    button('crate_preview_play',864,185,190,44,'PREVIEW PLAY');button('crate_preview_stop',1064,185,191,44,'STOP')
    button('crate_auto_preview',864,239,391,43,'AUTO PREVIEW OFF','AUTO PREVIEW ON')
    read('crate_file_details',983,286,272,27,14)
    lines.append('knob cx=921 cy=426 r=31 label="" key=crate_preview_volume bw=88 ns=0 vs=0')
    read('crate_preview_volume',983,336,272,31,22)
    lines.append('enum_h cx=955 cy=530 label="" key=tempo sw=90 sh=40 rows=1 img=skin/looks/gawd-red/native-off.svg img_on=skin/looks/gawd-red/native-on.svg')
    button('crate_load',1071,425,184,40,'LOAD',color='be172c')
    read('track_name',864,491,392,29,24);read('crate_preview_status',18,571,680,35,19);read('status',710,571,552,35,15)
    lines.append('qlinks "LOAD" = crate_preview_volume,tempo')
    layout.write_text(text[:start]+'\n'.join(lines)+'\n'+text[end:])

def finish(folder,params):
    folder=Path(folder);p=folder/'TUI.json';j=json.loads(p.read_text());pd=j['pageData']; defs={d['key']:d['value'] for d in pd['componentDefinitions']['localComponentDefinitions']}; tab=next(t for t in pd['tabs'] if t['tabName']=='LOAD'); comps=defs[tab['componentName']]['componentsData']; found={}
    for c in comps:
        for m in c.get('handle remapping',{}).get('map',[]):
            if m['key']=='Data' and m['value'].startswith('Parameter '):
                key=params[int(m['value'].split()[-1])]['key'];found.setdefault(key,[]).append(c)
    required=['crate_preview_play','crate_preview_stop','crate_auto_preview','crate_preview_volume','crate_preview_status','crate_load','crate_selected','crate_format','crate_favorites','crate_recent','crate_shortcuts','crate_fav_toggle','crate_pin_toggle','crate_fav_state']+[f'crate_{i}' for i in range(1,9)]
    required += ['crate_search_open','crate_sort','crate_search_text','crate_file_details']+[f'crate_key_{c}' for c in '1234567890qwertyuiopasdfghjklzxcvbnm']+['crate_key_space','crate_key_back','crate_key_clear','crate_key_done']
    assert all(k in found for k in required),set(required)-set(found)
    assert not any(k.startswith('pick_') for k in found)
    for k in required:
        for c in found[k]:
            x,y,w,h=map(int,c['bounds']['bounds'].split());assert 0<=x and 0<=y and x+w<=1280 and y+h<=628,(k,x,y,w,h)
    rects=[]
    for key, controls in found.items():
        for c in controls:
            x,y,w,h=map(int,c['bounds']['bounds'].split())
            mode=next((h for h in c['bounds'].get('additionalInvalidatingHandles',[]) if h.endswith('/Parameter '+str(next(i for i,p in enumerate(params) if p['key']=='crate_search_mode')))),None)
            for other,a,b,u,v,other_mode in rects:
                if mode and other_mode and mode!=other_mode:continue
                assert x+w<=a or a+u<=x or y+h<=b or b+v<=y,(key,other,(x,y,w,h),(a,b,u,v))
            rects.append((key,x,y,w,h,mode))
    # Numeric tab indices in Q-Links remain unchanged.
    tab['tabName']='CRATE';p.write_text(json.dumps(j,indent=2)+'\n')
    print('CRATE native controls verified:',len(required),'required parameter bindings')

if __name__=='__main__':
    if sys.argv[1]=='prepare':prepare(sys.argv[2])
    else:finish(sys.argv[2],json.loads(Path(sys.argv[3]).read_text())['params'])
