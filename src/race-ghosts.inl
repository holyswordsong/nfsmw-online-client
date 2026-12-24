struct ReplayPose { unsigned ms; float pos[3], q[4]; };
static_assert(sizeof(ReplayPose)==32,"replay wire frame");
constexpr int ReplayLimit=18000, ReplayChunk=12;
constexpr unsigned Hello=Tag('g','h','l','o'), Upload=Tag('g','h','u','p');
constexpr unsigned Download=Tag('g','h','r','d'), Finish=Tag('g','h','f','n');
struct Playback { std::vector<ReplayPose> poses; int total; char name[64]; };
struct ReplayState {
    int race, ack, count, index, finishMs;
    unsigned uploadCommand, lastUpload, lastDownload, clock;
    bool opened, requested, finished, uploadFailed, downloadFailed, visible;
    float player[3];
    bool playerKnown;
    char course[32];
    std::vector<ReplayPose> recording;
    Playback best[3];
};
ReplayState replay{};

void replayResponse(unsigned cmd,unsigned status,const char* body) {
    if (!room.ghosts || !room.race || room.race!=replay.race) return;
    if (status) {
        if (cmd==Download) replay.downloadFailed=true;
        else replay.uploadFailed=true;
        logLine("Race %d: replay request %08x rejected",room.race,cmd);
        return;
    }
    if (number(body,"RACE")!=replay.race) return;
    if (cmd==Hello) {
        int n=number(body,"COUNT",-1);
        if (n<0 || n>3) return;
        if (!replay.opened) logLine("Race %d: server offered %d ghosts",replay.race,n);
        replay.opened=true; replay.count=n;
    } else if (cmd==Upload) {
        int next=number(body,"NEXT",-1);
        if (next<=replay.ack || next>int(replay.recording.size())) return;
        replay.ack=next; replay.uploadCommand=0;
    } else if (cmd==Finish) {
        if (!replay.finished) logLine("Race %d: replay finish acknowledged (%d ms)",room.race,replay.finishMs);
        replay.finished=true;
    } else if (cmd==Download && replay.index<replay.count && number(body,"I",-1)==replay.index) {
        Playback& p=replay.best[replay.index];
        int off=number(body,"OFF",-1), total=number(body,"N",-1);
        if (off!=int(p.poses.size()) || total<2 || total>ReplayLimit || (off && total!=p.total)) return;
        char encoded[520]; ReplayPose chunk[ReplayChunk]; DWORD bytes=sizeof(chunk);
        if (!value(body,"DATA",encoded,sizeof(encoded)) ||
            !CryptStringToBinaryA(encoded,0,CRYPT_STRING_BASE64,(BYTE*)chunk,&bytes,nullptr,nullptr) ||
            !bytes || bytes%sizeof(ReplayPose) || off+int(bytes/sizeof(ReplayPose))>total) return;
        unsigned prior=off?p.poses.back().ms:0;
        for (unsigned i=0;i<bytes/sizeof(ReplayPose);++i) {
            const auto& sample=chunk[i];
            double norm=0;
            for(float axis:sample.pos) if (!isfinite(axis) || fabs(axis)>=1000000) return;
            for(float axis:sample.q) norm+=double(axis)*axis;
            if (!isfinite(norm) || norm<=.5 || norm>=1.5 || sample.ms>3600000 ||
                ((off || i) && sample.ms<=prior)) return;
            prior=sample.ms;
        }
        p.total=total; value(body,"PERS",p.name,sizeof(p.name));
        p.poses.insert(p.poses.end(),chunk,chunk+bytes/sizeof(ReplayPose));
        replay.requested=false;
        if (int(p.poses.size())==total) {
            logLine("Race %d: loaded ghost %s (%d samples)",room.race,p.name,total);
            ++replay.index;
        }
    }
}

