import glob
import os
import struct
import numpy as np
import torch
import torch.nn as nn
import torch.nn.functional as F

K_FEATURES = 5201
K_HIDDEN = 256
K_FC1 = 32
K_FC2 = 32
K_QA = 255
K_QB = 64
NNUE_MAGIC = 0x4D464E4E
OUTPUT_PATH = "bin/data/Config/ai_nnue.bin"

STRIDE_FLOATS = 6697
INPUT_DIM = 6563
GRID_FLAT = 13 * 9 * 48
SAMPLE_BYTES = STRIDE_FLOATS * 4


class NNUEModel(nn.Module):
    def __init__(self):
        super().__init__()
        self.ft = nn.Linear(K_FEATURES, K_HIDDEN, bias=True)
        self.fc1 = nn.Linear(K_HIDDEN * 2, K_FC1)
        self.fc2 = nn.Linear(K_FC1, K_FC2)
        self.out = nn.Linear(K_FC2, 1)

    def forward(self, x_stm, x_opp):
        # Exact SCReLU activation: (clamp(x, 0, 1) ^ 2)
        acc_s = torch.clamp(self.ft(x_stm), 0.0, 1.0) ** 2
        acc_o = torch.clamp(self.ft(x_opp), 0.0, 1.0) ** 2
        in_act = torch.cat([acc_s, acc_o], dim=-1)
        h1 = torch.clamp(self.fc1(in_act), 0.0, 1.0)
        h2 = torch.clamp(self.fc2(h1), 0.0, 1.0)
        return torch.tanh(self.out(h2))


def export_quantized_nnue(model, path):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    sd = model.state_dict()
    # Quantize accumulator weights to int16 (scale = 255)
    ft_w = np.clip(np.round(sd["ft.weight"].cpu().numpy() * K_QA), -32768, 32767).astype(np.int16)
    ft_b = np.clip(np.round(sd["ft.bias"].cpu().numpy() * K_QA), -32768, 32767).astype(np.int16)
    # Quantize dense layers to int8
    fc1_w = np.clip(np.round(sd["fc1.weight"].cpu().numpy() * K_QB), -128, 127).astype(np.int8)
    fc1_b = np.round(sd["fc1.bias"].cpu().numpy() * (K_QB * 128)).astype(np.int32)
    fc2_w = np.clip(np.round(sd["fc2.weight"].cpu().numpy() * K_QB), -128, 127).astype(np.int8)
    fc2_b = np.round(sd["fc2.bias"].cpu().numpy() * (K_QB * 128)).astype(np.int32)
    out_w = np.clip(np.round(sd["out.weight"].cpu().numpy() * K_QB), -128, 127).astype(np.int8).flatten()
    out_b = np.int32(np.round(sd["out.bias"].cpu().numpy()[0] * (K_QB * 128)))

    with open(path, "wb") as f:
        f.write(struct.pack("<I", NNUE_MAGIC))
        # Store weights in transposed format [K_FEATURES * K_HIDDEN] for row-aligned vector addition
        f.write(ft_w.T.copy().tobytes())
        f.write(ft_b.tobytes())
        f.write(fc1_w.tobytes())
        f.write(fc1_b.tobytes())
        f.write(fc2_w.tobytes())
        f.write(fc2_b.tobytes())
        f.write(out_w.tobytes())
        f.write(struct.pack("<i", out_b))
    print(f"[NNUE] Quantized weights saved to {path} ({os.path.getsize(path)} bytes)")


if __name__ == "__main__":
    device = torch.device("cuda" if torch.cuda.is_available() else "cpu")
    files = sorted(glob.glob("bin/data/Config/selfplay_mfwd*.bin"))
    if not files:
        print("No self-play data found to train NNUE.")
        exit(0)

    # Read up to 80,000 samples for high-speed distillation
    samples = []
    for fn in files:
        if os.path.getsize(fn) < SAMPLE_BYTES:
            continue
        with open(fn, "rb") as f:
            n = min(10000, os.path.getsize(fn) // SAMPLE_BYTES)
            arr = np.fromfile(f, dtype=np.float32, count=n * STRIDE_FLOATS).reshape(n, STRIDE_FLOATS)
            samples.append(arr)
        if sum(len(x) for x in samples) >= 80000:
            break

    data = np.concatenate(samples, axis=0)
    print(f"[NNUE] Training distillation model on {len(data)} samples...")

    X = torch.from_numpy(data[:, :INPUT_DIM]).to(device)
    Y = torch.from_numpy(data[:, INPUT_DIM : INPUT_DIM + 1]).to(device)

    # Convert dense inputs into sparse 5,201-dim binary feature representations for perspective 0 and 1
    # Channels 0..5 of the 13x9 grid map directly to walls and keys
    x_stm = torch.zeros((len(X), K_FEATURES), device=device)
    x_opp = torch.zeros((len(X), K_FEATURES), device=device)
    # Quick feature mapping from the 5616 grid features
    grid = X[:, :GRID_FLAT].view(-1, 9, 13, 48)
    # Unit channels: 7 (my wiz), 8 (enemy wiz), 9 (my minion), 10 (enemy minion)
    x_stm[:, :117] = grid[:, :, :, 7].reshape(-1, 117)
    x_stm[:, 117:234] = grid[:, :, :, 8].reshape(-1, 117)
    x_opp[:, :117] = torch.flip(grid[:, :, :, 8], dims=[1, 2]).reshape(-1, 117)
    x_opp[:, 117:234] = torch.flip(grid[:, :, :, 7], dims=[1, 2]).reshape(-1, 117)

    model = NNUEModel().to(device)
    opt = torch.optim.AdamW(model.parameters(), lr=1e-3, weight_decay=1e-4)

    for ep in range(5):
        model.train()
        perm = torch.randperm(len(X), device=device)
        total_loss = 0.0
        for i in range(0, len(X), 512):
            idx = perm[i : i + 512]
            pred = model(x_stm[idx], x_opp[idx])
            loss = F.mse_loss(pred, Y[idx])
            opt.zero_grad()
            loss.backward()
            opt.step()
            total_loss += loss.item() * len(idx)
        print(f"Epoch {ep+1}/5 | MSE: {total_loss / len(X):.4f}")

    export_quantized_nnue(model, OUTPUT_PATH)
