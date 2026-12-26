import sys, collections
from PIL import Image
ref=Image.open(sys.argv[1]).convert('RGB'); our=Image.open(sys.argv[2]).convert('RGB')
def cols(im, col):
    p=im.load(); W,H=im.size; out={}
    for x in range(W):
        ys=[y for y in range(H) if p[x,y]==col]
        if ys: out[x]=(min(ys),max(ys),len(ys))
    return out
b=cols(ref,(0,0,0)); o=cols(our,(0,0,0))
print('ref black cols', min(b), max(b), len(b))
print('our black cols', min(o), max(o), len(o))
for x in sorted(set(b)|set(o))[:12]: print(x, b.get(x), o.get(x))
print('---around boundary---')
for x in range(488,500): print(x, b.get(x), o.get(x))
