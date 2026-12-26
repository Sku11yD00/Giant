// One-bounce model of voxel_gi.slang's cones against ray-traced truth, boxes only.
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <unordered_map>
#include <vector>
#include <random>
#include <functional>
#include <string>
#include <cstring>
#include <map>
std::map<std::string,double> EO,EH,EL,C1,C2;
using F=double; struct V{F x,y,z; V operator+(V o)const{return{x+o.x,y+o.y,z+o.z};}V operator-(V o)const{return{x-o.x,y-o.y,z-o.z};}V operator*(F s)const{return{x*s,y*s,z*s};}F operator[](int i)const{return i==0?x:i==1?y:z;}};
F dot(V a,V b){return a.x*b.x+a.y*b.y+a.z*b.z;} V cross(V a,V b){return{a.y*b.z-a.z*b.y,a.z*b.x-a.x*b.z,a.x*b.y-a.y*b.x};} F len(V a){return sqrt(dot(a,a));} V nrm(V a){return a*(1/len(a));}
F sat(F x){return x<0?0:x>1?1:x;}
struct Box{V lo,hi;F alb;}; std::vector<Box> B; bool HID=true; V sun; F Es; F Sky;
bool ray(V o,V d,F&t,V&n,F&alb){ // boxes and ground is a box
  t=1e30; bool h=false; for(auto&b:B){F a=-1e30,c=1e30;int ax=-1;F sg=0;bool ok=true;for(int i=0;i<3;i++){F oi=o[i],di=d[i];if(fabs(di)<1e-12){if(oi<=b.lo[i]||oi>=b.hi[i]){ok=false;break;}continue;}F t0=(b.lo[i]-oi)/di,t1=(b.hi[i]-oi)/di;F s=-1;if(t0>t1){std::swap(t0,t1);s=1;}if(t0>a){a=t0;ax=i;sg=s;}if(t1<c)c=t1;}
    if(ok&&a<c&&a>1e-6&&a<t){t=a;h=true;n={ax==0?sg:0,ax==1?sg:0,ax==2?sg:0};alb=b.alb;}}return h;}
F sunlit(V p,V n){F c=dot(n,sun);if(c<=0)return 0;F t;V m;F a;return ray(p+n*1e-4,sun,t,m,a)?0:c;}
F truth(V p,V n,int N=20000){std::mt19937 g(1);std::uniform_real_distribution<F>u(0,1);V h=fabs(n.y)<.99?V{0,1,0}:V{1,0,0};V tx=nrm(cross(h,n)),ty=cross(n,tx);F s=0;for(int i=0;i<N;i++){F r=sqrt(u(g)),f=6.2831853*u(g);V d=tx*(r*cos(f))+ty*(r*sin(f))+n*sqrt(1-r*r);F t;V m;F a;if(!ray(p+n*1e-4,d,t,m,a))s+=Sky;else s+=a*sunlit(p+d*t,m)*Es/M_PI;}return s/N;}
// voxels
struct P;struct Vox{bool fill=false,thin=false;V n{0,0,0};int ax=0;F alb=0;F L[2]={-1,-1};}; 
struct K{int l,x,y,z;bool operator==(const K&o)const{return l==o.l&&x==o.x&&y==o.y&&z==o.z;}};struct H{size_t operator()(const K&k)const{return ((size_t)k.x*73856093)^((size_t)k.y*19349663)^((size_t)k.z*83492791)^((size_t)k.l*1000003);}};
std::unordered_map<K,Vox,H> M; const F v0=.25;
#include "giant/voxel/brick.h"
struct BK{int l,x,y,z;};std::unordered_map<K,giant::voxel::Brick*,H> BR;giant::voxel::BrickBuilder BB;
void clearBricks(){for(auto&[k,b]:BR)delete b;BR.clear();}
giant::voxel::Brick&brickAt(int l,int x,int y,int z){auto&r=BR[K{l,x,y,z}];if(r)return*r;float s=float(v0*(1<<l));double bs=8*v0*(1<<l);double o[3]={x*bs,y*bs,z*bs};BB.reset(s,7);
 for(size_t q=0;q<B.size();q++){auto&b=B[q];bool gr=b.alb==.2;bool out=false;for(int i=0;i<3;i++)if(b.lo[i]>o[i]+bs+1e-3||b.hi[i]<o[i]-1e-3)out=true;if(out)continue;
  for(int i=0;i<3;i++)for(int sd=0;sd<2;sd++){if(gr&&!(i==1&&sd==1))continue;double lo[3],hi[3];for(int j=0;j<3;j++){lo[j]=std::max(b.lo[j]-o[j],gr?-20.*bs:-1e9);hi[j]=std::min(b.hi[j]-o[j],gr?20.*bs:1e9);}double pl=sd?hi[i]:lo[i];if(pl<-1e-3||pl>bs+1e-3)continue;int u=(i+1)%3,w=(i+2)%3;auto pt=[&](double a,double c){double p[3];p[i]=pl;p[u]=a;p[w]=c;return giant::Vec3{(float)p[0],(float)p[1],(float)p[2]};};giant::Vec3 A=pt(lo[u],lo[w]),Bb=pt(hi[u],lo[w]),C=pt(hi[u],hi[w]),D=pt(lo[u],hi[w]);giant::Vec3 col{(float)b.alb,(float)b.alb,(float)b.alb};
   if(sd){BB.add_triangle(A,Bb,C,col,false,1,{},gr);BB.add_triangle(A,C,D,col,false,1,{},gr);}else{BB.add_triangle(A,C,Bb,col,false,1,{},gr);BB.add_triangle(A,D,C,col,false,1,{},gr);}}}
 r=new giant::voxel::Brick(BB.build());return*r;}
