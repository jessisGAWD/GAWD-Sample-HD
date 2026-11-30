"""New native CHOP page. Existing PLAY/LOAD layout is not rewritten."""
from pathlib import Path
from PIL import Image, ImageDraw, ImageFont
from html import escape
P='skin/looks/gawd-red/'

def add_chop(vst,lines):
    a=Path(vst)/P
    old=Image.open(a/'play-v081.png').convert('RGB')
    bg=Image.new('RGB',(1280,628),(196,19,43)); bg.paste(old.crop((0,0,1280,67)),(0,0))
    d=ImageDraw.Draw(bg)
    d.rectangle((690,17,1039,58),fill=(17,19,24),outline=(98,104,115),width=1)
    d.rounded_rectangle((234,69,1047,261),radius=4,fill=(17,19,24),outline=(98,104,115),width=2)
    font=ImageFont.truetype('DejaVuSans-Bold.ttf',19); small=ImageFont.truetype('DejaVuSans-Bold.ttf',16)
    def text(x,y,t,f=font):d.text((x,y),t,font=f,anchor='mm',fill=(246,245,246))
    text(117,101,'SELECT CHOP'); text(1160,91,'START'); text(1160,163,'DURATION'); text(1160,245,'AUTO END',small)
    labels=['PITCH','STRETCH','VOLUME','ATTACK','RELEASE','START','FINE START']
    for x,t in zip([94,276,458,640,822,1004,1186],labels):text(x,288,t)
    bg.save(a/'chop-v088.png')
    def button(k,t,cx,cy,w,h):
        for state,fill,ink in [('off','#232429','#f6f5f6'),('on','#f1f0f0','#15171b')]:
            (a/f'{k}-chop-{state}.svg').write_text(f'<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 {w} {h}"><rect width="{w}" height="{h}" rx="3" fill="{fill}"/><text x="{w/2}" y="{h*.64}" text-anchor="middle" font-family="DejaVu Sans,sans-serif" font-size="17" font-weight="600" fill="{ink}">{escape(t)}</text></svg>')
        return f'button cx={cx} cy={cy+86} w={w} h={h} label="" key={k} img={P}{k}-chop-off.svg img_on={P}{k}-chop-on.svg'
    tab=['[tab CHOP]',f'art file={P}chop-v088.png',
         'readout cx=865 cy=124 w=350 h=42 label="" key=chop_title tsize=24 tcolor=f6f5f6',
         next(l for l in lines if l.startswith('enum_h ') and 'key=bank ' in l),
         button('sel_prev','< PREV',65,145,98,42),button('sel_next','NEXT >',170,145,98,42),button('cue_play','AUDITION',117,202,204,46),
         'readout cx=117 cy=336 w=206 h=32 label="" key=pad_status tsize=18 tcolor=f6f5f6',
         'readout cx=1160 cy=213 w=200 h=36 label="" key=chop_start_info tsize=22 tcolor=f6f5f6',
         'readout cx=1160 cy=286 w=200 h=36 label="" key=chop_duration tsize=22 tcolor=f6f5f6']
    for x,key in zip([94,276,458,640,822,1004,1186],['chop_pitch','chop_stretch','chop_volume','chop_attack','chop_release','cursor','trim']):
        tab.append(f'knob cx={x} cy=428 r=31 label="" key={key} ns=0 vs=20 bw=168')
    tab += [button('chop_duplicate','DUPLICATE',116,454,200,46),button('rev_button','REVERSE',330,454,200,46),button('chop_reset','RESET CHOP',544,454,200,46),
            'readout cx=963 cy=540 w=588 h=42 label="" key=chop_message tsize=16 tcolor=f6f5f6']
    for i in range(1,33):
        slot=(i-1)%16+1
        bank=(i-1)//16
        x=49+(slot-1)*78
        cy=617 if bank else 681
        src=Image.open(a/f'pad-{slot:02d}.png').convert('RGBA');assert src.size==(108,768)
        strip=Image.new('RGBA',(68,240))
        for f in range(4):
            q=4*bank+f
            strip.paste(src.crop((0,96*q,108,96*(q+1))).resize((68,60),Image.Resampling.LANCZOS),(0,60*f))
        strip.save(a/f'chop-pad-{i:02d}.png')
        tab += [f'meter cx={x} cy={cy} w=68 h=60 key=chop_pad_{i:02d} strip={P}chop-pad-{i:02d}.png frames=4',
                f'button cx={x} cy={cy} w=68 h=60 label="" key=chop_select_{i:02d} img=skin/looks/gawd/retro-touch-clear.svg img_on=skin/looks/gawd/retro-touch-active.svg']
    tab += ['qlinks "CHOP" = chop_pitch,chop_stretch,chop_volume,chop_attack,chop_release,cursor,trim']
    at=lines.index('[tab LOAD]'); return lines[:at]+tab+lines[at:]
