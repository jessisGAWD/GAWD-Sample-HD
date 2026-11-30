"""Signature Red: polish the actual native skin output; no DSP or runtime code.
Called only for the default print look before the skinset merge.
"""
from pathlib import Path
import json
import numpy as np
from PIL import Image, ImageDraw, ImageFont, ImageFilter


WAVE_BUTTONS={'zoom_out': (245, 263, 138, 39), 'zoom_in': (389, 263, 138, 39), 'zoom_fit': (245, 307, 90, 39), 'mv_bar_b': (341, 307, 90, 39), 'mv_bar_f': (437, 307, 90, 39), 'start_minus': (739, 263, 142, 39), 'start_plus': (889, 263, 142, 39), 'fine_minus': (739, 307, 142, 39), 'fine_plus': (889, 307, 142, 39)}
WAVE_READOUT=(539,263,189,39)
WAVE_GAIN=[(539+i*65,307,58,39) for i in range(3)]

def save(p, a):
    Image.fromarray(np.clip(np.rint(a),0,255).astype(np.uint8)).save(p)


def metal_plate(p):
    im=Image.open(p).convert('RGB'); a=np.array(im,dtype=np.float32)
    h,w=a.shape[:2]; y,x=np.mgrid[0:h,0:w]; yy=y/max(1,h-1); xx=x/max(1,w-1)
    rng=np.random.default_rng(860)
    # Broad satin reflection, softly dark edges, very fine metallic grain.
    shine=17*np.exp(-((yy-.13)/.26)**2)+10*np.exp(-((xx-.31)/.48)**2)-19*yy-8*(2*xx-1)**2
    grain=rng.normal(0,1.15,(h,w)) + .65*np.sin(y*2.4)
    red=np.stack((191+shine+grain,15+shine*.32+grain*.45,31+shine*.30+grain*.48),axis=-1)
    mask=np.max(np.abs(a-[196,19,43]),axis=-1)<.5
    a[mask]=red[mask]
    # Dark panel gradients only on the existing flat panel pixels.
    for base,top,bottom in [([35,39,46],[35,40,49],[15,18,24]),([36,40,46],[35,40,49],[15,18,24]),([17,19,24],[17,22,30],[9,12,18])]:
        m=np.max(np.abs(a-base),axis=-1)<.5
        c=np.array(top)[None,None,:]*(1-yy[:,:,None])+np.array(bottom)[None,None,:]*yy[:,:,None]
        a[m]=c[m]
    return Image.fromarray(np.clip(np.rint(a),0,255).astype(np.uint8))


def play_art(p):
    im=metal_plate(p); d=ImageDraw.Draw(im)
    # Exact existing waveform panel boundary; no live controls or meters drawn here.
    d.rounded_rectangle((234,69,1047,338),radius=4,outline=(79,88,102),width=2)
    d.line((238,71,1043,71),fill=(105,112,126),width=1)
    d.line((235,337,1046,337),fill=(10,13,18),width=2)
    d.rectangle((243,73,1036,258),outline=(7,10,15),width=2)
    # The native side-knob component has a Value label but no Name label.
    # Draw the six fixed names on the actual background and move the live value down.
    font=ImageFont.truetype('DejaVuSans-Bold.ttf',15)
    for x,labels in [(152,('PITCH','KEY','STRETCH')),(1199,('PLAYHEAD','CHOP START','FINE START'))]:
        for i,label in enumerate(labels):
            d.text((x,101+i*86),label,font=font,fill=(250,245,247),anchor='mm')
    # Subtle recessed readout borders, no changes to the text handles.
    for box in [(690,17,1039,58),(675,270,890,304),(1147,571,1268,602)]:
        d.rounded_rectangle(box,radius=4,outline=(91,97,108),width=1)
        x0,y0,x1,y1=box; d.line((x0+4,y0+1,x1-4,y0+1),fill=(12,15,21),width=1)
    # Only the approved two-row control strip; preserve waveform and surrounding art.
    for y in range(260,349):
        t=(y-260)/88
        color=tuple(round(a*(1-t)+b*t) for a,b in zip((27,33,42),(17,21,29)))
        d.line((236,y,1045,y),fill=color)
    d.line((235,260,235,347),fill=(79,88,102),width=2)
    d.line((1046,260,1046,347),fill=(79,88,102),width=2)
    d.line((235,348,1046,348),fill=(10,13,18),width=2)
    d.rounded_rectangle((539,263,727,301),radius=4,fill=(13,17,23),outline=(91,97,108))
    for x in (533,733): d.line((x,266,x,343),fill=(64,70,81),width=1)
    im.save(p)


