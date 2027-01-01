#!/usr/bin/env python3
"""多线程 HTTP Range 分块下载器（阿里云 OSS 实测可用）。

用法:
    python3 scripts/download_oss_multithread.py URL [-o OUT] [-c 32] [-s 8MiB]
                                                      [--crc64 十进制值] [--resume]

特性:
  * 固定大小分块 + Range 并发，默认 32 连接（-c 可调）
  * <out>.dlstate 记录已完成块，中断后同命令重跑即续传
  * 每块独立重试（指数退避），单连接失效自动重连
  * 每秒打印进度、速度、ETA
  * 可选校验: Content-Length 必校验；--crc64 传入 OSS x-oss-hash-crc64ecma 做 CRC-64/XZ 校验
"""
import argparse
import http.client
import os
import queue
import re
import ssl
import sys
import threading
import time
import urllib.parse
import urllib.request

CHUNK_DEFAULT = 8 * 1024 * 1024


def parse_size(s: str) -> int:
    s = s.strip().upper()
    m = re.fullmatch(r"(\d+(?:\.\d+)?)([KMGT]?I?B?)", s)
    if not m:
        raise argparse.ArgumentTypeError(f"bad size: {s}")
    n = float(m.group(1))
    unit = m.group(2)
    mul = {"": 1, "B": 1, "K": 1024, "KB": 1024, "KIB": 1024,
           "M": 1024**2, "MB": 1024**2, "MIB": 1024**2,
           "G": 1024**3, "GB": 1024**3, "GIB": 1024**3,
           "T": 1024**4, "TB": 1024**4, "TIB": 1024**4}
    return int(n * mul[unit])


def probe_total(url: str, timeout=30, tries=6) -> int:
    """用 Range: bytes=0-0 拿 Content-Range 里的总大小；HEAD 在代理下容易 SSL EOF，故重试+回退。"""
    u = urllib.parse.urlsplit(url)
    path = u.path + ("?" + u.query if u.query else "")
    last = None
    for i in range(tries):
        conn = None
        try:
            conn = http.client.HTTPSConnection(u.hostname, u.port or 443, timeout=timeout,
                                               context=ssl.create_default_context())
            conn.putrequest("GET", path)
            conn.putheader("Range", "bytes=0-0")
            conn.putheader("User-Agent", "elish-dl/1.0")
            conn.endheaders()
            r = conn.getresponse()
            cr = r.getheader("Content-Range", "")
            r.read()
            if r.status != 206:
                raise RuntimeError(f"HTTP {r.status} no Content-Range {cr!r}")
            m = re.match(r"bytes 0-0/(\d+)", cr)
            if not m:
                raise RuntimeError("bad Content-Range " + cr)
            return int(m.group(1))
        except Exception as e:
            last = e
            time.sleep(1 + i)
        finally:
            if conn:
                conn.close()
    raise SystemExit(f"probe failed after {tries} tries: {last}")


_CRC64_TABLE = None


def crc64ecma(data: bytes, crc: int = 0) -> int:
    """阿里云 OSS crc64ecma 的纯表驱动更新（反射多项式 0xC96C5795D7870F42）。
    调用方需以 init=~0 起步，最后再 ^0xFFFFFFFFFFFFFFFF（CRC-64/XZ），见 run()。"""
    global _CRC64_TABLE
    if _CRC64_TABLE is None:
        poly = 0xC96C5795D7870F42
        table = []
        for i in range(256):
            c = i
            for _ in range(8):
                c = (c >> 1) ^ poly if c & 1 else c >> 1
            table.append(c)
        _CRC64_TABLE = table
    t = _CRC64_TABLE
    for b in data:
        crc = t[(crc ^ b) & 0xFF] ^ (crc >> 8)
    return crc


