"""Default red skin: use the approved static assets, keep parameter identities and Q-links."""
from pathlib import Path
import re, shlex, shutil
from html import escape

PREFIX='skin/looks/gawd-red/'

def palette(theme, own):
    theme.update(bg='c4132b',panel='c4132b',line='40444c',ink='f6f5f6',ink_dim='d5cdd0',ink_faint='b9a6ac',accent='ff4556',accent_hi='f1f0f0',knob_face='30343b',knob_ring='626873',knob_dot='ecedf0',seg_active='f1f0f0',seg_inactive='232429',seg_active_tx='15171b',btn_text='f6f5f6',btn_bg='232429',btn_on='f1f0f0',tile_on='373c45',lcd='111318',box='25282e')
    own.update(title='f6f5f6',dim='d5cdd0',disp='f6f5f6',key='272b32',plate='c4132b',cool='385df8',primary='373c45',m_bg='111318',glow=False)

def fields(line):
    words=shlex.split(line)
    return words[0],dict(w.split('=',1) for w in words[1:] if '=' in w)

def change(line,k,v):
    pattern=r'(?<!\S)'+re.escape(k)+r'=(?:"[^"\n]*"|[^\s]+)'
    val=k+'='+v
    if re.search(pattern,line): return re.sub(pattern,lambda m:val,line,count=1)
    return line+' '+val

def control_map(lines):
    tab=None; out={}
    for line in lines:
        s=line.strip()
        if s.startswith('[tab '): tab=s[5:-1]; continue
        if not s.startswith(('readout ','knob ','button ','enum_h ','meter ','toggle ','list ')): continue
        typ,p=fields(s)
        if 'key' in p:
            key=(tab,p['key'])
            if key in out: raise ValueError('Duplicate control '+str(key))
            out[key]=(typ,p)
    return out

def verify_layout(src, preview):
    old=control_map(src); new=control_map(preview)
    if old.keys()!=new.keys(): raise ValueError('Control identities differ: '+str(old.keys()^new.keys()))
    for k,(typ,p) in old.items():
        nt,np=new[k]
        if typ!=nt: raise ValueError('Control type mismatch: '+str(k))
        for f in ('cx','cy','x','y','w','h','r','bw','bh','sw','sh','rows','cols','th','gap','frames'):
            if k==('LOAD','browse_info') and f in ('cy','h'): continue
            if p.get(f)!=np.get(f): raise ValueError('Control geometry mismatch '+str(k)+' '+f+': '+str((p.get(f),np.get(f))))
    return len(old)