void replayNetwork(void* transport) {
    if (!room.race || replay.race!=room.race || !replay.course[0]) return;
    DWORD now=GetTickCount(); char msg[640];
    if (!replay.opened) {
        if (replay.uploadFailed || (replay.uploadCommand && now-replay.lastUpload<1500)) return;
        sprintf_s(msg,"RACE=%d\tCOURSE=%s",room.race,replay.course);
        if (sendPacket(transport,Hello,msg)>=0) { replay.uploadCommand=Hello; replay.lastUpload=now; }
        return;
    }
    if (!replay.downloadFailed && replay.index<replay.count && (!replay.requested || now-replay.lastDownload>=1500)) {
        auto& p=replay.best[replay.index];
        sprintf_s(msg,"RACE=%d\tI=%d\tOFF=%u",room.race,replay.index,unsigned(p.poses.size()));
        if (sendPacket(transport,Download,msg)>=0) { replay.requested=true; replay.lastDownload=now; }
    }
    if (replay.finished || replay.uploadFailed || (replay.uploadCommand==Upload && now-replay.lastUpload<1500)) return;
    int left=int(replay.recording.size())-replay.ack;
    if (left>=ReplayChunk || (left>0 && replay.finishMs)) {
        int n=(std::min)(left,ReplayChunk);
        DWORD size=520; char encoded[520];
        if (!CryptBinaryToStringA((BYTE*)&replay.recording[replay.ack],n*sizeof(ReplayPose),
                CRYPT_STRING_BASE64|CRYPT_STRING_NOCRLF,encoded,&size)) return;
        sprintf_s(msg,"RACE=%d\tOFF=%d\tDATA=%s",room.race,replay.ack,encoded);
        if(sendPacket(transport,Upload,msg)>=0) { replay.uploadCommand=Upload; replay.lastUpload=now; }
    } else if (!left && replay.finishMs && (replay.uploadCommand!=Finish || now-replay.lastUpload>=1500)) {
        sprintf_s(msg,"RACE=%d\tN=%d\tMS=%d",room.race,replay.ack,replay.finishMs);
        if(sendPacket(transport,Finish,msg)>=0) { replay.uploadCommand=Finish; replay.lastUpload=now; }
    }
}

void sampleReplay(const View& v) {
    { Locked lock;
      if (replay.race!=v.race) { replay=ReplayState{}; replay.race=v.race; }
      replay.visible=false;
      if (!room.ghosts || !v.race || replay.finishMs) return;
    }
    if (*at<int*>(0x925E90)!=6) return;
    auto rs=*at<char**>(RaceStatus);
    auto menu=*at<char**>(0x91CF90);
    if (!menu || !liveGrid(rs) || field<int>(rs,0x1964)!=1) return;
    auto list=*at<void***>(0x92CD7C);
    int count=*at<int*>(0x92CD84);
    for(int i=0;list && i<count && count<=64;++i) {
        void* vehicle=list[i];
        if (!vehicle || field<uintptr_t>(vehicle,0)!=0x8AA828 ||
            method<int(__thiscall*)(void*)>(vehicle,22)(vehicle)!=0) continue;
        void* sim=method<GetObject>(vehicle,1)(vehicle);
        if (!sim) return;
        auto racer=at<char*(__thiscall*)(void*,void*)>(0x5E8B20)(rs,sim);
        if (!racer) return;
        int slot=field<int>(racer,0x0c);
        if (slot<0 || slot>=field<int>(rs,0x1958) || racer!=rs+0x18+slot*0x194) return;
        bool running=field<unsigned char>(racer,0x154)!=0, finished=field<unsigned char>(racer,0x21)!=0;
        unsigned track=field<unsigned>(menu,0x18C);
        if (!track) return;
        Locked lock;
        if (room.race!=v.race || replay.race!=v.race) return;
        if (!replay.course[0]) {
            unsigned rules=field<unsigned char>(menu,0x190) | (field<unsigned char>(menu,0x191)<<8) |
                           (field<unsigned char>(menu,0x192)<<16);
            sprintf_s(replay.course,"%08X-%08X-%08X",track,field<unsigned>(menu,0x168),rules);
            logLine("Race %d: course %s, driver %d",v.race,replay.course,slot);
        }
        if (!running && !finished) return;
        float seconds=at<float(__thiscall*)(void*)>(0x5DDEC0)(racer+0x14C);
        if (!isfinite(seconds) || seconds<0 || seconds>3600) return;
        unsigned ms=unsigned(seconds*1000+.5f);
        replay.clock=ms; replay.visible=running && !finished;
        replay.playerKnown=false;
        auto& frames=replay.recording;
        bool due=!replay.uploadFailed && frames.size()<ReplayLimit &&
                 (frames.empty() || finished || ms>=frames.back().ms+200);
        if (!due && !replay.count) return;
        void* obj=field<void*>(vehicle,4);
        auto rb=obj?at<void*(__thiscall*)(void*,unsigned)>(0x5D59F0)(obj,0x4039F0):nullptr;
        if (!rb) return;
        Car car{}; if (!readCar({rb,reinterpret_cast<unsigned char*>(racer)},car)) return;
        memcpy(replay.player,car.pos,sizeof(replay.player));
        replay.playerKnown=true;
        if (!due) return;
        if (frames.empty() || ms>frames.back().ms) {
            ReplayPose sample{ms}; memcpy(sample.pos,car.pos,12); memcpy(sample.q,car.rotation,16);
            frames.push_back(sample);
            if (frames.size()==1) logLine("Race %d: recording started at %u ms",v.race,ms);
        }
        if (finished && frames.size()>1 && ms>=1000) replay.finishMs=ms;
        return;
    }
}

