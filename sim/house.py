s=open('/tmp/sim/r4.cpp').read()
i=s.index(' auto wallroom='); 
s=s[:i]+r'''
 F el=68*M_PI/180,az=M_PI;sun={cos(el)*sin(az),sin(el),-cos(el)*cos(az)};
 for(double h:{0.,.04,.1,.13,.17,.21}){const F HX=-35,HZ=-10,T=.25,X=3,Z=4,RH=3,f0=h+.15,top=f0+RH;B.clear();auto cube=[&](F cx,F cy,F cz,F sx,F sy,F sz,F a){B.push_back({{cx-sx/2,cy-sy/2,cz-sz/2},{cx+sx/2,cy+sy/2,cz+sz/2},a});};F pl=.72,wo=.25,ro=.2;
 cube(HX,h+.075,HZ,2*(X+T),.15,2*(Z+T),wo);cube(HX,top+.15,HZ,2*(X+T)+.6,.3,2*(Z+T)+.6,ro);cube(HX-X-T/2,f0+RH/2,HZ,T,RH,2*(Z+T),pl);cube(HX,f0+RH/2,HZ-Z-T/2,2*X,RH,T,pl);
 cube(HX+X+T/2,f0+RH/2,HZ-(Z+T+.6)/2,T,RH,Z+T-.6,pl);cube(HX+X+T/2,f0+RH/2,HZ+(Z+T+.6)/2,T,RH,Z+T-.6,pl);cube(HX+X+T/2,f0+2.2+.4,HZ,T,.8,1.2,pl);
 cube(HX-X+(X+.4)/2,f0+RH/2,HZ+Z+T/2,X+.4,RH,T,pl);cube(HX+1.6+(X-1.6)/2,f0+RH/2,HZ+Z+T/2,X-1.6,RH,T,pl);cube(HX+1,f0+.5,HZ+Z+T/2,1.2,1,T,pl);cube(HX+1,f0+2.5,HZ+Z+T/2,1.2,1,T,pl);
 cube(HX-1,f0+RH/2,HZ-(Z+.5)/2,.15,RH,Z-.5,pl);cube(HX-1,f0+RH/2,HZ+(Z+.5)/2,.15,RH,Z-.5,pl);cube(HX-1,f0+2.55,HZ,.15,.9,1,pl);B.push_back({{-1000,-50,-1000},{1000,h,1000},.3});
 struct J{const char*n;V p,nn,along,off,eye;F len;};V room{HX+2,f0+1.6,HZ+2.5},back{HX-2,f0+1.6,HZ};F px=HX-.925,pb=HX-1.075;
 J js[]={{"floorNWroom",{px,f0,HZ-Z},{0,1,0},{1,0,0},{0,0,1},room,.3},{"floorNroom",{px+.5,f0,HZ-Z},{0,1,0},{1,0,0},{0,0,1},room,2},{"floorPart",{px,f0,HZ-3.5},{0,1,0},{0,0,1},{1,0,0},room,2},
 {"ceilN",{px,top,HZ-Z},{0,-1,0},{1,0,0},{0,0,1},room,3},{"wallNtop",{px,top,HZ-Z},{0,0,1},{1,0,0},{0,-1,0},room,3},{"wallNbot",{px,f0,HZ-Z},{0,0,1},{1,0,0},{0,1,0},room,3},{"wallPedge",{px,f0+.3,HZ-Z},{1,0,0},{0,1,0},{0,0,1},room,2},
 {"floorBackE",{pb,f0,HZ-Z},{0,1,0},{-1,0,0},{0,0,1},back,.3},{"floorBackW",{HX-X,f0,HZ-Z},{0,1,0},{1,0,0},{0,0,1},back,.3},{"floorBackN",{HX-X+.3,f0,HZ-Z},{0,1,0},{1,0,0},{0,0,1},back,1.4},{"wallBackN",{HX-X,f0,HZ-Z},{0,0,1},{1,0,0},{0,1,0},back,1.9}};
 for(auto&[n,q]:Q)if(n==VAR){M.clear();clearBricks();GL.clear();for(auto&m:SM)m.clear();for(auto&j:js){EYE=j.eye;printf("h %.2f %-3s %-12s",h,n.c_str(),j.n);for(F o:{-.004,.004,.02,.05,.1,.2,.4}){F mx=0,mean=0;for(int k=0;k<32;k++){F r=lookup(q,j.p+j.along*(j.len*(k+.1)/32)+j.off*o,j.nn);mx=std::max(mx,r);mean+=r/32;}printf(" %.4f/%.4f",mean,mx);}printf("\n");}}}
}
'''
s=s.replace('int main(','const char*VAR="X8";int main(',1).replace('#include "variants.inc"','if(argc>1)VAR=argv[1];\n#include "variants.inc"',1)
open('/tmp/sim/house.cpp','w').write(s)
