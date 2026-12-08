from pathlib import Path
import zipfile,io,json
import numpy as np
import matplotlib
matplotlib.use('Agg')
import matplotlib.pyplot as plt
root=Path(__file__).parent
z=zipfile.ZipFile(r'C:\Users\robbe\Documents\Waveforms\20261204.zip')
rows=[];arrays={}
def crc(bs):
 c=65535
 for b in bs:
  c^=b
  for _ in range(8):c=(c>>1)^(0xa001 if c&1 else 0)
 return c

def decode(v,t,pol):
 state=True;bits=[]
 for value in v*pol:
  if value>.5:state=True
  elif value<-.5:state=False
  bits.append(state)
 bits=np.array(bits);edges=np.where(bits[:-1]&~bits[1:])[0]+1
 result=[];end=-1;dt=t[1]-t[0];bit=1/38400
 for idx in edges:
  if idx<end:continue
  q=[int(round(idx+(n+.5)*bit/dt)) for n in range(11)]
  if q[-1]>=len(bits):continue
  if bits[q[0]]:continue
  b=[int(bits[q[n]]) for n in range(1,9)];value=sum(x<<n for n,x in enumerate(b))
  result.append(dict(t_ms=float(t[idx]*1000),byte=value,parity_ok=(sum(b)+int(bits[q[9]]))%2==0,stop_ok=bool(bits[q[10]])))
  end=idx+int(round(10.8*bit/dt))
 groups=[]
 for ch in result:
  if not groups or ch['t_ms']-groups[-1][-1]['t_ms']>1.0:groups.append([])
  groups[-1].append(ch)
 return [dict(hex=' '.join(f'{c["byte"]:02X}' for c in g),parity_errors=sum(not c['parity_ok'] for c in g),stop_errors=sum(not c['stop_ok'] for c in g),start_ms=g[0]['t_ms'],crc_ok=len(g)>=4 and crc([c['byte'] for c in g])==0) for g in groups]
for name in z.namelist():
 if not name.endswith('.csv'):continue
 text=z.read(name).decode('utf-8-sig').replace(',','.').replace('\u221e','inf').replace('\u2212','-')
 a=np.loadtxt(io.StringIO(text),delimiter=';',skiprows=3)
 t=a[:,0]*.001;A=a[:,1];B=a[:,2];D=A-B;CM=(A+B)/2
 key=Path(name).stem;arrays[key]=(t,A,B,D,CM)
 r=dict(file=key,samples=len(t),dt_us=float((t[1]-t[0])*1e6),duration_ms=float((t[-1]-t[0])*1000))
 for label,values in [('A',A),('B',B),('D',D),('CM',CM)]:
  r[label+'_min']=float(np.min(values));r[label+'_max']=float(np.max(values));r[label+'_overrange']=int(np.isinf(values).sum())
 r['outside_trigger']=int(((A< -5)|(A>6)).sum());r['driven_samples']=int((np.isfinite(D)&(abs(D)>1)).sum())
 with np.errstate(invalid='ignore'):
  r['math_max_error']=float(max(np.nanmax(abs(a[:,3]-D)),np.nanmax(abs(a[:,4]-CM))))
 r['decode']={str(p):decode(D,t,p) for p in [1,-1]}
 rows.append(r)
(root/'analysis.json').write_text(json.dumps(rows,indent=2),encoding='utf-8')
print('Captures',len(rows),'samples/capture',rows[0]['samples'],'dt_us',rows[0]['dt_us'],'duration_ms',rows[0]['duration_ms'])
for m,f in [('A_min',min),('A_max',max),('B_min',min),('B_max',max),('CM_min',min),('CM_max',max),('D_min',min),('D_max',max)]:
 r=f(rows,key=lambda x:x[m]);print(m,r[m],r['file'])
print('Outside trigger captures:',sum(r['outside_trigger']>0 for r in rows))
for r in rows:
 if r['driven_samples'] or r['A_overrange'] or r['B_overrange']:
  print('CAPTURE',r['file'],'driven',r['driven_samples'],'overrange A/B',r['A_overrange'],r['B_overrange'],'decode',json.dumps(r['decode']))
fig,ax=plt.subplots(2,1,figsize=(12,7),layout='constrained');x=np.arange(1,len(rows)+1)
for name,color in [('A','tab:blue'),('B','tab:red'),('CM','tab:green')]:
 for metric,style in [('max','-'),('min','--')]:
  values=[r[name+'_'+metric] if np.isfinite(r[name+'_'+metric]) else np.nan for r in rows]
  ax[0].plot(x,values,label=name+' '+metric,color=color,ls=style)
ax[0].axhline(6,color='gray',ls=':');ax[0].axhline(-5,color='gray',ls=':');ax[0].legend(ncol=3)
ax[0].set(xlabel='Capture number (not continuous time)',ylabel='V',title='Finite voltage ranges; overrange captures are marked separately')
for r,i in zip(rows,x):
 if r['A_overrange'] or r['B_overrange']:ax[0].scatter(i,9,color='black',marker='x')
ax[1].bar(x,[r['driven_samples'] for r in rows]);ax[1].set(xlabel='Capture number',ylabel='Samples with |A-B| > 1 V',title='Differential activity')
for a in ax:a.grid(alpha=.3)
fig.savefig(root/'overview.png',dpi=150);plt.close(fig)
selected=sorted(rows,key=lambda r:r['driven_samples'],reverse=True)[:3]
fig,axes=plt.subplots(len(selected),2,figsize=(14,3*len(selected)),layout='constrained')
for axrow,r in zip(axes,selected):
 t,A,B,D,CM=arrays[r['file']]
 for ax in axrow:
  for y,label in [(A,'A'),(B,'B'),(D,'A-B'),(CM,'(A+B)/2')]:ax.plot(t*1000,np.where(np.isfinite(y),y,np.nan),label=label,lw=.8)
  ax.set(xlabel='Time within capture [ms]',ylabel='V',title=r['file']);ax.grid(alpha=.3);ax.legend(ncol=4,fontsize=8)
 ix=np.where(np.isfinite(D)&(abs(D)>1))[0];start=t[ix[0]]*1000 if len(ix) else 0
 axrow[1].set_xlim(max(0,start-.1),min(t[-1]*1000,start+1.3))
fig.savefig(root/'traffic.png',dpi=150)