struct GhostIdentity { char name[64]; int slot; unsigned opacity; };
static bool continuousSegment(const ReplayPose& a,const ReplayPose& b) {
    const unsigned dt=b.ms-a.ms;
    if (!dt || dt>500) return false;
    float d=0;
    for (int j=0;j<3;++j) {
        float delta=b.pos[j]-a.pos[j];
        d+=delta*delta;
    }
    float limit=2.f+.16f*dt;
    return d<=limit*limit;
}
static float ghostSlope(float left,float right) {
    return left*right>0 ? 2.f*left*right/(left+right) : 0.f;
}
static void ghostPosition(const ReplayPose* prev,const ReplayPose& a,const ReplayPose& b,
                          const ReplayPose* next,float t,float* pos) {
    const float dt=float(b.ms-a.ms);
    for(int j=0;j<3;++j) {
        const float delta=b.pos[j]-a.pos[j];
        float start=delta,end=delta;
        if(prev) start=ghostSlope((a.pos[j]-prev->pos[j])*dt/(a.ms-prev->ms),delta);
        if(next) end=ghostSlope(delta,(next->pos[j]-b.pos[j])*dt/(next->ms-b.ms));
        pos[j]=a.pos[j]+t*(delta+(1-t)*((1-t)*(start-delta)+t*(delta-end)));
    }
}
int currentGhosts(int race,ReplayPose* result,GhostIdentity* authors=nullptr) {
    Locked lock;
    if (race!=replay.race || !replay.visible) return 0;
    int n=0;
    for (int i=0;i<replay.count;++i) {
        const auto& poses=replay.best[i].poses;
        if (poses.size()<2 || replay.clock<poses.front().ms || replay.clock>poses.back().ms) continue;
        auto hi=std::lower_bound(poses.begin()+1,poses.end(),replay.clock,
                            [](const ReplayPose& a,unsigned t){return a.ms<t;});
        const ReplayPose& a=hi[-1]; const ReplayPose& b=*hi;
        if (!continuousSegment(a,b) && replay.clock!=a.ms && replay.clock!=b.ms) continue;
        float t=float(replay.clock-a.ms)/(b.ms-a.ms);
        if (authors) { strcpy_s(authors[n].name,replay.best[i].name); authors[n].slot=i; }
        ReplayPose& r=result[n++];
        r.ms=replay.clock;
        const auto* prev=hi>poses.begin()+1 && continuousSegment(hi[-2],a)?&hi[-2]:nullptr;
        const auto* next=hi+1!=poses.end() && continuousSegment(b,hi[1])?&hi[1]:nullptr;
        ghostPosition(prev,a,b,next,t,r.pos);
        if (authors) {
            float distance=10.f;
            if (replay.playerKnown) {
                const float* car=replay.player;
                float d=0;
                for(int j=0;j<3;++j) d+=(r.pos[j]-car[j])*(r.pos[j]-car[j]);
                distance=sqrtf(d);
            }
            authors[n-1].opacity=unsigned(32+72*(std::min)(1.f,(std::max)(0.f,(distance-2.f)/5.f)));
        }
        float dot=0,len=0;
        for(int j=0;j<4;++j) dot+=a.q[j]*b.q[j];
        for(int j=0;j<4;++j) {
            r.q[j]=a.q[j]*(1-t)+(dot<0?-b.q[j]:b.q[j])*t;
            len+=r.q[j]*r.q[j];
        }
        float inv=1/sqrtf(len); for(float& axis:r.q) axis*=inv;
    }
    return n;
}

