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
Path('leaf.ext').write_text('basicConstraints=critical,CA:FALSE\nkeyUsage=critical,digitalSignature\nextendedKeyUsage=codeSigning\n')
openssl('x509', '-req', '-in', 'leaf.csr', '-CA', 'ca.pem', '-CAkey', 'ca.key', '-days', '1',
        '-extfile', 'leaf.ext', '-out', 'leaf.pem')
subprocess.run(['clang', '--target=x86_64-pc-windows-msvc', '-O2', '-c', '-x', 'c', '-', '-o', 'test.obj'],
               input=b'int start(void){return 1;} __declspec(dllexport) int run(void){return 42;}', check=True)
subprocess.run(['lld-link', '/dll', '/nodefaultlib', '/entry:start', '/base:0x10000', '/out:unsigned.dll', 'test.obj'], check=True)
signed = sign(bytearray(Path('unsigned.dll').read_bytes()))
Path('abi.toml').write_text('namespace="trust"\n[exports]\nrun="u64()"\n')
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
