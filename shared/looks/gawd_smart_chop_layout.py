"""Append native momentary Smart Chop controls to the approved CHOP page."""
from pathlib import Path
import json,copy,shutil
ROWS=[(1539,116,'duplicate'),(210,110,'reverse'),(1540,132,'reset_chop'),(1676,88,'undo'),(1677,88,'redo'),(1678,132,'shuffle'),(1679,110,'lock')]
def finish(folder):
    folder=Path(folder); path=folder/'TUI.json'; j=json.loads(path.read_text()); p=j['pageData']; defs=p['componentDefinitions']['localComponentDefinitions']; d={x['key']:x['value'] for x in defs}; c=d['CHOP|CHOP']['componentsData']
    ids={i for i,_,_ in ROWS[:5]}
    def param(comp):
        m=comp.get('handle remapping',{}).get('map',[])
        return next((int(x['value'].split()[-1]) for x in m if x['key']=='Data' and x['value'].startswith('Parameter ')),None)
    old={param(x):x for x in c if param(x) in ids and x['bounds']['bounds'].split()[1]=='431'}
    assert set(old)==ids, 'Unexpected approved CHOP controls'
    assert not any('smart110_' in k for k in d)
    template=old[1676]; base=d[template['componentData']['type']]; c[:]=[x for x in c if not any(x is v for v in old.values())]
    xpos=16
    for i,w,label in ROWS:
        n='smart110_'+label; definition=copy.deepcopy(base)
        for x in definition['componentsData']:
            x['bounds']['bounds']=f'0 0 {w} 44'
            if x['componentData']['type']=='Button':
                a=x['componentData']['data']
                for state in ('on','off'):
                    f=f'{n}_{state}.png'; a[state+'Image']=f
                    shutil.copyfile(Path(__file__).with_name('smart110-art')/f,folder/f)
        defs.append({'key':n,'value':definition})
        inst=copy.deepcopy(template); inst['componentData']['type']=n; inst['handle remapping']['map']=[{'key':'Data','value':f'Parameter {i}'}];inst['bounds']['bounds']=f'{xpos} 431 {w} 44';c.append(inst); xpos+=w+8
    assert xpos-8<=844
    path.write_text(json.dumps(j)); print('PASS: 7 native CHOP controls; original status, pads, waveform and other pages retained')