def polish_knob(p):
    im=Image.open(p).convert('RGBA'); a=np.array(im,dtype=np.float32); h,w=a.shape[:2]
    assert h%w==0 and w in (68,72), (p,h,w)
    frames=a.reshape(h//w,w,w,4); y,x=np.mgrid[0:w,0:w]; c=(w-1)/2; dx=x-c;dy=y-c; r=np.sqrt(dx*dx+dy*dy)
    # Preserve all original tick marks, transparency and rotating pointer pixels.
    face=frames[:,:,:,:3]; base=np.array([48,52,59]); mask=(np.max(np.abs(face-base),axis=-1)<1)&(frames[:,:,:,3]>250)
    light=12-24*(y/(w-1))+8*np.exp(-((dx+8)**2+(dy+12)**2)/(w*.43)**2)
    rim=np.clip((r-(w/2-12))/8,0,1)
    shade=light-9*rim
    grad=np.stack([44+shade,49+shade,58+shade],axis=-1)
    face[mask]=np.broadcast_to(grad,face.shape)[mask]
    ring=(np.max(np.abs(face-[98,104,115]),axis=-1)<1)&(frames[:,:,:,3]>250)
    ringrgb=np.stack([100-45*dy/w,109-45*dy/w,122-45*dy/w],axis=-1)
    face[ring]=np.broadcast_to(ringrgb,face.shape)[ring]
    save(p,a)


def polish_button(p):
    im=Image.open(p).convert('RGBA'); a=np.array(im,dtype=np.float32); h,w=a.shape[:2]
    if w<20 or h<14 or 'tap_' in p.name or 'chop_select_' in p.name: return
    on=p.stem.endswith('_on'); rgb=a[:,:,:3]; base=np.array([241,240,240] if on else [35,36,41]); y,x=np.mgrid[0:h,0:w]; q=y/max(h-1,1)
    # Preserve rendered lettering (including anti-aliasing) and state-specific accent.
    weight=np.clip(1-np.max(np.abs(rgb-base),axis=-1)/110,0,1)
    top=np.array([224,246,255] if on else [53,60,70]); bottom=np.array([164,209,232] if on else [23,27,34]); target=top[None,None,:]*(1-q[:,:,None])+bottom[None,None,:]*q[:,:,None]
    rgb+=(target-base)*weight[:,:,None]
    opaque=a[:,:,3]>245
    for mask,col in [((y==1)&(x>=3)&(x<w-3),[244,251,255] if on else [111,122,137]),((y==h-2)&(x>=3)&(x<w-3),[93,151,177] if on else [10,12,17]),(((x==1)|(x==w-2))&(y>=3)&(y<h-3),[178,218,238] if on else [77,87,100])]:
        m=mask&opaque&(weight>.55); rgb[m]=col
    save(p,a)


def polish_pad(p):
    im=Image.open(p).convert('RGBA'); a=np.array(im,dtype=np.float32); h,w=a.shape[:2]
    assert (w,h)==(108,768),(p,w,h)
    f=a.reshape(8,96,108,4); rgb=f[:,:,:,:3]; y,x=np.mgrid[0:96,0:108]
    # Only the dark neutral face is re-lit; colored outlines, pad numbers,
    # bank switching and all eight state frames are retained.
    neutral=(np.max(rgb,axis=-1)-np.min(rgb,axis=-1)<18)&(np.max(rgb,axis=-1)<78)
    interior=(x>=6)&(x<102)&(y>=6)&(y<90)
    m=neutral&interior[None,:,:]
    q=y/95; shine=12*np.exp(-((q-.10)/.24)**2)-6*q
    rgb[m]+=np.broadcast_to(shine[None,:,:,None],rgb.shape)[m]
    # Boost existing saturated state borders rather than assigning new colors.
    hi=(np.max(rgb,axis=-1)>110)&(np.max(rgb,axis=-1)-np.min(rgb,axis=-1)>48)&(~interior[None,:,:]); rgb[hi]*=1.06
    save(p,a)


def verify_wave_strip(comps):
    # Check actual native component bounds and adjust the SDK's enum gaps only.
    def kind(c): return c['componentData']['type']
    def bounds(c): return tuple(map(int,c['bounds']['bounds'].split()))
    for key,expected in WAVE_BUTTONS.items():
        matches=[c for c in comps if kind(c).startswith('shTrig_'+key+'_')]
        assert len(matches)==1,(key,len(matches))
        assert bounds(matches[0])==expected,(key,bounds(matches[0]),expected)
    readouts=[c for c in comps if kind(c).startswith('shReadout') and 260<=bounds(c)[1]<=310]
    assert len(readouts)==1 and bounds(readouts[0])==WAVE_READOUT,[(kind(c),bounds(c)) for c in readouts]
    for i,expected in enumerate(WAVE_GAIN):
        matches=[c for c in comps if kind(c)=='shSeg_wave_gain_'+str(i)]
        assert len(matches)==1,(i,len(matches))
        c=matches[0]; x,y,w,h=bounds(c)
        assert (w,h)==expected[2:] and abs(x-expected[0])<=6 and abs(y-expected[1])<=1,(i,bounds(c),expected)
        c['bounds']['bounds']=' '.join(map(str,expected))
    rects=list(WAVE_BUTTONS.values())+[WAVE_READOUT]+WAVE_GAIN
    for i,(x,y,w,h) in enumerate(rects):
        assert x>=245 and x+w<=1035 and y>=263 and y+h<=346
        for a,b,c,d in rects[i+1:]:
            assert x+w<=a or a+c<=x or y+h<=b or b+d<=y,((x,y,w,h),(a,b,c,d))
    print('GAWD v0.8.7: native waveform control geometry verified')


def polish(skin):
    # The SDK emits a single unmerged skin. Locate via actual TUI and use
    # its native component definitions rather than guessing knob geometry.
    paths=list(Path(skin).rglob('TUI.json')); assert len(paths)==1,paths
    p=paths[0]; folder=p.parent; j=json.loads(p.read_text()); pd=j['pageData']
    defs={d['key']:d['value'] for d in pd['componentDefinitions']['localComponentDefinitions']}
    play=next(t for t in pd['tabs'] if t['tabName']=='PLAY'); comps=defs[play['componentName']]['componentsData']
    verify_wave_strip(comps)
    def kind(c): return c['componentData']['type']
    def name(c): return c['componentData']['name']
    def asset(value): return folder/Path(value).name
    bg=next(c for c in comps if name(c) in ('Background Image','Background'))
    play_art(asset(bg['componentData']['data']['image']))
    load=next(t for t in pd['tabs'] if t['tabName']=='LOAD')
    loadbg=next(c for c in defs[load['componentName']]['componentsData'] if name(c) in ('Background Image','Background'))
    lp=asset(loadbg['componentData']['data']['image']); metal_plate(lp).save(lp)
    chop=next((t for t in pd['tabs'] if t['tabName']=='CHOP'),None)
    if chop:
        cc=defs[chop['componentName']]['componentsData']
        cbg=next(c for c in cc if name(c) in ('Background Image','Background'))
        cp=asset(cbg['componentData']['data']['image']); metal_plate(cp).save(cp)
    side={kind(c) for c in comps if name(c) in ('PITCH','KEY','STRETCH','PLAYHEAD','CHOP START','FINE START')}
    assert len(side)==1 and next(iter(side)) in defs,side
    items=defs[next(iter(side))]['componentsData']; val=next(c for c in items if name(c)=='Value')
    assert val['bounds']['bounds']=='76 0 126 72',val['bounds']
    val['bounds']['bounds']='76 28 126 40'
    # Verify horizontal geometry from the actual emitted native controls.
    sels=[c for c in comps if kind(c).startswith(('shSeg_tempo_','shSeg_pitch_mode_'))]
    assert len(sels)==4
    rects=[tuple(map(int,c['bounds']['bounds'].split())) for c in sels]
    assert all(w==90 and h==40 and x>=0 and x+w<=192 for x,y,w,h in rects),rects
    assert sorted({y for x,y,w,h in rects})==[445,550],rects
    # Same parameter-defined button assets across PLAY and LOAD; size matches.
    loadsels=[c for c in defs[load['componentName']]['componentsData'] if kind(c).startswith('shSeg_tempo_')]
    assert len(loadsels)==2 and all(tuple(map(int,c['bounds']['bounds'].split()))[2:]==(90,40) for c in loadsels)
    for q in folder.glob('sh_knob_r*.png'): polish_knob(q)
    for q in folder.glob('sh_*.png'):
        if q.name.startswith(('sh_btn_','sh_seg_','sh_tog_')): polish_button(q)
        if q.name.startswith('sh_meter_108x96_'):
            polish_pad(q)
    if chop:
        # Transfer the original polished eight states to the small CHOP pad row.
        play_pads={name(c):c for c in comps if kind(c).startswith('shMeter_108x96_')}
        chop_pads={name(c):c for c in cc if kind(c).startswith('shMeter_68x60_')}
        assert len(play_pads)==16 and len(chop_pads)==32, (play_pads.keys(),chop_pads.keys())
        def meter_art(c):
            m=next(q for q in defs[kind(c)]['componentsData'] if name(q)=='Meter')
            return asset(m['componentData']['data']['filmStrip'])
        def idx(c):
            return int(c['handle remapping']['map'][0]['value'].split()[-1])
        pp=sorted(play_pads.values(),key=idx)
        cp=sorted(chop_pads.values(),key=idx)
        for i,c in enumerate(cp):
            src=Image.open(meter_art(pp[i%16])).convert('RGBA'); assert src.size==(108,768)
            dst=Image.new('RGBA',(68,240))
            for f in range(4):
                q=(i//16)*4+f
                dst.paste(src.crop((0,96*q,108,96*(q+1))).resize((68,60),Image.Resampling.LANCZOS),(0,60*f))
            dst.save(meter_art(c))
        assert sum(name(c).startswith('gawd_hd_meter_') for c in cc)==1024
        assert sum(name(c).startswith('gawd_hd_marker_') for c in cc)==384
    p.write_text(json.dumps(j,indent=2)+'\n')
    print('GAWD SIGNATURE RED: satin metal, graphite controls, original filmstrip frames, horizontal tempo/pitch selectors, knob names restored')
