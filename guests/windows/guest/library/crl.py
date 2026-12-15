"""Exercise a locally issued CRL; no network or external cache in this test."""
import hashlib
import os
from pathlib import Path
import subprocess


def exercise(openssl):
    Path('index.txt').write_text('')
    Path('crlnumber').write_text('1000\n')
    Path('fixture.cnf').write_text('''[ca]
default_ca = fixture
[fixture]
database = index.txt
certificate = ca.pem
private_key = ca.key
default_md = sha256
default_crl_hours = 1
crlnumber = crlnumber
''')
    url = 'http://fixture.invalid/list.crl'
    cache = Path('build/library/trust/crls')
    cache.mkdir(exist_ok=True)
    path = cache / (hashlib.sha256(url.encode()).hexdigest() + '.crl')
    project = Path('relift.toml')
    original = project.read_text()
    project.write_text(original + 'crl-hosts=["fixture.invalid"]\n')
    for revoked in [False, True]:
        if revoked:
            openssl('ca', '-config', 'fixture.cnf', '-revoke', 'leaf.pem')
        openssl('ca', '-config', 'fixture.cnf', '-gencrl', '-out', 'test.crl')
        encoded = openssl('crl', '-in', 'test.crl', '-outform', 'DER')
        for broken in [True, False]:
            path.write_bytes(encoded[:-1] + bytes([encoded[-1] ^ broken]))
            subprocess.run([os.environ['RELIFT'], 'refresh-trust', '--library', 'trust', '--offline'], check=True)
            env = {**os.environ, 'REVOCATION': '1'}
            result = subprocess.check_output(['./test'], env=env).strip()
            expected = b'800b010e' if broken else b'800b010c' if revoked else b'0'
            assert result == expected, (result, expected)
            print('CRL:', result, 'revoked:', revoked, 'bad signature:', broken)
            if not revoked and not broken:
                stale = subprocess.check_output(['./test'], env={**env, 'STALE': '1'}).strip()
                assert stale == b'800b010e', stale
                print('CRL stale:', stale)
    project.write_text(original)
