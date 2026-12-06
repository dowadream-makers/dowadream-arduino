import sys, cadquery as cq, itertools
src=open(sys.argv[1]).read(); src=src[:src.index('out="/tmp/case2/out"')]
g={}; exec(src,g)
body,lid,shelf=g['body'],g['lid'],g['shelf']
FLOOR,SHELF_Z,TOT_H,IL,IW=g['FLOOR'],g['SHELF_Z'],g['TOT_H'],g['IL'],g['IW']
BB_H=float(sys.argv[2]) if len(sys.argv)>2 else 9.5     # 브레드보드 높이(인터넷 8~10)
def box(cx,cy,z0,l,w,h): return cq.Workplane("XY").workplane(offset=z0).center(cx,cy).box(l,w,h,centered=(True,True,False))
shelf_bot=FLOOR+SHELF_Z; 
P={}
P['shelf']=shelf.translate((0,0,shelf_bot))
P['lid']=lid.translate((0,0,TOT_H))
P['breadboard']=box(0,0,shelf_bot-BB_H,165.0,55.0,BB_H)
pcb_top=shelf_bot-BB_H-2.5          # 핀 플라스틱 2.5
P['esp32_pcb']=box(0,0,pcb_top-1.6,62.74,28.0,1.6)
P['esp32_module']=box(-8,0,pcb_top-1.6-3.2,25.5,18.0,3.2)   # WROOM-1 18x25.5x3.1
P['esp32_usb']=box(-31.37+4,0,pcb_top-1.6-3.3,8,9,3.3)
RX=g.get('RAD_X',0); RY=g.get('RAD_Y',0)
P['radar']=box(RX,RY,FLOOR+3,29.36,28,1.6+3)               # 폼 3mm + 기판 + 뒷면 부품 3mm [추정]
P['battery']=box(g['BAT_PORT_X']-99.5/2,0,shelf_bot+3,99.5,62,15)
P['usb_a_plug']=box(g['BAT_PORT_X']+15,19,shelf_bot+3+3.5,30,16,8)   # 출력 플러그 머리 약 30mm [추정]
res=[]
for a,b in itertools.combinations(['body']+list(P),2):
    A=body if a=='body' else P[a]; B=body if b=='body' else P[b]
    try: v=A.intersect(B).val().Volume()
    except Exception: v=0
    if v>0.01: res.append((a,b,round(v,2)))
print("겹침:",res or "없음")
# 틈 계산
print("레이더 뒷면→브레드보드 아랫면 틈(mm):", round(shelf_bot-BB_H-(FLOOR+3+4.6),1))
print("빛 통 윗면→ESP32 부품 면 틈(mm):", round(pcb_top-1.6-3.2-(FLOOR+g.get('HOOD_H',0)),1), " LED 높이→창 거리:", round(pcb_top-1.6-0.9-0.6,1))
print("배터리 윗면→뚜껑 안쪽:", round(TOT_H-(shelf_bot+3+15),1))
# 단면 그림
import trimesh, numpy as np, matplotlib, os, tempfile
matplotlib.use("Agg"); import matplotlib.pyplot as plt
P['body']=body; d=tempfile.mkdtemp()
col={'body':'#bbbbbb','lid':'#999999','shelf':'#c8a26b','breadboard':'#f2f2f2','esp32_pcb':'#2f7d3a','esp32_module':'#555555','esp32_usb':'#888888','radar':'#2a59c9','battery':'#e0b040','usb_a_plug':'#d04040'}
fig,axs=plt.subplots(2,1,figsize=(13,10))
for ax,(org,nrm,ax2,title) in zip(axs,[((0,0,0),(0,1,0),0,'section y=0 (long side)'),((0,0,0),(1,0,0),1,'section x=0 (through LED window)')]):
    for k,s in P.items():
        f=f"{d}/{k}.stl"; cq.exporters.export(s,f,tolerance=0.05); m=trimesh.load(f)
        sec=m.section(plane_origin=org,plane_normal=nrm)
        if sec is None: continue
        for e in sec.discrete:
            ax.fill(e[:,ax2],e[:,2],color=col[k],ec='k',lw=0.4,alpha=0.9 if k!='body' else 1)
    ax.set_aspect('equal'); ax.set_title(title); ax.set_xlabel('mm'); ax.grid(alpha=.2)
axs[0].text(-88,-6,"front (radar window) = bottom of this picture",fontsize=9)
from matplotlib.patches import Patch
axs[0].legend(handles=[Patch(color=c,label=k) for k,c in col.items()],ncol=5,fontsize=8,loc='upper center',bbox_to_anchor=(0.5,-0.12))
plt.tight_layout(); plt.savefig("/tmp/case2/out/fit_check.png",dpi=100)
