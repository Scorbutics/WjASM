# Names of wasm function indices from a module with a name section (a --profiling-funcs build).
#   python3 aot/tools/wasmnames.py <java.wasm> <index>...
import sys
def leb(b,i):
    r=s=0
    while True:
        x=b[i]; i+=1; r|=(x&0x7f)<<s; s+=7
        if x<0x80: return r,i
b=open(sys.argv[1],'rb').read(); i=8; names={}
while i<len(b):
    sid=b[i]; i+=1; size,i=leb(b,i); end=i+size
    if sid==0:
        nl,j=leb(b,i); nm=b[j:j+nl].decode(); j+=nl
        if nm=='name':
            while j<end:
                sub=b[j]; j+=1; sz,j=leb(b,j); se=j+sz
                if sub==1:
                    n,j=leb(b,j)
                    for _ in range(n):
                        idx,j=leb(b,j); l,j=leb(b,j); names[idx]=b[j:j+l].decode(errors='replace'); j+=l
                j=se
    i=end
for a in sys.argv[2:]: print(a, names.get(int(a),'?')[:160])
