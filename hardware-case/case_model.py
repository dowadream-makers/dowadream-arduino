# 도와드림 레이더 장치 케이스 v2 (시안 외형: 둥근 모서리, 정면 보드 LED 창, 정면 = 레이더 창)
# 좌표: 본체 바닥판(z=0)이 정면. 세워 두면 로컬 -y 쪽이 아래, 로컬 +z 쪽이 뒤(뚜껑).
import cadquery as cq, os
WALL=2.4; FLOOR=1.5
IL, IW = 176.0, 72.0          # 안쪽 (브레드보드 165.2x54.6, 배터리 99.5x62)
H = 63.0
SHELF_Z = 36.5
OL, OW = IL+2*WALL, IW+2*WALL
TOT_H = FLOOR+H
RC = 10.0                     # 모서리 둥글기(옆에서 본 네 귀)
RF = 3.0                      # 정면 테두리 둥글기
LIPH, LIPT, CL = 7.0, 3.0, 0.3    # 테두리 7mm: 배터리(선반 위 15mm)와 안 겹치게

def rbox(l, w, h, r, z0=0):
    return cq.Workplane("XY").workplane(offset=z0).rect(l, w).extrude(h).edges("|Z").fillet(r)

body = rbox(OL, OW, TOT_H, RC).faces("<Z").edges().fillet(RF)
body = body.cut(rbox(IL, IW, H+1, RC-WALL, FLOOR))
# 선반 받침 (짧은 벽 양쪽)
for sx in (-1,1):
    # 받침 폭 4.5mm(브레드보드 165.2mm와 0.9mm 틈), 아래는 45° 경사라 정면을 바닥에 두고 뽑아도 서포트 없음
    rib = (cq.Workplane("XZ").polyline([(sx*IL/2,FLOOR+SHELF_Z-4-4.5),(sx*IL/2,FLOOR+SHELF_Z),(sx*(IL/2-4.5),FLOOR+SHELF_Z),(sx*(IL/2-4.5),FLOOR+SHELF_Z-4)]).close()
           .extrude(-(IW-10)/2, both=True))
    body = body.union(rib)
    for sy in (-1,1):   # 세워 두면 선반이 아래로 미끄러지지 않게 잡는 턱 (선반 58mm 양옆)
        body = body.union(cq.Workplane("XY").workplane(offset=FLOOR+SHELF_Z).center(sx*(IL/2-2.25), sy*30.4).box(4.5, 2, 2.5, centered=(True,True,False)))
# 보드 내장 RGB LED 창: 정면 가운데 조금 아래, 안쪽에서 파서 0.6mm만 남김 + 빛 가림 통(후드)
# 브레드보드는 선반 아래에 부품 면이 정면을 보게 붙임 -> 보드 LED가 정면 안쪽 면에서 약 23mm 뒤 [추정]
LED_X, LED_Y = 0.0, -8.0
body = body.cut(cq.Workplane("XY").workplane(offset=0.6).center(LED_X, LED_Y).slot2D(36, 5).extrude(2))
HOOD_IN_X, HOOD_IN_Y, HOOD_T, HOOD_H = 44.0, 26.0, 1.2, 15.0
HOOD_CY = LED_Y + 4
hood = (cq.Workplane("XY").workplane(offset=FLOOR).center(LED_X, HOOD_CY).rect(HOOD_IN_X+2*HOOD_T, HOOD_IN_Y+2*HOOD_T).extrude(HOOD_H)
        .cut(cq.Workplane("XY").workplane(offset=FLOOR-0.1).center(LED_X, HOOD_CY).rect(HOOD_IN_X, HOOD_IN_Y).extrude(HOOD_H+1)))
body = body.union(hood)
# 레이더 붙일 자리 표시(안쪽 바닥, 높이 0.6mm 테두리): 29.4x28 모듈 + 여유 1mm
RAD_X, RAD_Y = 55.0, 0.0
mark = (cq.Workplane("XY").workplane(offset=FLOOR).center(RAD_X, RAD_Y).rect(33.0, 32.0).extrude(0.6)
        .cut(cq.Workplane("XY").workplane(offset=FLOOR-0.1).center(RAD_X, RAD_Y).rect(31.4, 30.4).extrude(1)))
body = body.union(mark)
# 옆면(짧은 벽): ESP32 USB, 배터리 충전
body = body.cut(cq.Workplane("YZ").workplane(offset=-OL/2-1).center(0, FLOOR+20).rect(40,16).extrude(WALL+4))
body = body.cut(cq.Workplane("YZ").workplane(offset=OL/2-WALL-3).center(0, FLOOR+SHELF_Z+3+7.5).rect(36,12).extrude(WALL+4))
# 보조배터리(모즈온 MOZ-BT5000A 62x99.5x15): 단자 3개가 짧은 면, 전원 버튼은 긴 옆면(단자 쪽 끝에서 약 24mm [사진으로 추정])
# 배터리 단자 면을 충전 구멍 쪽 벽에서 35mm 띄워 USB-A 출력 플러그가 들어갈 자리를 둠
BAT_PORT_X = IL/2 - 35.0
BAT_BTN_X = BAT_PORT_X - 24.0
BAT_ZC = FLOOR + SHELF_Z + 3 + 7.5
# 전원 버튼 구멍: 세웠을 때 윗면(+y 벽), 펜 끝으로 누름
body = body.cut(cq.Workplane("XZ", origin=(0, OW/2+1, 0)).center(BAT_BTN_X, BAT_ZC).slot2D(18, 10).extrude(WALL+2))
# 통풍: 세웠을 때 아랫면(-y 벽)에만, 눈에 안 띄게
for i in range(-5,6):
    body = body.cut(cq.Workplane("XY").workplane(offset=FLOOR+12).center(i*12, -(OW/2-WALL/2)).box(3, WALL+2, 40, centered=(True,True,False)))
