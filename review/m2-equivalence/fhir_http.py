"""Minimal synchronous FHIR R4 Patient client for a dedicated loopback server.

Stdlib only. No proxies, no redirects, no automatic retries. Errors carry fixed
codes and never include payload values.
"""

import http.client
import math
import re
from urllib.parse import urljoin, urlsplit

import compare

MAX_RESOURCE_BYTES = 1 << 20
MAX_RESPONSE_BYTES = 8 << 20
MAX_PAGES = 1000
MAX_URL_LEN = 4096
SERVER_META = ("versionId", "lastUpdated")
LOOPBACK = {"127.0.0.1", "::1"}
FHIR_JSON = "application/fhir+json"
_URL_CHARS = re.compile(r"[A-Za-z0-9._~!$&'()*+,;=:@/%\-]*")
_BAD_ESCAPES = re.compile(r"%(2e|2f|5c|00)", re.IGNORECASE)


class FhirError(Exception):
    """FHIR failure; message is a fixed code without payload data."""


class UnconfirmedWrite(FhirError):
    """A PUT was sent but the client could not confirm its completion."""


class PreexistingPatient(FhirError):
    """The read found an existing Patient before this receiver tried to create it."""


def _parse_json(raw, limit):
    if not isinstance(raw, (bytes, bytearray)) or len(raw) > limit:
        raise FhirError("invalid_json")
    try:
        return compare.parse_json(raw)
    except compare.Incomparable:
        raise FhirError("invalid_json") from None


def _check_patient(resource, expected_id=None):
    if not isinstance(resource, dict) or resource.get("resourceType") != "Patient":
        raise FhirError("not_patient")
    if not compare.is_fhir_id(resource.get("id")):
        raise FhirError("invalid_id")
    if expected_id is not None and resource["id"] != expected_id:
        raise FhirError("id_mismatch")
    if "meta" in resource:
        meta = resource["meta"]
        if not isinstance(meta, dict):
            raise FhirError("invalid_meta")
        if "versionId" in meta and not compare.is_fhir_id(meta["versionId"]):
            raise FhirError("invalid_meta")
        if "lastUpdated" in meta and not compare.is_nonempty_str(meta["lastUpdated"]):
            raise FhirError("invalid_meta")
    return resource


def _strip_server_meta(resource):
    result = dict(resource)
    if isinstance(result.get("meta"), dict):
        meta = {k: v for k, v in result["meta"].items() if k not in SERVER_META}
        if meta:
            result["meta"] = meta
        else:
            del result["meta"]
    return result


def _split_loopback(url):
    """Return (host, port, path, query) for an allowed loopback http URL."""
    if not isinstance(url, str) or not url or len(url) > MAX_URL_LEN:
        raise FhirError("invalid_url")
    try:
        parts = urlsplit(url)
        port = parts.port if parts.port is not None else 80
    except ValueError:
        raise FhirError("invalid_url") from None
    host = parts.hostname
    if (
        parts.scheme != "http"
        or not port
        or not url.isascii()
        or any(ord(c) <= 32 or ord(c) == 127 for c in url)
        or host not in LOOPBACK
        or parts.username is not None
        or parts.password is not None
        or parts.fragment
        or "#" in url
        or not _URL_CHARS.fullmatch(parts.path)
        or not _URL_CHARS.fullmatch(parts.query.replace("?", ""))
        or _BAD_ESCAPES.search(parts.path)
        or any(seg in (".", "..") for seg in parts.path.split("/"))
    ):
        raise FhirError("invalid_url")
    return host, port, parts.path, parts.query


