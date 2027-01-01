import pefile,os,struct,sys
from capstone import *
p=pefile.PE(os.path.expanduser('~/TheForest-data/game/TheForest32_Data/Mono/mono.dll'),fast_load=True)
p.parse_data_directories()
d=p.get_memory_mapped_image(); md=Cs(CS_ARCH_X86,CS_MODE_32); md.skipdata=True
exp=sorted((e.address+0x10000000,e.name.decode()) for e in p.DIRECTORY_ENTRY_EXPORT.symbols if e.name)
for a in sys.argv[1:]:
    a,n=a.split(':'); a=int(a,16); n=int(n,16)
    near=[e for e in exp if e[0]<=a][-1]; print('==',hex(a),'after',near[1],hex(near[0]))
    for i in md.disasm(d[a-0x10000000:a-0x10000000+n],a):
        c=''
        try:
            o=int(i.op_str.split()[-1].strip('[]'),16); q=d[o-0x10000000:o-0x10000000+60]
            if 0x10131000<=o<0x101f4000 and q[:4].isalnum(): c=' ; '+q.split(b'\0')[0].decode()
        except Exception: pass
        print(hex(i.address),i.mnemonic,i.op_str,c)
