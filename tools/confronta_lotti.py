#!/usr/bin/env python3
"""Due versioni della grafica sullo stesso dump: i lotti che arrivano al GS sono gli stessi?
  confronta_lotti.py messaggi A B          A, B scritti da glplay con IMPRONTE=
  confronta_lotti.py elenco A B ELENCO     le coppie riferimento / vertici sciolti, da rifare con ELENCO= e STESI=
  confronta_lotti.py conf X Y              X, Y scritti con STESI=: costanti uguali, vertici entro una soglia
Il metodo è in docs/metodo.md."""
import numpy as np,sys,struct,collections
if len(sys.argv)<4: sys.exit(__doc__)
if sys.argv[1]=='messaggi':
    a,b=[np.fromfile(x,dtype='<u4') for x in sys.argv[2:4]]; a=a[:len(a)//4*4].reshape(-1,4); b=b[:len(b)//4*4].reshape(-1,4)
    n=min(len(a),len(b)); h=a[:n,3]!=b[:n,3]; way=a[:n,1]!=b[:n,1]
    ref=lambda w:(w>>24==8)&((w&64)!=0)
    mixed=h&(ref(a[:n,1])!=ref(b[:n,1])); d=np.nonzero(h&~mixed)[0]
    print('messaggi',len(a),len(b),'| in viaggio diverso',int(way.sum()),'| disegno diverso',int(h.sum()),'di cui riferimento contro vertici sciolti (ossa o UV mossi: da stendere)',int(mixed.sum()),'| DIVERSI VERI',len(d))
    for k in d[:8]: print(k,[hex(x) if j in(1,3) else int(x) for j,x in enumerate(a[k])],[hex(x) if j in(1,3) else int(x) for j,x in enumerate(b[k])])
    print(collections.Counter((hex(a[k,1]),hex(b[k,1])) for k in d).most_common(8))
    sys.exit()
if sys.argv[1]=='elenco':
    a,b=[np.fromfile(x,dtype='<u4').reshape(-1,4) for x in sys.argv[2:4]]; ref=lambda w:(w>>24==8)&((w&64)!=0)
    d=np.nonzero((a[:,3]!=b[:,3])&(ref(a[:,1])!=ref(b[:,1])))[0]; d.astype('<u4').tofile(sys.argv[4]); print(len(d),'da stendere'); sys.exit()
def rd(f):
    b=open(f,'rb').read(); o=0; r=[]
    while o<len(b):
        h=struct.unpack_from('<4I',b,o); o+=16; p=np.frombuffer(b,'<f4',48,o); o+=192; n=h[1]
        v=np.frombuffer(b,np.dtype([('p','<f4',3),('t','<f4',2),('c','u1',4)]),n,o); o+=24*n; fl=b[o:o+n]; o+=n; r.append((h,p,v,fl))
    return r
A,B=rd(sys.argv[2]),rd(sys.argv[3]); assert len(A)==len(B); bad=0; mp=mt=mc=0; al=collections.Counter()
for (h,p,v,f),(k,q,w,g) in zip(A,B):
    assert h[0]==k[0]; lit=h[3]&1; size=max(1.,np.abs(w['p']).max())
    e=np.abs(v['p']-w['p']).max()/size; t=np.abs(v['t']-w['t']).max()/max(1.,np.abs(w['t']).max()) if h[2]&16 else 0; nc=3 if lit else 4
    c=np.abs(v['c'][:,:nc].astype(int)-w['c'][:,:nc]).max(); fix=h[1:3]==k[1:3] and (h[3]&0xffff)==(k[3]&0xffff) and f==g and (p==q).all(); al[(h[3]>>16==k[3]>>16)]+=1
    mp=max(mp,e); mt=max(mt,t); mc=max(mc,c)
    if not fix or e>2e-4 or t>2e-4 or c>2:
        bad+=1
        if bad<6: print('DIVERSO',h,k,'pos %.5f uv %.5f col %d'%(e,t,c),'intestazione/costanti/strisce uguali',fix)
print(len(A),'confrontati, diversi',bad,'| scarto massimo pos %.6f uv %.6f byte %d'%(mp,mt,mc),'| alfa intestazione uguale',dict(al))