Vox&vox(int l,int x,int y,int z){auto[it,nw]=M.try_emplace(K{l,x,y,z});Vox&v=it->second;if(!nw)return v;auto&b=brickAt(l,x>>3,y>>3,z>>3);u_int32_t i=(x&7)+8*((y&7)+8*(z&7));if(!b.occupied(i))return v;auto p=b.voxels[i];v.fill=true;v.alb=giant::voxel::unpack_color(p).x;if(giant::voxel::thin_voxel(p)){v.thin=true;v.ax=giant::voxel::thin_axis(p);v.n={v.ax==0?1.:0,v.ax==1?1.:0,v.ax==2?1.:0};}else{auto n=giant::voxel::unpack_normal(p);v.n={n.x,n.y,n.z};}return v;}
struct P{F clear=0;bool resid=true;F head=-1,side=-1;F near_=0;F foot=0;int steps=24;F stop=.95;F aim=.5;int sel=0;int M=0;F ct=.577;int skip=0;F big=0;F concave=0;bool embed=false;F most=1;int rot=0;F own=1;int it=8;int wide=0;F fa=1.25,fb=.25;F bs=1;F thin=0;F cap=0,cc=0,sh=0,so=1;int nw=0;bool cov=false;};
F OS=.25;F cone(const P&q,V o,V d,V gn,F gw,int minl,F t);
F gatherVox(const P&q,int l,int x,int y,int z,Vox&v,bool back);extern const P*CUR;int DEPTH=0,MAXD=1;bool UNDER=false;F TOP=0;
F TT=getenv("TT")?atof(getenv("TT")):1e9;F J0=getenv("J0")?atof(getenv("J0")):.15,AL=getenv("AL")?atof(getenv("AL")):.1,CC=getenv("CC")?atof(getenv("CC")):1,CT=getenv("CT")?atof(getenv("CT")):.3,NE=getenv("NE")?atof(getenv("NE")):2;int MM=getenv("MM")?atoi(getenv("MM")):5;F TB=getenv("TB")?atof(getenv("TB")):0;F SL=5;F skyOf(V o,V d){F u=UNDER&&o.x<0?sat((TOP-o.y)/OS-1):0;F r=sat(d.y*SL);if(r<1&&u>0)for(F t=8;t<300;t*=2)if(o.y+d.y*t>(o.x+d.x*t>0?-16:0))r=1;return Sky*(1+(r-1)*u);}std::unordered_map<K,F,H> LL[4];F lightOf(int l,int x,int y,int z,Vox&v,bool back){if(DEPTH<MAXD){K k{l*2+back,x,y,z};auto it=LL[DEPTH].find(k);if(it!=LL[DEPTH].end())return it->second;F s=v0*(1<<l);V c{(x+.5)*s,(y+.5)*s,(z+.5)*s};V n=back?v.n*-1:v.n;DEPTH++;F g=gatherVox(*CUR,l,x,y,z,v,back);DEPTH--;return LL[DEPTH][k]=v.alb*(sunlit(c+n*s,n)*Es/M_PI+std::max(g,0.));}F&L=v.L[back];if(L>=0)return L;F s=v0*(1<<l);V c{(x+.5)*s,(y+.5)*s,(z+.5)*s};V n=back?v.n*-1:v.n;return L=v.alb*sunlit(c+n*s,n)*Es/M_PI;}
long NS=0,NF=0;
bool emptyBrick(int l,int x,int y,int z){static std::unordered_map<K,bool,H> C;static size_t tag=0;size_t now=(size_t)(B.size()*1000003)^(size_t)(B[1].lo.x*1e4+B[1].hi.y*1e3+B[0].hi.y*77);if(now!=tag){C.clear();tag=now;}auto it=C.find({l,x,y,z});if(it!=C.end())return it->second;F s=8*v0*(1<<l);F lo[3]={x*s,y*s,z*s};bool e=true;for(auto&b:B)for(int i=0;i<3&&e;i++)for(int sd=0;sd<2;sd++){F q=sd?b.hi[i]:b.lo[i];if(q<lo[i]-1e-6||q>lo[i]+s+1e-6)continue;bool ok=true;for(int j=0;j<3;j++)if(j!=i&&(b.hi[j]<=lo[j]||b.lo[j]>=lo[j]+s))ok=false;if(ok)e=false;}return C[{l,x,y,z}]=e;}
F cone(const P&q,V o,V d,V gn,F gw,int minl,F t){const F OSK=OS;OS=v0*(1<<minl);struct RR{F k;~RR(){OS=k;}}rr{OSK};F col=0,a=0,prev=0;for(int st=0;st<q.steps&&a<q.stop;st++){NS++;F w=2*(q.ct*std::min(t,TT)+.3*std::max(t-TT,0.));F aim=q.near_>0?std::max(w*.25,w*.5-q.near_):w*q.aim;int l=std::max(minl,(int)floor(log2(std::max(aim/v0,1.0))));if(l>10)l=10;F s=v0*(1<<l);V p=o+d*t;if(t>1500)break;
   if(q.skip){F bs=8*s;int bx=floor(p.x/bs),by=floor(p.y/bs),bz=floor(p.z/bs);if(emptyBrick(l,bx,by,bz)){F e=1e30;bool in=true;F m[3]={bx*bs,by*bs,bz*bs};for(int i=0;i<3;i++){F a=m[i]+.5*s,c=m[i]+bs-.5*s;if(p[i]<a||p[i]>c)in=false;F di=d[i];if(fabs(di)>1e-9)e=std::min(e,((di>0?c:a)-p[i])/di);}
     if(in){t+=std::max(std::min(e,q.most*t),std::min(std::max(w*.5,s*.5),s));continue;}}}NF++;F mc=0,ma=0,md=0,mcos=0; F g[3];int b[3];F f[3];bool smooth=l>minl;for(int i=0;i<3;i++){g[i]=p[i]/s-(smooth?.5:0);b[i]=(int)floor(g[i]);f[i]=smooth?g[i]-b[i]:0;}
   for(int c=0;c<(smooth?8:1);c++){int k[3]={c&1,(c>>1)&1,c>>2};F wt=1;for(int i=0;i<3;i++)wt*=k[i]?f[i]:1-f[i];if(wt<=0)continue;int X=b[0]+k[0],Y=b[1]+k[1],Z=b[2]+k[2];Vox&v=vox(l,X,Y,Z);if(!v.fill)continue;V ce{(X+.5)*s,(Y+.5)*s,(Z+.5)*s};bool back=v.thin&&dot(v.n,o-ce)<0;V n=back?v.n*-1:v.n;if(dot(gn,ce)-gw<.5*s&&!(q.concave>0&&dot(n,d)<-q.concave))continue;F facing=sat(10*(.1-dot(n,d)));F met=1-(1-facing)*sat(4*dot(n,p-ce)/s+q.foot);if(UNDER&&o.x<0&&n.y>.5&&ce.y>o.y+.5*s)met=1-(1-met)*(1-sat((TOP-o.y)/OS-1));F L=lightOf(l,X,Y,Z,v,back)*facing;
     F cs=fabs(dot(n,d)); F dep=q.head>0?q.side+(q.head-q.side)*(q.sel?cs*cs:cs):0;if(v.thin)dep=std::max(dep,q.thin); mc+=wt*met*L;ma+=wt*met;md+=wt*met*dep;mcos+=wt*met*cs;}
   F stp;if(q.head>0){stp=std::min(std::max(w*.5,s*.5),s);F use=q.big>0&&prev>0?std::max(prev,stp*0):stp;if(q.big>0&&smooth&&ma<=1e-6)stp=std::max(stp,std::min(w*.5,q.big*s));prev=stp;if(ma>1e-6){F z=1-exp(-md*(q.sh>0?sat(ma*(1+2*q.sh)-q.sh)/ma:1)*use/s);F da=(1-a)*z;if(q.cap>0){F C=sat(ma*q.cap+mcos/ma*q.cc);da=std::min(da,std::max(0.,C-a));}col+=da*mc/ma;a+=da;}}else{stp=std::max(w*.5,s*.5);col+=(1-a)*.85*mc;a+=(1-a)*.85*ma;}t+=stp;}
  return col+(q.resid?1-a:sat((1-a-(1-q.stop))/q.stop))*skyOf(o,d);}