def layout(vst, lines):
    a=Path(vst)/PREFIX
    preview=control_map((a/'layout-preview.conf').read_text().splitlines())
    n=verify_layout(lines,(a/'layout-preview.conf').read_text().splitlines())
    tab=None; out=[]
    for s in lines:
        if s.startswith('[tab '): tab=s[5:-1]
        if s=='art file=skin/looks/gawd/play-retro.png': s='art file='+PREFIX+'play-native.png'
        elif s=='art file=skin/looks/gawd/load-crate-v065.png': s='art file='+PREFIX+'load-native.png'
        if s.startswith(('readout ','knob ','button ','enum_h ','meter ','toggle ','list ')):
            typ,p=fields(s); k=p.get('key',''); wanted=preview.get((tab,k))
            if wanted:
                pp=wanted[1]
                for f in ('tsize','ns','vs','cy','h','tweight','color','tcolor'):
                    if f in pp and (f not in ('cy','h') or (tab,k)==('LOAD','browse_info')): s=change(s,f,pp[f])
                if typ=='knob':
                    # Enlarge only explicit native knob name/value sizes.
                    _, kp=fields(s)
                    for f in ('ns','vs'):
                        if f in kp:
                            s=change(s,f,str(round(float(kp[f])*1.15)))
                if typ=='meter' and k.startswith('pad_'): s=change(s,'strip',PREFIX+'pad-'+k[-2:]+'.png')
                if typ=='enum_h':
                    s=change(s,'img',PREFIX+'native-off.svg'); s=change(s,'img_on',PREFIX+'native-on.svg')
                elif typ in ('button','toggle') and not k.startswith('tap_'):
                    # Each fixed label is part of its two state images, just like the tested v0.6.8 toggles.
                    label=p.get('label') or {'flip_rev':'REVERSE','flip_half':'HALF','flip_filt':'FILTER'}.get(k)
                    if not label: raise ValueError('Missing fixed label '+k)
                    s=change(s,'label','""')
                    s=change(s,'img',PREFIX+k+'-off.svg'); s=change(s,'img_on',PREFIX+k+'-on.svg')
        out.append(s)
    # Allocate only space formerly occupied by the PLAY waveform readout.
    # Original verification runs first; no existing touch targets or Q-links move.
    tab=None; final=[]; count=0
    for line in out:
        if line.startswith('[tab '): tab=line[5:-1]
        if tab=='PLAY' and line.startswith('readout '):
            _, p=fields(line)
            if p.get('key')=='wave_info':
                x,y,w,h=(int(p[k]) for k in ('cx','cy','w','h'))
                if w<300 or h<28:
                    raise ValueError('Vertical zoom: waveform readout too small; no build')
                left=x-w//2; right=left+w; reserve=144
                line=change(change(line,'w',str(w-reserve)),'cx',str(left+(w-reserve)//2))
                final.append(line)
                final.append(f'enum_h cx={right-69} cy={y} label="" key=wave_gain sw=42 sh={min(h-2,33)} rows=1 img={PREFIX}native-off.svg img_on={PREFIX}native-on.svg')
                count+=1; continue
        final.append(line)
    if count!=1: raise ValueError('Vertical zoom: expected one PLAY waveform readout')
    # Red PLAY layout: move tempo and use its original slot for the full-size stretch knob.
    # Leave the four original nudge buttons at their approved geometry.
    tab=None; result=[]; seen=set()
    for line in final:
        if line.startswith('[tab '): tab=line[5:-1]
        if line.startswith('art file='+PREFIX+'play-native.png'):
            line='art file='+PREFIX+'play-v081.png'
        elif line.startswith('art file='+PREFIX+'load-native.png'):
            line='art file='+PREFIX+'load-v081.png'
        if tab=='PLAY' and line.startswith(('readout ','enum_h ')):
            _,p=fields(line); k=p.get('key')
            if k=='track_name':
                seen.add(k); continue
            if k=='info':
                line='readout cx=865 cy=124 w=350 h=42 label="" key=info tsize=24 tcolor=f6f5f6'
                seen.add(k)
            if k=='tempo':
                result.append('knob cx=116 cy=378 r=31 label="STRETCH" key=chop_stretch lay=side bw=206 bh=65 ns=18 vs=21')
                line=change(change(change(change(change(line,'cx','100'),'cy','551'),'sw','90'),'sh','40'),'rows','1')
                seen.add(k)
            if k=='pitch_mode':
                line=change(change(change(change(change(line,'cx','100'),'cy','656'),'sw','90'),'sh','40'),'rows','1')
                seen.add(k)
        # The SDK shares enum artwork/definitions by parameter key across tabs.
        # Match PLAY dimensions to LOAD to prevent reuse of incompatible assets.
        if tab=='LOAD' and line.startswith('enum_h ') and fields(line)[1].get('key')=='tempo':
            line=change(change(line,'sw','90'),'sh','40')
        if tab=='LOAD' and line.startswith('readout ') and fields(line)[1].get('key')=='browse_info':
            result.append(line)
            result.append('readout cx=407 cy=184 w=742 h=20 label="" key=track_name tsize=16 talign=left tcolor=f6f5f6')
            seen.add('load_name'); continue
        result.append(line)
    if seen!={'track_name','info','tempo','pitch_mode','load_name'}: raise ValueError('Unexpected v0.8.1 layout anchors: '+str(seen))
    old=control_map(final); new=control_map(result)
    expected=(set(old)-{('PLAY','track_name')})|{('LOAD','track_name'),('PLAY','chop_stretch')}
    if set(new)!=expected: raise ValueError('Unexpected changed control bindings')
    for k in set(old)&set(new):
        if k not in {('PLAY','info'),('PLAY','tempo'),('PLAY','pitch_mode'),('LOAD','tempo')} and old[k]!=new[k]: raise ValueError('Unexpected moved control '+str(k))
    assert [x for x in final if x.startswith('qlinks ')]==[x for x in result if x.startswith('qlinks ')]
    # v0.8.7: reflow only the approved PLAY waveform strip. Native page origin y=86.
    from gawd_signature_v086 import WAVE_BUTTONS, WAVE_READOUT, WAVE_GAIN
    tab=None; updated=[]; moved=set()
    for line in result:
        if line.startswith('[tab '): tab=line[5:-1]
        if tab=='PLAY' and line.startswith(('button ','readout ','enum_h ')):
            typ,p=fields(line); k=p.get('key')
            if k in WAVE_BUTTONS or k=='wave_info':
                x,y,w,h=WAVE_BUTTONS[k] if k in WAVE_BUTTONS else WAVE_READOUT
                for f,v in (('cx',x+w//2),('cy',y+h//2+86),('w',w),('h',h)):
                    line=change(line,f,str(v))
                if k in WAVE_BUTTONS:
                    line=change(line,'img',PREFIX+k+'-v087-off.svg')
                    line=change(line,'img_on',PREFIX+k+'-v087-on.svg')
                moved.add(k)
            elif k=='wave_gain':
                # SDK uses fixed 2px segment gaps; the native post-pass sets exact 7px gaps.
                x,y,w,h=WAVE_GAIN[0]
                for f,v in (('cx',633),('cy',y+h//2+86),('sw',w),('sh',h)):
                    line=change(line,f,str(v))
                moved.add(k)
        updated.append(line)
    assert moved==set(WAVE_BUTTONS)|{'wave_info','wave_gain'},moved
    old=control_map(result); new=control_map(updated)
    assert old.keys()==new.keys()
    for k in old:
        if k not in {('PLAY',x) for x in moved}: assert old[k]==new[k],k
    assert [x for x in result if x.startswith('qlinks ')]==[x for x in updated if x.startswith('qlinks ')]
    result=updated
    make_brand_art(vst)
    print('GAWD RED: Signature Red: 90x40 horizontal selectors; LOAD tempo artwork dimensions matched; Q-links preserved')
    from gawd_chop_v088 import add_chop
    return add_chop(vst,result)


def make_brand_art(vst):
    from PIL import Image, ImageDraw, ImageFont
    import json
    a=Path(vst)/PREFIX
    version=int(json.loads((Path(vst)/'vst.json').read_text())['version'])
    version=f'v{version//1000}.{(version//100)%10}.{(version//10)%10}'
    logo=Image.open(a/'gawd-sample-logo.png').convert('RGBA')
    logo=logo.crop(logo.getchannel('A').getbbox())
    w=325; logo=logo.resize((w,round(w*logo.height/logo.width)),Image.Resampling.LANCZOS)
    try: font=ImageFont.truetype('DejaVuSans-Bold.ttf',18); small=ImageFont.truetype('DejaVuSans.ttf',16)
    except OSError: font=ImageFont.load_default(); small=font
    for page in ('play','load'):
        im=Image.open(a/(page+'-native.png')).convert('RGB'); assert im.size==(1280,628)
        d=ImageDraw.Draw(im); bg=im.getpixel((10,400))
        d.rectangle((285,0,665,67),fill=bg)
        im.paste(logo,(288,12),logo)
        d.text((622,35),version,fill=(246,245,246),font=font,anchor='lm')
        if page=='play':
            # Remove the old tempo caption and the decorative crate/record and LOAD caption.
            d.rectangle((0,230,230,285),fill=bg)
            d.rectangle((0,405,195,627),fill=bg)
            d.text((10,425),'TEMPO',fill=(246,245,246),font=small,anchor='lm')
            d.text((10,530),'PITCH MODE',fill=(246,245,246),font=small,anchor='lm')
        im.save(a/(page+'-v081.png'))

def css(css):
    # Replace the existing Retro color tokens; no extra real-time drawing.
    for old,new in {'eee2c5':'f6f5f6','272624':'c4132b','30302c':'30343b','252521':'30343b','45423a':'626873','555149':'40444c','101815':'111318','73542d':'373c45','beb09a':'d5cdd0','777064':'626873'}.items():
        css=css.replace('#'+old,'#'+new)
    # Allow the native enum state to choose contrasting text through theme_seg_active_tx.
    css=re.sub(r'\.seg\.look-image \.seg-tx\s*\{[^}]*\}', '.seg.look-image .seg-tx { font-weight: 600; font-size: 14px; }',css)
    return css+'\n.knob-face { fill:#30343b; stroke:#626873; }\n.knob-sheen { opacity:0; }\n.knob-pointer { stroke:#ecedf0; }\n'

def waveform(vst,skin):
    # Match hardware-tested WaveLab H colors using native Meter V3 artwork.
    from PIL import Image
    for name,color in [('gawd-hd-off.png',(13,17,23)),('gawd-hd-gold.png',(39,94,155))]:
        hits=list(Path(skin).rglob(name))
        if len(hits)!=1: raise RuntimeError('Expected exactly one generated '+name+'; got '+str(hits))
        with Image.open(hits[0]) as old: size=old.size
        Image.new('RGBA',size,color+(255,)).save(hits[0])
    print('GAWD RED: WaveLab H blue signed-peak artwork installed')
    from gawd_signature_v086 import polish
    polish(skin)
