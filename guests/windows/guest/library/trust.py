"""Build an independent, disposable RSA signing chain and PE fixture using OpenSSL CLI."""
import hashlib
import json
import os
from pathlib import Path
import struct
import subprocess
import sys


def openssl(*args, data=None):
    return subprocess.run(['openssl', *args], input=data, check=True, stdout=subprocess.PIPE).stdout


def sign(image):
    # lld emitted a contiguous PE with no overlay. Exclude CheckSum and security directory.
    pe, = struct.unpack_from('<I', image, 60)
    checksum, directory = pe + 88, pe + 168
    digest = hashlib.sha256(image[:checksum] + image[checksum + 4:directory] + image[directory + 8:]).digest()
    obj = bytes.fromhex('3017060a2b06010401823702010f3009030100a004a2028000')
    data = obj + bytes.fromhex('3031300d060960864801650304020105000420') + digest
    content_type = '1.3.6.1.4.1.311.2.1.4'
    sig = bytearray(openssl('cms', '-sign', '-binary', '-nodetach', '-nosmimecap', '-md', 'sha256',
                            '-signer', 'leaf.pem', '-inkey', 'leaf.key', '-outform', 'DER',
                            '-econtent_type', content_type, data=data))
    # Authenticode uses PKCS#7's raw SpcIndirectDataContent SEQUENCE instead of CMS's OCTET STRING.
    pos = sig.index(bytes([4, len(data)]) + data)
    sig[pos] = 0x30
    length = (len(sig) + 15) & ~7
    struct.pack_into('<II', image, directory, len(image), length)
    return image + struct.pack('<IHH', length, 0x200, 2) + sig.ljust(length - 8, b'\0')


src = Path(__file__).resolve().parent
out = Path(sys.argv[1])
out.mkdir(parents=True, exist_ok=True)
os.chdir(out)
os.umask(0o077)
openssl('req', '-x509', '-newkey', 'rsa:2048', '-nodes', '-subj', '/CN=Fixture CA', '-days', '1',
        '-keyout', 'ca.key', '-out', 'ca.pem', '-addext', 'basicConstraints=critical,CA:TRUE',
        '-addext', 'keyUsage=critical,keyCertSign,cRLSign')
openssl('req', '-newkey', 'rsa:2048', '-nodes', '-subj', '/CN=Fixture Signer',
        '-keyout', 'leaf.key', '-out', 'leaf.csr')
Path('leaf.ext').write_text('basicConstraints=critical,CA:FALSE\nkeyUsage=critical,digitalSignature\nextendedKeyUsage=codeSigning\ncrlDistributionPoints=URI:http://fixture.invalid/list.crl\n')
openssl('x509', '-req', '-in', 'leaf.csr', '-CA', 'ca.pem', '-CAkey', 'ca.key', '-days', '1',
        '-extfile', 'leaf.ext', '-out', 'leaf.pem')