F gather(const P&q,V p,V n){F s=v0;V c{(floor(p.x/s-n.x*1e-6)+.5)*s,(floor(p.y/s-n.y*1e-6)+.5)*s,(floor(p.z/s-n.z*1e-6)+.5)*s};V o=c+n*s;F gw=dot(n,o);V h=fabs(n.y)<.99?V{0,1,0}:V{1,0,0};V tx=nrm(cross(h,n)),ty=cross(n,tx);if(q.M){F r=0;for(int i=0;i<q.M;i++){F a=sqrt((i+.5)/q.M),f=i*2.39996323;r+=cone(q,o,tx*(a*cos(f))+ty*(a*sin(f))+n*sqrt(1-a*a),n,gw,0,s)/q.M;}return r;}F r=.25*cone(q,o,n,n,gw,0,s);for(int k=0;k<5;k++){F f=k*6.2831853/5;r+=.15*cone(q,o,n*.5+(tx*cos(f)+ty*sin(f))*.8660254,n,gw,0,s);}return r;}

std::unordered_map<K,F,H> GLS[4];const P*CUR=nullptr;
bool embedded(int l,V c,V n){F s=v0*(1<<l);V o=c+n*s;auto at=[&](V p)->Vox&{return vox(l,(int)floor(p.x/s),(int)floor(p.y/s),(int)floor(p.z/s));};Vox&a=at(o);if(!a.fill||fabs(dot(a.n,n))>=.5)return false;if(a.thin)return true;Vox&b=at(o+a.n*s);return b.fill&&dot(b.n,a.n)>.5;}
F g_rot=0;F gatherVox(const P&q,int l,int x,int y,int z,Vox&v,bool back){K k{l*2+back,x,y,z};auto&GL=GLS[DEPTH];auto it=GL.find(k);if(it!=GL.end())return it->second;F s=v0*(1<<l);V c{(x+.5)*s,(y+.5)*s,(z+.5)*s};V n=back?v.n*-1:v.n;F r=0;
 if(q.embed&&embedded(l,c,n))r=-1;else{V o=c+n*s;F gw=dot(n,o);V h=fabs(n.y)<.99?V{0,1,0}:V{1,0,0};V tx=nrm(cross(h,n)),ty=cross(n,tx);F r0=0,j0=.5;if(q.rot){unsigned hh=(unsigned)x*73856093u^(unsigned)y*19349663u^(unsigned)z*83492791u;hh^=hh>>13;hh*=0x5bd1e995u;hh^=hh>>15;r0=6.2831853*(hh&1023)/1024.;if(q.rot==2)j0=J0+(1-2*J0)*((hh>>10)&1023)/1024.;if(q.rot==3){static const int B4[16]={0,8,2,10,12,4,14,6,3,11,1,9,15,7,13,5};int u=(fabs(n.x)>.7?z:x)&3,w=(fabs(n.y)>.7?z:y)&3;r0=6.2831853*B4[u+4*w]/16.;}};if(q.M){for(int i=0;i<q.M;i++){F a=sqrt((i+j0)/q.M),f=i*2.39996323+r0;r+=cone(q,o,tx*(a*cos(f))+ty*(a*sin(f))+n*sqrt(1-a*a),n,gw,l,s)/q.M;}}else{r=.25*cone(q,o,n,n,gw,l,s);for(int k=0;k<5;k++){F f=k*6.2831853/5+r0;r+=.15*cone(q,o,n*.5+(tx*cos(f)+ty*sin(f))*.8660254,n,gw,l,s);}}}
 return GLS[DEPTH][k]=r;}
