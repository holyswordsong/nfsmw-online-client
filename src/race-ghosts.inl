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
    if (!rs || !menu || field<int>(rs,0x1964)!=1 || field<int>(rs,0x1960)!=1) return;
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
        bool running=field<unsigned char>(racer,0x154)!=0, finished=field<unsigned char>(racer,0x21)!=0;
        unsigned track=field<unsigned>(menu,0x18C);
        if (!track) return;
        Locked lock;
        if (room.race!=v.race || replay.race!=v.race) return;
        if (!replay.course[0]) {
            unsigned rules=field<unsigned char>(menu,0x190) | (field<unsigned char>(menu,0x191)<<8) |
                           (field<unsigned char>(menu,0x192)<<16);
            sprintf_s(replay.course,"%08X-%08X-%08X",track,field<unsigned>(menu,0x168),rules);
        }
        if (!running && !finished) return;
        float seconds=at<float(__thiscall*)(void*)>(0x5DDEC0)(racer+0x14C);
        if (!isfinite(seconds) || seconds<0 || seconds>3600) return;
        unsigned ms=unsigned(seconds*1000+.5f);
        replay.clock=ms; replay.visible=running && !finished;
        auto& frames=replay.recording;
        if (replay.uploadFailed || frames.size()>=ReplayLimit) return;
        if (!frames.empty() && !finished && ms<frames.back().ms+200) return;
        if (frames.empty() || ms>frames.back().ms) {
            void* obj=field<void*>(vehicle,4);
            auto rb=obj?at<void*(__thiscall*)(void*,unsigned)>(0x5D59F0)(obj,0x4039F0):nullptr;
            if (!rb) return;
            Car car{}; if (!readCar({rb,reinterpret_cast<unsigned char*>(racer)},car)) return;
            ReplayPose sample{ms}; memcpy(sample.pos,car.pos,12); memcpy(sample.q,car.rotation,16);
            frames.push_back(sample);
        }
        if (finished && frames.size()>1 && ms>=1000) replay.finishMs=ms;
        return;
    }
}

struct GhostIdentity { char name[64]; int slot; };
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
        float t=float(replay.clock-a.ms)/(b.ms-a.ms);
        if (authors) { strcpy_s(authors[n].name,replay.best[i].name); authors[n].slot=i; }
        ReplayPose& r=result[n++];
        for(int j=0;j<3;++j) r.pos[j]=a.pos[j]+(b.pos[j]-a.pos[j])*t;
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
static void renderGhosts(IDirect3DDevice9* dev,const D3DMATRIX* matrices,const ReplayPose* poses,
                         const GhostIdentity* authors,int count) {
    static const GhostMesh mesh=loadGhostMesh();
    static GhostName names[3];
    static std::vector<NameVertex> labels;
    labels.clear();
    D3DVIEWPORT9 viewport{};
    if (FAILED(dev->GetViewport(&viewport))) return;
    IDirect3DStateBlock9* saved=nullptr;
    if (FAILED(dev->CreateStateBlock(D3DSBT_ALL,&saved))) return;
    if (SUCCEEDED(saved->Capture())) {
        D3DMATRIX identity{}; identity._11=identity._22=identity._33=identity._44=1;
        dev->SetVertexShader(nullptr); dev->SetPixelShader(nullptr);
        dev->SetFVF(D3DFVF_XYZ|D3DFVF_DIFFUSE); dev->SetTexture(0,nullptr);
        dev->SetTransform(D3DTS_WORLD,&identity); dev->SetTransform(D3DTS_VIEW,matrices);
        dev->SetTransform(D3DTS_PROJECTION,matrices+1);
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
        dev->SetRenderState(D3DRS_COLORWRITEENABLE,15);
        for(int i=0;i<count;++i) {
            D3DMATRIX world=ghostWorld(poses[i]); dev->SetTransform(D3DTS_WORLD,&world);
            if (!mesh.indices.empty())
                dev->DrawIndexedPrimitiveUP(D3DPT_TRIANGLELIST,0,UINT(mesh.vertices.size()),UINT(mesh.indices.size()/3),
                    mesh.indices.data(),D3DFMT_INDEX16,mesh.vertices.data(),sizeof(GhostVertex));
            addGhostName(labels,names[authors[i].slot],authors[i].name,world,matrices[2],viewport);
        }
        if (!labels.empty()) {
            dev->SetFVF(D3DFVF_XYZRHW|D3DFVF_DIFFUSE);
            dev->SetRenderState(D3DRS_ZWRITEENABLE,FALSE);
            dev->DrawPrimitiveUP(D3DPT_TRIANGLELIST,UINT(labels.size()/3),labels.data(),sizeof(NameVertex));
        }
        saved->Apply();
    }
    saved->Release();
}

void drawReplayCars(IDirect3DDevice9* dev,int race) {
    ReplayPose poses[3]; GhostIdentity authors[3]{};
    int count=currentGhosts(race,poses,authors);
    auto matrices=*at<D3DMATRIX**>(0x919650);
    if (count && matrices && *at<unsigned char*>(0x919658))
        renderGhosts(dev,matrices,poses,authors,count);
}