# 옆면 고정 나사 구멍 (뚜껑 테두리에 M3로, 한쪽 2개)
SCREW_Z = TOT_H - LIPH/2
for sx in (-1,1):
    for y in (-22, 22):
        body = body.cut(cq.Workplane("YZ").workplane(offset=sx*(OL/2-WALL-1)).center(y, SCREW_Z).circle(1.7).extrude((WALL+2)*(1 if sx>0 else -1)))

# ---- 뚜껑 (뒷면) ----
LT = 3.0
lid = rbox(OL, OW, LT, RC).faces(">Z").edges().fillet(1.5)
ring_o = rbox(IL-2*CL, IW-2*CL, LIPH, RC-WALL-CL, -LIPH)
ring_i = rbox(IL-2*CL-2*LIPT, IW-2*CL-2*LIPT, LIPH+1, RC-WALL-CL-LIPT, -LIPH-0.5)
lid = lid.union(ring_o.cut(ring_i))
for sx in (-1,1):   # 옆 나사가 박히는 구멍 (2.6mm, 테두리에 직접)
    for y in (-22,22):
        lid = lid.cut(cq.Workplane("YZ").workplane(offset=sx*(IL/2-CL-LIPT-0.5)).center(y, -LIPH/2).circle(1.3).extrude(LIPT+2 if sx>0 else -(LIPT+2)))
for px in (-25,25):  # 거치대용 M3
    lid = lid.cut(cq.Workplane("XY").workplane(offset=-1).center(px,0).circle(1.7).extrude(LT+2))
for px in (-60,60):  # 벽 나사 4.5mm
    lid = lid.cut(cq.Workplane("XY").workplane(offset=-1).center(px,0).circle(2.25).extrude(LT+2))
for i in range(-4,5):  # 뒷면 위쪽 통풍(벽·거치대에 가려 안 보임)
    lid = lid.cut(cq.Workplane("XY").workplane(offset=-1).center(i*12, OW/2-14).rect(3, 14).extrude(LT+2))
arrow = cq.Workplane("XY").workplane(offset=LT).polyline([(-8,-22),(8,-22),(8,-14),(14,-14),(0,-2),(-14,-14),(-8,-14)]).close().extrude(0.6)
lid = lid.cut(arrow.translate((0, -8, -0.6)))   # 위쪽을 가리키는 화살표 (0.6mm 새김: 바깥 면을 바닥에 두고 출력)

# ---- 선반 ----
shelf = cq.Workplane("XY").rect(IL-4, 58).extrude(3).edges("|Z").fillet(1.5)
# 배터리 뒤쪽 끝을 받치는 턱(높이 2.5): 배터리를 여기 밀어 붙이면 버튼이 구멍에, 단자 앞에 35mm가 남음
shelf = shelf.union(cq.Workplane("XY").workplane(offset=3).center(BAT_PORT_X-99.5-0.5-1.0, 0).box(2, 50, 2.5, centered=(True,True,False)))

# ---- 탁자 거치대 ----
ST_W, ST_D, ST_T, UP_H, HOLE_Z = 110.0, 125.0, 5.0, 108.0, 75.0
ds = cq.Workplane("XY").center(0, ST_D/2-25).box(ST_W, ST_D, ST_T, centered=(True,True,False)).edges("|Z").fillet(8)
ds = ds.union(cq.Workplane("XY").center(0,2.5).box(ST_W, ST_T, UP_H, centered=(True,True,False)))
for sx in (-1,1):
    ds = ds.union(cq.Workplane("YZ").workplane(offset=sx*(ST_W/2)-(5 if sx>0 else 0)).polyline([(0,ST_T),(-17,ST_T),(0,ST_T+55)]).close().extrude(5))
for px in (-25,25):
    ds = ds.cut(cq.Workplane("XZ").workplane(offset=1).center(px,HOLE_Z).circle(1.7).extrude(-(ST_T+2)))

out="/tmp/case2/out"; os.makedirs(out, exist_ok=True)
for name, part in [("1_body",body),("2_lid",lid),("3_shelf",shelf),("4_desk_stand",ds)]:
    cq.exporters.export(part, f"{out}/{name}.stl", tolerance=0.05, angularTolerance=0.2)
    cq.exporters.export(part, f"{out}/{name}.step")
    bb=part.val().BoundingBox(); print(name, round(bb.xlen,1), round(bb.ylen,1), round(bb.zlen,1))
