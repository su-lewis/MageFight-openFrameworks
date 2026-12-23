import argparse
import os
import queue
import socket
import struct
import threading
import time

os.environ.setdefault("TRITON_DEFAULT_FP_FUSION", "1")

import numpy as np
import torch

from train_value_net import (
    CHAMPION,
    INPUT_DIM,
    SpatialWDLAuxNet,
    try_load_weights,
)

CANDIDATE = "bin/data/Config/ai_value_net_candidate.bin"

CMD_EVAL_BATCH = 1
CMD_PING = 2
CMD_RELOAD = 3

MAX_BATCH = int(os.environ.get("MAGEFIGHT_GPU_MAX_BATCH", "96"))
MAX_WAIT_S = float(os.environ.get("MAGEFIGHT_GPU_MAX_WAIT_MS", "0.4")) / 1000.0
FEAT_BYTES = INPUT_DIM * 4  # 26252
MAX_ACTION_ID = 8379


def recv_exact(sock: socket.socket, n: int):
    if n == 0:
        return b""
    buf = bytearray(n)
    view = memoryview(buf)
    got = 0
    while got < n:
        r = sock.recv_into(view[got:], n - got)
        if r == 0:
            return None
        got += r
    return buf


class EvalItem:
    __slots__ = ("model_id", "features", "legal_ids", "reply_wdl", "reply_priors")

    def __init__(self, model_id: int, features: np.ndarray, legal_ids: np.ndarray):
        self.model_id = model_id
        self.features = features
        self.legal_ids = legal_ids
        self.reply_wdl = None
        self.reply_priors = None


class BatchRequest:
    __slots__ = ("items", "event")

    def __init__(self, items):
        self.items = items
        self.event = threading.Event()


