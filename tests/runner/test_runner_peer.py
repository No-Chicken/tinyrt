"""Level 13 PEER through the desktop runner: stages, limits and two-process exchange."""
import json, os, random, subprocess, sys, time, unittest
from pathlib import Path
ROOT=Path(__file__).resolve().parents[2]
RUNNER=Path(os.environ.get('TINYRT_RUNNER',str(ROOT/'build/tinyrt-run.exe')))
sys.path.insert(0,str(ROOT/'tests/runtime'))
from make_fixtures import c, call  # noqa: E402
from make_round_fixtures import guest  # noqa: E402

IMPORTS=[('draw_clear',1),('kv_set',2),('peer_open',2),('peer_send',3),('peer_recv',4),
         ('peer_pair',2),('peer_close',0),('wifi_configure',4)]
CLEAR,KV,OPEN,SEND,RECV,PAIR,CLOSE,WIFI=range(len(IMPORTS))
PERMISSIONS=str(1|2|4|8|2048|8192)
PAYLOAD=b'pingssid'
LOAD=b'\x28\x02\x00'
STORE=b'\x36\x02\x00'


def invoke(index,*args):
    return b''.join(c(x) for x in args)+call(index)


def save(key,value):
    return c(key)+value+call(KV)+b'\x1a'


def local(n):
    return b'\x20'+bytes([n])


def write(folder,name,module):
    folder.mkdir(exist_ok=True)
    path=folder/f'{name}.wasm'
    path.write_bytes(module)
    return path


def exchange_guest():
    """touch 0 broadcasts, touch 1 unicasts to peer 1, touch 2 y pairs peer 1 with
    code y; every tick reads one packet."""
    def when(x,body):
        return local(1)+c(x)+b'\x46\x04\x40'+body+b'\x0b'
    touch=(when(0,save(6,invoke(SEND,0,0,4)))+when(1,save(4,invoke(SEND,1,0,4)))
           +when(2,save(5,c(1)+local(2)+call(PAIR))))
    tick=(c(100)+c(0)+STORE+save(0,invoke(RECV,100,104,200,64))
          +save(1,c(100)+LOAD)+save(2,c(104)+LOAD)+save(3,c(200)+LOAD))
    event=local(0)+c(1)+b'\x46\x04\x40'+touch+b'\x05'+tick+b'\x0b'+c(0)
    return guest(IMPORTS,invoke(CLEAR,0),init=save(7,invoke(OPEN,0,0))+c(0),event=event,payload=PAYLOAD)


class Process:
    """One interactive runner; each command answers with JSON rows."""
    def __init__(self,wasm,port,app='duel'):
        self.p=subprocess.Popen([str(RUNNER),str(wasm),'--min-api-level','13','--permissions',PERMISSIONS,
                                 '--peer-port',str(port),'--peer-app',app],
                                stdin=subprocess.PIPE,stdout=subprocess.PIPE,stderr=subprocess.PIPE,text=True)
        self.first=self.row()

    def row(self):
        while True:
            line=self.p.stdout.readline()
            if not line: raise AssertionError('runner ended: '+self.p.stderr.read())
            if line.startswith('{'): return json.loads(line)

    def send(self,command):
        self.p.stdin.write(command+'\n')
        self.p.stdin.flush()
        return self.row()

    def close(self):
        if self.p.poll() is None:
            self.p.stdin.close()
            self.p.wait(timeout=20)
        self.p.stdout.close();self.p.stderr.close()
        return self.p.returncode


