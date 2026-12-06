import trimesh, numpy as np, sys
o="/tmp/case2/out"
orient={"1_body":np.eye(4),"2_lid":trimesh.transformations.rotation_matrix(np.pi,[1,0,0]),"3_shelf":np.eye(4),"4_desk_stand":np.eye(4)}
for n,T in orient.items():
    m=trimesh.load(f"{o}/{n}.stl"); m.apply_transform(T); m.apply_translation([0,0,-m.bounds[0][2]])
    c=m.triangles_center; nz=m.face_normals[:,2]; A=m.area_faces
    down=(nz<-0.70)&(c[:,2]>0.3)
    print(f"== {n} 출력 높이 {m.extents[2]:.1f}mm, 바닥 접촉 면적 {A[(nz<-0.99)&(c[:,2]<0.3)].sum()/100:.1f}cm2, 45° 넘는 아랫면 {A[down].sum():.0f}mm2")
    # 묶어서 보기: 아랫면 삼각형을 연결 요소로
    if down.any():
        sub=m.submesh([np.where(down)[0]],append=True)
        for comp in sub.split(only_watertight=False):
            b=comp.bounds; sz=b[1]-b[0]
            if comp.area>2: print(f"   z={b[0][2]:.1f} 크기 {sz[0]:.1f}x{sz[1]:.1f} 면적 {comp.area:.0f}  중심 x={(b[0][0]+b[1][0])/2:.0f} y={(b[0][1]+b[1][1])/2:.0f}")
