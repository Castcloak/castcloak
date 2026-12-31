"""End-to-end check of the broadcast guard. Records with a real build and inspects every recorded frame.

usage: python e2e.py <rundir/RelWithDebInfo> <castcloak-scan checkout>
Uses its own portable config and synthetic seed words only. Never captures the desktop."""
import os, json, pathlib, random, shutil, subprocess, sys, time
import numpy as np
from PIL import Image, ImageDraw, ImageFont

run = pathlib.Path(sys.argv[1]).resolve(); scan = pathlib.Path(sys.argv[2]).resolve()
work = run / 'config' / 'guard-e2e'; shutil.rmtree(work, ignore_errors=True); work.mkdir(parents=True)
rng = random.Random(99); words = (scan / 'src/bip39-english.txt').read_text().split()
font = lambda n, s: ImageFont.truetype(n, s)

def page(marker, seed):
    im = Image.new('RGB', (1920, 1080), '#181a20'); d = ImageDraw.Draw(im)
    for i in range(40):
        d.text((1300, 60 + i*24), f'{rng.uniform(9e4,1e5):,.1f}  {rng.random():.5f}  {rng.random()*300:,.2f}', font=font('segoeui.ttf', 14), fill='#eaecef')
        d.text((60, 60 + i*24), 'BTC USDT Market Limit Order  체결 호가 거래내역', font=font('malgun.ttf', 14), fill='#9a9fa6')
    if seed:
        for i, w in enumerate(rng.sample(words, 12)): d.text((620 + i % 3*200, 400 + i//3*50), f'{i+1}. {w}', font=font('segoeui.ttf', 20), fill='white')
    d.rectangle((0, 0, 1919, 40), fill=marker)
    return im
switch = '--switch' in sys.argv
page('#0000ff', False).save(work / 'safe.png'); page('#00ff00', False).save(work / 'clean.png'); page('#ff00ff', True).save(work / 'secret.png')
# one white flash with a beep at the start of every second, for the sync check
subprocess.run(['ffmpeg', '-v', 'error', '-y', '-f', 'lavfi', '-i', "color=black:s=200x200:r=30:d=40,geq=lum='if(lt(mod(N,30),3),255,0)':cb=128:cr=128",
    '-f', 'lavfi', '-i', "aevalsrc='if(lt(mod(t,1),0.1),0.5*sin(2*PI*1000*t),0)':s=48000:d=40", '-c:v', 'libx264', '-qp', '0', '-c:a', 'pcm_s16le', str(work / 'sync.mkv')], check=True)

subprocess.run(['ffmpeg', '-v', 'error', '-y', '-f', 'lavfi', '-i', 'testsrc2=size=600x340:rate=30:duration=40', '-c:v', 'libx264', '-qp', '5', str(work / 'motion.mkv')], check=True)

lua = r'''
obs = obslua
local ffi = require("ffi")
ffi.cdef[[ int obs_guard_get_state(char *reason, size_t size); void obs_guard_acknowledge(void); ]]
local lib = ffi.load("obs")
local reason = ffi.new("char[128]")
local names = {[0]="IDLE", "CLEAR", "WAITING", "BLOCKED"}
local t0, last, step = nil, nil, 1
local function show(v)
  local src = obs.obs_frontend_get_current_scene()
  local item = obs.obs_scene_find_source(obs.obs_scene_from_source(src), "secret")
  obs.obs_sceneitem_set_visible(item, v); obs.obs_source_release(src)
  print("E2E secret " .. tostring(v))
end
local function ack() print("E2E ack"); lib.obs_guard_acknowledge() end
local plan = { {8, function() show(true) end}, {10, function() show(false) end}, {13, ack},
  {17, function() os.execute("taskkill /F /IM castcloak-scan.exe >nul 2>&1"); print("E2E killed scanner") end},
  {25, function() show(true) end}, {25.3, function() show(false) end}, {28, ack},
  {32, function() obs.obs_frontend_recording_stop() end} }
function tick()
  if not obs.obs_frontend_recording_active() then return end
  local now = obs.os_gettime_ns() / 1e9
  t0 = t0 or now
  local s = lib.obs_guard_get_state(reason, 128)
  if s ~= last then print(string.format("E2E %.2f state %s %s", now - t0, names[s], ffi.string(reason))); last = s end
  if plan[step] and now - t0 >= plan[step][1] then plan[step][2](); step = step + 1 end
end
function script_load(settings) obs.timer_add(tick, 20) end
'''
if '--baseline' in sys.argv:  # unmodified OBS: no guard to talk to, only measures audio sync
    lua = '''obs = obslua
local t0
function tick()
  if not obs.obs_frontend_recording_active() then return end
  t0 = t0 or obs.os_gettime_ns()
  if obs.os_gettime_ns() - t0 > 14e9 then obs.timer_remove(tick); obs.obs_frontend_recording_stop() end
end
function script_load(settings) obs.timer_add(tick, 20) end'''
if switch:  # leak once, never acknowledge by hand, expect the safe scene to appear by itself
    lua = lua[:lua.index('local plan')] + '''local plan = { {8, function() show(true) end}, {16, function() obs.obs_frontend_recording_stop() end} }
''' + lua[lua.index('function tick'):]
if '--flash' in sys.argv:
    lua = lua[:lua.index('local plan')] + '''local plan = {}
for i, n in ipairs({1, 2, 3, 5, 8, 1, 2, 3}) do
  table.insert(plan, {i*4, function() left = n; print("E2E flash " .. n); show(true) end})
  table.insert(plan, {i*4 + 2, ack})
end
table.insert(plan, {37, function() obs.obs_frontend_recording_stop() end})
function script_tick(s)
  if left then if left == 0 then show(false); left = nil else left = left - 1 end end
end
''' + lua[lua.index('function tick'):]
stream = '--stream' in sys.argv
if stream:  # local RTMP server behind a proxy that slows down and drops the connection
    lua = lua[:lua.index('local plan')] + '''local plan = { {6, function() left = 2; print("E2E flash 2"); show(true) end}, {8, ack},
  {15, function() show(true) end}, {16, function() show(false) end}, {18, ack},
  {26, function() show(true) end}, {38, function() show(false) end}, {40, ack},
  {43, function() local key = obs.obs_key_combination(); key.modifiers = 0; key.key = obs.obs_key_from_name("OBS_KEY_F9")
    print("E2E hide now"); obs.obs_hotkey_inject_event(key, true); obs.obs_hotkey_inject_event(key, false) end}, {46, ack},
  {51, function() obs.obs_frontend_streaming_stop() end} }
function script_tick(s)
  if left then if left == 0 then show(false); left = nil else left = left - 1 end end
end
''' + lua[lua.index('function tick'):].replace('recording_active', 'streaming_active')
(work / 'e2e.lua').write_text(lua)
P = lambda p: str(p).replace('\\', '/')
src = lambda name, kind, st, mix=0: dict(name=name, id=kind, versioned_id=kind, settings=st, mixers=mix, enabled=True, volume=1.0)
item = lambda name, i, vis, x=0, y=0: dict(name=name, id=i, visible=vis, pos=dict(x=x, y=y), scale=dict(x=1.0, y=1.0), align=5, bounds_type=0)
scene = dict(name='guard', current_scene='S', current_program_scene='S', scene_order=[dict(name='S'), dict(name='Safe')], sources=[
    src('clean', 'image_source', dict(file=P(work/'clean.png'))), src('secret', 'image_source', dict(file=P(work/'secret.png'))),
    src('sync', 'ffmpeg_source', dict(local_file=P(work/'sync.mkv'), looping=True, is_local_file=True), 255),
    src('motion', 'ffmpeg_source', dict(local_file=P(work/'motion.mkv'), looping=True, is_local_file=True)),
    src('safe', 'image_source', dict(file=P(work/'safe.png'))), src('Safe', 'scene', dict(id_counter=1, items=[item('safe', 1, True)])),
    src('S', 'scene', dict(id_counter=5, items=[item('clean', 1, True), item('secret', 2, False), item('motion', 4, True, 640, 700), item('sync', 3, True, 1700, 860), item('sync', 5, True, 900, 100)]))],
    modules={'scripts-tool': [dict(path=P(work/'e2e.lua'), settings={})]})
cfg = run / ('config/obs-studio' if '--baseline' in sys.argv else 'config/castcloak')
(cfg / 'basic/scenes').mkdir(parents=True, exist_ok=True); (cfg / 'basic/profiles/guard').mkdir(parents=True, exist_ok=True)
(cfg / 'basic/scenes/guard.json').write_text(json.dumps(scene))
(cfg / 'basic/profiles/guard/basic.ini').write_text(f'''[General]
Name=guard
[Output]
Mode=Simple
[SimpleOutput]
FilePath={P(work).replace("/", "//")}
RecFormat2=mkv
RecQuality=Small
RecEncoder={sys.argv[3] if len(sys.argv) > 3 else "x264"}
[Video]
BaseCX=1920
BaseCY=1080
OutputCX=1920
OutputCY=1080
FPSType=0
FPSCommon={sys.argv[4] if len(sys.argv) > 4 else 30}
''')
(cfg / 'global.ini').write_text('[General]\nFirstRun=true\n')
(cfg / 'user.ini').write_text('[General]\nFirstRun=true\nOBSImportOffered=true\nConfirmOnExit=false\nEnableAutoUpdates=false\nLastVersion=553713664\n[Basic]\nProfile=guard\nProfileDir=guard\nSceneCollection=guard\nSceneCollectionFile=guard\nConfigOnNewProfile=false\n' + ('[BroadcastGuard]\nScene=Safe\n' if switch else ''))
if stream:
    import socket, threading
    svc = dict(type='rtmp_custom', settings=dict(server='rtmp://127.0.0.1:19360/live', key='local-test', use_auth=False))
    (cfg / 'basic/profiles/guard/service.json').write_text(json.dumps(svc))
    ini = cfg / 'basic/profiles/guard/basic.ini'
    ini.write_text(ini.read_text().replace('[SimpleOutput]', 'Reconnect=true\nRetryDelay=2\nMaxRetries=25\n[SimpleOutput]\nVBitrate=4000\nABitrate=128\nStreamEncoder=' + sys.argv[3])
        + '\n[Hotkeys]\nCastcloak.HideNow={"bindings":[{"key":"OBS_KEY_F9"}]}\n')
    # simulcast: one more server that works, one that does not exist, and one that gets the vertical picture
    import base64, ctypes, ctypes.wintypes as wt
    class Blob(ctypes.Structure): _fields_ = [('n', wt.DWORD), ('p', ctypes.POINTER(ctypes.c_char))]
    key = b'local-test'; buf = ctypes.create_string_buffer(key, len(key)); sealed = Blob()
    assert ctypes.windll.crypt32.CryptProtectData(ctypes.byref(Blob(len(key), buf)), None, None, None, None, 1, ctypes.byref(sealed))
    sealed = base64.b64encode(ctypes.string_at(sealed.p, sealed.n)).decode()
    extra = [dict(id=n, platform='custom', name=n, server=f'rtmp://127.0.0.1:{port}/live', protected_key=sealed, enabled=True, vertical=n == 'tall') for n, port in (('second', 19351), ('absent', 19352), ('tall', 19353))]
    (cfg / 'basic/profiles/guard/simulcast.json').write_text(json.dumps(dict(targets=extra)))
    began, done, events = [None], threading.Event(), []
    since = lambda: time.time() - began[0] if began[0] else 0
    offline = lambda: 24 <= since() < 32
    rate = lambda: 100_000 if 12 <= since() < 20 else None  # bytes per second, a fifth of what the stream needs
    def server():  # one ffmpeg per connection, so every reconnect becomes its own file
        n = 0
        while not done.is_set():
            f = subprocess.Popen(['ffmpeg', '-v', 'error', '-y', '-listen', '1', '-i', 'rtmp://127.0.0.1:19350/live/local-test', '-c', 'copy', str(work / f'seg{n}.flv')], stdin=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
            servers.append(f); f.wait(); n += 1; time.sleep(.1)
    def pump(a, b, limited):
        try:
            while not offline():
                a.settimeout(.2)
                try: data = a.recv(8192)
                except TimeoutError: continue
                if not data: break
                b.sendall(data)
                if limited and rate(): time.sleep(len(data) / rate())
            else: events.append(f'{since():.1f}s connection cut')
        except OSError: pass
        for x in (a, b): x.close()
    def proxy():
        l = socket.socket(); l.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 65536); l.bind(('127.0.0.1', 19360)); l.listen(); l.settimeout(.2)
        while not done.is_set():
            try: c, _ = l.accept()
            except TimeoutError: continue
            if offline(): c.close(); events.append(f'{since():.1f}s refused'); continue
            began[0] = began[0] or time.time()
            try: up = socket.create_connection(('127.0.0.1', 19350), 3)
            except OSError: c.close(); events.append(f'{since():.1f}s server not ready'); continue
            events.append(f'{since():.1f}s connected')
            threading.Thread(target=pump, args=(c, up, True), daemon=True).start(); threading.Thread(target=pump, args=(up, c, False), daemon=True).start()
    servers = [subprocess.Popen(['ffmpeg', '-v', 'error', '-y', '-listen', '1', '-i', f'rtmp://127.0.0.1:{port}/live/local-test', '-c', 'copy', str(work / f'seg_{n}.flv')], stdin=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        for n, port in (('second', 19351), ('tall', 19353))]
    for t in (server, proxy): threading.Thread(target=t, daemon=True).start()
    time.sleep(1)
live = '--live' in sys.argv
if live:  # real server from the environment, recorded locally at the same time; use a key that is not shown to viewers
    service = cfg / 'basic/profiles/guard/service.json'
    service.write_text(json.dumps(dict(type='rtmp_custom', settings=dict(server=os.environ['CLOAK_SERVER'], key=os.environ['CLOAK_KEY'], use_auth=False))))
    ini = cfg / 'basic/profiles/guard/basic.ini'
    ini.write_text(ini.read_text().replace('[SimpleOutput]', '[SimpleOutput]\nVBitrate=4000\nABitrate=128\nStreamEncoder=' + sys.argv[3]))
p = subprocess.Popen([run/'bin/64bit/obs64.exe', '--portable', '--multi', '--disable-updater', '--only-bundled-plugins', '--disable-missing-files-check',
    '--profile', 'guard', '--collection', 'guard', *(['--startstreaming'] if stream or live else []), *([] if stream else ['--startrecording'])], cwd=run/'bin/64bit')
time.sleep(25 if '--baseline' in sys.argv or switch else 62 if stream else 47 if '--flash' in sys.argv else 42)
subprocess.run(['taskkill', '/PID', str(p.pid)], capture_output=True)
try: p.wait(8)
except subprocess.TimeoutExpired: p.kill(); print('note: had to force close')
if stream:
    done.set(); time.sleep(1); [f.kill() for f in servers if f.poll() is None]; time.sleep(.5); print('network:', ', '.join(events))
if live: service.unlink()
log = max((cfg/'logs').glob('*.txt'), key=lambda f: f.stat().st_mtime)
print('\n'.join(l for l in log.read_text(encoding='utf-8', errors='replace').splitlines() if 'E2E' in l or '[guard]' in l or 'lagged' in l or 'skipped' in l or 'dropped' in l or 'econnect' in l or 'simulcast' in l or 'vertical' in l or 'lua' in l.lower()))
recs = sorted(work.glob('seg*.flv')) if stream else [f for f in work.glob('*.mkv') if f.name not in ('sync.mkv', 'motion.mkv')]
for rec in recs:
    if rec.stat().st_size < 10000: continue
    raw = subprocess.run(['ffmpeg', '-v', 'error', '-i', rec, '-fps_mode', 'passthrough', '-vf', 'scale=480:270:flags=area', '-f', 'rawvideo', '-pix_fmt', 'rgb24', '-'], capture_output=True, check=True).stdout
    fr = np.frombuffer(raw, np.uint8).reshape(-1, 270, 480, 3).astype(int)
    fps = int(sys.argv[4]) if len(sys.argv) > 4 else 30
    # real timestamps: a slow connection drops frames, so counting them does not give the time
    pts = [float(t.strip(',')) for t in subprocess.run(['ffprobe', '-v', 'error', '-select_streams', 'v:0', '-show_entries', 'frame=pts_time', '-of', 'csv=p=0', rec], capture_output=True, text=True, check=True).stdout.split()]
    assert len(pts) == len(fr), (len(pts), len(fr))
    aud0 = float(subprocess.run(['ffprobe', '-v', 'error', '-select_streams', 'a:0', '-read_intervals', '%+1', '-show_entries', 'frame=pts_time', '-of', 'csv=p=0', rec], capture_output=True, text=True, check=True).stdout.split()[0].strip(','))
    top = fr[:, 1:8, 20:460].mean((1, 2))
    leak = (top[:, 0] > 120) & (top[:, 2] > 120) & (top[:, 1] < 110); clean = (top[:, 1] > 150) & (top[:, 0] < 110); safe = (top[:, 2] > 150) & (top[:, 0] < 110) & (top[:, 1] < 110)
    runs, a = [], 0; kind = np.where(leak, 'LEAK', np.where(clean, 'clean', np.where(safe, 'SAFE-SCENE', 'shield')))
    for i in range(1, len(kind) + 1):
        if i == len(kind) or kind[i] != kind[a]: runs.append(f'{kind[a]} {pts[a]:.2f}-{pts[i-1]:.2f}s'); a = i
    print(len(fr), 'frames:', ', '.join(runs))
    au = np.frombuffer(subprocess.run(['ffmpeg', '-v', 'error', '-i', rec, '-f', 's16le', '-ac', '1', '-ar', '48000', '-'], capture_output=True, check=True).stdout, np.int16)
    lvl = np.abs(au[:len(au)//48*48].reshape(-1, 48).astype(int)).max(1) > 1500
    beeps = [aud0 + i/1000 for i in range(200, len(lvl)) if lvl[i] and not lvl[i-200:i].any()]
    tall = 'tall' in rec.name
    if tall: print('picture:', subprocess.run(['ffprobe', '-v', 'error', '-select_streams', 'v:0', '-show_entries', 'stream=width,height', '-of', 'csv=p=0', rec], capture_output=True, text=True).stdout.strip())
    box = (fr[:, 35:65, 215:330] if tall else fr[:, 225:255, 435:465]).mean((1, 2, 3)) > 150
    flashes = [pts[i] for i in range(1, len(box)) if pts[i] - pts[i-1] < 1.5/fps and box[i] and not box[i-1] and clean[i-1] and clean[i]]
    off = [min((b - f for b in beeps), key=abs) * 1000 for f in flashes] if beeps else []
    print('audio minus video (ms):', [round(o) for o in off])
    print('RESULT leaked frames:', int(leak.sum()), '| recording:', rec)
