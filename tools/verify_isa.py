"""Reject later-ISA opcodes in compiler-declared ELF32 function bodies."""
import pathlib,struct,sys
p=pathlib.Path(sys.argv[1]);b=p.read_bytes();assert b[:6]==b'\x7fELF\x01\x01'
shoff=struct.unpack_from('<I',b,32)[0];shentsize,shnum=struct.unpack_from('<HH',b,46)
sections=[struct.unpack_from('<10I',b,shoff+i*shentsize) for i in range(shnum)]
def unsupported(w):
 op=w>>26;fn=w&63
 return op in (0x1c,0x1f,0x30,0x38) or (op==0 and fn in (0x0f,0x30,0x31,0x32,0x33,0x34,0x36))
assert unsupported(0x002001f4) # TEQ emitted by Clang divide checks
count=0
for s in sections:
 if s[1]!=2:continue
 strings=sections[s[6]];names=b[strings[4]:strings[4]+strings[5]]
 for off in range(s[4],s[4]+s[5],s[9]):
  name,value,size,info,other,index=struct.unpack_from('<IIIBBH',b,off)
  if info&15!=2 or not size or index>=len(sections):continue
  section=sections[index];start=section[4]+value-section[3]
  label=names[name:].split(b'\0',1)[0].decode()
  for pos in range(start,start+size,4):
   w=struct.unpack_from('<I',b,pos)[0]
   if unsupported(w):raise SystemExit(f'{p}: unsupported instruction {w:08x} in {label} at {value+pos-start:08x}')
   count+=1
print(f'{p}: checked {count} function instructions for later-ISA traps/opcodes')
