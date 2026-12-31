#!/usr/bin/env python3
"""Mirror the USA discs of a login-gated Internet Archive item into an open item.

Source: psx-chd-roms-n  ("PSX CHD ROMS N", in archive.org's `loggedin` collection:
every file answers 401/403 without a logged-in cookie). Target: a new open item
(psx-chd-roms-n-usa) created and filled by this script, so the ROM Store catalog
can list the N titles and every console downloads them without an account.

Runs on a GitHub Actions runner (workflow mirror-ps1-n-usa.yml); needs four secrets:
  IA_COOKIE_USER  logged-in-user cookie (email, URL-encoded: name%40example.com)
  IA_COOKIE_SIG   logged-in-sig cookie
  IA_S3_ACCESS    archive.org S3 access key  (https://archive.org/account/s3.php)
  IA_S3_SECRET    archive.org S3 secret key

One archive.org download connection is throttled to about 1 MB/s, so several
files are mirrored at once (each worker downloads a whole file, verifies its
md5, uploads it, deletes it). Resumable: files already in the target item (same
name and size) are skipped, a run stops cleanly when its time budget is spent
(exit 3) and can simply be dispatched again until it prints "complete" (exit 0).
"""
import argparse
import hashlib
import http.client
import json
import os
import sys
import threading
import time
import urllib.error
import urllib.parse
import urllib.request
from concurrent.futures import ThreadPoolExecutor

SOURCE = "psx-chd-roms-n"
TARGET = "psx-chd-roms-n-usa"
MATCH = "(USA)"
EXT = ".chd"
CHUNK = 1024 * 1024
UA = "ps5-romstore-mirror/1.0 (github.com/eric-m1p/ps5-romstore)"

# Item metadata written when the target item is created on the first upload.
TARGET_META = {
    "mediatype": "software",
    "collection": "opensource_media",
    "title": "PSX CHD ROMS N (USA) - Redump CHD",
    "creator": "ROM Store",
    "subject": "PlayStation; PSX; PS1; CHD; Redump; USA; romset",
    "description": (
        "USA discs of the PlayStation Redump CHD set, letter N (the source item "
        "psx-chd-roms-n is in archive.org's logged-in collection). Mirrored so the "
        "PS5 ROM Store catalog (github.com/eric-m1p/ps5-romstore) can list these "
        "titles without a login. Files are unchanged copies of "
        "https://archive.org/details/psx-chd-roms-n"
    ),
    "original-source": "https://archive.org/details/psx-chd-roms-n",
}


def metadata(identifier):
    url = "https://archive.org/metadata/" + urllib.parse.quote(identifier)
    request = urllib.request.Request(url, headers={"User-Agent": UA})
    with urllib.request.urlopen(request, timeout=90) as response:
        return json.loads(response.read().decode("utf-8"))


def source_files():
    payload = metadata(SOURCE)
    files = []
    for item in payload.get("files", []):
        name = item.get("name", "")
        if not name.lower().endswith(EXT) or (MATCH and MATCH not in name):
            continue
        files.append({"name": name, "size": int(item.get("size") or 0),
                      "md5": str(item.get("md5", "")).lower()})
    files.sort(key=lambda entry: (entry["size"], entry["name"]))
    return files


def target_sizes():
    try:
        payload = metadata(TARGET)
    except urllib.error.HTTPError:
        return {}
    except Exception:
        return {}
    if not payload or not payload.get("files"):
        return {}
    return {item["name"]: int(item.get("size") or 0) for item in payload["files"]
            if not item["name"].startswith("_")}


def download(file, cookies, destination):
    """Download one source file with the logged-in cookies; verify size and md5."""
    url = "https://archive.org/download/%s/%s" % (SOURCE, urllib.parse.quote(file["name"]))
    request = urllib.request.Request(url, headers={"User-Agent": UA, "Cookie": cookies})
    digest = hashlib.md5()
    written = 0
    with urllib.request.urlopen(request, timeout=180) as response, open(destination, "wb") as out:
        while True:
            chunk = response.read(CHUNK)
            if not chunk:
                break
            out.write(chunk)
            digest.update(chunk)
            written += len(chunk)
    if written != file["size"]:
        raise RuntimeError("size mismatch: got %d, expected %d" % (written, file["size"]))
    if file["md5"] and digest.hexdigest() != file["md5"]:
        raise RuntimeError("md5 mismatch: got %s, expected %s" % (digest.hexdigest(), file["md5"]))


def upload(file, path, credentials, create):
    """PUT one file into the target item through the archive.org S3 endpoint."""
    access, secret = credentials
    name = urllib.parse.quote(file["name"])
    headers = {
        "Authorization": "LOW %s:%s" % (access, secret),
        "x-archive-queue-derive": "0",
        "User-Agent": UA,
        "Content-Type": "application/octet-stream",
        "Content-Length": str(file["size"]),
    }
    if create:
        headers["x-archive-auto-make-bucket"] = "1"
        for key, value in TARGET_META.items():
            headers["x-archive-meta-" + key] = value
    conn = http.client.HTTPSConnection("s3.us.archive.org", timeout=3600)
    try:
        conn.putrequest("PUT", "/%s/%s" % (TARGET, name), skip_accept_encoding=True)
        for key, value in headers.items():
            conn.putheader(key, value)
        conn.endheaders()
        with open(path, "rb") as handle:
            while True:
                chunk = handle.read(CHUNK)
                if not chunk:
                    break
                conn.send(chunk)
        response = conn.getresponse()
        body = response.read(4096).decode("utf-8", "replace")
        if response.status not in (200, 201):
            raise RuntimeError("upload HTTP %s: %s" % (response.status, body[:300]))
    finally:
        conn.close()


