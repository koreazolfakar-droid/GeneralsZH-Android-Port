#!/usr/bin/env python3
"""Run the production tank-track flush and check it locks only the vertices it writes and draws."""
# GeneralsX @test Android port 25/12/2026 Whole-buffer lock re-sent every track vertex slot each frame.
import importlib.util, subprocess, tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
spec = importlib.util.spec_from_file_location('gles', ROOT / 'scripts/qa/test-gles-upload-regressions.py')
gles = importlib.util.module_from_spec(spec); spec.loader.exec_module(gles)
source = (ROOT / 'Core/GameEngineDevice/Source/W3DDevice/GameClient/W3DTerrainTracks.cpp').read_text()

code = r'''
#include <cassert>
#include <cstdio>
#include <vector>
using Int=int; using Real=float; using Bool=bool; using UnsignedShort=unsigned short;
#define REAL_TO_INT(x) ((Int)(x))
struct Vector3{float X=0,Y=0,Z=0;}; struct Vector2{float X=0,Y=0;};
struct VertexFormatXYZDUV1{float x,y,z;unsigned diffuse;float u1,v1;};
struct RGB{float red,green,blue;};
struct Global{RGB m_terrainAmbient[3]={{.2f,.2f,.2f}},m_terrainDiffuse[3]={{.6f,.5f,.4f}};} g,*TheGlobalData=&g;
struct ShaderClass{static bool Is_Backface_Culling_Inverted(){return false;}static void Invalidate(){}};
struct DX8VertexBufferClass{
 std::vector<VertexFormatXYZDUV1> v; unsigned locks=0,first=0,count=0; unsigned size()const{return (unsigned)v.size();}
 struct WriteLockClass{DX8VertexBufferClass*b;explicit WriteLockClass(DX8VertexBufferClass*p):b(p){++b->locks;b->first=0;b->count=b->size();}void*Get_Vertex_Array(){return b->v.data();}};
 struct AppendLockClass{DX8VertexBufferClass*b;AppendLockClass(DX8VertexBufferClass*p,unsigned f,unsigned n):b(p){assert(n>0&&f+n<=b->size());++b->locks;b->first=f;b->count=n;}void*Get_Vertex_Array(){return b->v.data()+b->first;}};
};
struct Draw{int offset,triangles,vertices;}; static std::vector<Draw> draws; static int offsetNow=0;
#define D3DTS_WORLD 0
struct DX8Wrapper{
 template<class T>static void Set_Material(T){} template<class T>static void Set_Shader(T){} template<class T>static void Set_Index_Buffer(T,int){}
 template<class T>static void Set_Vertex_Buffer(T){} template<class T>static void Set_Transform(int,T){} template<class T>static void Set_Texture(int,T){}
 static void Set_Index_Buffer_Index_Offset(int o){offsetNow=o;}
 static void Draw_Triangles(int,int t,int,int n){draws.push_back({offsetNow,t,n});}
};
struct Edge{Vector3 endPointPos[2];Vector2 endPointUV[2];Int timeAdded=0;Real alpha=1;};
struct TerrainTracksRenderObjClass{
 Int m_activeEdgeCount=0,m_bottomIndex=0;Edge m_edges[100];bool visible=true;int Transform=0,m_stageZeroTexture=0;TerrainTracksRenderObjClass*m_nextSystem=nullptr;
 bool Is_Really_Visible(){return visible;}
};
struct TerrainTracksRenderObjClassSystem{
 TerrainTracksRenderObjClass*m_usedModules=nullptr;Int m_edgesToFlush=0,m_maxTankTrackEdges=100,m_maxTankTrackOpaqueEdges=25;
 DX8VertexBufferClass*m_vertexBuffer=nullptr;int m_indexBuffer=0,m_vertexMaterialClass=0,m_shaderClass=0;void flush();
};
''' + gles.extract(source, 'void TerrainTracksRenderObjClassSystem::flush()') + r'''
static TerrainTracksRenderObjClass mods[100];
int main(){
 TerrainTracksRenderObjClassSystem s;DX8VertexBufferClass vb;vb.v.resize(100*100*2);s.m_vertexBuffer=&vb;
 for(int m=0;m<100;++m){mods[m].m_nextSystem=m<99?&mods[m+1]:nullptr;for(int e=0;e<100;++e){auto&d=mods[m].m_edges[e];d.endPointPos[0]={float(m),float(e),1};d.endPointPos[1]={float(m),float(e),2};}}
 s.m_usedModules=mods;
 mods[0].m_activeEdgeCount=30;mods[0].m_bottomIndex=90;       // ring wrap
 mods[1].m_activeEdgeCount=1;                                  // too short to draw
 mods[2].m_activeEdgeCount=40;mods[2].visible=false;           // culled
 mods[3].m_activeEdgeCount=10;
 s.m_edgesToFlush=80;s.flush();
 printf("locked %u of %u vertices\n",vb.count,vb.size());
 assert(vb.locks==1 && vb.first==0 && vb.count==80);           // (30+10) edges * 2
 assert(draws.size()==2 && draws[0].offset==0 && draws[0].vertices==60 && draws[1].offset==60 && draws[1].vertices==20);
 for(auto&d:draws)assert(unsigned(d.offset+d.vertices)<=vb.count); // never draw outside the sent range
 assert(vb.v[0].y==90 && vb.v[20].y==0 && vb.v[60].x==3 && vb.v[79].z==2);
 vb.locks=0;draws.clear();s.m_edgesToFlush=40;mods[0].visible=mods[3].visible=false;s.flush();
 assert(vb.locks==0 && draws.empty());                         // nothing visible: no zero-size (=whole buffer) lock
 for(auto&m:mods){m.visible=true;m.m_activeEdgeCount=100;}s.m_edgesToFlush=10000;s.flush();
 assert(vb.count==vb.size() && draws.size()==100);             // full capacity still fits
}
'''
with tempfile.TemporaryDirectory() as d:
    (Path(d) / 't.cpp').write_text(code)
    subprocess.run(['g++', '-std=c++17', '-fsanitize=address,undefined', d + '/t.cpp', '-o', d + '/t'], check=True)
    subprocess.run([d + '/t'], check=True)
print('PASS: tank tracks lock exactly the drawn vertices')
