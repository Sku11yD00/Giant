python3 /tmp/house.py; python3 /tmp/edge.py; bash mk.sh house; ./house > h.out; awk '{for(i=4;i<=NF;i++){split($i,a,"/");if(a[2]>.012)f=1}if(f)print;f=0}' h.out
for t in .1 .15 .2 .25 .3 .5; do (sed "s/F t=.3,fl=.2/F t=$t,fl=.2/" edge.cpp > e$t.cpp; bash mk.sh e$t; ./e$t > e$t.out)& done; wait 2>/dev/null
for t in .1 .15 .2 .25 .3 .5; do echo -n "t $t "; awk '$3=="X8"{for(i=5;i<=NF;i++){split($i,a,"/");m=(a[2]>m?a[2]:m);s+=a[1];n++}}END{print m,s/n}' e$t.out;done; bash sc.sh | grep "X[8]"