class GpuEvalServer:
    def __init__(self, host: str, port: int, champ_path: str, cand_path: str):
        self.host = host
        self.port = port
        self.device = torch.device("cuda" if torch.cuda.is_available() else "cpu")
        self.use_bf16 = (self.device.type == "cuda") and (
            not hasattr(torch.cuda, "is_bf16_supported") or torch.cuda.is_bf16_supported()
        )
        self.models = {}
        self.model_paths = {0: champ_path, 1: cand_path, 2: ""}
        self.model_lock = threading.Lock()
        self.eval_queue = queue.Queue()
        self.running = True
        self.total_evals = 0
        self.total_batches = 0
        self._empty_f32 = np.empty(0, dtype=np.float32)

        for slot in (0, 1):
            p = self.model_paths[slot]
            if p and os.path.exists(p):
                self.load_slot(slot, p)

        self._warmup()

    def load_slot(self, slot: int, path: str) -> bool:
        m = SpatialWDLAuxNet(drop=0.0).to(self.device).eval()
        ok, mode = try_load_weights(m, path)
        if not ok:
            print(f"[GPU Server] Slot {slot} failed to load: {path}", flush=True)
            return False
        with self.model_lock:
            self.models[slot] = m
            self.model_paths[slot] = path
        print(f"[GPU Server] Loaded slot {slot} ({mode}) from {path}", flush=True)
        return True

    def loaded_mask(self) -> int:
        mask = 0
        with self.model_lock:
            for slot in self.models:
                if 0 <= slot < 8:
                    mask |= (1 << slot)
        return mask

    def _warmup(self):
        with self.model_lock:
            m = self.models.get(0)
        if m is None:
            return
        with torch.inference_mode(), torch.amp.autocast("cuda", enabled=self.use_bf16, dtype=torch.bfloat16):
            dummy = torch.zeros((16, INPUT_DIM), dtype=torch.float32, device=self.device)
            _ = m(dummy)
        if self.device.type == "cuda":
            torch.cuda.synchronize()
        dev_name = torch.cuda.get_device_name(0) if self.device.type == "cuda" else "CPU"
        print(f"[GPU Server] Warmed up on {dev_name} (bf16={self.use_bf16}, max_batch={MAX_BATCH})", flush=True)

    def _gpu_loop(self):
        last_stat_t = time.monotonic()
        last_evals = 0
        last_batches = 0

        while self.running:
            now = time.monotonic()
            if now - last_stat_t >= 10.0:
                de = self.total_evals - last_evals
                db = self.total_batches - last_batches
                if de > 0:
                    dt = now - last_stat_t
                    print(
                        f"[GPU Server] {de / dt:,.0f} evals/s | {db / dt:.1f} batches/s | avg_batch={de / max(1, db):.1f}",
                        flush=True,
                    )
                last_stat_t = now
                last_evals = self.total_evals
                last_batches = self.total_batches

            try:
                first_req = self.eval_queue.get(timeout=0.1)
            except queue.Empty:
                continue

            pending_reqs = [first_req]
            total_items = len(first_req.items)
            deadline = time.perf_counter() + MAX_WAIT_S

            while total_items < MAX_BATCH:
                rem = deadline - time.perf_counter()
                if rem <= 0.0:
                    break
                try:
                    nxt = self.eval_queue.get(timeout=rem)
                    pending_reqs.append(nxt)
                    total_items += len(nxt.items)
                except queue.Empty:
                    break

            by_slot = {}
            for req in pending_reqs:
                for it in req.items:
                    by_slot.setdefault(it.model_id, []).append(it)

            for slot, items in by_slot.items():
                with self.model_lock:
                    model = self.models.get(slot) or self.models.get(0)
                if model is None:
                    for it in items:
                        it.reply_wdl = np.zeros(3, dtype=np.float32)
                        n_leg = len(it.legal_ids)
                        it.reply_priors = np.full(n_leg, 1.0 / n_leg, dtype=np.float32) if n_leg > 0 else self._empty_f32
                    continue

                b = len(items)
                x_np = np.stack([it.features for it in items], axis=0)
                bx = torch.from_numpy(x_np).to(self.device, non_blocking=False)

                # Gather only legal action logits on GPU (transfers ~5 KB instead of ~2-3 MB!)
                row_parts = []
                col_parts = []
                lengths = []
                for i, it in enumerate(items):
                    n_leg = len(it.legal_ids)
                    lengths.append(n_leg)
                    if n_leg > 0:
                        row_parts.append(np.full(n_leg, i, dtype=np.int64))
                        col_parts.append(np.clip(it.legal_ids.astype(np.int64), 0, MAX_ACTION_ID))

                with torch.inference_mode(), torch.amp.autocast("cuda", enabled=self.use_bf16, dtype=torch.bfloat16):
                    wdl_l, _aux, pol_l = model(bx)
                    if row_parts:
                        rows_t = torch.from_numpy(np.concatenate(row_parts)).to(self.device, non_blocking=False)
                        cols_t = torch.from_numpy(np.concatenate(col_parts)).to(self.device, non_blocking=False)
                        gathered_t = pol_l.float()[rows_t, cols_t]
                    else:
                        gathered_t = None

                wdl_cpu = wdl_l.float().cpu().numpy()
                gathered_cpu = gathered_t.cpu().numpy() if gathered_t is not None else None

                off = 0
                for i, it in enumerate(items):
                    it.reply_wdl = np.ascontiguousarray(wdl_cpu[i], dtype=np.float32)
                    n_leg = lengths[i]
                    if n_leg == 0:
                        it.reply_priors = self._empty_f32
                    else:
                        sel = gathered_cpu[off : off + n_leg]
                        off += n_leg
                        sel = np.clip(sel - np.max(sel), -20.0, 0.0)
                        ex = np.exp(sel)
                        s = float(ex.sum())
                        it.reply_priors = (
                            np.ascontiguousarray(ex / s, dtype=np.float32)
                            if s > 1e-9
                            else np.full(n_leg, 1.0 / n_leg, dtype=np.float32)
                        )

                self.total_evals += b
                self.total_batches += 1

            for req in pending_reqs:
                req.event.set()

    def _handle_client(self, sock: socket.socket):
        sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        empty_u16 = np.empty(0, dtype=np.uint16)
        try:
            while self.running:
                hdr = recv_exact(sock, 4)
                if hdr is None:
                    break
                cmd, model_id, count = struct.unpack("<BBH", hdr)

                if cmd == CMD_PING:
                    sock.sendall(struct.pack("<BB", 1, self.loaded_mask()))
                    continue

                if cmd == CMD_RELOAD:
                    plen_b = recv_exact(sock, 2)
                    if plen_b is None:
                        break
                    (plen,) = struct.unpack("<H", plen_b)
                    if plen > 0:
                        pb = recv_exact(sock, plen)
                        if pb is None:
                            break
                        path = bytes(pb).decode("utf-8", errors="ignore")
                    else:
                        path = self.model_paths.get(model_id, "")
                    ok = self.load_slot(model_id, path) if path else False
                    sock.sendall(struct.pack("<B", 1 if ok else 0))
                    continue

                if cmd == CMD_EVAL_BATCH:
                    if count == 0:
                        continue
                    items = []
                    bad = False
                    for _ in range(count):
                        ihdr = recv_exact(sock, 4)
                        if ihdr is None:
                            bad = True
                            break
                        num_legal, _pad = struct.unpack("<HH", ihdr)
                        fb = recv_exact(sock, FEAT_BYTES)
                        if fb is None:
                            bad = True
                            break
                        # Fresh bytearray per item -> zero-copy view is safe.
                        feats = np.frombuffer(fb, dtype=np.float32)
                        if num_legal > 0:
                            lb = recv_exact(sock, num_legal * 2)
                            if lb is None:
                                bad = True
                                break
                            legal_ids = np.frombuffer(lb, dtype=np.uint16)
                        else:
                            legal_ids = empty_u16
                        items.append(EvalItem(model_id, feats, legal_ids))
                    if bad:
                        break

                    req = BatchRequest(items)
                    self.eval_queue.put(req)
                    req.event.wait()

                    out_chunks = []
                    for it in items:
                        out_chunks.append(it.reply_wdl.tobytes())
                        if len(it.reply_priors) > 0:
                            out_chunks.append(it.reply_priors.tobytes())
                    sock.sendall(b"".join(out_chunks))
                    continue

                break
        except (OSError, BrokenPipeError, ConnectionResetError):
            pass
        finally:
            try:
                sock.close()
            except OSError:
                pass

    def serve(self):
        threading.Thread(target=self._gpu_loop, daemon=True).start()
        srv = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        srv.bind((self.host, self.port))
        srv.listen(64)
        srv.settimeout(0.5)
        print(f"[GPU Server] Listening on {self.host}:{self.port} (mask=0x{self.loaded_mask():x})", flush=True)

        try:
            while self.running:
                try:
                    conn, _addr = srv.accept()
                except socket.timeout:
                    continue
                threading.Thread(target=self._handle_client, args=(conn,), daemon=True).start()
        except KeyboardInterrupt:
            pass
        finally:
            self.running = False
            srv.close()


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--host", default="127.0.0.1")
    ap.add_argument("--port", type=int, default=5556)
    ap.add_argument("--champ", default=CHAMPION)
    ap.add_argument("--cand", default=CANDIDATE)
    args = ap.parse_args()
    GpuEvalServer(args.host, args.port, args.champ, args.cand).serve()


if __name__ == "__main__":
    main()