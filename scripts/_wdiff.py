import sys, collections
from PIL import Image
n=sys.argv[1]
ref=Image.open(sys.argv[2]).convert('RGB'); our=Image.open(sys.argv[3]).convert('RGB')
print(ref.size, our.size)
print('ref', dict(collections.Counter(ref.getdata())))
print('our', dict(collections.Counter(our.getdata())))
pr=ref.load(); po=our.load(); W,H=ref.size
d=collections.Counter(); cols=collections.Counter(); rows=collections.Counter(); ex=[]
for y in range(H):
    for x in range(W):
        a,b=pr[x,y],po[x,y]
        if a!=b:
            d[(a,b)]+=1; cols[x]+=1; rows[y]+=1
            if len(ex)<8: ex.append((x,y,a,b))
print('diff', d.most_common(6))
print('cols', cols.most_common(6))
print('rows', rows.most_common(6))
print('ex', ex)