#include "ghost-car.inl"
#include "ghost-name.inl"

static D3DMATRIX ghostWorld(const ReplayPose& pose) {
    const float x=pose.q[0], y=pose.q[1], z=pose.q[2], w=pose.q[3];

    D3DMATRIX m{};
    m._11=2*(x*z-y*w); m._12=-(1-2*(y*y+z*z)); m._13=2*(x*y+z*w);
    m._21=2*(y*z+x*w); m._22=-2*(x*y-z*w); m._23=1-2*(x*x+z*z);
    m._31=1-2*(x*x+y*y); m._32=-2*(x*z+y*w); m._33=2*(y*z-x*w);
    m._41=pose.pos[2]; m._42=-pose.pos[0]; m._43=pose.pos[1]; m._44=1;
    return m;
}
static void projectGhost(const GhostMesh& mesh,const D3DMATRIX& world,const D3DMATRIX& vp,
                         const D3DVIEWPORT9& rect,unsigned opacity,std::vector<NameVertex>& out,
                         std::vector<WORD>& triangles) {
    D3DMATRIX m{};
    for (int i=0;i<4;i++) for (int j=0;j<4;j++) for(int k=0;k<4;k++)
        m.m[i][j]+=world.m[i][k]*vp.m[k][j];
    out.resize(mesh.vertices.size());
    triangles.clear();
    triangles.reserve(mesh.indices.size());
    for (size_t i=0;i<out.size();++i) {
        const auto& v=mesh.vertices[i];
        auto& p=out[i];
        p={};
        const float w=v.x*m._14+v.y*m._24+v.z*m._34+m._44;
        if (!(w>.1f && w<500.f)) continue;
        const float x=(v.x*m._11+v.y*m._21+v.z*m._31+m._41)/w;
        const float y=(v.x*m._12+v.y*m._22+v.z*m._32+m._42)/w;
        const float z=(v.x*m._13+v.y*m._23+v.z*m._33+m._43)/w;
        if (!(fabsf(x)<8 && fabsf(y)<8 && z>=0 && z<=1)) continue;
        p={rect.X+(1+x)*rect.Width*.5f-.5f,rect.Y+(1-y)*rect.Height*.5f-.5f,
           rect.MinZ+z*(rect.MaxZ-rect.MinZ),1.f/w,(v.color&0xffffff)|(opacity<<24)};
    }
    for(size_t i=0;i+2<mesh.indices.size();i+=3) {
        auto t=mesh.indices.data()+i;
        if(out[t[0]].w && out[t[1]].w && out[t[2]].w)
            triangles.insert(triangles.end(),t,t+3);
    }
}
static void rasterGhost(const std::vector<NameVertex>& points,const std::vector<WORD>& indices,
                        const D3DVIEWPORT9& rect,std::vector<NameVertex>& batch) {
    constexpr int limit=384;
    struct Pixel { float z; DWORD color; };
    static std::vector<Pixel> pixels;
    float left=float(rect.X+rect.Width),top=float(rect.Y+rect.Height),right=float(rect.X),bottom=float(rect.Y);
    for (WORD i:indices) {
        const auto& p=points[i];
        left=(std::min)(left,p.x); right=(std::max)(right,p.x);
        top=(std::min)(top,p.y); bottom=(std::max)(bottom,p.y);
    }
    left=(std::max)(float(rect.X),floorf(left)); top=(std::max)(float(rect.Y),floorf(top));
    right=(std::min)(float(rect.X+rect.Width),ceilf(right));
    bottom=(std::min)(float(rect.Y+rect.Height),ceilf(bottom));
    if(right<=left || bottom<=top) return;
    const float step=(std::max)(1.f,(std::max)(right-left,bottom-top)/limit);
    const int width=(std::min)(limit,int(ceilf((right-left)/step)));
    const int height=(std::min)(limit,int(ceilf((bottom-top)/step)));
    pixels.assign(width*height,Pixel{2.f,0});
    for(size_t i=0;i+2<indices.size();i+=3) {
        const auto& a=points[indices[i]];
        const auto& b=points[indices[i+1]];
        const auto& c=points[indices[i+2]];
        const float bx=b.x-a.x,by=b.y-a.y,cx=c.x-a.x,cy=c.y-a.y;
        const float area=bx*cy-cx*by;
        if(fabsf(area)<.0001f) continue;
        const float inv=1.f/area;
        int x0=(std::max)(0,int(((std::min)({a.x,b.x,c.x})-left)/step));
        int x1=(std::min)(width-1,int(((std::max)({a.x,b.x,c.x})-left)/step));
        int y0=(std::max)(0,int(((std::min)({a.y,b.y,c.y})-top)/step));
        int y1=(std::min)(height-1,int(((std::max)({a.y,b.y,c.y})-top)/step));
        for(int y=y0;y<=y1;++y) {
            const float dy=top+(y+.5f)*step-a.y;
            for(int x=x0;x<=x1;++x) {
                const float dx=left+(x+.5f)*step-a.x;
                float u=(dx*cy-dy*cx)*inv,v=(dy*bx-dx*by)*inv;
                if(u<0 || v<0 || u+v>1) continue;
                float z=a.z+u*(b.z-a.z)+v*(c.z-a.z);
                auto& dest=pixels[y*width+x];
                if(z<dest.z) dest={z,a.color};
            }
        }
    }
    for(int y=0;y<height;++y) for(int x=0;x<width;) {
        const int start=x;
        DWORD color=pixels[y*width+x++].color;
        while(x<width && pixels[y*width+x].color==color) ++x;
        if(color) labelQuad(batch,left+start*step,top+y*step,(x-start)*step,step,0,color);
    }
}

