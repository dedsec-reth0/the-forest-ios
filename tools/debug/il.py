import sys,dnfile
from dncil.cil.body import CilMethodBody
from dncil.cil.body.reader import CilMethodBodyReaderBase
from dncil.clr.token import Token,StringToken,InvalidToken
class R(CilMethodBodyReaderBase):
    def __init__(s,pe,row): s.pe=pe; s.o=pe.get_offset_from_rva(row.Rva)
    def read(s,n): d=s.pe.get_data(s.pe.get_rva_from_offset(s.o),n); s.o+=n; return d
    def tell(s): return s.o
    def seek(s,o): s.o=o; return o
pe=dnfile.dnPE(sys.argv[1]); T=pe.net.mdtables
def name(r):
    if r is None: return '?'
    c=getattr(r,'Class',None)
    base=(name(c.row)+'::') if c is not None and hasattr(c,'row') else ''
    return base+str(getattr(r,'TypeName',None) or getattr(r,'Name',None) or type(r).__name__)
def res(t):
    if isinstance(t,StringToken): 
        try: return repr(pe.net.user_strings.get(t.rid).value)
        except Exception: return hex(t.value)
    if isinstance(t,Token):
        for tb in T.tables.values():
            if tb.number==t.table: return name(tb.rows[t.rid-1])
    return t
for td in T.TypeDef.rows:
    if str(td.TypeName)!=sys.argv[2]: continue
    for m in td.MethodList:
        if str(m.row.Name) in sys.argv[3:] and m.row.Rva:
            print('==',m.row.Name)
            for i in CilMethodBody(R(pe,m.row)).instructions: print(' %04x %-10s %s'%(i.offset,i.opcode.name,res(i.operand) if i.operand is not None else ''))