std::vector<std::unordered_map<K,F,H>> SM(32);
bool covered(int l,int x,int y,int z,V n,int ax){int d[3]={0,0,0};d[ax]=n[ax]>0?1:-1;Vox&u=vox(l,x+d[0],y+d[1],z+d[2]);if(!u.fill)return false;bool b=u.thin&&dot(u.n,n)<0;V un=b?u.n*-1:u.n;return dot(un,n)<=.8;}
F smooth(const P&q,int l,int x,int y,int z,Vox&v,bool back,int it){F own=gatherVox(q,l,x,y,z,v,back);if(q.own>=1||own<0)return own;K k{l*2+back,x,y,z};auto f=SM[it].find(k);if(f!=SM[it].end())return f->second;V n=back?v.n*-1:v.n;int ax=fabs(n.x)>fabs(n.y)?(fabs(n.x)>fabs(n.z)?0:2):(fabs(n.y)>fabs(n.z)?1:2);int A=(ax+1)%3,Bx=(ax+2)%3;int R=q.it;
 auto tap=[&](int i,int j,F&e)->F{int d[3]={0,0,0};d[A]=i;d[Bx]=j;Vox&u=vox(l,x+d[0],y+d[1],z+d[2]);if(!u.fill)return 0;bool b=u.thin&&dot(u.n,n)<0;V un=b?u.n*-1:u.n;F w=sat(dot(un,n)*5-4);if(w<=0)return 0;if(q.cov&&covered(l,x+d[0],y+d[1],z+d[2],n,ax))return 0;e=gatherVox(q,l,x+d[0],y+d[1],z+d[2],u,b);return e<0?0:w;};
 bool cv=q.cov&&covered(l,x,y,z,n,ax);F S=0,W=0,ig=0;for(int i=-R;i<=R;i++)for(int j=-R;j<=R;j++){F w=(R+1-abs(i))*(R+1-abs(j));F e=own,m=1;if(i||j){m=tap(i,j,e);if(abs(i)>1||abs(j)>1)if(tap(i/2+(abs(i)==1?i:0)*0,j/2,ig)<=0&&(i/2||j/2))m=0;}if(cv){if(!i&&!j)m=0;m/=e+1e-3;}S+=w*m*e;W+=w*m;}
 return SM[it][k]=W>0?S/W:own;}
