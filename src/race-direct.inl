static bool directEnabled() {
    char ini[MAX_PATH];
    strcpy_s(ini,logPath);
    char* slash=strrchr(ini,'\\');
    if(!slash || sizeof(ini)-size_t(slash-ini)<sizeof("\\nfsmw-online.ini")) return true;
    strcpy_s(slash,sizeof(ini)-size_t(slash-ini),"\\nfsmw-online.ini");
    return GetPrivateProfileIntA("Server","DirectUDP",1,ini)!=0;
}

struct DirectLink {
    sockaddr_in endpoint;
    BYTE key[16];
    DWORD sent,highest,probe,lastProbe,lastReply,rtt;
    uint64_t window;
    int streak;
    bool active;
};
static DirectLink links[GridLimit]{};
static SOCKET directSocket=INVALID_SOCKET;
static BCRYPT_ALG_HANDLE directHash=nullptr;
static DWORD registration;
static void closeDirect() {
    if(directSocket!=INVALID_SOCKET) closesocket(directSocket);
    if(directHash) BCryptCloseAlgorithmProvider(directHash,0);
    directSocket=INVALID_SOCKET;
    directHash=nullptr;
    SecureZeroMemory(links,sizeof(links));
    registration=0;
}
static bool directReady(int i,DWORD now) {
    return links[i].active && now-links[i].lastReply<500 && (receivedPeers&(1u<<i));
}
static void readDirect(const char* body,int game,unsigned uid) {
    char ip[24],key[40];
    int port=number(body,"DPORT");
    DirectLink link{};
    DWORD n=16;
    unsigned a,b,c,d;
    if(port<1024 || port>65535 || !value(body,"DHOST",ip,sizeof(ip)) ||
       sscanf_s(ip,"%3u.%3u.%3u.%3u",&a,&b,&c,&d)!=4 ||
       !a || a>=224 || b>255 || c>255 || d>255 ||
       !value(body,"DKEY",key,sizeof(key)) || strlen(key)!=32 ||
       !CryptStringToBinaryA(key,32,CRYPT_STRING_HEXRAW,link.key,&n,nullptr,nullptr) || n!=16) return;
    link.endpoint.sin_family=AF_INET;
    link.endpoint.sin_port=htons(u_short(port));
    link.endpoint.sin_addr.s_addr=htonl((a<<24)|(b<<16)|(c<<8)|d);
    AcquireSRWLockExclusive(&routeLock);
    if(routes.local && routes.game==game && directSocket!=INVALID_SOCKET) {
        for(int i=0;i<routes.count;++i)
            if(routes.peers[i]==uid && memcmp(links[i].key,link.key,16)) links[i]=link;
    }
    ReleaseSRWLockExclusive(&routeLock);
}
static bool signDirect(DirectLink& link,BYTE* packet,int length,BYTE* digest) {
    BCRYPT_HASH_HANDLE hash=nullptr;
    if(BCryptCreateHash(directHash,&hash,nullptr,0,link.key,16,0)<0) return false;
    bool ok=BCryptHashData(hash,packet,length,0)>=0 && BCryptFinishHash(hash,digest,32,0)>=0;
    BCryptDestroyHash(hash);
    return ok;
}
struct DirectFrame {
    BYTE magic[4];
    DWORD uid,seq;
    BYTE kind,channel;
    uint16_t port;
    DWORD echo;
    BYTE payload[MaxRaceData+16];
};
static_assert(offsetof(DirectFrame,payload)==20);
static bool emitDirect(DirectLink& link,BYTE kind,DWORD echo,const RaceMessage* msg=nullptr) {
    DirectFrame frame{{'M','W','D','1'},routes.local,++link.sent,kind,0,0,echo,{}};
    int size=msg?msg->size:0;
    if(msg) {
        frame.port=msg->port;
        frame.channel=BYTE(msg->channel);
        memcpy(frame.payload,msg->data,size);
    }
    BYTE digest[32];
    if(!signDirect(link,reinterpret_cast<BYTE*>(&frame),20+size,digest)) return false;
    memcpy(frame.payload+size,digest,16);
    return sendto(directSocket,reinterpret_cast<const char*>(&frame),36+size,0,
                  reinterpret_cast<const sockaddr*>(&link.endpoint),sizeof(sockaddr_in))==36+size;
}
static bool sendDirect(int i,const RaceMessage& msg) {
    if(!directReady(i,GetTickCount()) || (msg.channel==0 && msg.size==8)) return false;
    return emitDirect(links[i],2,0,&msg);
}
static bool acceptDirect(DirectLink& link,DirectFrame& frame,int size) {
    BYTE digest[32];
    if(!frame.seq || !signDirect(link,reinterpret_cast<BYTE*>(&frame),20+size,digest)) return false;
    unsigned diff=0;
    for(int j=0;j<16;++j) diff|=digest[j]^frame.payload[size+j];
    if(diff) return false;
    if(frame.seq>link.highest) {
        DWORD jump=frame.seq-link.highest;
        link.window=jump>=64?1:(link.window<<jump)|1;
        link.highest=frame.seq;
    } else {
        DWORD back=link.highest-frame.seq;
        if(back>=64 || ((link.window>>back)&1)) return false;
        link.window|=uint64_t(1)<<back;
    }
    return true;
}
static void registerDirect(const BYTE* cookie) {
    BYTE packet[43]={'M','W','R','1'};
    memcpy(packet+4,routes.key,16);
    packet[26]=2;
    if(cookie) memcpy(packet+27,cookie,16);
    sendto(directSocket,reinterpret_cast<const char*>(packet),sizeof(packet),0,
           reinterpret_cast<const sockaddr*>(&routes.server),sizeof(RaceAddress));
}
static void drainDirect(DWORD now) {
    for(int count=0;count<64;++count) {
        DirectFrame frame{};
        sockaddr_in from{};
        int len=sizeof(from);
        int n=recvfrom(directSocket,reinterpret_cast<char*>(&frame),sizeof(frame),0,
                       reinterpret_cast<sockaddr*>(&from),&len);
        if(n<0) break;
        if(n==20 && !memcmp(&frame,"MWC1",4) && !memcmp(&from,&routes.server,8)) {
            registerDirect(reinterpret_cast<BYTE*>(&frame)+4);
            continue;
        }
        if(n<36 || memcmp(frame.magic,"MWD1",4) || frame.channel>1) continue;
        for(int i=0;i<routes.count;++i) {
            DirectLink& link=links[i];
            if(routes.peers[i]!=frame.uid || memcmp(&from,&link.endpoint,8) ||
               !acceptDirect(link,frame,n-36)) continue;
            if(frame.kind==0 && n==36) {
                emitDirect(link,1,frame.seq);
            } else if(frame.kind==1 && n==36 && link.probe && frame.echo==link.probe) {
                link.probe=0;
                link.rtt=now-link.lastProbe;
                if(link.rtt<200) {
                    link.lastReply=now;
                    if(link.streak<3) ++link.streak;
                    if(link.streak==3 && !link.active) {
                        link.active=true;
                        logLine("Room %d: UDP driver %u (%lu ms)",routes.game,frame.uid,link.rtt);
                    }
                } else link.streak=0;
            } else if(frame.kind==2 && n>36 && frame.port) {
                RaceMessage msg{frame.uid,n-36,frame.channel,frame.port,{}};
                memcpy(msg.data,frame.payload,msg.size);
                raceIn[msg.channel].push(msg);
            }
            break;
        }
    }
}
static void pollDirect() {
    AcquireSRWLockExclusive(&routeLock);
    if(routes.local && routes.count) {
        DWORD now=GetTickCount();
        if(directSocket==INVALID_SOCKET && (!registration || now-registration>=4000)) {
            registration=now;
            u_long nonblocking=1;
            directSocket=socket(AF_INET,SOCK_DGRAM,IPPROTO_UDP);
            if(directSocket==INVALID_SOCKET || ioctlsocket(directSocket,FIONBIO,&nonblocking) ||
               BCryptOpenAlgorithmProvider(&directHash,BCRYPT_SHA256_ALGORITHM,nullptr,BCRYPT_ALG_HANDLE_HMAC_FLAG)<0) {
                closeDirect();
                registration=now;
            } else registerDirect(nullptr);
        }
        if(directSocket!=INVALID_SOCKET) {
            if(now-registration>=3000) {
                registration=now;
                registerDirect(nullptr);
            }
            drainDirect(now);
            for(int i=0;i<routes.count;++i) {
                DirectLink& link=links[i];
                if(!link.endpoint.sin_port) continue;
                if(link.active && now-link.lastReply>=500) {
                    link.active=false;
                    link.streak=0;
                    logLine("Room %d: TCP fallback driver %u",routes.game,routes.peers[i]);
                }
                if(now-link.lastProbe>=200) {
                    if(link.probe) link.streak=0;
                    link.lastProbe=now;
                    link.probe=emitDirect(link,0,0)?link.sent:0;
                }
            }
        }
    }
    ReleaseSRWLockExclusive(&routeLock);
}