subprocess.run(['clang', '--target=x86_64-pc-windows-msvc', '-O2', '-c', '-x', 'c', '-', '-o', 'test.obj'],
               input=br'''
__declspec(dllimport) void *LoadLibraryW(const unsigned short *);
__declspec(dllimport) void *GetProcAddress(void *,const char *);
__declspec(dllimport) int lstrcmpA(const char *,const char *);
__declspec(dllimport) int FileTimeToSystemTime(void *,unsigned short *);
__declspec(dllimport) unsigned GetFullPathNameW(const unsigned short *,unsigned,unsigned short *,unsigned short **);
int start(void){return 1;}
typedef unsigned long long word;
__declspec(dllexport) unsigned query(void){
    static unsigned short buffer[260]; unsigned short *part=0;
    if(GetFullPathNameW(L"C:/one/../test.dll",0,0,0)!=12 ||
       GetFullPathNameW(L"C:/one/../test.dll",260,buffer,&part)!=11 || part!=buffer+3 || *part!='t') return 12;
    void *shell=LoadLibraryW(L"Shell32.dll");
    int (*folder)(void *,int,void *,unsigned,unsigned short *)=GetProcAddress(shell,"SHGetFolderPathW");
    if(!folder || folder(0,0x24,0,0,buffer) || buffer[3]!='W' || !folder(0,0xff,0,0,buffer)) return 13;
    void *dll=LoadLibraryW(L"crypt32.dll");
    if (!dll) return 1;
    int (*query)(unsigned,const void *,unsigned,unsigned,unsigned,unsigned *,unsigned *,unsigned *,word *,word *,void *)=GetProcAddress(dll,"CryptQueryObject");
    int (*param)(word,unsigned,unsigned,void *,unsigned *)=GetProcAddress(dll,"CryptMsgGetParam");
    word (*find)(word,unsigned,unsigned,unsigned,void *,word)=GetProcAddress(dll,"CertFindCertificateInStore");
    unsigned (*name)(word,unsigned,unsigned,void *,char *,unsigned)=GetProcAddress(dll,"CertGetNameStringA");
    int (*release)(word)=GetProcAddress(dll,"CertFreeCertificateContext");
    int (*close_store)(word,unsigned)=GetProcAddress(dll,"CertCloseStore");
    int (*close_msg)(word)=GetProcAddress(dll,"CryptMsgClose");
    if (!query || !param || !find || !name || !release || !close_store || !close_msg) return 2;
    word store,msg,info[24],signer[400]; unsigned enc,kind,fmt,len=0;
    if (!query(1,L"C:\\test.dll",1024,2,0,&enc,&kind,&fmt,&store,&msg,0)) return 3;
    if (enc!=0x10001 || kind!=10 || fmt!=1 || !param(msg,6,0,0,&len) || len<136 || len>sizeof signer) return 4;
    if (!param(msg,6,0,signer,&len) || !signer[1] || !signer[3] || !signer[13]) return 5;
    int (*decode)(unsigned,const char *,void *,unsigned,unsigned,void *,void *,unsigned *)=GetProcAddress(dll,"CryptDecodeObjectEx");
    word *attrs=(word *)signer[14]; word filetime=0;
    for (unsigned i=0;i<(unsigned)signer[13];++i) {
        word *value=(word *)attrs[i*3+2];
        unsigned size=8;
        if (decode && decode(enc,(char *)attrs[i*3],(void *)value[1],(unsigned)value[0],0,0,&filetime,&size)) break;
    }
    unsigned short utc[8];
    if (!filetime || !FileTimeToSystemTime(&filetime,utc) || utc[0]<2000 || utc[1]>12) return 10;
    if (!lstrcmpA("one","two") || lstrcmpA("a","a")) return 11;
    info[1]=signer[3]; info[2]=signer[4]; info[6]=signer[1]; info[7]=signer[2];
    word cert=find(store,enc,0,0xb0000,info,0);
    char subject[64];
    if (!cert || name(cert,4,0,0,subject,64)!=15) return 6;
    for (unsigned i=0;i<15;++i) if(subject[i]!="Fixture Signer"[i]) return 7;
    info[1]=0;
    if (find(store,enc,0,0xb0000,info,0)) return 8;
    if (!release(cert) || !close_store(store,0) || !close_msg(msg) || param(msg,6,0,0,&len)) return 9;
    return 0;
}
__declspec(dllexport) unsigned run(unsigned revocation){
    void *dll=LoadLibraryW(L"wintrust.dll");
    if (!dll) return 1;
    unsigned (*verify)(void *,void *,void *)=GetProcAddress(dll,"WinVerifyTrust");
    if (!verify) return 2;
    unsigned guid[]={0x00aac56b,0x11d0cd44,0xc000c28c,0xee95c24f};
    unsigned long long file[]={32,(unsigned long long)L"C:\\test.dll",0,0};
    unsigned long long data[]={88,0,0,2+((word)revocation<<32),1,(unsigned long long)file,0,0,0,0,0};
    return verify(0,guid,data);
}''', check=True)
subprocess.run(['llvm-dlltool', '-m', 'i386:x86-64', '-d', src/'kernel32.def', '-l', 'kernel32.lib'], check=True)
subprocess.run(['lld-link', '/dll', '/nodefaultlib', '/entry:start', '/base:0x10000', '/out:unsigned.dll', 'test.obj', 'kernel32.lib'], check=True)
signed = sign(bytearray(Path('unsigned.dll').read_bytes()))
Path('abi.toml').write_text('namespace="trust"\n[exports]\nrun="u64(u64)"\nquery="u64()"\n')
Path('relift.toml').write_text('[library]\nguest="windows"\nroot="test.dll"\nabi="abi.toml"\nnamespace="trust"\ntrust-roots="ca.pem"\n')
for offset, expected in [(None, True), (2, False), (-50, False)]:
    sample = signed.copy()
    if offset is not None:
        sample[offset] ^= 1
    Path('test.dll').write_bytes(sample)
    subprocess.run([os.environ['RELIFT'], 'build'], check=True)
    item, = json.loads(Path('build/library/trust/abi.json').read_text())['pe_images']
    assert item['trusted'] == expected, item
    print('trusted:', item['trusted'], 'mutation:', offset)
    if expected:
        build = 'build/library/trust/'
        subprocess.run(['cc', '-I'+build, '-x', 'c', '-', '-x', 'none', build+'libtrust.a', '-pthread', '-lm', '-Wl,--wrap=time', '-o', 'test'],
                       input=br'''
#include "trust.h"
#include <stdio.h>
#include <time.h>
#include <stdlib.h>
time_t __real_time(time_t *t);
time_t __wrap_time(time_t *t) {
    time_t value = __real_time(NULL) + (getenv("FIXTURE_EXPIRED") ? 172800 : getenv("STALE") ? 7200 : 0);
    if (t) *t=value;
    return value;
}
int main(void) {
    trust_instance *instance;
    trust_config cfg={.size=sizeof cfg,.version=TRUST_ABI,.drive_c=".",.trust_file="build/library/trust/trust.verdict"};
    uint64_t r=0;
    if (trust_open(&cfg,&instance) || trust_call_run(instance,getenv("REVOCATION")!=NULL,&r)) return 1;
    if (getenv("QUERY") && trust_call_query(instance,&r)) return 2;
    printf("%x\n",(unsigned)r);
    return trust_close(instance);
}''', check=True)
        assert subprocess.check_output(['./test']).strip() == b'0', 'signed file rejected'
        expired = subprocess.check_output(['./test'], env={**os.environ, 'FIXTURE_EXPIRED': '1'}).strip()
        assert expired == b'800b0101', 'expired signing certificate accepted'
        result = subprocess.check_output(['./test'], env={**os.environ, 'QUERY':'1'}).strip()
        assert result == b'0', ('query signed file', result)
        import runpy
        runpy.run_path(str(src / 'crl.py'))['exercise'](openssl)
        changed = sample.copy()
        changed[2] ^= 1
        Path('test.dll').write_bytes(changed)
        assert subprocess.check_output(['./test']).strip() == b'80096010', 'changed file accepted'