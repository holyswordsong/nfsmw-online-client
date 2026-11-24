#pragma comment(lib,"gdi32.lib")
struct TextSpan { int x,y,width; BYTE opacity; };
struct GhostName {
    char name[64]{};
    int width=0,height=0;
    std::vector<TextSpan> spans;
};

static void makeGhostName(GhostName& tag,const char* name) {
    tag={}; strcpy_s(tag.name,name);
    HDC dc=CreateCompatibleDC(nullptr);
    if (!dc) return;
    HFONT font=CreateFontW(-19,0,0,0,FW_SEMIBOLD,FALSE,FALSE,FALSE,DEFAULT_CHARSET,
        OUT_DEFAULT_PRECIS,CLIP_DEFAULT_PRECIS,ANTIALIASED_QUALITY,DEFAULT_PITCH,L"Segoe UI");
    auto oldFont=font?SelectObject(dc,font):nullptr;
    wchar_t wide[64]{};
    int length=MultiByteToWideChar(CP_ACP,0,name,-1,wide,_countof(wide))-1;
    SIZE size{};
    if(length>0 && GetTextExtentPoint32W(dc,wide,length,&size) && size.cx>0 && size.cx<2048 && size.cy>0 && size.cy<80) {
        BITMAPINFO info{}; auto& h=info.bmiHeader;
        h.biSize=sizeof(h); h.biWidth=size.cx; h.biHeight=-size.cy; h.biPlanes=1; h.biBitCount=32;
        void* pixels=nullptr; HBITMAP bitmap=CreateDIBSection(dc,&info,DIB_RGB_COLORS,&pixels,nullptr,0);
        if (bitmap && pixels) {
            auto oldBitmap=SelectObject(dc,bitmap); SetTextColor(dc,RGB(255,255,255)); SetBkColor(dc,0);
            TextOutW(dc,0,0,wide,length); GdiFlush();
            tag.width=size.cx;tag.height=size.cy;
            auto data=static_cast<DWORD*>(pixels);
            for(int y=0;y<size.cy;++y) for(int x=0;x<size.cx;) {
                int begin=x; BYTE alpha=BYTE(data[y*size.cx+x++]);
                while(x<size.cx && BYTE(data[y*size.cx+x])==alpha) ++x;
                if(alpha) tag.spans.push_back({begin,y,x-begin,alpha});
            }
            SelectObject(dc,oldBitmap);
        }
        if (bitmap) DeleteObject(bitmap);
    }
    if(oldFont) SelectObject(dc,oldFont);
    if(font) DeleteObject(font);
    DeleteDC(dc);
}
struct NameVertex {float x,y,z,w; DWORD color;};
static void labelQuad(std::vector<NameVertex>& batch,float x,float y,float w,float h,float depth,DWORD color) {
    NameVertex a{x-.5f,y-.5f,depth,1,color},b=a,c=a,d=a;
    b.x+=w;c.y+=h;d.x+=w;d.y+=h;
    batch.insert(batch.end(),{a,b,c,b,d,c});
}
static void addGhostName(std::vector<NameVertex>& batch,GhostName& tag,const char* name,
                         const D3DMATRIX& world,const D3DMATRIX& vp,const D3DVIEWPORT9& viewport) {
    if (!name[0]) return;

    float point[4]={world._41+1.38f*world._21,world._42+1.38f*world._22,world._43+1.38f*world._23,1};
    float clip[4]{};
    for(int j=0;j<4;++j) for(int k=0;k<4;++k) clip[j]+=point[k]*vp.m[k][j];
    if (!(clip[3]>.2f && clip[3]<180 && clip[2]>=0 && clip[2]<=clip[3] &&
          fabsf(clip[0])<clip[3] && fabsf(clip[1])<clip[3])) return;
    if (strcmp(tag.name,name)) makeGhostName(tag,name);
    if (tag.spans.empty()) return;
    float scale=(std::max)(.65f,(std::min)(2.f,viewport.Height/860.f));
    float x=viewport.X+(1+clip[0]/clip[3])*viewport.Width*.5f-tag.width*scale*.5f;
    float y=viewport.Y+(1-clip[1]/clip[3])*viewport.Height*.5f-tag.height*scale;
    float depth=viewport.MinZ+(viewport.MaxZ-viewport.MinZ)*clip[2]/clip[3];
    labelQuad(batch,x-4*scale,y-1*scale,(tag.width+8)*scale,(tag.height+2)*scale,depth,0xab101820);
    for(auto& s:tag.spans)
        labelQuad(batch,x+s.x*scale,y+s.y*scale,s.width*scale,scale,depth,D3DCOLOR_ARGB(s.opacity,250,252,255));
}
