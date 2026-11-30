"""CRATE Edition: offline 3-D treatment for the native default skin.
Only artwork changes; no remapping, geometry or runtime audio changes.
Run after the original Signature Red postprocessor and before CRATE tab rename.
"""
from pathlib import Path
import json, numpy as np
from PIL import Image, ImageDraw, ImageFont


def auto_preview_face(w,h):
    # Match the red selected file state with a readable white static ON label.
    im=Image.new('RGB',(w,h));d=ImageDraw.Draw(im)
    for y in range(h):
        q=y/max(1,h-1);d.line((0,y,w-1,y),fill=(round(201-52*q),round(28-13*q),round(47-16*q)))
    d.rounded_rectangle((0,0,w-1,h-1),radius=3,outline=(109,25,34))
    d.line((4,1,w-5,1),fill=(245,92,99));d.line((3,h-2,w-4,h-2),fill=(91,12,24))
    d.text((w//2,h//2),'AUTO PREVIEW ON',font=ImageFont.truetype('DejaVuSans-Bold.ttf',19),fill=(250,249,250),anchor='mm')
    return im

def finish(folder):
    folder=Path(folder); j=json.loads((folder/'TUI.json').read_text());pd=j['pageData'];defs={d['key']:d['value'] for d in pd['componentDefinitions']['localComponentDefinitions']}
    pages={t['tabName']:defs[t['componentName']]['componentsData'] for t in pd['tabs']}
    assert set(pages)=={'PLAY','CHOP','LOAD'},list(pages)
    bg={name:folder/next(c['componentData']['data']['image'] for c in cs if c['componentData']['name']=='Background') for name,cs in pages.items()}
    brand=Image.open(Path(__file__).with_name('phase1-play-brand.png')).convert('RGB');assert brand.size==(234,65)
    for name,path in bg.items():
        im=Image.open(path).convert('RGB');a=np.asarray(im,dtype=np.float32).copy();h,w=a.shape[:2];assert (w,h)==(1280,628)
        y,x=np.mgrid[:h,:w];r,g,b=a.transpose(2,0,1).copy();mask=(r>100)&(r>g*2.3)&(r>b*1.65)&(g<82)&(b<115)&(y>=65)
        if name=='PLAY':
            mask &= ~((x>=235)&(x<1049)&(y>=68)&(y<350));mask &= ~((x>=203)&(x<1116)&(y>=415)&(y<614));mask &= ~((y>=352)&(y<399))
            for cx,cy in [(49,120),(49,206),(49,292),(1096,120),(1096,206),(1096,292),(1208,483)]: mask &= ((x-cx)**2+(y-cy)**2>38**2)
        grain=1.1*np.sin((x+y*.67)*2.7)+.6*np.sin((x-y*.31)*4.1)+np.random.default_rng(90).normal(0,.65,(h,w))
        light=13*np.exp(-((y-102)/170)**2)+8*np.exp(-((x-400)/540)**2)-17*y/h-7*abs(x-w/2)/(w/2)
        for k,v in enumerate([r*.91+light+grain+5,g*.65+3+grain*.25,b*.68+4+grain*.25]):a[:,:,k][mask]=v[mask]
        im=Image.fromarray(np.clip(a,0,255).astype('uint8'));im.paste(brand,(0,0));im.save(path)
    # Reuse the generated PLAY header (exact logo + version, no old head) across all pages.
    header=Image.open(bg['PLAY']).crop((0,0,688,65))
    for name in ('CHOP','LOAD'):
        im=Image.open(bg[name]);im.paste(header,(0,0))
        if name=='LOAD':
            # Smooth the header seam, preserving the CRATE text.
            a=np.array(im.convert('RGB'),dtype=np.float32)
            for x in range(688,778):
                fade=max(0,1-(x-688)/90)
                a[:65,x,:]+=fade*(a[:65,687,:]-a[:65,688,:])
            im=Image.fromarray(np.clip(a,0,255).astype('uint8'))
        im.save(bg[name])
    assets={}
    for cs in pages.values():
        for c in cs:
            typ=c['componentData']['type']
            if typ not in defs:continue
            if typ.startswith(('shTrig_tap_','shTrig_chop_select_')):continue # transparent touch overlays
            for child in defs[typ]['componentsData']:
                d=child['componentData'];data=d['data']
                if d['type']=='Knob' and 'filmStrip' in data:
                    kind='pad' if typ.startswith('shMeter_') else 'knob' if typ.startswith('shKnob') else None
                    if kind:assets[data['filmStrip']]=(kind, data['numFrames'])
                elif d['type']=='Button':
                    for k in ('onImage','offImage'):
                        if k in data:assets[data[k]]=('button',1)
    count={'pad':0,'knob':0,'button':0}
    for asset,(kind,n) in assets.items():
        p=folder/asset;im=Image.open(p).convert('RGBA');a=np.asarray(im,dtype=np.float32).copy();H,w=a.shape[:2]
        if kind=='knob':n=H//w # SDK stores 128 frames, numFrames=127 (maximum index).
        assert H%n==0,(asset,H,n);h=H//n
        if min(w,h)<14:continue
        f=a.reshape(n,h,w,4);rgb=f[:,:,:,:3];r,g,b=rgb.transpose(3,0,1,2).copy();y,x=np.mgrid[:h,:w];opaque=f[:,:,:,3]>245;neutral=(rgb.max(axis=3)-rgb.min(axis=3)<38)&(rgb.max(axis=3)<145)&opaque
        if kind=='knob':
            assert w==h and n==128,(asset,w,h,n);dx=x-(w-1)/2;dy=y-(h-1)/2;rad=np.hypot(dx,dy);theta=np.arctan2(dy,dx);face=w*.374
            m=neutral&(rad<face);v=23+27*(.5+.5*np.cos(theta-2.1))+26*(.5+.5*np.cos(2*theta+1.7))**5+3*np.sin(rad*2.8)+9*(1-rad/face)
            for k,off in enumerate([0,2,5]):rgb[:,:,:,k][m]=np.broadcast_to(v+off,m.shape)[m]
            edge=(rad>=face-1.8)&(rad<face+1.5)&neutral
            rgb[edge]+=np.broadcast_to((12-15*dy/w)[None,:,:,None],rgb.shape)[edge]
        else:
            # Keep all existing labels, saturated pad outlines, white pointer/number pixels and alpha.
            inset=4 if kind=='pad' else 1;bevel=max(2,min(8,round(min(w,h)*(.095 if kind=='pad' else .13))))
            dist=np.minimum.reduce([x-inset,w-1-inset-x,y-inset,h-1-inset-y]);inside=(dist>=0); bevel_area=(dist<bevel)&inside
            top=(y-inset<=np.minimum(x-inset,w-1-inset-x))&(y-inset<=h-1-inset-y);bottom=(h-1-inset-y<=np.minimum(x-inset,w-1-inset-x))&(h-1-inset-y<y-inset)
            left=(x-inset<w-1-inset-x)&~top&~bottom
            shade=np.where(top,35,np.where(bottom,-30,np.where(left,12,-22)))*np.maximum(0,1-dist/max(bevel,1))
            shade=np.where(bevel_area,shade,0)
            m=neutral&inside;value=38+15*(1-y/max(h-1,1))+4*np.exp(-((y-5)/max(4,h*.13))**2)+shade
            # Preserve dark number shadows and bright text using a soft weight rather than repainting them.
            weight=np.clip((145-rgb.max(axis=3))/48,0,1)*m
            for k,off in enumerate([0,2,4]):rgb[:,:,:,k]+= (value+off-rgb[:,:,:,k])*weight
        if kind=='button' and 'crate_auto_preview' in asset and asset.endswith('_on.png'):
            rgb[0]=np.asarray(auto_preview_face(w,h),dtype=np.float32)
        out=np.clip(np.rint(a),0,255).astype('uint8');assert np.array_equal(out[:,:,3],np.asarray(im)[:,:,3]);Image.fromarray(out).save(p);count[kind]+=1
    print('CRATE Edition 3D artwork:',count,'native assets; geometry and mappings unchanged')
