"""실제 FHIR R4 테스트 데이터베이스에 대한 선택적 충돌 테스트용 루프백 HTTP 릴레이이다."""
import http.client
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import threading
from urllib.parse import urlsplit

from fhir_http import Patients


# 루프백 중계기에서 HTTP 응답 경계를 제어한다. 실제 FHIR 서버가 쓰기를 반영한 뒤 응답이 유실되는 시점을 재현하는 데 쓴다.
class HapiRelay:
    def __init__(self, base):
        Patients(base, 10).check_r4()
        upstream = urlsplit(base)
        prefix = upstream.path.rstrip("/")
        self.upstream = upstream
        self.prefix = prefix
        self.action = None
        self.puts = []
        self.rows = {}
        self.entered = threading.Event()
        self.release = threading.Event()
        relay = self

        class Handler(BaseHTTPRequestHandler):
            def log_message(self, *args):
                pass

            def forward(self):
                if self.command == "GET" and urlsplit(self.path).path.startswith(prefix + "/Patient/"):
                    relay.pause("before_lookup")
                length = int(self.headers.get("Content-Length", 0))
                body = self.rfile.read(length) if length else None
                # HAPI의 절대 페이징 링크가 계속 이 릴레이를 가리키도록 Host를 보존한다.
                headers = {k: self.headers[k] for k in ("Host", "Accept", "Content-Type", "Prefer",
                           "Cache-Control", "If-None-Match", "If-Match") if k in self.headers}
                status, media, data = relay.request(self.command, self.path, body, headers)
                if self.command == "PUT" and status in (200, 201):
                    patient = json.loads(data)
                    rid = patient["id"]
                    relay.rows[rid] = patient
                    relay.puts.append(rid)
                    relay.pause("after_store")
                try:
                    self.send_response(status)
                    self.send_header("Content-Type", media)
                    self.send_header("Content-Length", str(len(data)))
                    self.end_headers()
                    self.wfile.write(data)
                except ConnectionError:
                    pass  # HTTP 호출이 진행 중일 때 테스트가 수신기를 종료했다

            do_GET = do_PUT = forward

        self.server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
        self.base = f"http://127.0.0.1:{self.server.server_port}{prefix}"
        self.thread = threading.Thread(target=self.server.serve_forever, kwargs={"poll_interval": 0.02})
        self.thread.start()

    def request(self, method, path, body=None, headers=None):
        conn = http.client.HTTPConnection(self.upstream.hostname, self.upstream.port, timeout=10)
        try:
            conn.request(method, path, body=body, headers=headers or {"Accept": "application/fhir+json"})
            response = conn.getresponse()
            return response.status, response.getheader("Content-Type", "application/fhir+json"), response.read()
        finally:
            conn.close()

    def pause(self, boundary):
        if self.action == boundary:
            self.action = None
            self.entered.set()
            if not self.release.wait(15):
                raise TimeoutError("receiver did not reach the crash boundary")

    def versions(self, rid):
        status, _, data = self.request("GET", f"{self.prefix}/Patient/{rid}/_history?_count=2")
        bundle = json.loads(data)
        if (status != 200 or bundle.get("type") != "history" or bundle.get("resourceType") != "Bundle"
                or any(link.get("relation") == "next" for link in bundle.get("link", []))):
            raise ValueError("expected a complete Patient history")
        return [entry["resource"]["meta"]["versionId"] for entry in bundle["entry"]]

    def close(self):
        self.release.set()
        self.server.shutdown()
        self.thread.join(5)
        self.server.server_close()