class Downloader:
    def __init__(self, url, out, conns=32, chunk=CHUNK_DEFAULT, crc64_expected=None,
                 resume=True, max_errors=200):
        self.url = url
        self.out = out
        self.conns = conns
        self.chunk = chunk
        self.crc64_expected = crc64_expected
        self.max_errors = max_errors
        self.state_path = out + ".dlstate"
        u = urllib.parse.urlsplit(url)
        self.scheme, self.host, self.path = u.scheme, u.hostname, u.path + (
            "?" + u.query if u.query else "")
        self.port = u.port
        self.total = probe_total(url)
        self.nchunks = (self.total + chunk - 1) // chunk
        self.lock = threading.Lock()
        self.done = bytearray(self.nchunks)  # 1=已完成
        self.done_count = 0
        self.done_bytes = 0
        self.started_at = time.time()
        self._load_or_init(resume)

    def _load_or_init(self, resume):
        if resume and os.path.exists(self.state_path) and os.path.exists(self.out):
            try:
                import json
                st = json.load(open(self.state_path))
                if (st.get("url") == self.url and st.get("total") == self.total
                        and st.get("chunk") == self.chunk):
                    for i in st.get("done", []):
                        if 0 <= i < self.nchunks and not self.done[i]:
                            self.done[i] = 1
                            self.done_bytes += min(self.chunk, self.total - i * self.chunk)
                            self.done_count += 1
                    print(f"[resume] {self.done_count}/{self.nchunks} 块已完成", flush=True)
                    return
            except Exception as e:
                print(f"[warn] state unreadable: {e}", flush=True)
        # 新下载
        with open(self.out, "wb") as f:
            f.truncate(self.total)
        self._save_state()

    def _save_state(self):
        import json
        tmp = self.state_path + ".tmp"
        st = {"url": self.url, "total": self.total, "chunk": self.chunk,
              "done": [i for i in range(self.nchunks) if self.done[i]]}
        with open(tmp, "w") as f:
            json.dump(st, f)
        os.replace(tmp, self.state_path)

    def _connect(self):
        timeout = 60
        if self.scheme == "https":
            return http.client.HTTPSConnection(self.host, self.port or 443,
                                               timeout=timeout,
                                               context=ssl.create_default_context())
        return http.client.HTTPConnection(self.host, self.port or 80, timeout=timeout)

    def _fetch_chunk(self, idx):
        start = idx * self.chunk
        end = min(start + self.chunk - 1, self.total - 1)
        want = end - start + 1
        last_err = None
        for attempt in range(1, 9):
            conn = None
            try:
                conn = self._connect()
                conn.putrequest("GET", self.path)
                conn.putheader("Range", f"bytes={start}-{end}")
                conn.putheader("Host", self.host)
                conn.putheader("User-Agent", "elish-dl/1.0")
                conn.endheaders()
                resp = conn.getresponse()
                if resp.status != 206:
                    raise RuntimeError(f"HTTP {resp.status} for chunk {idx}")
                data = resp.read(want + 1024)
                if len(data) != want:
                    raise RuntimeError(f"short read {len(data)}/{want}")
                fd = os.open(self.out, os.O_WRONLY)
                try:
                    os.pwrite(fd, data, start)
                finally:
                    os.close(fd)
                return idx, want
            except Exception as e:
                last_err = e
                time.sleep(min(2 ** (attempt - 2), 8) if attempt > 1 else 0.2)
            finally:
                if conn:
                    try:
                        conn.close()
                    except Exception:
                        pass
        raise RuntimeError(f"chunk {idx} failed: {last_err}")

    def run(self):
        q = queue.Queue()
        for i in range(self.nchunks):
            if not self.done[i]:
                q.put(i)
        stop = threading.Event()
        errs = []

        def worker():
            while not stop.is_set():
                try:
                    idx = q.get(timeout=0.5)
                except queue.Empty:
                    return
                try:
                    _, n = self._fetch_chunk(idx)
                    with self.lock:
                        self.done[idx] = 1
                        self.done_count += 1
                        self.done_bytes += n
                        self._save_state()
                except Exception as e:
                    # 单块连续重试仍失败（SSL EOF/断网）时重新排队，不终止整个下载；
                    # 总失败次数超过阈值才放弃，防止死循环。
                    with self.lock:
                        errs.append(str(e))
                        if len(errs) >= self.max_errors:
                            stop.set()
                            return
                    q.put(idx)
                    time.sleep(1)

        threads = [threading.Thread(target=worker, daemon=True) for _ in range(self.conns)]
        t0 = time.time()
        last = t0
        last_bytes = self.done_bytes
        for t in threads:
            t.start()
        try:
            while any(t.is_alive() for t in threads):
                time.sleep(1)
                now = time.time()
                with self.lock:
                    db = self.done_bytes
                    dc = self.done_count
                speed = db - last_bytes
                pct = db * 100.0 / self.total
                eta = (self.total - db) / speed if speed > 0 else 0
                print(f"\r{pct:6.2f}%  {db/1048576:8.1f}/{self.total/1048576:.1f} MiB  "
                      f"{speed/1048576:6.1f} MiB/s  ETA {int(eta)}s  chunks {dc}/{self.nchunks}",
                      end="", flush=True)
                last, last_bytes = now, db
                if stop.is_set():
                    break
        except KeyboardInterrupt:
            stop.set()
        for t in threads:
            t.join()
        print()
        if self.done_count != self.nchunks:
            print(f"[partial] {self.done_count}/{self.nchunks} (重试过的错误 {len(errs)} 次)")
            return False
        if errs:
            print(f"[info] 已恢复 {len(errs)} 次瞬时网络错误（SSL EOF 等）")
        # 校验
        size = os.path.getsize(self.out)
        if size != self.total:
            print(f"[error] size {size} != {self.total}")
            return False
        if self.crc64_expected is not None:
            print("[verify] CRC64...", flush=True)
            crc = 0xFFFFFFFFFFFFFFFF
            with open(self.out, "rb") as f:
                while True:
                    b = f.read(8 * 1024 * 1024)
                    if not b:
                        break
                    crc = crc64ecma(b, crc)
            crc ^= 0xFFFFFFFFFFFFFFFF
            ok = crc == self.crc64_expected
            print(f"[verify] crc64 {crc} expected {self.crc64_expected} -> {'OK' if ok else 'MISMATCH'}")
            os.remove(self.state_path)
            return ok
        os.remove(self.state_path)
        print("[done]", self.out, size, "bytes")
        return True


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("url")
    ap.add_argument("-o", "--out")
    ap.add_argument("-c", "--conns", type=int, default=32)
    ap.add_argument("-s", "--chunk", default="8MiB", type=parse_size)
    ap.add_argument("--crc64", type=int, default=None)
    ap.add_argument("--no-resume", action="store_true")
    a = ap.parse_args()
    out = a.out or os.path.basename(urllib.parse.urlsplit(a.url).path)
    print(f"GET {a.url}\n -> {out}  conns={a.conns} chunk={a.chunk} crc64={a.crc64}", flush=True)
    d = Downloader(a.url, out, a.conns, a.chunk, a.crc64, resume=not a.no_resume)
    ok = d.run()
    sys.exit(0 if ok else 1)


if __name__ == "__main__":
    main()
