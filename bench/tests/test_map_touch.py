"""Tap production MAP controls in both postures; retain reviewable lssim stills."""
from pathlib import Path
import os, re, subprocess, sys, tempfile
from PIL import Image
root=Path(__file__).resolve().parents[2]
exe=Path(sys.argv[1]).resolve()
out=Path(os.environ.get('LSSIM_TEST_OUT',root/'bench/build-blocks/map-touch'))
out.mkdir(parents=True,exist_ok=True)
def run(name,wide,script='',received=False,extra=(),**more):
    tag=name+('-landscape' if wide else '-portrait')
    with tempfile.TemporaryDirectory(prefix='map-touch-') as tmp:
        env=dict(os.environ,TEMP=tmp,TMP=tmp,LSSIM_MAP_CLASSIC='1')
        env.pop('LSSIM_MAP_RECEIVED',None)
        if received: env['LSSIM_MAP_RECEIVED']='1'
        args=[str(exe),'map','--tft','-f','8','-d','-o',str(out/(tag+'.bmp'))]
        if wide: args+=['-l']
        args+=extra; env.update(more)
        if script: args+=['-x',script]
        p=subprocess.run(args,cwd=root,env=env,text=True,capture_output=True,check=True)
    text=p.stdout+p.stderr
    (out/(tag+'.txt')).write_text(text)
    im=Image.open(out/(tag+'.bmp'))
    if wide: im=im.transpose(Image.Transpose.ROTATE_270)
    im.save(out/(tag+'.png'))
    (out/(tag+'.bmp')).unlink()
    return text

def map_tap(text,label):
    for line in text.splitlines():
        m=re.match(r'\s*(\d+) (.*)',line)
        if m and label in m[2] and '|' not in m[2]:
            return f'{m[2].index(label)}:{m[1]}'
    raise AssertionError(label)

def tap(text,label):
    hits=[]
    for line in text.splitlines():
        m=re.match(r'\s*(\d+) (.*)',line)
        if m and label in m[2] and '|' in m[2]:
            hits.append(f'{m[2].index(label)+len(label)//2}:{m[1]}')
    assert hits,(label,text)
    return hits[-1]

for wide in (False,True):
    browse=run('browse',wide)
    peer_script=map_tap(browse,'NORTH')
    peer=run('peer-selected',wide,peer_script)
    assert 'MEASURE' in peer and 'MESSAGE' in peer
    message=run('peer-message',wide,peer_script+','+tap(peer,'MESSAGE'))
    assert 'MESH DM' in message
    marker_tap=run('marker-tapped',wide,map_tap(browse,'MARK 1'))
    assert 'MOVE HERE' in marker_tap
    mark=tap(browse,'MARK')
    selected=run('marker-selected',wide,mark)
    assert all(x in selected for x in ('PREV','NEXT','RENAME','MOVE HERE','DELETE','SEND','DONE'))
    renamed=run('rename',wide,mark+','+tap(selected,'RENAME'))
    assert 'CANCEL' in renamed and 'SPACE' in renamed and ' OK ' in renamed
    moved=run('move-here',wide,mark+',@right,'+tap(selected,'MOVE HERE'))
    assert 'MOVE HERE' in moved
    # The rarer ones are in OPTIONS.
    menu=tap(browse,'OPTIONS')
    options=run('options',wide,menu)
    select_script=menu
    for page in range(2,12):                    # sideways it is further on
        if 'MARKERS' in options: break
        select_script+=',@pgdn'
        options=run('options-%d'%page,wide,select_script)
    select_script+=','+tap(options,'MARKERS')
    markers=run('markers',wide,select_script)
    select_script+=','+tap(markers,'MARK 1')
    item=run('marker-item',wide,select_script)
    assert all(x in item for x in ('GO TO IT','RENAME'))
    assert all(x in item for x in ('DELETE','MOVE HERE')),item
    send_page=run('marker-item-send',wide,select_script+',@pgdn') if 'SEND OVER' not in item else item
    assert re.search(r'\|\s*SEND over\s*\|',send_page,re.I),send_page
    select_script+=','+tap(item,'GO TO IT')
    selection=run('select',wide,select_script)
    assert 'RENAME' in selection
    for step in range(5):                       # past the marks, to the line
        if 'MOVE HERE' not in selection: break
        select_script+=','+tap(selection,'NEXT')
        selection=run('next',wide,select_script)
    assert 'MOVE HERE' not in selection and 'SEND' in selection
    delete=mark+','+tap(selected,'DELETE')
    confirm=run('delete-confirm',wide,delete)
    assert 'SURE?' in confirm
    deleted=run('deleted',wide,delete+','+tap(confirm,'SURE?'))
    assert 'FOLLOW' in deleted and 'SURE?' not in deleted
    send=run('send-picker',wide,mark+','+tap(selected,'SEND'))
    assert all(word in send for word in ('NORTH','DM','TRANSMIT disarmed'))
    send_script=mark+','+tap(selected,'SEND')
    refused=run('send-refused',wide,send_script+','+tap(send,'NORTH'))
    assert all(word in refused for word in ('NORTH','DM','TRANSMIT disarmed'))
    channels=run('send-channels',wide,send_script+',@pgdn') if 'CHANNEL' not in send else send
    assert 'CHANNEL' in channels
    draw_script=menu; options=run('options',wide,menu)
    for page in range(2,12):
        if 'DRAW LINE' in options: break
        draw_script+=',@pgdn'
        options=run('options-%d'%page,wide,draw_script)
    draw_script+=','+tap(options,'DRAW LINE')
    draw=run('draw-empty',wide,draw_script)
    draw_script+=','+tap(draw,'ADD')
    draw=run('draw-mode',wide,draw_script)
    assert '1 POINTS' in draw and all(x in draw for x in ('UNDO','FINISH','CANCEL'))
    undone=run('draw-undo',wide,draw_script+','+tap(draw,'UNDO'))
    assert '0 POINTS' in undone
    # A map tap adds a second, distinct point; FINISH selects the line.
    two_script=draw_script+(',90:10' if wide else ',40:15')
    two=run('draw-two',wide,two_script)
    assert '2 POINTS' in two
    finished=run('line-selected',wide,two_script+','+tap(two,'FINISH'))
    assert 'SEND' in finished and 'MOVE HERE' not in finished
    cancelled=run('draw-cancel',wide,draw_script+','+tap(draw,'CANCEL'))
    assert 'FOLLOW' in cancelled and 'UNDO' not in cancelled
    received=run('received-item',wide,received=True)
    assert all(x in received for x in ('SAVE','DELETE','DONE','RECEIVED CAMP'))
    saved=run('received-saved',wide,tap(received,'SAVE'),True)
    assert 'SEND' in saved and 'MOVE HERE' in saved
# No map for this place: what was put, heard and driven there is shown all the same, in every look.
for view in '012':
    bare=run('nomap-'+view,False,extra=['-m','no-such.pmtiles'],LSSIM_MAP_VIEW=view,LSSIM_MAP_AT='40.9,-73.78',LSSIM_MAP_ZOOM='12')
    for word in ('OUTLINES ONLY: no map archive loaded  TILES >','NO TILES HERE','ON CARD','BASE CAMP','WASHOUT','LINE 1','NORTH','UAL442','N55EM'):
        assert word in bare,(view,word,bare)

print('PASS: touch OPTIONS, Markers/NEXT, RENAME, MOVE, FINISH, MARK, DELETE/SURE?, SEND refusal, DRAW/ADD/UNDO/CANCEL, received SAVE in both postures')
