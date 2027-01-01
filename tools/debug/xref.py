import pefile,os,struct,sys
from capstone import *
p=pefile.PE(os.path.expanduser('~/TheForest-data/game/TheForest32.exe'),fast_load=True);p.parse_data_directories(directories=[1])
B=0x400000;d=p.get_memory_mapped_image();md=Cs(CS_ARCH_X86,CS_MODE_32);md.skipdata=True
imp={i.address:(i.name or b'#%d'%i.ordinal).decode() for e in p.DIRECTORY_ENTRY_IMPORT for i in e.imports}
def st(o):
    if not 0<=o-B<len(d): return ''
    q=d[o-B:o-B+80].split(b'\0')[0]
    if len(q)>2 and q.isascii() and all(32<=c<127 for c in q): return q.decode()
    w=d[o-B:o-B+120].split(b'\0\0')[0]+b'\0'
    try:
        w=w.decode('utf-16le'); return 'L'+w if len(w)>2 and w.isascii() and w.isprintable() else ''
    except Exception: return ''
for a in sys.argv[1:]:
    if a[0]=='s':  # string xrefs
        k=-1
        for enc in (a[1:].encode()+b'\0',a[1:].encode('utf-16le')+b'\0\0'):
            k=-1
            while (k:=d.find(enc,k+1))>=0:
                pat=struct.pack('<I',k+B);j=-1;r=[]
                while (j:=d.find(pat,j+1))>=0: r.append(hex(j+B))
                print(a[1:],hex(k+B),d[k-1:k],r)
    elif a[0]=='c':  # callers
        t=int(a[1:],16); tx=d[0x1000:0xf00000]; r=[]
        j=-1
        while (j:=tx.find(b'\xe8',j+1))>=0:
            if j+5<len(tx) and struct.unpack('<i',tx[j+1:j+5])[0]+j+5+0x1000+B==t: r.append(hex(j+0x1000+B))
        print('callers',a[1:],r)
    else:
        s,n=a.split(':'); s=int(s,16)
        for i in md.disasm(d[s-B:s-B+int(n,16)],s):
            c=''
            for w in i.op_str.replace('[',' ').replace(']',' ').replace(',',' ').split():
                if w.startswith('0x'):
                    v=int(w,16); c+=(' ; '+imp[v]) if v in imp else ((' ; "'+st(v)+'"') if v>0xe00000 and st(v) else '')
            print(hex(i.address),i.mnemonic,i.op_str,c)
