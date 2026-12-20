import queue
import socket
import struct
import threading
import time
import numpy as np
import torch
from train_value_net import SpatialWDLAuxNet, CHAMPION, try_load_weights, INPUT_DIM

PORT = 5556
BATCH_TIMEOUT_S = 0.0003   # 0.3 ms micro-batch window
MAX_BATCH_STATES = 64
SEND_POLICY = False        # Matches ofApp.cpp GpuServerClient::evaluateBatchSingle (reads 1 float)
DRAW_CONTEMPT = -0.25      # Default contempt matching C++


def recv_exact(conn, n):
    buf = bytearray(n)
    view = memoryview(buf)
    got = 0
    while got < n:
        r = conn.recv_into(view[got:], n - got)
        if r == 0:
            return None
        got += r
    return buf


def client_thread(conn, req_q):
    conn.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
    reply_q = queue.Queue()
    try:
        while True:
            hdr = recv_exact(conn, 4)
            if hdr is None:
                break
            num_states = struct.unpack("<I", hdr)[0]
            if num_states == 0 or num_states > 4096:
                break
            raw = recv_exact(conn, num_states * INPUT_DIM * 4)
            if raw is None:
                break
            arr = np.frombuffer(raw, dtype=np.float32).reshape(num_states, INPUT_DIM)
            req_q.put((arr, reply_q))
            payload = reply_q.get()
            conn.sendall(payload)
    except (ConnectionResetError, BrokenPipeError, OSError):
        pass
    finally:
        conn.close()


def gpu_worker(model, device, use_bf16, req_q):
    while True:
        first_arr, first_rq = req_q.get()
        items = [(first_arr, first_rq)]
        total = first_arr.shape[0]
        deadline = time.perf_counter() + BATCH_TIMEOUT_S

        while total < MAX_BATCH_STATES:
            rem = deadline - time.perf_counter()
            if rem <= 0:
                break
            try:
                arr, rq = req_q.get(timeout=rem)
                items.append((arr, rq))
                total += arr.shape[0]
            except queue.Empty:
                break

        batch_np = items[0][0] if len(items) == 1 else np.concatenate([a for a, _ in items], axis=0)
        x = torch.from_numpy(batch_np).to(device, non_blocking=True)

        with torch.no_grad(), torch.amp.autocast("cuda", enabled=use_bf16, dtype=torch.bfloat16):
            wdl_logits, _, pol = model(x)
            wdl_p = torch.softmax(wdl_logits.float(), dim=1)
            # Scalar value with draw contempt: P(Win) - P(Loss) + contempt * P(Draw)
            val = (wdl_p[:, 0] - wdl_p[:, 2]) + DRAW_CONTEMPT * wdl_p[:, 1]

        val_np = np.ascontiguousarray(val.unsqueeze(1).float().cpu().numpy())
        pol_np = np.ascontiguousarray(pol.float().cpu().numpy()) if SEND_POLICY else None

        offset = 0
        for arr, rq in items:
            n = arr.shape[0]
            out = val_np[offset : offset + n].tobytes()
            if pol_np is not None:
                out += pol_np[offset : offset + n].tobytes()
            rq.put(out)
            offset += n


def main():
    device = torch.device("cuda" if torch.cuda.is_available() else "cpu")
    print(f"[GPU Server] Initializing on {device}...")
    if device.type == "cuda":
        print(f"[GPU Server] Device 0: {torch.cuda.get_device_name(0)}")

    model = SpatialWDLAuxNet(drop=0.0).to(device)
    resumed, mode = try_load_weights(model, CHAMPION)
    if not resumed:
        print(f"[GPU Server] Warning: Could not load {CHAMPION}, running random weights.")
    else:
        print(f"[GPU Server] Loaded champion ({mode}) from {CHAMPION}")
    model.eval()

    use_bf16 = (device.type == "cuda") and (
        not hasattr(torch.cuda, "is_bf16_supported") or torch.cuda.is_bf16_supported()
    )

    req_q = queue.Queue()
    threading.Thread(target=gpu_worker, args=(model, device, use_bf16, req_q), daemon=True).start()

    server = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    server.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    server.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
    server.bind(("127.0.0.1", PORT))
    server.listen(32)
    print(f"[GPU Server] Listening on 127.0.0.1:{PORT} (send_policy={SEND_POLICY})...")

    while True:
        conn, _ = server.accept()
        threading.Thread(target=client_thread, args=(conn, req_q), daemon=True).start()


if __name__ == "__main__":
    main()