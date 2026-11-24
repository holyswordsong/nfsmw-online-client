struct GhostVertex { float x,y,z; DWORD color; };
struct GhostMesh { std::vector<GhostVertex> vertices; std::vector<WORD> indices; };
struct AssetChunk { size_t begin,end; unsigned id; };
static unsigned assetWord(const std::vector<BYTE>& file,size_t offset) {
    unsigned word; memcpy(&word,file.data()+offset,4); return word;
}
static bool nextChunk(const std::vector<BYTE>& file,size_t& cursor,size_t end,AssetChunk& chunk) {
    if (end-cursor<8) return false;
    chunk.id=assetWord(file,cursor);
    size_t size=assetWord(file,cursor+4);
    chunk.begin=cursor+8;
    if (size>end-chunk.begin) return false;
    cursor=chunk.end=chunk.begin+size;
    return true;
}
static size_t alignAsset(size_t n,size_t alignment) {return (n+alignment-1)&~(alignment-1);}
static const char* assetString(const std::vector<BYTE>& file,size_t start,size_t end) {
    if (start>=end || !memchr(file.data()+start,0,end-start)) return "";
    return reinterpret_cast<const char*>(file.data()+start);
}
static DWORD carPaint(const char* material,float nx,float ny,float nz) {
    unsigned rgb=0x99bdde;
    if (strstr(material,"WINDOW")) rgb=0x33576b;
    else if (strstr(material,"BRAKELIGHT") && !strstr(material,"MOLD")) rgb=0xe53229;
    else if (strstr(material,"HEADLIGHT") && !strstr(material,"MOLD")) rgb=0xe2f2ff;
    else if (strstr(material,"SILVER") || strstr(material,"CHROME") || strstr(material,"BADGING")) rgb=0xd9e4ee;
    else if (strstr(material,"TIRE") || strstr(material,"INTERIOR") || strstr(material,"BLACK") ||
             strstr(material,"PLASTIC") || strstr(material,"BOTTOM") || strstr(material,"MOLD")) rgb=0x25303a;
    else if (strstr(material,"CARBON")) rgb=0x414e5b;
    float light=.63f+.36f*(std::max)(0.f,.35f*nx+.44f*ny+.82f*nz);
    return D3DCOLOR_ARGB(215,int((rgb>>16)*light),int(((rgb>>8)&255)*light),int((rgb&255)*light));
}
static bool appendExteriorPart(const std::vector<BYTE>& file,const AssetChunk& object,GhostMesh& mesh) {
    AssetChunk child{},plat{},materials{},indices{},vertices{};
    const char* part="";
    for(size_t p=object.begin;nextChunk(file,p,object.end,child);) {
        if (child.id==0x134011) part=assetString(file,alignAsset(child.begin,16)+160,child.end);
        if (child.id==0x80134100) plat=child;
    }
    constexpr char prefix[]="BMWM3GTR_KIT00_";
    size_t length=strlen(part);
    if (strncmp(part,prefix,sizeof(prefix)-1) || length<2 || strcmp(part+length-2,"_B") ||
        strstr(part,"DAMAGE") || strstr(part,"DECAL") || strstr(part,"_BRAKE_B")) return true;
    bool wheels=strstr(part,"FRONT_TIRE")!=nullptr;
    std::vector<const char*> names;
    for(size_t p=plat.begin;nextChunk(file,p,plat.end,child);) {
        if (child.id==0x134b01) {if(vertices.end) return false; vertices=child;}
        if (child.id==0x134b02) materials=child;
        if (child.id==0x134b03) indices=child;
        if (child.id==0x134c02) names.push_back(assetString(file,child.begin,child.end));
    }
    size_t mat=alignAsset(materials.begin,16),vb=alignAsset(vertices.begin,128),ib=alignAsset(indices.begin,16);
    if (mat>materials.end || vb>vertices.end || ib>indices.end ||
        (materials.end-mat)!=104*names.size() || !names.size()) return false;
    size_t nv=(vertices.end-vb)/36, ni=0;
    for(size_t m=0;m<names.size();++m) ni+=3ULL*assetWord(file,mat+m*104+64);
    if (ni>(indices.end-ib)/2 || (vertices.end-vb)%36) return false;
    unsigned copies=wheels?4:1;
    if (!nv || !ni || ni%3 || mesh.vertices.size()+nv*copies>65535) return false;
    for(unsigned copy=0;copy<copies;++copy) {
        size_t base=mesh.vertices.size(),v=0;
        for(size_t m=0;m<names.size();++m) {
            size_t n=assetWord(file,mat+m*104+60);
            if (n>nv-v) return false;
            for(size_t end=v+n;v<end;++v) {
                float xyz[6]; memcpy(xyz,file.data()+vb+v*36,sizeof(xyz));
                for(float f:xyz) if (!isfinite(f) || fabsf(f)>12) return false;
                if (wheels) {
                    xyz[0]+=(copy<2?1.60f:-1.12f);
                    xyz[1]-=.90f;
                    if (copy&1) {xyz[1]=-xyz[1];xyz[4]=-xyz[4];}
                    xyz[2]+=.19f;
                }
                mesh.vertices.push_back({-xyz[1],xyz[2]-.26f,xyz[0],carPaint(names[m],xyz[3],xyz[4],xyz[5])});
            }
        }
        if (v!=nv) return false;
        for(size_t i=0;i<ni;i++) {
            WORD index; memcpy(&index,file.data()+ib+i*2,2);
            if (index>=nv) return false;
            mesh.indices.push_back(WORD(base+index));
        }
    }
    return true;
}
static GhostMesh loadGhostMesh() {
    wchar_t path[MAX_PATH];
    if (!GetModuleFileNameW(nullptr,path,MAX_PATH) || !wcsrchr(path,L'\\')) return {};
    auto tail=wcsrchr(path,L'\\')+1;
    if(wcscpy_s(tail,_countof(path)-(tail-path),L"CARS\\BMWM3GTR\\GEOMETRY.BIN")) return {};
    FILE* fp=nullptr;
    if (_wfopen_s(&fp,path,L"rb") || !fp) return {};
    fseek(fp,0,SEEK_END); long size=ftell(fp); rewind(fp);
    std::vector<BYTE> file(size>0 && size<=32*1024*1024?size:0);
    size_t read=fread(file.data(),1,file.size(),fp); fclose(fp);
    GhostMesh mesh; size_t cursor=0; AssetChunk root{},obj{};
    if (read!=file.size() || !nextChunk(file,cursor,file.size(),root) || root.id!=0x80134000) return {};
    for(size_t p=root.begin;nextChunk(file,p,root.end,obj);)
        if(obj.id==0x80134010 && !appendExteriorPart(file,obj,mesh)) return {};
    return mesh;
}