class PeerRunner(unittest.TestCase):
    folder=RUNNER.parent/'runner-fixtures'

    def run_guest(self,path,commands='',*options):
        self.assertTrue(RUNNER.is_file(),'tinyrt-run executable is required')
        p=subprocess.run([str(RUNNER),str(path),*options],input=commands,text=True,capture_output=True,timeout=20)
        return p,[json.loads(s) for s in p.stdout.splitlines() if s.startswith('{')]

    def port(self):
        return random.randint(20000,60000)

    def test_stages_limits_and_cleanup(self):
        init=(save(0,invoke(SEND,0,0,4))+save(1,invoke(OPEN,2,0))+save(2,invoke(OPEN,0,1))
              +save(3,invoke(OPEN,6,0))+save(4,invoke(OPEN,6,0))+save(5,invoke(OPEN,1,0))
              +save(6,invoke(SEND,0,0,1401))+save(7,invoke(SEND,5,0,4))
              +save(8,invoke(RECV,100,104,200,64))+save(9,invoke(PAIR,0,1))
              +save(10,invoke(PAIR,3,1000000))+save(11,invoke(PAIR,3,1))
              +save(12,invoke(WIFI,4,4,0,0)))
        burst=b''.join(invoke(SEND,0,0,0)+b'\x1a' for _ in range(19))
        init+=save(13,invoke(SEND,0,0,0))+burst+save(14,invoke(SEND,0,0,0))+c(0)
        event=save(15,invoke(OPEN,6,0))+save(16,invoke(SEND,0,0,4))+c(0)
        render=save(17,invoke(OPEN,6,0))+invoke(CLEAR,0)
        stop=save(18,invoke(CLOSE))+save(19,invoke(SEND,0,0,4))+c(0)
        path=write(self.folder,'peer-stages',guest(IMPORTS,render,stop,init=init,event=event,payload=PAYLOAD))
        p,rows=self.run_guest(path,'tick 100\ntick 200\nstop\n','--min-api-level','13','--permissions',PERMISSIONS,
                              '--peer-port',str(self.port()),'--peer-app','stages')
        self.assertEqual(p.returncode,0,p.stdout+p.stderr)
        kv=rows[-1]['kv']
        self.assertEqual(kv[:13],[-1,-1,-1,0,0,-1,-1,-2,-3,-1,-1,-2,-2])
        # Twenty packets fit the burst; the twenty-first waits for refill.
        self.assertEqual(kv[13:15],[0,1])
        # Open is init/event only, sends refill at 200/s of virtual time.
        self.assertEqual(rows[1]['kv'][15:18],[0,0,-1])
        self.assertEqual(kv[18:20],[0,-1])
        self.assertEqual(rows[-1]['heap_bytes'],0)

    def test_permission_and_level_gate_loading(self):
        path=write(self.folder,'peer-open',guest([('draw_clear',1),('peer_open',2)],invoke(0,0),
                                                 init=invoke(1,0,0)))
        for level,mask in (('13','13'),('12','8205'),('12','13')):
            p,rows=self.run_guest(path,'','--min-api-level',level,'--permissions',mask)
            self.assertNotEqual(p.returncode,0,(level,mask))
            self.assertEqual(rows[0]['phase'],'create')
        p,rows=self.run_guest(path,'','--min-api-level','13','--permissions','8205','--peer-off','1')
        self.assertNotEqual(p.returncode,0)  # init returns -2 as its failure code.
        p,rows=self.run_guest(path,'','--min-api-level','13','--permissions','8205')
        self.assertEqual(p.returncode,0,p.stdout+p.stderr)

    def test_two_runners_exchange_and_isolate_apps(self):
        path=write(self.folder,'peer-exchange',exchange_guest())
        port=self.port()
        a,b,other=Process(path,port),Process(path,port),Process(path,port,'other')
        ping=int.from_bytes(b'ping','little',signed=True)
        def heard(x,expected):
            time.sleep(0.2)
            return self.assertEqual(x.send('tick 10')['kv'][0:2],expected)
        try:
            self.assertEqual([x.first['kv'][7] for x in (a,b,other)],[0,0,0])
            self.assertEqual(a.send('touch 0 0')['kv'][6],0)
            time.sleep(0.2)
            # B hears A's broadcast as session peer 1, never A's address.
            self.assertEqual(b.send('tick 10')['kv'][0:4],[4,1,-40,ping])
            self.assertEqual(b.send('touch 1 0')['kv'][4],0)
            heard(a,[4,1])
            heard(a,[-3,0])
            # Another app_id on the same port is invisible in both directions.
            heard(other,[-3,0])
            self.assertEqual(other.send('touch 0 0')['kv'][6],0)
            heard(a,[-3,0])
            heard(b,[-3,0])
            # Matching codes keep unicast flowing; after B changes its code the
            # unicast is dropped while broadcasts still arrive in the clear.
            self.assertEqual(a.send('touch 2 123')['kv'][5],0)
            self.assertEqual(b.send('touch 2 123')['kv'][5],0)
            a.send('touch 1 0')
            heard(b,[4,1])
            self.assertEqual(b.send('touch 2 124')['kv'][5],0)
            self.assertEqual(a.send('touch 1 0')['kv'][4],0)
            heard(b,[-3,0])
            a.send('touch 0 0')
            heard(b,[4,1])
        finally:
            codes=[x.close() for x in (a,b,other)]
        self.assertEqual(codes,[0,0,0])

if __name__=='__main__':
    unittest.main()
