import sys,struct
hdr=bytearray(open(sys.argv[1],'rb').read()[:0x200])   # ndstool's header (logo etc.)
a9=open(sys.argv[2],'rb').read();a7=open(sys.argv[3],'rb').read()
n9=0x4000;n7=(n9+len(a9)+0x1FF)&~0x1FF
out=bytearray(hdr)+bytearray(n7+len(a7)+0x200-0x200)
out[n9:n9+len(a9)]=a9;out[n7:n7+len(a7)]=a7
for at,o,ram,e,l in((0x20,n9,0x02000000,0x02000800,len(a9)),(0x30,n7,0x03800000,0x03800000,len(a7))):
    struct.pack_into('<IIII',out,at,o,e,ram,l)
struct.pack_into('<I',out,0x80,(len(out)+3)&~3);struct.pack_into('<I',out,0x84,0x200)
out[0x40:0x50]=bytes(16);out[0x68:0x6C]=bytes(4)
c=0xFFFF
for b in out[:0x15E]:
    c^=b
    for _ in range(8): c=(c>>1)^0xA001 if c&1 else c>>1
struct.pack_into('<H',out,0x15E,c)
open(sys.argv[4],'wb').write(out)
