s=open('/tmp/sim/r4.cpp').read()
i=s.index(' std::vector<std::vector<F>> I;'); 
s=s[:i]+r'''
 // points within a few mm of the joints, along the wall; brightest and spread
 for(F ov:{0.,.02,.1}){(void)ov;}
 struct S{const char*n;V p,nn,along,off;};
 for(double sh:{0.,.03,.1,.125,.19}){B=wallroom(true);B.push_back({{-1000,-50,-1000},{1000,0,1000},.3});for(size_t i=0;i+1<B.size();i++){B[i].lo=B[i].lo+V{sh,sh,sh};B[i].hi=B[i].hi+V{sh,sh,sh};}
 S J[]={{"wall@ceil",{-4,3,0},{1,0,0},{0,0,1},{0,-1,0}},{"ceil@wall",{-4,3,0},{0,-1,0},{0,0,1},{1,0,0}},{"wall@floor",{-4,.2,0},{1,0,0},{0,0,1},{0,1,0}},{"floor@wall",{-4,.2,0},{0,1,0},{0,0,1},{1,0,0}},{"wall@wall",{-4,1.5,-3.5},{1,0,0},{0,1,0},{0,0,1}},{"floor@corner",{-4,.2,-3.5},{0,1,0},{1,0,0},{0,0,1}}};
 for(auto&[n,q]:Q){M.clear();clearBricks();GL.clear();for(auto&m:SM)m.clear();
 for(auto&j:J){printf("sh %.3f %-4s %-13s",sh,n.c_str(),j.n);for(F o:{-.01,-.002,.002,.01,.03,.06,.12,.25,.4}){F mx=0,mean=0;for(int k=0;k<16;k++){F a=(j.n[0]=='f'&&j.n[6]=='c')?.05*k:.05*k-.3;F r=lookup(q,j.p+V{sh,sh,sh}+j.along*a+j.off*o,j.nn);mx=std::max(mx,r);mean+=r/16;}printf(" %.3f/%.3f",mean,mx);}printf("\n");}}}
}
'''
open('/tmp/sim/edge.cpp','w').write(s)