bool HAVE_EYE=false;V EYE{0,0,0};int LV=0;F lookup(const P&q,V p,V n){F sum=0,have=0,ar=0,aw=0;for(int l=LV;l<LV+3&&have<1;l++){F s=v0*(1<<l);F g[3],f[3];int b[3];for(int i=0;i<3;i++){g[i]=p[i]/s-.5;b[i]=(int)floor(g[i]);f[i]=g[i]-b[i];}F S=0,W=0;for(int c=0;c<8;c++){int k[3]={c&1,(c>>1)&1,c>>2};F nr=1;for(int i=0;i<3;i++)nr*=k[i]?f[i]:1-f[i];int X=b[0]+k[0],Y=b[1]+k[1],Z=b[2]+k[2];Vox&v=vox(l,X,Y,Z);if(!v.fill||nr<=0)continue;V ce{(X+.5)*s,(Y+.5)*s,(Z+.5)*s};V to=p+n*(.5*s)-ce;bool back=v.thin&&dot(v.n,to)<0;V vn=back?v.n*-1:v.n;F L=smooth(q,l,X,Y,Z,v,back,1);if(L<0)continue;F fc=dot(n,vn);F w=nr*sat(fc*q.fa-q.fb);if(q.nw){w=nr*sat(fc*1.25-.25);if(w>0&&fc<.95&&vox(l,X+(int)round(n.x),Y+(int)round(n.y),Z+(int)round(n.z)).fill)w=0;}S+=w*L;W+=w;if(l==LV){F e=nr*sat(fc*2+1);ar+=e*L;aw+=e;}}if(W>1e-4){F tr=(1-have)*sat(W*4);sum+=tr*S/W;have+=tr;}
  if(q.wide&&have<1&&l<q.wide){F S=0,W=0;for(int i=-1;i<=2;i++)for(int j=-1;j<=2;j++)for(int k=-1;k<=2;k++){int X=b[0]+i,Y=b[1]+j,Z=b[2]+k;V ce{(X+.5)*s,(Y+.5)*s,(Z+.5)*s};V r=p-ce;F w=1;for(int a=0;a<3;a++)w*=std::max(0.,2-fabs(r[a]/s));if(w<=0||fabs(dot(r,n))>s)continue;if(q.nw){w*=(q.nw>=3?.5:.125)*sat(2-2*fabs(dot(r,n))/s);if(w<=0)continue;F cc[3]={(F)X,(F)Y,(F)Z};int R[3]={(int)round(n.x),(int)round(n.y),(int)round(n.z)};V go=(r-n*dot(r,n))*-1;V qg{g[0],g[1],g[2]};if(HAVE_EYE){V te=EYE-p;te=te-n*dot(te,n);F m=std::max(std::max(fabs(te.x),fabs(te.y)),fabs(te.z));if(m>1e-6)qg=qg+te*(.12/std::max(m,.12*s));}bool stop=false;for(int half=0;half<2&&!stop;half++){int h[3];for(int a=0;a<3;a++)h[a]=(int)floor((half?(qg[a]+cc[a])*.5:qg[a])+.5)+R[a];if(fabs(n.x)>.9)h[0]=X+R[0];if(fabs(n.y)>.9)h[1]=Y+R[1];if(fabs(n.z)>.9)h[2]=Z+R[2];Vox&f=vox(l,h[0],h[1],h[2]);if(!f.fill)continue;V fc{h[0]-qg.x,h[1]-qg.y,h[2]-qg.z};V te=HAVE_EYE?EYE-p:V{0,0,0};te=te-n*dot(te,n);V fl=f.n-n*dot(f.n,n);F bad=0;for(int a=0;a<3;a++){bool own=h[a]==(int)floor(qg[a]+.5)+R[a];F x=go[a]*fl[a];if(own){if(!HAVE_EYE)x=f.thin?0:x;else if(fl[a]*te[a]<0)x=-x;}else x=-fabs(x);bad+=std::min(x,0.);}stop=bad<-.1*s;}if(stop)continue;}Vox&v=vox(l,X,Y,Z);if(!v.fill)continue;V to=r+n*(.5*s);bool bk=v.thin&&dot(v.n,to)<0;V vn=bk?v.n*-1:v.n;w*=sat(dot(n,vn)*5-4);if(w<=0)continue;F L=smooth(q,l,X,Y,Z,v,bk,1);S+=w*L;W+=w;}if(W>1e-4){F tr=(1-have)*sat(W*4);sum+=tr*S/W;have+=tr;}}}
 if(have<1&&aw>1e-4){F fl=(1-have)*sat(aw*4);sum+=fl*std::min(ar/aw,Sky);have+=fl;}return have>1e-3?sum/have*have+(1-have)*Sky:Sky;}
