import http.server
import pathlib
import ssl
import subprocess
import sys
import tempfile
import threading

class Handler(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        assert self.headers['X-Test'] == 'local'
        assert self.headers.get_all('User-Agent') == ['app/1']
        assert not self.headers.get('Cookie') and not self.headers.get('Authorization')
        self.send_response(200)
        self.send_header('Content-Length', '8')
        self.send_header('Set-Cookie', 'test=secret')
        self.end_headers()
        self.wfile.write(b'\0\xffbinary' if self.path == '/binary' else b'verified')

with tempfile.TemporaryDirectory(dir=sys.argv[1]) as directory:
    key = pathlib.Path(directory) / 'key'
    cert = pathlib.Path(directory) / 'cert'
    subprocess.run(['openssl','req','-x509','-newkey','rsa:2048','-nodes','-days','1',
                    '-subj','/CN=localhost','-addext','subjectAltName=DNS:localhost',
                    '-keyout',key,'-out',cert],check=True,stderr=subprocess.PIPE)
    context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    context.load_cert_chain(cert,key)
    with http.server.HTTPServer(('127.0.0.1',0),Handler) as server:
        server.socket = context.wrap_socket(server.socket,server_side=True)
        thread = threading.Thread(target=server.serve_forever,daemon=True)
        thread.start()
        try:
            subprocess.run([sys.argv[2],cert,f'https://localhost:{server.server_port}/',
                            f'https://127.0.0.1:{server.server_port}/'],check=True,timeout=20)
        finally:
            server.shutdown()
            thread.join()
