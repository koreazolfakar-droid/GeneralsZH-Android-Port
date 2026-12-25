#!/usr/bin/env python3
"""Run the production three-way blend pass against the original per-frame computation.

Compares every submitted vertex and index over camera moves, height, lighting, texture-layout and
tile-list changes, and counts how many vertex colours were recomputed. No device or FPS claim.
"""
# GeneralsX @test Android port 25/12/2026 renderExtraBlendTiles relit every visible tile each frame.
import importlib.util, subprocess, tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
spec = importlib.util.spec_from_file_location('gles', ROOT / 'scripts/qa/test-gles-upload-regressions.py')
gles = importlib.util.module_from_spec(spec); spec.loader.exec_module(gles)
read = lambda p: (ROOT / p).read_text()
source = read('Core/GameEngineDevice/Source/W3DDevice/GameClient/HeightMap.cpp')
heightmap = read('Core/GameEngineDevice/Include/W3DDevice/GameClient/WorldHeightMap.h')
layout = gles.extract(read('Core/Libraries/Source/WWVegas/WW3D2/dx8fvf.h'), 'struct VertexFormatXYZNDUV2') + ';'
cached = 'GXExtraBlendCache.h' in source

code = r'''
#include <algorithm>
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <vector>
using Int=int;using Real=float;using Bool=bool;using UnsignedInt=unsigned;using UnsignedByte=unsigned char;using UnsignedShort=unsigned short;
#define TRUE true
#define FALSE false
constexpr float MAP_XY_FACTOR=10,MAP_HEIGHT_SCALE=0.625f;constexpr int MAX_GLOBAL_LIGHTS=3;
#define DEFAULT_MAX_FRAME_EXTRABLEND_TILES 256
''' + layout + r'''
struct RGBColor{float red,green,blue;};struct Coord3D{float x,y,z;};struct Vector3{float X=0,Y=0,Z=0;};
struct Global{RGBColor m_terrainAmbient[3]={{.1f,.2f,.3f}},m_terrainDiffuse[3]={{.4f,.5f,.6f}};Coord3D m_terrainLightPos[3]={{1,2,3}};int m_numGlobalLights=1,m_use3WayTerrainBlends=1;float m_waterPositionZ=0;bool m_adjustCliffTextures=true,m_isWorldBuilder=false,m_useLightMap=false;} g,*TheGlobalData=&g;
struct WorldHeightMap{
 static constexpr int W=120,H=90;std::vector<UnsignedByte> store=std::vector<UnsignedByte>(W*H);UnsignedByte*m_data=store.data();int m_dataSize=W*H,m_width=W;int ox=0,oy=0,dw=60,dh=50,uvShift=0;
''' + ('''
 UnsignedInt m_geometryRevision=0;
 ''' + gles.extract(heightmap, 'static UnsignedInt nextGeometryRevision()') + '\n' + gles.extract(heightmap, 'UnsignedInt getGeometryRevision() const') + '\n WorldHeightMap(){m_geometryRevision=nextGeometryRevision();}\n' if cached else '') \
 + gles.extract(heightmap, 'void setRawHeight(') + r'''
 UnsignedByte*getDataPtr(){return m_data;}int getXExtent(){return W;}int getYExtent(){return H;}int getBorderSizeInline()const{return 5;}
 int getDrawOrgX(){return ox;}int getDrawOrgY(){return oy;}int getDrawWidth(){return dw;}int getDrawHeight(){return dh;}
 bool getExtraAlphaUVData(int x,int y,float U[4],float V[4],UnsignedByte a[4],bool*flip,bool*cliff){
  if((x*7+y*13)%5==0)return false;
  for(int i=0;i<4;++i){U[i]=x*.01f+i+uvShift;V[i]=y*.02f+i;a[i]=(x+y+i)&1?255:0;}
  *flip=(x+y)%3==0;*cliff=(m_data[y*W+x]&3)==0;return true;}
};
struct Matrix{Vector3 z;Vector3 Get_Z_Vector()const{return z;}};
struct LightClass{enum LightType{POINT,DIRECTIONAL,SPOT};LightType type=POINT;Vector3 position,diffuse,ambient;Matrix transform;double start=1,end=9;
 LightType Get_Type()const{return type;}Vector3 Get_Position()const{return position;}const Matrix&Get_Transform()const{return transform;}
 void Get_Diffuse(Vector3*v)const{*v=diffuse;}void Get_Ambient(Vector3*v)const{*v=ambient;}void Get_Far_Attenuation_Range(double&a,double&b)const{a=start;b=end;}};
struct LightIterator{std::vector<LightClass>*all;size_t at=99;void First(){at=0;}void Next(){++at;}bool Is_Done(){return at>=all->size();}LightClass*Peek_Obj(){return &(*all)[at];}};
using RefRenderObjListIterator=LightIterator;
struct RTS3DScene{std::vector<LightClass>lights;LightIterator*createLightsIterator(){return new LightIterator{&lights};}void destroyLightsIterator(LightIterator*i){delete i;}};
#define BUFFER_TYPE_DYNAMIC_DX8 0
#define DX8_FVF_XYZNDUV2 0
struct DynamicVBAccessClass{std::vector<VertexFormatXYZNDUV2> v;DynamicVBAccessClass(int,int,unsigned short n):v(n){assert(n>0);}
 struct WriteLockClass{DynamicVBAccessClass*p;WriteLockClass(DynamicVBAccessClass*q):p(q){}VertexFormatXYZNDUV2*Get_Formatted_Vertex_Array(){return p->v.data();}};};
struct DynamicIBAccessClass{std::vector<UnsignedShort> v;DynamicIBAccessClass(int,unsigned short n):v(n){assert(n>0);}
 struct WriteLockClass{DynamicIBAccessClass*p;WriteLockClass(DynamicIBAccessClass*q):p(q){}UnsignedShort*Get_Index_Array(){return p->v.data();}};};
struct ShaderClass{enum{DEPTH_WRITE_DISABLE,GRADIENT_DISABLE,TEXTURING_DISABLE};static ShaderClass _PresetOpaqueShader;static void Invalidate(){}void Set_Depth_Mask(int){}void Set_Primary_Gradient(int){}void Set_Texturing(int){}};ShaderClass ShaderClass::_PresetOpaqueShader;
struct VertexMaterialClass{enum{PRELIT_DIFFUSE};static VertexMaterialClass*Get_Preset(int){return nullptr;}};
#define REF_PTR_RELEASE(x) x=nullptr
struct Sent{std::vector<VertexFormatXYZNDUV2>v;std::vector<UnsignedShort>i;size_t capacity=0;}sent;
struct DX8Wrapper{static DynamicIBAccessClass*ib;static DynamicVBAccessClass*vb;static void Set_Index_Buffer(DynamicIBAccessClass&b,int){ib=&b;}static void Set_Vertex_Buffer(DynamicVBAccessClass&b){vb=&b;}
 static void Set_Material(void*){}static void Set_Shader(ShaderClass){}static void Set_Texture(int,void*){}
 static void Draw_Triangles(int,int t,int,int n){sent.v.assign(vb->v.begin(),vb->v.begin()+n);sent.i.assign(ib->v.begin(),ib->v.begin()+t*3);sent.capacity=vb->v.size();}};
DynamicIBAccessClass*DX8Wrapper::ib=nullptr;DynamicVBAccessClass*DX8Wrapper::vb=nullptr;
struct W3DShaderManager{enum ShaderTypes{ST_ROAD_BASE,ST_ROAD_BASE_NOISE1,ST_ROAD_BASE_NOISE2,ST_ROAD_BASE_NOISE12};static void setTexture(int,void*){}static int getShaderPasses(int){return 1;}static void setShader(int,int){}static void resetShader(int){}};
struct HeightMapRenderObjClass{
 WorldHeightMap*m_map=nullptr;std::vector<Int>list;Int*m_extraBlendTilePositions=nullptr;Int m_numExtraBlendTiles=0,m_numVisibleExtraBlendTiles=0;UnsignedInt m_extraBlendRevision=0;
 bool m_useDepthFade=false;Vector3 m_depthFade;RTS3DScene scene,*Scene=&scene;void*m_stageOneTexture=nullptr,*m_stageTwoTexture=nullptr,*m_stageThreeTexture=nullptr;unsigned lit=0;
 Bool useCloud(){return false;}Bool Is_Hidden(){return false;}
 Int shade(int x,int y){int s=int(g.m_terrainAmbient[0].red*100+g.m_terrainDiffuse[0].green*50+g.m_terrainLightPos[0].z*3+m_depthFade.X*9);
  for(auto&l:scene.lights)s+=int(l.type*3+l.position.X*5+l.position.Y*7+l.position.Z*11+l.diffuse.X*13+l.diffuse.Z*17+l.ambient.Y*19+l.transform.z.Y*23+l.start*29+l.end*31);
  auto h=[&](int a,int b){a=std::clamp(a,0,WorldHeightMap::W-1);b=std::clamp(b,0,WorldHeightMap::H-1);return int(m_map->m_data[b*WorldHeightMap::W+a]);};
  return (s*65537+h(x-1,y)*3+h(x+1,y)*5+h(x,y-1)*257+h(x,y+1)*1031+h(x,y)*7)|0x5a000000;}
 Int getStaticDiffuse(Int x,Int y){++lit;return shade(x,y);}
 void setList(){list.clear();float U[4],V[4];UnsignedByte a[4];bool f,c;for(int y=0;y<WorldHeightMap::H-1;++y)for(int x=0;x<WorldHeightMap::W-1;++x)if(m_map->getExtraAlphaUVData(x,y,U,V,a,&f,&c))list.push_back(x|(y<<16));sync();}
 void sync(){m_extraBlendTilePositions=list.data();m_numExtraBlendTiles=int(list.size());static UnsignedInt next=0;m_extraBlendRevision=++next;}
 void renderExtraBlendTiles();
};
''' + (read('Core/Libraries/Include/GXExtraBlendCache.h').replace('#pragma once', '') + gles.extract(source, 'bool gxBlendCacheDisabled()') + '\nnamespace GXTrace{inline bool isPerfEnabled(){return false;}}\nstatic size_t gxBlendVisible=0,gxBlendBuilt=0,gxBlendPasses=0,gxBlendUncached=0;\n' if cached else '') \
 + gles.extract(source, 'void HeightMapRenderObjClass::renderExtraBlendTiles()') + r'''
static void reference(HeightMapRenderObjClass&o,Sent&r){ // the original loop, without its 256-tile start
 r.v.clear();r.i.clear();auto*m=o.m_map;const UnsignedByte*d=m->getDataPtr();int ex=std::min(m->ox+m->dw-1,m->W-1),ey=std::min(m->oy+m->dh-1,m->H-1);
 for(int j=0;j<o.m_numExtraBlendTiles && r.v.size()<40000;++j){int x=o.m_extraBlendTilePositions[j]&0xffff,y=o.m_extraBlendTilePositions[j]>>16;float U[4],V[4];UnsignedByte a[4];bool flip,cliff;
  if(!(x>=m->ox&&x<ex&&y>=m->oy&&y<ey&&m->getExtraAlphaUVData(x,y,U,V,a,&flip,&cliff)))continue;
  int n=y*m->W+x;float p[4]={d[n]*MAP_HEIGHT_SCALE,d[n+1]*MAP_HEIGHT_SCALE,d[n+1+m->W]*MAP_HEIGHT_SCALE,d[n+m->W]*MAP_HEIGHT_SCALE};
  if(cliff&&abs(p[0]-p[2])>abs(p[1]-p[3]))flip=true;const int dx[4]={0,1,1,0},dy[4]={0,0,1,1};unsigned short c=(unsigned short)r.v.size();
  for(int k=0;k<4;++k)r.v.push_back({(x+dx[k]-5)*MAP_XY_FACTOR,(y+dy[k]-5)*MAP_XY_FACTOR,p[k],0,0,0,unsigned((unsigned(a[k])<<24)|(o.shade(x+dx[k],y+dy[k])&0xffffff)),U[k],V[k],0,0});
  const int f1[6]={1,3,0,1,2,3},f0[6]={0,2,3,0,1,2};for(int k=0;k<6;++k)r.i.push_back((unsigned short)(c+(flip?f1[k]:f0[k])));}
}
static unsigned step(HeightMapRenderObjClass&o){Sent r;reference(o,r);o.lit=0;sent=Sent();o.renderExtraBlendTiles();
 assert(sent.v.size()==r.v.size() && sent.i==r.i);assert(r.v.empty()||!memcmp(sent.v.data(),r.v.data(),r.v.size()*sizeof(r.v[0])));
 assert(o.m_numVisibleExtraBlendTiles==int(r.v.size()/4));assert(sent.capacity==sent.v.size());return o.lit;}
int main(int argc,char**){
 std::mt19937 rng(7);WorldHeightMap map;for(auto&h:map.store)h=rng()%40;HeightMapRenderObjClass o;o.m_map=&map;o.setList();
 unsigned first=step(o);assert(first>0);unsigned still=step(o);
 if(argc>1){assert(still==first);puts("opt-out file: every frame recomputed");return 0;}
 printf("colour computations: first frame %u, unchanged frame %u\n",first,still);assert(still==0);
 map.ox+=2;unsigned scroll=step(o);assert(scroll>0 && scroll<first/10);map.ox-=2;assert(step(o)==0); // only tiles never seen
 map.setRawHeight(20,20,200);assert(step(o)>0);map.setRawHeight(20,20,200);assert(step(o)==0);        // same value: no change
 g.m_terrainDiffuse[0].green=.9f;assert(step(o)>0);g.m_terrainLightPos[0].z=9;assert(step(o)>0);g.m_terrainAmbient[0].red=.7f;assert(step(o)>0);
 o.m_depthFade.X=.5f;assert(step(o)>0);assert(step(o)==0);
 std::reverse(o.list.begin(),o.list.end());o.sync();step(o);o.list.resize(o.list.size()/2);o.sync();step(o);
 {auto&L=o.scene.lights;L.resize(2);L[1].position.X=4;assert(step(o)>0);assert(step(o)==0);                  // map lights stand still: cached
 int n=0;auto changed=[&](auto&&f){++n;f(L[1]);assert(step(o)>0);assert(step(o)==0);};                       // every property doTheLight reads
 changed([](LightClass&l){l.position.X+=1;});changed([](LightClass&l){l.position.Y+=1;});changed([](LightClass&l){l.position.Z+=1;});
 changed([](LightClass&l){l.diffuse.X+=1;});changed([](LightClass&l){l.diffuse.Z+=1;});changed([](LightClass&l){l.ambient.Y+=1;});
 changed([](LightClass&l){l.transform.z.Y+=1;});changed([](LightClass&l){l.start+=1;});changed([](LightClass&l){l.end+=1;});
 changed([](LightClass&l){l.type=LightClass::SPOT;});assert(n==10);
 L.pop_back();assert(step(o)>0);L.clear();assert(step(o)>0);assert(step(o)==0);}
 g.m_isWorldBuilder=true;map.m_data[20*map.W+21]=3;assert(step(o)>0);g.m_isWorldBuilder=false;step(o);      // editor writes heights directly
 {WorldHeightMap other;for(auto&h:other.store)h=rng()%90;other.uvShift=4;o.m_map=&other;step(o);}o.m_map=&map;step(o);
 o.setList();
 for(int n=0;n<1500;++n){switch(rng()%6){case 0:map.ox=rng()%60;map.oy=rng()%40;break;case 1:map.setRawHeight(rng()%map.W,rng()%map.H,rng()%255);break;case 2:if(rng()%8==0)g.m_terrainAmbient[0].red=(rng()%100)/100.f;break;case 3:map.dw=2+rng()%118;map.dh=2+rng()%88;break;case 4:if(rng()%8==0){std::shuffle(o.list.begin(),o.list.end(),rng);o.sync();}break;}step(o);}
 map.ox=map.oy=0;map.dw=1;step(o);assert(sent.v.empty());                                                    // nothing visible: no zero-size buffer
}
'''
with tempfile.TemporaryDirectory() as d:
    (Path(d) / 't.cpp').write_text(code)
    subprocess.run(['g++', '-O1', '-std=c++17', '-fsanitize=address,undefined', d + '/t.cpp', '-o', d + '/t'], check=True)
    subprocess.run([d + '/t'], check=True, cwd=d)
    (Path(d) / 'gx_no_blend_cache.txt').touch()
    subprocess.run([d + '/t', 'opt-out'], check=True, cwd=d)
print('PASS: three-way blend tiles byte-identical to the original computation; unchanged frames relight nothing')
