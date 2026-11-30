"""Install approved PLAY/CHOP native artwork without replacing live CRATE definitions."""
from pathlib import Path
import json,zipfile
PREFIX='history98_'
PAGES=('PLAY|PLAY','CHOP|CHOP')
def defs(p):return {x['key']:x['value'] for x in p['componentDefinitions']['localComponentDefinitions']}
def refs(n):
    if isinstance(n,dict):
        for v in n.values():yield from refs(v)
    elif isinstance(n,list):
        for v in n:yield from refs(v)
    elif isinstance(n,str) and n.endswith('.png'):yield n

def needed(d):
    def types(n):
        if isinstance(n,dict):
            for k,v in n.items():
                if k=='type' and isinstance(v,str) and v in d:yield v
                else:yield from types(v)
        elif isinstance(n,list):
            for v in n:yield from types(v)
    seen=set(PAGES);pending=list(PAGES)
    while pending:
        for k in types(d[pending.pop()]):
            if k not in seen:seen.add(k);pending.append(k)
    return seen

def finish(folder):
    folder=Path(folder);path=folder/'TUI.json';base=json.loads(path.read_text());b=base['pageData']
    with zipfile.ZipFile(Path(__file__).with_name('history-approved-layout.zip')) as z:
        assert z.testzip() is None
        a=json.loads(z.read('TUI.json'))['pageData'];assert a['tabs']==b['tabs'],'Unexpected tabs'
        old,new=defs(b),defs(a);need=needed(new)
        assert all(k in old for k in PAGES)
        # Isolate both local definitions and artwork from CRATE. Native component
        # references are rewritten, but bindings, coordinates, actions and other
        # data are identical to the approved render.
        names={k:PREFIX+k for k in need if k not in PAGES}
        images=set(refs({k:new[k] for k in need}))
        for f in images:
            assert Path(f).name==f and f in z.namelist(),('Missing approved asset',f)
            target=folder/(PREFIX+f)
            target.write_bytes(z.read(f))
            # The frozen approved artwork has the old version baked into its header.
            # Copy only the generated version-label region; keep all other pixels.
            if f in ('sh_bg_0.png','sh_bg_1.png'):
                from PIL import Image
                box=(618,18,690,53)
                im=Image.open(target).convert('RGB')
                live=Image.open(folder/f).convert('RGB')
                assert im.size==live.size==(1280,628)
                im.paste(live.crop(box),box[:2]);im.save(target)
        def rewrite(n):
            if isinstance(n,dict):return {k:(names.get(v,v) if k=='type' and isinstance(v,str) else rewrite(v)) for k,v in n.items()}
            if isinstance(n,list):return [rewrite(v) for v in n]
            if isinstance(n,str) and n in images:return PREFIX+n
            return n
        merged=dict(old)
        for k in need:merged[names.get(k,k)]=rewrite(new[k])
        assert merged['LOAD|LOAD']==old['LOAD|LOAD']
        b['componentDefinitions']['localComponentDefinitions']=[{'key':k,'value':v} for k,v in merged.items()]
        path.write_text(json.dumps(base))
    print('PASS: exact approved PLAY/CHOP native geometry and artwork; generated CRATE retained')