def main():
    global SOURCE, TARGET, MATCH, EXT, TARGET_META
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--budget-minutes", type=float, default=300.0,
                        help="stop cleanly after this long (re-run to continue)")
    parser.add_argument("--workers", type=int, default=6, help="files mirrored at once")
    parser.add_argument("--list", action="store_true", help="print the selection and exit")
    parser.add_argument("--source", default=SOURCE, help="source item identifier")
    parser.add_argument("--target", default=TARGET, help="target (open) item identifier")
    parser.add_argument("--ext", default=EXT, help="file extension to mirror (default .chd)")
    parser.add_argument("--match", default=MATCH, help="substring required in file names (empty = all)")
    parser.add_argument("--title", default=TARGET_META["title"], help="target item title")
    parser.add_argument("--subject", default=TARGET_META["subject"], help="target item subject")
    parser.add_argument("--description", default=TARGET_META["description"], help="target item description")
    args = parser.parse_args()

    SOURCE, TARGET, MATCH, EXT = args.source, args.target, args.match, args.ext.lower()
    TARGET_META = dict(TARGET_META, title=args.title, subject=args.subject,
                       description=args.description,
                       **{"original-source": "https://archive.org/details/" + SOURCE})

    files = source_files()
    total_bytes = sum(f["size"] for f in files)
    print("source %s: %d %s files%s, %.1f GB" % (SOURCE, len(files), EXT, " matching " + MATCH if MATCH else "",
                                                 total_bytes / 1e9), flush=True)
    if args.list:
        for f in files[:10]:
            print("  %s (%.0f MB)" % (f["name"], f["size"] / 1e6))
        print("  ...")
        return 0

    cookie_user = os.environ.get("IA_COOKIE_USER", "")
    cookie_sig = os.environ.get("IA_COOKIE_SIG", "")
    access = os.environ.get("IA_S3_ACCESS", "")
    secret = os.environ.get("IA_S3_SECRET", "")
    missing = [name for name, value in (("IA_COOKIE_USER", cookie_user), ("IA_COOKIE_SIG", cookie_sig),
                                        ("IA_S3_ACCESS", access), ("IA_S3_SECRET", secret)) if not value]
    if missing:
        print("missing repository secrets: " + ", ".join(missing), file=sys.stderr)
        return 1
    cookies = "logged-in-user=%s; logged-in-sig=%s" % (cookie_user, cookie_sig)

    existing = target_sizes()
    todo = [f for f in files if existing.get(f["name"]) != f["size"]]
    print("target %s: %d/%d already present, %d to mirror"
          % (TARGET, len(files) - len(todo), len(files), len(todo)), flush=True)
    if not todo:
        print("complete: nothing to mirror", flush=True)
        return 0

    scratch = os.path.join(os.environ.get("RUNNER_TEMP", "/tmp"), "mirror-ps1-n")
    os.makedirs(scratch, exist_ok=True)
    started = time.time()
    deadline = started + args.budget_minutes * 60
    created = bool(existing)
    create_lock = threading.Lock()
    report_lock = threading.Lock()
    state = {"done": 0, "bytes": 0, "failures": [], "skipped": 0, "exceeded": False}

    def mirror_one(file, force_create):
        """Returns True when the file was mirrored, False on failure."""
        nonlocal created
        path = os.path.join(scratch, "part-%s.bin" % hashlib.md5(file["name"].encode()).hexdigest()[:10])
        for attempt in range(1, 4):
            try:
                if os.path.exists(path):
                    os.remove(path)
                download(file, cookies, path)
                with create_lock:
                    create = force_create or not created
                upload(file, path, (access, secret), create=create)
                with create_lock:
                    created = True
                if os.path.exists(path):
                    os.remove(path)
                return True
            except Exception as error:
                print("  retry %d/3 %s: %s" % (attempt, file["name"], str(error)[:200]), flush=True)
                time.sleep(5 * attempt)
        try:
            if os.path.exists(path):
                os.remove(path)
        except OSError:
            pass
        return False

    def work(file, force_create=False):
        if time.time() > deadline:
            with report_lock:
                state["skipped"] += 1
                state["exceeded"] = True
            return
        if mirror_one(file, force_create):
            with report_lock:
                state["done"] += 1
                state["bytes"] += file["size"]
                elapsed = max(1.0, time.time() - started)
                print("[done %d/%d] %s  %.0f MB  | %.1f GB, %.1f MB/s avg, %.0f min in"
                      % (state["done"], len(todo), file["name"], file["size"] / 1e6,
                         state["bytes"] / 1e9, state["bytes"] / elapsed / 1e6, elapsed / 60), flush=True)
        else:
            with report_lock:
                state["failures"].append(file["name"])

    # Create the item with its first (smallest) file alone, then mirror the rest in parallel.
    first, rest = todo[0], todo[1:]
    if not created:
        work(first, force_create=True)
    else:
        rest = todo
    with ThreadPoolExecutor(max_workers=max(1, args.workers)) as pool:
        list(pool.map(work, rest))

    if state["failures"]:
        print("FAILED %d file(s): %s" % (len(state["failures"]), ", ".join(state["failures"][:10])),
              file=sys.stderr, flush=True)
        return 1
    if state["exceeded"]:
        print("budget reached: %d mirrored this run, %d left - dispatch again to continue"
              % (state["done"], state["skipped"]), flush=True)
        return 3
    print("complete: %d files mirrored (%.1f GB this run), %.1f min"
          % (state["done"], state["bytes"] / 1e9, (time.time() - started) / 60), flush=True)
    return 0


if __name__ == "__main__":
    sys.exit(main())
