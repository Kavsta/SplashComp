// bmpcmp: frame diff tool (stdlib only). BMP 24/32 bit.
//  bmpcmp pair A.bmp B.bmp [heat.ppm]          -> one line: max mean frac>0 >2 >4 >24 cells24 bbox
//  bmpcmp triple OFF1.bmp OFF2.bmp ON.bmp [heat.ppm] -> noise-masked comparison (mask = OFF1!=OFF2 dilated 6 px)
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cstdint>
#include <vector>
#include <string>
#include <algorithm>
struct Img { int w=0,h=0; std::vector<uint8_t> rgb; };  // 3 bytes per pixel, top-down
static bool load(const char* p, Img& im) {
    FILE* f = fopen(p, "rb"); if (!f) return false;
    std::vector<uint8_t> b; uint8_t buf[1<<16]; size_t n;
    while ((n = fread(buf,1,sizeof buf,f))>0) b.insert(b.end(),buf,buf+n); fclose(f);
    if (b.size()<54 || b[0]!='B'||b[1]!='M') return false;
    auto u32=[&](int o){return (uint32_t)b[o]|(uint32_t)b[o+1]<<8|(uint32_t)b[o+2]<<16|(uint32_t)b[o+3]<<24;};
    uint32_t off=u32(10); int w=(int)u32(18); int h=(int)u32(22); int bpp=b[28]|b[29]<<8;
    bool topdown=h<0; if(topdown)h=-h; if(bpp!=24&&bpp!=32) return false;
    int bytes=bpp/8; size_t stride=((size_t)w*bytes+3)&~3u;
    if (off+stride*h>b.size()) return false;
    im.w=w; im.h=h; im.rgb.resize((size_t)w*h*3);
    for(int y=0;y<h;y++){ int sy=topdown?y:h-1-y; const uint8_t*s=&b[off+stride*sy]; uint8_t*d=&im.rgb[(size_t)y*w*3];
        for(int x=0;x<w;x++){ d[x*3]=s[x*bytes+2]; d[x*3+1]=s[x*bytes+1]; d[x*3+2]=s[x*bytes]; } }
    return true;
}
static void heat(const char* path, const std::vector<uint8_t>& mx, int w, int h) { // block max over 4x4 -> ppm, log-ish colour
    if(!path) return; int bw=(w+3)/4,bh=(h+3)/4; std::vector<uint8_t> o((size_t)bw*bh*3);
    for(int by=0;by<bh;by++)for(int bx=0;bx<bw;bx++){ int m=0;
        for(int y=by*4;y<std::min(h,by*4+4);y++)for(int x=bx*4;x<std::min(w,bx*4+4);x++) m=std::max<int>(m,mx[(size_t)y*w+x]);
        uint8_t r=0,g=0,bl=0; if(m==0){r=g=bl=0;} else if(m<=2){bl=120;} else if(m<=4){bl=255;g=120;} else if(m<=12){g=255;r=255;} else if(m<=24){r=255;g=140;} else {r=255;g=0;bl=0; if(m>64){g=255;bl=255;}}
        uint8_t*d=&o[((size_t)by*bw+bx)*3]; d[0]=r;d[1]=g;d[2]=bl; }
    FILE*f=fopen(path,"wb"); fprintf(f,"P6\n%d %d\n255\n",bw,bh); fwrite(o.data(),1,o.size(),f); fclose(f);
}
int main(int argc,char**argv){
    if(argc<4) return 2; std::string mode=argv[1];
    Img a,b,c;
    if(mode=="pair"){
        if(!load(argv[2],a)||!load(argv[3],b)||a.w!=b.w||a.h!=b.h){puts("ERR load/size");return 1;}
        size_t n=(size_t)a.w*a.h; std::vector<uint8_t> mx(n); uint64_t sum=0,gt0=0,gt2=0,gt4=0,gt24=0; int mxall=0; int x0=a.w,y0=a.h,x1=-1,y1=-1;
        for(size_t i=0;i<n;i++){ int m=0; for(int k=0;k<3;k++){int d=abs((int)a.rgb[i*3+k]-(int)b.rgb[i*3+k]); sum+=d; m=std::max(m,d);} mx[i]=(uint8_t)m; mxall=std::max(mxall,m);
            if(m>0){gt0++; int x=i%a.w,y=i/a.w; x0=std::min(x0,x);x1=std::max(x1,x);y0=std::min(y0,y);y1=std::max(y1,y);} if(m>2)gt2++; if(m>4)gt4++; if(m>24)gt24++; }
        int cells=0; for(int by=0;by<a.h/8;by++)for(int bx=0;bx<a.w/8;bx++){ bool hit=false; for(int y=by*8;y<by*8+8&&!hit;y++)for(int x=bx*8;x<bx*8+8;x++) if(mx[(size_t)y*a.w+x]>24){hit=true;break;} cells+=hit; }
        printf("max=%d mean=%.4f gt0=%.3f%% gt2=%.3f%% gt4=%.3f%% gt24=%.3f%% cells24=%d bbox=%d,%d,%d,%d\n",mxall,(double)sum/(3.0*n),100.0*gt0/n,100.0*gt2/n,100.0*gt4/n,100.0*gt24/n,cells,x0,y0,x1,y1);
        heat(argc>4?argv[4]:nullptr,mx,a.w,a.h); return 0;
    }
    if(mode=="triple"){
        if(argc<5||!load(argv[2],a)||!load(argv[3],b)||!load(argv[4],c)||a.w!=b.w||a.w!=c.w||a.h!=b.h||a.h!=c.h){puts("ERR load/size");return 1;}
        int w=a.w,h=a.h; size_t n=(size_t)w*h; std::vector<uint8_t> noise(n,0),tmp(n,0);
        for(size_t i=0;i<n;i++){ bool d=false; for(int k=0;k<3;k++) d|= a.rgb[i*3+k]!=b.rgb[i*3+k]; tmp[i]=d; }
        const int R=6; // dilate (separable box)
        std::vector<uint8_t> t2(n,0);
        // simple O(n*R) dilation, fine for a handful of frames
        for(int y=0;y<h;y++)for(int x=0;x<w;x++){ if(!tmp[(size_t)y*w+x]) continue; for(int dx=-R;dx<=R;dx++){int xx=x+dx; if(xx>=0&&xx<w) t2[(size_t)y*w+xx]=1;} }
        for(int y=0;y<h;y++)for(int x=0;x<w;x++){ if(!t2[(size_t)y*w+x]) continue; for(int dy=-R;dy<=R;dy++){int yy=y+dy; if(yy>=0&&yy<h) noise[(size_t)yy*w+x]=1;} }
        uint64_t nz=0,out=0,out_gt0=0,out_gt2=0,out_gt4=0; int outmax=0; std::vector<uint8_t> mx(n,0); uint64_t inmask_gt24=0;
        for(size_t i=0;i<n;i++){ nz+=noise[i]; int m=0; for(int k=0;k<3;k++) m=std::max(m,abs((int)a.rgb[i*3+k]-(int)c.rgb[i*3+k]));
            if(!noise[i]){ out++; if(m>0)out_gt0++; if(m>2)out_gt2++; if(m>4)out_gt4++; outmax=std::max(outmax,m); mx[i]=(uint8_t)m; } else if(m>24) inmask_gt24++; }
        printf("noise_mask=%.3f%% outside: px=%llu gt0=%llu gt2=%llu gt4=%llu max=%d  (inside mask gt24=%llu)\n",100.0*nz/n,(unsigned long long)out,(unsigned long long)out_gt0,(unsigned long long)out_gt2,(unsigned long long)out_gt4,outmax,(unsigned long long)inmask_gt24);
        heat(argc>5?argv[5]:nullptr,mx,w,h); return 0;
    }
    return 2;
}