struct Pt{const char*name;V p,n;};

const char*VAR="X8";int main(int argc,char**argv){std::vector<std::pair<std::string,P>> Q;auto add=[&](const char*n,P p){Q.push_back({n,p});};P N;add("N",N);
 P d;d.resid=false;d.stop=.95;d.steps=48;d.head=4;d.side=.1;d.big=2;
 if(argc>1)VAR=argv[1];
#include "variants.inc"
 if(getenv("THIN"))for(auto&x:Q)x.second.thin=atof(getenv("THIN"));
 Es=2.6;Sky=.2;HAVE_EYE=true;EYE={0,1.8,0};



 F el=68*M_PI/180;F az=argc>5?atof(argv[5])*M_PI/180:M_PI/2;sun={cos(el)*cos(az),sin(el),cos(el)*sin(az)};HAVE_EYE=false;
 F D=15,W=.6;MAXD=argc>2?atoi(argv[2]):3;UNDER=argc>3?atoi(argv[3]):1;SL=5;
 auto cube=[&](F x0,F y0,F z0,F x1,F y1,F z1,F a){B.push_back({{x0,y0,z0},{x1,y1,z1},a});};F fl=-D;
 cube(-180,fl-1,-4.1,0,fl,4.1,.28);cube(-180,fl,-4.1,0,fl+5,-3.5,.4);cube(-180,fl,3.5,0,fl+5,4.1,.4);cube(-180,fl+5,-4.1,0,fl+5.6,4.1,.4);
 cube(0,fl-1,-6.5,10,fl,6.5,.41);cube(0,fl,-6.6,10,0,-3.6,.41);cube(0,fl,3.6,10,0,6.6,.41);cube(0,fl+5.6,-4.1,.6,0,4.1,.41);
 cube(-3000,-.2,-3000,0,0,3000,.2);cube(10,-16.2,-3000,3000,-16,3000,.2);cube(0,-16.2,6.6,10,-16,3000,.2);cube(0,-16.2,-3000,10,-16,-6.6,.2);
 cube(-.3,-16,6.6,0,-.2,3000,.201);cube(-.3,-16,-3000,0,-.2,-6.6,.201);
 std::mt19937 g(1);std::uniform_real_distribution<F>u(0,1);
 auto path=[&](V p,V n,int N){F s=0;for(int i=0;i<N;i++){V x=p,m=n;F w=1;for(int b=0;b<=MAXD;b++){V h=fabs(m.y)<.99?V{0,1,0}:V{1,0,0};V tx=nrm(cross(h,m)),ty=cross(m,tx);F r=sqrt(u(g)),f=6.2831853*u(g);V d=tx*(r*cos(f))+ty*(r*sin(f))+m*sqrt(1-r*r);F t;V q;F a;if(!ray(x+m*1e-4,d,t,q,a)){s+=w*Sky;break;}x=x+d*t+m*1e-4;m=q;w*=a;s+=w*sunlit(x,m)*Es/M_PI;}}return s/N;};

 F out=Sky+Es*sun.y/M_PI;
 for(auto&[n,q]:Q)if(n==VAR){q.side=AL;q.cc=CC;q.ct=CT;q.steps=getenv("ST")?atoi(getenv("ST")):64;q.near_=NE;q.M=MM;CUR=&q;for(F x:{-3.,-6.,-12.,-18.}){struct J{V p,nn;};J js[]={{{x,fl,.2},{0,1,0}},{{x,fl+2.3,-3.5},{0,0,1}},{{x,fl+5,.2},{0,-1,0}}};F me=0,sd=0;
  for(auto&j:js){F tr=log2(path(j.p,j.nn,60000)/out);LV=0;std::vector<F> L;F m=0;for(int i=-6;i<=6;i++)for(int k=-6;k<=6;k++){V p=j.p;p.x+=i*.2;if(j.nn.z)p.y+=k*.2;else p.z+=k*.2;F a=std::max(lookup(q,p,j.nn),1e-7);L.push_back(a);m+=a/169;}F v=0;for(F a:L)v+=(a-m)*(a-m)/169;me+=(log2(m/out)-tr)/3;sd+=sqrt(v)/m/3;}
  printf("%g: %.2f noise %.2f  ",x,me,sd);}printf(" samples %ld\n",NF);}
}
