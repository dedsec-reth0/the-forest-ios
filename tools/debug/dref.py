import pefile,os,struct,sys
p=pefile.PE(os.path.expanduser('~/TheForest-data/game/TheForest32.exe'),fast_load=True);d=p.get_memory_mapped_image()
for a in sys.argv[1:]:
    k=-1;r=[]
    while (k:=d.find(struct.pack('<I',int(a,16)),k+1))>=0: r.append(hex(k+0x400000))
    print(a,r)
