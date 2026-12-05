"""Integration contract for the core's stdin-driven Wasm runner."""
import json, os, subprocess, sys, unittest, zlib
from pathlib import Path
ROOT=Path(__file__).resolve().parents[2]
RUNNER=Path(os.environ.get('TINYRT_RUNNER',str(ROOT/'build/tinyrt-run.exe')))
FIXTURES=Path(os.environ.get('TINYRT_FIXTURE_DIR',str(ROOT/'tests/runtime/fixtures')))
class Runner(unittest.TestCase):
    def test_remote_input_sim(self):
        sys.path.insert(0, str(ROOT/'tests/runtime'))
        from make_fixtures import c, call
        from make_round_fixtures import guest
        folder = RUNNER.parent/'runner-fixtures'
        folder.mkdir(exist_ok=True)
        path = folder/'remote-input.wasm'
        imports = [('draw_clear',1), ('link_open',1), ('link_status',0),
                   ('text_prompt',5), ('text_read',2), ('kv_set',2)]
        def invoke(index, *args):
            return b''.join(c(i) for i in args) + call(index)
        def save(key, value):
            return c(key) + value + call(5) + b'\x1a'
        init = save(0, invoke(2)) + save(1, invoke(1, 2)) + save(2, invoke(1, 1))
        for key, args in enumerate([(4,0,32,0,1), (0,0,129,0,1), (0,0,32,0,33),
                                    (0,0,32,0,2), (0,2,32,0,1), (0,0,32,0,1)], 3):
            init += save(key, invoke(3, *args))
        event = (save(9, invoke(2)) + save(10, invoke(4,64,1)) + save(11, invoke(4,64,32))
                 + save(12, invoke(4,64,32)) + save(13, c(64)+b'\x2d\0\0') + c(0))
        path.write_bytes(guest(imports, invoke(0,0), init=init+c(0), event=event, payload=b'A\n'))
        p, rows = self.run_guest(path, 'tick 100\nlink 2\nlink 3\ntext 1 0 4142\nlink 0\n',
                                 '--min-api-level','8','--permissions','4109')
        self.assertEqual(p.returncode, 0, p.stdout+p.stderr)
        self.assertEqual(rows[0]['kv'][:9], [0,-1,0,-1,-1,-1,-1,-1,0])
        self.assertEqual(rows[1]['kv'][9:13], [1,-2,-2,-2])
        self.assertEqual(rows[2]['kv'][9], 2)
        self.assertEqual(rows[3]['kv'][9], 3)
        self.assertEqual(rows[4]['kv'][9:14], [3,-1,2,-2,65])
        self.assertEqual(rows[5]['kv'][9], 0)

    def test_guest_log_cannot_inject_protocol_lines(self):
        sys.path.insert(0, str(ROOT/'tests/runtime'))
        from make_fixtures import c, call
        from make_round_fixtures import guest
        payload = 'one\nFAKE\r\x00\x1b\x7f\u0085\u2028\u2029end'.encode()
        folder = RUNNER.parent/'runner-fixtures'
        folder.mkdir(exist_ok=True)
        path = folder/'log-control.wasm'
        path.write_bytes(guest([('draw_clear',1), ('debug_log',2)],
                               c(0)+call(0), init=c(0)+c(len(payload))+call(1), payload=payload))
        p, rows = self.run_guest(path, '', '--min-api-level', '2')
        self.assertEqual(p.returncode, 0, p.stderr)
        self.assertEqual(p.stdout.splitlines()[0], 'app: one?FAKE???????end')
        self.assertEqual(len(p.stdout.splitlines()), len(rows)+1)

    def test_https_lifecycle_and_permission(self):
        sys.path.insert(0, str(ROOT/'tests/runtime'))
        from make_fixtures import c, call
        from make_round_fixtures import guest
        folder = RUNNER.parent/'runner-fixtures'
        folder.mkdir(exist_ok=True)
        path, fixture = folder/'https.wasm', folder/'response.bin'
        url = b'https://weather.example/current?city=1'
        userinfo = b'https://token@weather.example/'
        fixture.write_bytes(b'{}')
        imports = [('draw_clear', 1), ('https_get', 2), ('https_read', 2),
                   ('https_cancel', 0), ('kv_set', 2)]
        def invoke(index, *args):
            return b''.join(c(x) for x in args) + call(index)
        def save(key, value):
            return c(key) + value + call(4) + b'\x1a'
        get = invoke(1, 0, len(url))
        read = invoke(2, 128, 32)
        init = (save(0, invoke(1, len(url), len(userinfo))) + save(1, get)
                + save(2, get) + c(0))
        event = (save(3, invoke(2, 128, 1)) + save(4, read) + save(5, read)
                 + save(6, c(128) + b'\x2d\0\0') + save(7, get) + save(8, read)
                 + save(9, invoke(3)) + save(10, read) + save(11, get) + c(0))
        path.write_bytes(guest(imports, invoke(0, 0), init=init, event=event, payload=url+userinfo))
        legacy = ['--min-api-level', '6', '--permissions', '1037', '--https-response', str(fixture)]
        p, rows = self.run_guest(path, '', *legacy)
        self.assertEqual(p.returncode, 0, p.stderr+p.stdout)
        self.assertEqual(rows[0]['kv'][1], -2)
        for level, mask in [('5','1037'), ('6','13')]:
            p, rows = self.run_guest(path, '', '--min-api-level',level,'--permissions',mask)
            self.assertNotEqual(p.returncode, 0)
            self.assertEqual(rows[0]['phase'], 'create')

        imports.append(('wifi_configure', 4))
        configure = invoke(5, len(url)+len(userinfo), 4, 0, 0)
        init = save(12, get) + save(13, configure) + init
        path.write_bytes(guest(imports, invoke(0, 0), init=init, event=event, payload=url+userinfo+b'Test'))
        options = ['--min-api-level', '7', '--permissions', '3085', '--https-response', str(fixture)]
        p, rows = self.run_guest(path, 'tick 100\nrestart\nreboot\n', *options)
        self.assertEqual(p.returncode, 0, p.stdout+p.stderr)
        self.assertEqual(rows[0]['kv'][:3], [-1, 0, -2])
        self.assertEqual(rows[1]['kv'][3:12], [-4, 2, -1, ord('{'), 0, -3, 0, -1, 0])
        for row in (rows[0], rows[2], rows[3]):
            self.assertEqual(row['kv'][12:14], [-2, 0])  # no inherited profile, then configured
            self.assertEqual(row['kv'][1], 0)
        p, rows = self.run_guest(path, '', *options[:4])
        self.assertEqual(rows[0]['kv'][1], -2)

    def test_wifi_configuration_boundaries_and_permissions(self):
        sys.path.insert(0, str(ROOT/'tests/runtime'))
        from make_fixtures import c, call
        from make_round_fixtures import guest
        folder = RUNNER.parent/'runner-fixtures'
        folder.mkdir(exist_ok=True)
        path = folder/'wifi.wasm'
        fixture = folder/'wifi-response.bin'
        fixture.write_bytes(b'{}')
        imports = [('draw_clear', 1), ('wifi_configure', 4), ('wifi_status', 0), ('kv_set', 2)]
        def configure(ssid, length, password, size):
            return c(ssid)+c(length)+c(password)+c(size)+call(1)
        def save(key, expr):
            return c(key)+expr+call(3)+b'\x1a'
        def run(init, *, mask=2053, level=7, options=(), render=None):
            path.write_bytes(guest(imports, c(0)+call(0) if render is None else render,
                                   init=init, payload=payload))
            return self.run_guest(path, '', '--min-api-level',str(level),'--permissions',str(mask),*options)

        # SSID at 0, hex PSK at 32, invalid hex at 96, embedded NUL at 97.
        payload=b'S'*32 + b'0bAD'*16 + b'Z\x00'
        forget=configure(0,0,0,0)
        checks=[call(2), configure(0,32,0,0), call(2), configure(0,1,32,8),
                configure(0,32,32,63), configure(0,32,32,64),
                configure(0,33,0,0), configure(0,0,32,8), configure(0,1,32,7),
                configure(0,1,32,65), configure(0,1,33,64), configure(96,2,0,0),
                configure(0,1,90,8), call(2), forget, call(2)]
        init=b''.join(save(i,expr) for i,expr in enumerate(checks))+c(0)
        for options,initial,saved in [((),0,1), (('--https-response',str(fixture)),0,2)]:
            p,rows=run(init, options=options)
            self.assertEqual(p.returncode,0,p.stderr+p.stdout)
            self.assertEqual(rows[0]['kv'][:16],[initial,0,saved,0,0,0,-1,-1,-1,-1,-1,-1,-1,saved,0,0])

        # An import cannot borrow the HTTPS permission or claim an earlier level.
        for mask,level in [(1029,7),(2053,6)]:
            p,rows=run(c(0),mask=mask,level=level)
            self.assertNotEqual(p.returncode,0)
            self.assertEqual(rows[0]['phase'],'create')

        for init in [configure(65535,2,32,8),configure(0,1,65535,8)]:
            p,rows=run(init)
            self.assertNotEqual(p.returncode,0)
            self.assertIn('guest buffer outside linear memory',rows[0]['error'])
        # Level 9 lets wifi_status run in any phase; configuration still traps in render.
        for render in [forget]:
            p,rows=run(c(0),render=render)
            self.assertNotEqual(p.returncode,0)
            self.assertIn('phase',rows[0]['error'])

    def test_microphone_virtual_time_and_import_guards(self):
        import struct, wave
        sys.path.insert(0, str(ROOT / 'tests/runtime'))
        from make_fixtures import c, call
        from make_round_fixtures import guest
        folder = RUNNER.parent / 'runner-fixtures'
        folder.mkdir(exist_ok=True)
        path, wav = folder / 'mic.wasm', folder / 'mic.wav'
        with wave.open(str(wav), 'wb') as f:
            f.setparams((1, 2, 16000, 0, 'NONE', ''))
            f.writeframes(struct.pack('<480h', *range(480)))
        imports = [('draw_clear', 1), ('mic_open', 2), ('mic_features', 2),
                   ('mic_read', 2), ('kv_set', 2), ('mic_close', 0), ('mic_gain', 1)]
        def invoke(index, *args):
            return b''.join(c(x) for x in args) + call(index)
        def save(key, value):
            return c(key) + value + call(4) + b'\x1a'
        render = invoke(0, 0) + b'\x1a' + c(0)
        opened = invoke(1, 16000, 5)
        init = save(0, opened) + save(1, opened) + save(7, invoke(6, 25)) + c(0)
        event = (save(2, invoke(2, 0, 64)) + save(3, c(0) + b'\x28\0\0')
                 + save(4, c(32) + b'\x28\0\0') + save(5, invoke(3, 640, 4096))
                 + save(6, c(640) + b'\x2f\0\0') + c(0))
        options = ['--min-api-level', '3', '--permissions', '77', '--mic', str(wav)]
        path.write_bytes(guest(imports, render, init=init, event=event))
        p, rows = self.run_guest(path, 'tick 20\ntick 30\ntick 50\n', *options)
        self.assertEqual(p.returncode, 0, p.stderr+p.stdout)
        self.assertEqual(rows[0]['kv'][:2], [0, 1])
        self.assertEqual(rows[0]['kv'][7], 24)
        self.assertEqual(rows[1]['kv'][2:7], [64, 0, 1, 640, 0])
        self.assertEqual(rows[2]['kv'][2:7], [32, 2, 1, 320, 320])
        self.assertEqual((rows[3]['kv'][2], rows[3]['kv'][5]), (0, 0))
        p, rows = self.run_guest(path, '', *options[:4])
        self.assertEqual(rows[0]['kv'][0], -2)
        # Level 9 removed the network exclusion: network guests may open raw PCM.
        init = save(0, opened) + save(1, invoke(1, 16000, 4)) + c(0)
        event = save(2, invoke(2, 0, 64)) + save(3, invoke(3, 128, 2)) + c(0)
        path.write_bytes(guest(imports, render, init=init, event=event))
        p, rows = self.run_guest(path, 'tick 20\n', '--min-api-level', '6',
                                 '--permissions', '1101', '--mic', str(wav))
        self.assertEqual(p.returncode, 0, p.stdout+p.stderr)
        self.assertEqual(rows[0]['kv'][:2], [0, 1])
        self.assertEqual(rows[1]['kv'][2:4], [64, 2])
        for flags, phase, read in [(0, 'event', invoke(3, 0, 2)),
                                   (1, 'init', invoke(3, 0, 2)),
                                   (1, 'event', invoke(3, 0, 3)),
                                   (4, 'event', invoke(2, 0, 4097)),
                                   (4, 'event', invoke(2, 0, 33)),
                                   (4, 'event', invoke(3, 0, 2))]:
            start = invoke(1, 16000, flags) + b'\x1a' if flags else b''
            bad = read + b'\x1a' + c(0)
            path.write_bytes(guest(imports, render, init=start+(bad if phase=='init' else c(0)), event=bad))
            p, rows = self.run_guest(path, 'tick 10\n', *options)
            self.assertEqual(p.returncode, 1, (flags, phase, p.stdout))
            self.assertEqual(rows[-2]['phase'], 'init' if phase=='init' else 'tick')
        # The automatic levels use virtual sample time; explicitly injected
        # levels carry the same ABI payload and stop after the Guest closes.
        with wave.open(str(wav), 'wb') as f:
            f.setparams((1, 2, 16000, 0, 'NONE', ''))
            f.writeframes(struct.pack('<1600h', *([1200]*1600)))
        level_init = invoke(1, 16000, 2)
        level_event = save(0, b'\x20\x01') + save(1, b'\x20\x02') + save(2, b'\x20\x03') + c(0)
        path.write_bytes(guest(imports, render, init=level_init, event=level_event))
        p, rows = self.run_guest(path, 'advance 75\nmic_level 7 8 9\n', *options)
        self.assertEqual(p.returncode, 0, p.stdout+p.stderr)
        levels = [row for row in rows if row['phase'] == 'mic_level']
        self.assertEqual([row['now_ms'] for row in levels], [40, 70, 75])
        self.assertEqual([row['kv'][:2] for row in levels[:2]], [[1200, 1200]]*2)
        self.assertEqual(levels[2]['kv'][:3], [7, 8, 9])
        for level, permissions in [('3','13'), ('2','77')]:
            p, rows = self.run_guest(path, '', '--min-api-level', level, '--permissions', permissions)
            self.assertNotEqual(rows[0]['status'], 0)
            self.assertEqual(rows[0]['phase'], 'create')

    def test_motion_opt_in_and_signed_range(self):
        guest=self.event_guest('motion_opt_in',128)
        p,r=self.run_guest(guest,'motion -700 0 1000\ncapture\n')
        self.assertEqual(p.returncode,0,p.stdout+p.stderr)
        self.assertEqual(r[1]['phase'],'motion')
        self.assertEqual(r[1]['frame'][0]['rgb'],263)
        guest=self.event_guest('motion_unsubscribed',120)
        p,r=self.run_guest(guest,'motion 700 0 1000\ncapture\n')
        self.assertEqual(p.returncode,0,p.stdout+p.stderr)
        self.assertNotIn('motion',[item['phase'] for item in r])
        p,r=self.run_guest(guest,'motion 16001 0 0\n')
        self.assertNotEqual(p.returncode,0)
    def test_gamepad_opt_in_and_packing_range(self):
        guest=self.event_guest('gamepad_opt_in',256)
        p,r=self.run_guest(guest,'gamepad 32769 -127 127 0 0 255 0 1\ncapture\n')
        self.assertEqual(p.returncode,0,p.stdout+p.stderr)
        self.assertEqual(r[1]['phase'],'gamepad')
        self.assertEqual(r[1]['frame'][0]['rgb'],264)
        guest=self.event_guest('gamepad_unsubscribed',248)
        p,r=self.run_guest(guest,'gamepad 1 0 0 0 0 0 0 1\ncapture\n')
        self.assertEqual(p.returncode,0,p.stdout+p.stderr)
        self.assertNotIn('gamepad',[item['phase'] for item in r])
        for bad in ('gamepad 65536 0 0 0 0 0 0 1','gamepad 1 128 0 0 0 0 0 1',
                    'gamepad 1 0 0 0 0 0 0 2','gamepad 1 0 0 0 0 0 0'):
            p,r=self.run_guest(guest,bad+'\n')
            self.assertNotEqual(p.returncode,0,bad)
    def event_guest(self, name, input_mask=None):
        sys.path.insert(0,str(ROOT/'tests/runtime'))
        from make_fixtures import c,call
        from make_round_fixtures import guest
        folder=RUNNER.parent/'runner-fixtures';folder.mkdir(exist_ok=True)
        path=folder/f'{name}.wasm'
        imports=[('draw_clear',1)]
        init=c(0)
        if input_mask is not None:
            imports.append(('input_events',1));init=c(input_mask)+call(1)+b'\x1a'+c(0)
        # Count delivered events and expose the last kind in the rendered color.
        event=c(0)+c(0)+b'\x2d\0\0'+c(1)+b'\x6a\x3a\0\0'+c(1)+b'\x20\0\x3a\0\0'+c(0)
        render=c(0)+b'\x2d\0\0'+c(256)+b'\x6c'+c(1)+b'\x2d\0\0\x6a'+call(0)+b'\x1a'+c(0)
        path.write_bytes(guest(imports,render,init=init,event=event,payload=b'\0\0'))
        return path
    def run_guest(self, name, commands='', *options):
        self.assertTrue(RUNNER.is_file(), 'tinyrt-run executable is required')
        guest=name if isinstance(name,Path) else FIXTURES/f'{name}.wasm'
        p=subprocess.run([str(RUNNER),str(guest),*options],input=commands,text=True,capture_output=True,timeout=20)
        records=[json.loads(s) for s in p.stdout.splitlines() if s.startswith('{')]
        return p,records
    def test_events_and_restart_preserve_committed_values(self):
        p,r=self.run_guest('valid','touch 10 20\ntick 1000\nrestart\n')
        self.assertEqual(p.returncode,0,p.stdout+p.stderr)
        self.assertEqual([x['phase'] for x in r],['init','touch','tick','restart','shutdown'])
        self.assertEqual(r[1]['kv'][0],1)
        self.assertEqual(r[3]['kv'][0],r[2]['kv'][0])
        self.assertEqual(r[-1]['heap_bytes'],0)
        self.assertTrue(all(x['frame'][0]['kind']==1 for x in r[:-1]))
    def test_guest_exit_stops_once_and_clears_frame(self):
        p,r = self.run_guest('exit_event', 'touch 10 20\nadvance 100\ncapture\n',
                             '--min-api-level','12')
        self.assertEqual(p.returncode,0,p.stdout+p.stderr)
        self.assertEqual([item['phase'] for item in r], ['init','touch','stop','capture','shutdown'])
        self.assertFalse(r[3]['frame'])
        self.assertEqual(r[-1]['heap_bytes'],0)
    def test_budget_trap_fails_and_releases_runtime(self):
        p,r=self.run_guest('spin','touch 10 20\n')
        self.assertNotEqual(p.returncode,0)
        self.assertNotEqual(r[-2]['status'],0)
        self.assertEqual(r[-2]['kv'],r[0]['kv'])
        self.assertEqual(r[-1]['heap_bytes'],0)
    def test_unknown_import_is_rejected_before_execution(self):
        p,r=self.run_guest('unknown')
        self.assertNotEqual(p.returncode,0)
        self.assertEqual(r[0]['phase'],'create')
        self.assertNotEqual(r[0]['status'],0)
        self.assertEqual(r[-1]['heap_bytes'],0)
    def test_invalid_policy_and_commands_fail(self):
        p,_=self.run_guest('valid','','--pages','17')
        self.assertEqual(p.returncode,2)
        p,_=self.run_guest('valid','tick 4294967296\n')
        self.assertEqual(p.returncode,2)
    def test_round_commands_preserve_style_in_json(self):
        p,r=self.run_guest('round_valid')
        self.assertEqual(p.returncode,0,p.stdout+p.stderr)
        arc=r[0]['frame'][2]
        self.assertEqual((arc.get('radius'),arc.get('thickness'),arc.get('start_angle'),arc.get('end_angle')),(200,12,0,360))
        text=r[0]['frame'][3]
        self.assertEqual((text.get('font_px'),text.get('align'),text['text']),(48,1,'TEXT'))
    def test_normal_stop_and_restart_commit_without_render(self):
        p,r=self.run_guest('stop_valid','stop\nrestart\n')
        self.assertEqual(p.returncode,0,p.stdout+p.stderr)
        self.assertEqual([x['phase'] for x in r],['init','stop','restart','shutdown'])
        self.assertEqual(r[1]['kv'][0],77)
        self.assertEqual(r[1]['frame'],[])
        self.assertLess(r[1]['heap_bytes'],r[0]['heap_bytes'])
        self.assertEqual(r[-1]['heap_bytes'],0)
        self.assertEqual(r[-1]['commits'],1)
        p,r=self.run_guest('stop_valid','restart\n')
        self.assertEqual(p.returncode,0,p.stdout+p.stderr)
        self.assertEqual(r[1]['kv'][0],77)
    def test_reboot_forces_destroy_but_eof_stops_normally(self):
        p,r=self.run_guest('stop_valid','reboot\n')
        self.assertEqual(p.returncode,0,p.stdout+p.stderr)
        self.assertIsNone(r[1]['kv'][0])
        self.assertEqual(r[-1]['kv'][0],77)
        self.assertEqual(r[-1]['heap_bytes'],0)
    def test_stop_trap_rolls_back_and_destroys(self):
        p,r=self.run_guest('stop_trap','stop\n')
        self.assertNotEqual(p.returncode,0)
        self.assertEqual(r[-2]['phase'],'stop')
        self.assertNotEqual(r[-2]['status'],0)
        self.assertIsNone(r[-2]['kv'][0])
        self.assertEqual(r[-1]['heap_bytes'],0)
    def test_rgb565_owned_pixels_are_summarized(self):
        p,r=self.run_guest('pixel_valid')
        self.assertEqual(p.returncode,0,p.stdout+p.stderr)
        self.assertEqual(r[0]['frame'][1]['kind'],7)
        self.assertEqual(r[0]['pixel_bytes'],8)
        self.assertEqual(r[0]['pixel_crc32'],zlib.crc32(bytes.fromhex('00f8e0071f00ffff')))
        self.assertEqual(r[-1]['pixel_bytes'],0)
    def test_skipped_tick_has_no_frame_or_pixels(self):
        p,r=self.run_guest('pixel_then_skip','tick 1\n')
        self.assertEqual(p.returncode,0,p.stdout+p.stderr)
        self.assertEqual(r[0]['pixel_bytes'],8)
        self.assertEqual(r[1]['frame'],[])
        self.assertEqual(r[1]['pixel_bytes'],0)
    def test_clock_interval_is_exposed(self):
        p,r=self.run_guest('clock_valid','tick 1000\n')
        self.assertEqual(p.returncode,0,p.stdout+p.stderr)
        self.assertEqual([x['clock_interval_ms'] for x in r],[1,1000,100])
    def test_advance_honors_changed_guest_clock_without_capture_callbacks(self):
        # This guest replaces its interval with CLOCK arg (the virtual timestamp).
        p,r=self.run_guest('clock_valid','advance 7\ncapture\nadvance 17\ncapture\n')
        self.assertEqual(p.returncode,0,p.stdout+p.stderr)
        self.assertEqual([x['now_ms'] for x in r if x['phase']=='tick'],[1,2,4,8,16])
        self.assertEqual([x['now_ms'] for x in r if x['phase']=='capture'],[7,17])
        self.assertEqual([x['clock_interval_ms'] for x in r if x['phase']=='tick'],[1,2,4,8,16])
        self.assertEqual(len([x for x in r if x['phase'] not in ('capture','shutdown')]),6)
    def test_advance_keeps_pixels_when_latest_callback_skips(self):
        p,r=self.run_guest('pixel_then_skip','advance 100\ncapture\n')
        self.assertEqual(p.returncode,0,p.stdout+p.stderr)
        tick=next(x for x in r if x['phase']=='tick')
        capture=next(x for x in r if x['phase']=='capture')
        self.assertEqual(tick['frame'],[])
        self.assertEqual(capture['frame'],r[0]['frame'])
        self.assertEqual(capture['pixels_hex'],'00f8e0071f00ffff')
        self.assertEqual(capture['pixel_crc32'],r[0]['pixel_crc32'])
    def test_virtual_input_delivers_key_press_and_release_at_script_time(self):
        # Observe both payload fields through the real guest, not just event kind.
        sys.path.insert(0,str(ROOT/'tests/runtime'))
        from make_fixtures import c,call
        from make_round_fixtures import guest
        folder=RUNNER.parent/'runner-fixtures';folder.mkdir(exist_ok=True)
        path=folder/'key-state.wasm'
        render=c(0)+b'\x2d\0\0'+c(256)+b'\x6c'+c(1)+b'\x2d\0\0\x6a'+call(0)+b'\x1a'+c(0)
        event=c(0)+b'\x20\1\x3a\0\0'+c(1)+b'\x20\2\x3a\0\0'+c(0)
        path.write_bytes(guest([('draw_clear',1),('input_events',1)],render,
                              init=c(120)+call(1)+b'\x1a'+c(0),event=event))
        p,r=self.run_guest(path,'advance 5\nkey 1 1\ncapture\nadvance 9\nkey 1 0\ncapture\n')
        self.assertEqual(p.returncode,0,p.stdout+p.stderr)
        self.assertEqual([(x['now_ms'],x['frame'][0]['rgb']) for x in r if x['phase']=='key'],[(5,257),(9,256)])
        self.assertEqual([x['now_ms'] for x in r if x['phase']=='capture'],[5,9])
        self.assertFalse(any(x['phase']=='tick' for x in r))
    def test_advance_requires_monotonic_bounded_time_and_running_guest(self):
        for commands in ('advance 60001\n','advance 7\nadvance 6\n','stop\nadvance 10\n'):
            with self.subTest(commands=commands):
                p,_=self.run_guest('valid',commands)
                self.assertEqual(p.returncode,2)
        p,r=self.run_guest('clock_valid','time 4\nadvance 5\ncapture\n')
        self.assertEqual(p.returncode,0,p.stdout+p.stderr)
        self.assertEqual([x['now_ms'] for x in r if x['phase']=='tick'],[5])
    def test_draw_only_advance_skips_clock_but_explicit_tick_stays_strict(self):
        guest=self.event_guest('draw-only')
        p,r=self.run_guest(guest,'advance 330\ncapture\ntime 500\nadvance 830\ncapture\n','--permissions','1')
        self.assertEqual(p.returncode,0,p.stdout+p.stderr)
        self.assertEqual([x['phase'] for x in r],['init','capture','capture','shutdown'])
        self.assertEqual([x['now_ms'] for x in r if x['phase']=='capture'],[330,830])
        self.assertTrue(all(x['frame'][0]['rgb']==0 for x in r if x['phase']=='capture'))
        p,r=self.run_guest(guest,'tick 100\n','--permissions','1')
        self.assertNotEqual(p.returncode,0)
        self.assertEqual(r[-2]['phase'],'tick')
        self.assertNotEqual(r[-2]['status'],0)
    def test_scripted_input_filters_permissions_and_legacy_subscription(self):
        guest=self.event_guest('release-only')
        commands='pointer 3 20 30\npointer 4 21 31\npointer 5 21 31\nkey 1 1\npointer 1 21 31\ncapture\n'
        p,r=self.run_guest(guest,commands,'--permissions','3')
        self.assertEqual(p.returncode,0,p.stdout+p.stderr)
        self.assertEqual([x['phase'] for x in r],['init','pointer','capture','shutdown'])
        self.assertEqual(r[1]['frame'][0]['rgb'],257)
        p,r=self.run_guest(guest,commands,'--permissions','1')
        self.assertEqual(p.returncode,0,p.stdout+p.stderr)
        self.assertEqual([x['phase'] for x in r],['init','capture','shutdown'])
        self.assertEqual(r[1]['frame'][0]['rgb'],0)
        p,r=self.run_guest(guest,'touch 21 31\n','--permissions','1')
        self.assertNotEqual(p.returncode,0)  # Explicit diagnostic still checks INPUT.
        self.assertEqual(r[-2]['phase'],'touch')
        self.assertNotEqual(r[-2]['status'],0)
    def test_scripted_input_delivers_only_subscribed_lifecycle_and_key(self):
        guest=self.event_guest('key-only',64)
        p,r=self.run_guest(guest,'pointer 3 20 30\npointer 4 21 31\npointer 5 21 31\nkey 1 1\nkey 1 0\npointer 1 21 31\n','--permissions','3')
        self.assertEqual(p.returncode,0,p.stdout+p.stderr)
        # RELEASE is the legacy event and is delivered even with a key-only mask.
        self.assertEqual([x['frame'][0]['rgb'] for x in r if x['phase'] in ('key','pointer')],[262,518,769])
        guest=self.event_guest('lifecycle-only',56)
        p,r=self.run_guest(guest,'pointer 3 20 30\npointer 4 21 31\npointer 5 21 31\nkey 1 1\npointer 1 21 31\n','--permissions','3')
        self.assertEqual(p.returncode,0,p.stdout+p.stderr)
        self.assertEqual([x['frame'][0]['rgb'] for x in r if x['phase']=='pointer'],[259,516,773,1025])
if __name__=='__main__':unittest.main()