class Patients:
    def __init__(self, base, timeout):
        host, port, path, query = _split_loopback(base)
        if query:
            raise FhirError("invalid_url")
        if (
            isinstance(timeout, bool)
            or not isinstance(timeout, (int, float))
            or not math.isfinite(timeout)
            or timeout <= 0
        ):
            raise FhirError("invalid_timeout")
        self._origin = urlsplit(base)._replace(path="", query="", fragment="").geturl()
        self._host = host
        self._port = port
        self._path = path.rstrip("/")
        self._timeout = timeout
        self._ownership = {}

    def _request(self, method, target, body=None, headers=None):
        all_headers = {"Accept": FHIR_JSON, "Connection": "close"}
        all_headers.update(headers or {})
        conn = http.client.HTTPConnection(self._host, self._port, timeout=self._timeout)
        try:
            conn.request(method, target or "/", body=body, headers=all_headers)
            resp = conn.getresponse()
            data = resp.read(MAX_RESPONSE_BYTES + 1)
            ctype = (resp.getheader("Content-Type") or "").lower()
            status = resp.status
        except (OSError, http.client.HTTPException):
            raise FhirError("transport") from None
        finally:
            conn.close()
        if len(data) > MAX_RESPONSE_BYTES:
            raise FhirError("response_too_large")
        return status, ctype, data

    @staticmethod
    def _json_body(ctype, data):
        media = ctype.split(";", 1)[0].strip()
        if media not in (FHIR_JSON, "application/json"):
            raise FhirError("bad_content_type")
        return _parse_json(data, MAX_RESPONSE_BYTES)

    def _patient_target(self, patient_id):
        if not compare.is_fhir_id(patient_id):
            raise FhirError("invalid_id")
        return self._path + "/Patient/" + patient_id

    def _next_target(self, url, current):
        if not isinstance(url, str) or not url:
            raise FhirError("bad_link")
        host, port, path, query = _split_loopback(urljoin(self._origin + current, url))
        if (host, port) != (self._host, self._port):
            raise FhirError("foreign_next")
        if not (path == self._path or path.startswith(self._path + "/")):
            raise FhirError("foreign_next")
        return path + ("?" + query if query else "")

    def check_r4(self):
        status, ctype, data = self._request("GET", self._path + "/metadata")
        if status != 200:
            raise FhirError("metadata_status")
        statement = self._json_body(ctype, data)
        if (not isinstance(statement, dict) or statement.get("resourceType") != "CapabilityStatement"
                or statement.get("fhirVersion") not in ("4.0.0", "4.0.1")):
            raise FhirError("unsupported_fhir_version")

    def ids(self):
        found = set()
        target = self._path + "/Patient?_elements=id&_count=100"
        seen_targets = {target}
        for _ in range(MAX_PAGES):
            # HAPI can reuse the initial search across a subsequent write.
            status, ctype, data = self._request("GET", target, headers={"Cache-Control": "no-cache"})
            if status != 200:
                raise FhirError("search_status")
            bundle = self._json_body(ctype, data)
            if (
                not isinstance(bundle, dict)
                or bundle.get("resourceType") != "Bundle"
                or bundle.get("type") != "searchset"
            ):
                raise FhirError("not_searchset")
            entries = bundle.get("entry", [])
            links = bundle.get("link", [])
            if not isinstance(entries, list) or not isinstance(links, list):
                raise FhirError("not_searchset")
            for entry in entries:
                if not isinstance(entry, dict):
                    raise FhirError("bad_entry")
                search = entry.get("search", {})
                if not isinstance(search, dict) or search.get("mode", "match") != "match":
                    raise FhirError("bad_entry")
                resource = _check_patient(entry.get("resource"))
                if resource["id"] in found:
                    raise FhirError("duplicate_id")
                found.add(resource["id"])
            next_urls = []
            for link in links:
                if not isinstance(link, dict) or not isinstance(link.get("relation"), str):
                    raise FhirError("bad_link")
                if link["relation"] == "next":
                    next_urls.append(link.get("url"))
            if not next_urls:
                return found
            if len(next_urls) > 1:
                raise FhirError("bad_link")
            target = self._next_target(next_urls[0], target)
            if target in seen_targets:
                raise FhirError("page_cycle")
            seen_targets.add(target)
        raise FhirError("too_many_pages")

    def read(self, patient_id):
        status, ctype, data = self._request("GET", self._patient_target(patient_id),
                                            headers={"Cache-Control": "no-cache"})
        if status == 404:
            return None
        if status != 200:
            raise FhirError("read_status")
        return _check_patient(self._json_body(ctype, data), patient_id)

    def deliver(self, resources):
        if not isinstance(resources, dict):
            raise FhirError("invalid_delivery")
        if not resources:
            return
        if len(resources) != 1:
            raise FhirError("multiple_patients")
        ((patient_id, raw),) = resources.items()
        self.put_patient(patient_id, raw, self._ownership.get(patient_id, "new"), self._mark_attempt)
        self._ownership[patient_id] = "owned"

    def _mark_attempt(self, patient_id):
        self._ownership.setdefault(patient_id, "attempted")

    def put_patient(self, patient_id, raw, ownership, mark_attempt):
        """Confirm one synchronous Patient write. Persist the claim before the first outbound PUT."""
        if not compare.is_fhir_id(patient_id):
            raise FhirError("invalid_id")
        desired = _strip_server_meta(
            _check_patient(_parse_json(raw, MAX_RESOURCE_BYTES), patient_id)
        )
        body = compare.exact_json(desired).encode("utf-8")
        if len(body) > MAX_RESOURCE_BYTES:
            raise FhirError("resource_too_large")
        target = self._patient_target(patient_id)

        headers = {"Content-Type": FHIR_JSON + "; charset=utf-8", "Prefer": "return=representation"}
        existing = self.read(patient_id)
        if existing is not None:
            if ownership == "new":
                raise PreexistingPatient("preexisting_id")
            if compare.canon(_strip_server_meta(existing)) == compare.canon(desired):
                return
            if ownership != "owned":
                raise FhirError("unconfirmed_id")
            version = existing.get("meta", {}).get("versionId")
            if version is None:
                raise FhirError("missing_version")
            headers["If-Match"] = f'W/"{version}"'
        else:
            headers["If-None-Match"] = "*"

        # Record the attempt before sending: a lost response may still have written.
        mark_attempt(patient_id)
        try:
            status, ctype, data = self._request("PUT", target, body=body, headers=headers)
            if status not in (200, 201):
                raise FhirError("write_status")
            if data:
                stored = _check_patient(self._json_body(ctype, data), patient_id)
            else:
                stored = self.read(patient_id)
            if stored is None or compare.canon(_strip_server_meta(stored)) != compare.canon(desired):
                raise FhirError("write_content")
        except FhirError as exc:
            raise UnconfirmedWrite(str(exc)) from None