static bool renderGhosts(IDirect3DDevice9* dev,const D3DMATRIX* matrices,const ReplayPose* poses,
                         const GhostIdentity* authors,int count,bool overlay=false) {
    static const GhostMesh mesh=loadGhostMesh();
    static GhostName names[3];
    static std::vector<NameVertex> labels,projected;
    static std::vector<WORD> indices;
    static bool logged=false;
    if(!logged) {
        logged=true;
        logLine("Ghost renderer: %u vertices, %u triangles",unsigned(mesh.vertices.size()),unsigned(mesh.indices.size()/3));
    }
    labels.clear();
    D3DVIEWPORT9 viewport{};
    if (FAILED(dev->GetViewport(&viewport))) return false;
    bool drawn=false;
    IDirect3DStateBlock9* saved=nullptr;
    if (FAILED(dev->CreateStateBlock(D3DSBT_ALL,&saved))) return false;
    if (SUCCEEDED(saved->Capture())) {
        dev->SetVertexShader(nullptr); dev->SetPixelShader(nullptr);
        dev->SetStreamSourceFreq(0,1);
        dev->SetFVF(D3DFVF_XYZRHW|D3DFVF_DIFFUSE); dev->SetTexture(0,nullptr);
        dev->SetRenderState(D3DRS_CLIPPLANEENABLE,0);
        dev->SetRenderState(D3DRS_FILLMODE,D3DFILL_SOLID);
        dev->SetRenderState(D3DRS_SEPARATEALPHABLENDENABLE,FALSE);
        dev->SetRenderState(D3DRS_MULTISAMPLEMASK,0xffffffff);
        dev->SetRenderState(D3DRS_DEPTHBIAS,0);
        dev->SetRenderState(D3DRS_SLOPESCALEDEPTHBIAS,0);
        dev->SetTextureStageState(0,D3DTSS_COLOROP,D3DTOP_SELECTARG1);
        dev->SetTextureStageState(0,D3DTSS_COLORARG1,D3DTA_DIFFUSE);
        dev->SetTextureStageState(0,D3DTSS_ALPHAOP,D3DTOP_SELECTARG1);
        dev->SetTextureStageState(0,D3DTSS_ALPHAARG1,D3DTA_DIFFUSE);
        dev->SetTextureStageState(1,D3DTSS_COLOROP,D3DTOP_DISABLE);
        dev->SetRenderState(D3DRS_LIGHTING,FALSE); dev->SetRenderState(D3DRS_FOGENABLE,FALSE);
        dev->SetRenderState(D3DRS_CULLMODE,D3DCULL_NONE);
        dev->SetRenderState(D3DRS_STENCILENABLE,FALSE); dev->SetRenderState(D3DRS_SCISSORTESTENABLE,FALSE);
        dev->SetRenderState(D3DRS_ZENABLE,TRUE); dev->SetRenderState(D3DRS_ZFUNC,D3DCMP_LESSEQUAL);
        dev->SetRenderState(D3DRS_ZWRITEENABLE,TRUE); dev->SetRenderState(D3DRS_ALPHATESTENABLE,FALSE);
        dev->SetRenderState(D3DRS_ALPHABLENDENABLE,TRUE); dev->SetRenderState(D3DRS_BLENDOP,D3DBLENDOP_ADD);
        dev->SetRenderState(D3DRS_SRCBLEND,D3DBLEND_SRCALPHA); dev->SetRenderState(D3DRS_DESTBLEND,D3DBLEND_INVSRCALPHA);
        dev->SetRenderState(D3DRS_COLORWRITEENABLE,7);
        for(int i=0;i<count;++i) {
            D3DMATRIX world=ghostWorld(poses[i]);
            projectGhost(mesh,world,matrices[2],viewport,authors[i].opacity,projected,indices);
            if (overlay) {
                rasterGhost(projected,indices,viewport,labels);
            } else if (!indices.empty()) {
                auto draw=[&]() {
                    return dev->DrawIndexedPrimitiveUP(D3DPT_TRIANGLELIST,0,UINT(projected.size()),UINT(indices.size()/3),
                        indices.data(),D3DFMT_INDEX16,projected.data(),sizeof(NameVertex));
                };
                dev->SetRenderState(D3DRS_COLORWRITEENABLE,0);
                dev->SetRenderState(D3DRS_ZWRITEENABLE,TRUE);
                dev->SetRenderState(D3DRS_ZFUNC,D3DCMP_LESSEQUAL);
                HRESULT hr=draw();
                dev->SetRenderState(D3DRS_COLORWRITEENABLE,7);
                dev->SetRenderState(D3DRS_ZWRITEENABLE,FALSE);
                if(SUCCEEDED(hr)) {
                    dev->SetRenderState(D3DRS_ZFUNC,D3DCMP_EQUAL);
                    hr=draw();
                    if (SUCCEEDED(hr)) drawn=true;
                }
                static HRESULT last=D3D_OK;
                if (hr!=last) { logLine("Ghost draw: %08x",unsigned(hr)); last=hr; }
            }
            addGhostName(labels,names[authors[i].slot],authors[i].name,world,matrices[2],viewport);
        }
        if (!labels.empty()) {
            if (overlay) dev->SetRenderState(D3DRS_ZENABLE,FALSE);
            dev->SetRenderState(D3DRS_ZFUNC,D3DCMP_LESSEQUAL);
            dev->SetRenderState(D3DRS_ZWRITEENABLE,FALSE);
            for(size_t off=0;off<labels.size();off+=30000) {
                size_t n=(std::min)(size_t(30000),labels.size()-off);
                if(SUCCEEDED(dev->DrawPrimitiveUP(D3DPT_TRIANGLELIST,UINT(n/3),labels.data()+off,sizeof(NameVertex))))
                    drawn=true;
            }
        }
        saved->Apply();
    }
    saved->Release();
    return drawn;
}

bool drawReplayCars(IDirect3DDevice9* dev,int race,bool overlay) {
    ReplayPose poses[3]; GhostIdentity authors[3]{};
    int count=currentGhosts(race,poses,authors);
    auto matrices=*at<D3DMATRIX**>(0x919650);
    if (!count || !matrices || !*at<unsigned char*>(0x919658) || !dev) return false;
    static int lastRace;
    if (race!=lastRace) {
        lastRace=race;
        logLine("Race %d: first ghost frame, %d cars, overlay=%d",race,count,overlay);
    }
    return renderGhosts(dev,matrices,poses,authors,count,overlay);
}
