import sys,json,os
sys.path.insert(0,'tools')
from pe import PE, EXE; from lift import Lifter
J=json.load(open('build/analysis.json')); pe=PE(EXE)
L=Lifter(pe,{int(x,16) for x in J['functions']},{int(a,16):c for a,c in J['tables'].items()})
for a in sys.argv[1:]:
    a,_,n=a.partition(':'); ins=L.cfg(int(a,16))[0]; print('==',a)
    for x in sorted(ins)[:int(n or 80)]:
        i=ins[x]; s=i.op_str
        for o in i.operands:
            v=(o.mem.disp if o.type==3 else o.imm if o.type==2 else 0)&0xffffffff
            if v in pe.imports: s+=' ; '+pe.imports[v]
            elif 0x13cc000<=v<0x1600000 and o.type==2:
                t=pe.bytes(v,60); 
                if t[:4].isascii() and t[0]>31: s+=' ; '+repr(t.split(b'\0')[0])
        print('  %x %s %s'%(x,i.mnemonic,s))
