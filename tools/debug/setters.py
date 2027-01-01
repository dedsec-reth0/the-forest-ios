import sys,os; sys.argv=[sys.argv[0]]+sys.argv[1:]
import dnfile
from dnfile.enums import MetadataTables
pe=dnfile.dnPE(sys.argv[1]); name=sys.argv[2]
import struct
toks=set()
for i,r in enumerate(pe.net.mdtables.Field.rows,1):
    if str(r.Name)==name: toks.add(0x04000000|i)
for i,r in enumerate(pe.net.mdtables.MemberRef.rows if pe.net.mdtables.MemberRef else [],1):
    if str(r.Name)==name: toks.add(0x0a000000|i)
for i,r in enumerate(pe.net.mdtables.MethodDef.rows,1):
    if str(r.Name)==name: toks.add(0x06000000|i)
for t in pe.net.mdtables.TypeDef.rows:
    for m in t.MethodList:
        r=m.row
        if not r or not r.Rva: continue
        b=pe.get_data(r.Rva,12); h=b[0]
        if h&3==2: n=h>>2; o=1
        else: n=struct.unpack('<I',b[4:8])[0]; o=12
        code=pe.get_data(r.Rva+o,n)
        for tk in toks:
            p=struct.pack('<I',tk); k=code.find(p)
            while k>0:
                op={0x80:'stsfld',0x7e:'ldsfld',0x7d:'stfld',0x7b:'ldfld',0x28:'call',0x6f:'callvirt'}.get(code[k-1])
                if op: print(op,t.TypeName,r.Name,hex(k))
                k=code.find(p,k+1)
