# first5.py speed|send direct|relay <reps> <MiB>: the WebAssembly package on both sides.
import os,socket,statistics,subprocess,sys,threading
S=os.path.dirname(os.path.abspath(__file__)); what,way,reps,mib=sys.argv[1],sys.argv[2],int(sys.argv[3]),int(sys.argv[4]); MiB=1<<20; total=mib*MiB
def loop(srv,work):
    while True: c,_=srv.accept(); threading.Thread(target=work,args=(c,),daemon=True).start()
def stream(c):
    try:
        for _ in range(total//65536): c.sendall(b'x'*65536)
    except OSError: pass
    c.close()
def sink(c):
    b=bytearray(1<<18)
    try:
        while c.recv_into(b): pass
    except OSError: pass
    c.close()
srv=socket.create_server(('127.0.0.1',0),backlog=64); threading.Thread(target=loop,args=(srv,sink if what=='send' else stream),daemon=True).start(); port=str(srv.getsockname()[1])
def once(b,limit):
    p=subprocess.run(['node',S+'/runw.mjs',S+'/'+b+'-pkg',S+'/sockbench',str(limit),'1' if way=='relay' else '0','w' if what=='send' else 'h',port,str(total)],capture_output=True,text=True)
    return float(p.stdout) if p.returncode==0 else p.returncode or p.stderr[-300:]
arms=[('main','main',0),('main again','main',0),('base, 1 GiB','base',1<<30),('A, 1 GiB','A',1<<30),('B, 1 GiB','new',1<<30)]; t={a[0]:[] for a in arms}; bad={}
for r in range(reps):
    k=r%len(arms)
    for n,b,l in arms[k:]+arms[:k]:
        x=once(b,l); (t if isinstance(x,float) else bad).setdefault(n,[]).append(x)
f=statistics.median(t['main'])
for n,v in t.items():
    if n in bad: print('WASM',n,'ended early',len(bad[n]),'times:',bad[n][0])
    if len(v)<4: continue
    v.sort(); m=statistics.median(v); q=len(v)//4; print(f'WASM {what} {way} {mib} MiB {n:14} {m:8.1f} ms {(m/f-1)*100:+6.1f}%  quartiles {v[q]:.1f}..{v[-1-q]:.1f}')
for b,l in [('base',1<<30),('A',1<<30),('new',1<<30)]:
    subprocess.run(['python3',S+'/stat.py',S+'/'+b+'-pkg'],check=True)
    for _ in range(3):
        p=subprocess.run(['node',S+'/runw.mjs',S+'/'+b+'-pkg',S+'/sockbench',str(l),'0','h',port,str(total)],capture_output=True,text=True); print('WASM stat',b,p.stdout.strip(),p.stderr.strip()[-300:])
