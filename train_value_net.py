import glob
import os
import struct
import sys
import zlib
import numpy as np
import torch
import torch.nn as nn
import torch.nn.functional as F

GRID_W = 13
GRID_H = 9
GRID_C = 48
GRID_FLAT = GRID_W * GRID_H * GRID_C  # 5616
GLOBAL_DIM = 947
INPUT_DIM = GRID_FLAT + GLOBAL_DIM   # 6563

CONV_CH = 32
REDUCE_CH = 4
MLP_IN = (GRID_W * GRID_H * REDUCE_CH) + (CONV_CH * 2) + GLOBAL_DIM  # 1479
FC1_DIM = 256
FC2_DIM = 128

POL_K = 16
POL_CARDS = 70
NUM_TILES = GRID_W * GRID_H  # 117
MAX_POL_STORED = 64

STRIDE_FLOATS = INPUT_DIM + 1 + 1 + MAX_POL_STORED + MAX_POL_STORED  # 6693
SAMPLE_BYTES = STRIDE_FLOATS * 4

MFSV_MAGIC = 0x4D465356
MFAZ_MAGIC = 0x4D46415A
MAX_SAMPLES = 200_000

DATA_GLOB = "bin/data/Config/selfplay_az*.bin"
CHAMPION = "bin/data/Config/ai_value_net.bin"
BOOTSTRAP = "bin/data/Config/spatial_bootstrap.bin"
WEIGHTS_OUT = "bin/data/Config/ai_value_net_candidate.bin"


class SpatialPolicyValueNet(nn.Module):
    def __init__(self, drop=0.15):
        super().__init__()
        self.proj = nn.Conv2d(GRID_C, CONV_CH, kernel_size=1, padding=0, bias=True)
        self.ln_proj = nn.LayerNorm(CONV_CH)
        self.conv1 = nn.Conv2d(CONV_CH, CONV_CH, kernel_size=3, padding=1, bias=True)
        self.ln1 = nn.LayerNorm(CONV_CH)
        self.conv2 = nn.Conv2d(CONV_CH, CONV_CH, kernel_size=3, padding=1, bias=True)
        self.ln2 = nn.LayerNorm(CONV_CH)
        self.conv_red = nn.Conv2d(CONV_CH, REDUCE_CH, kernel_size=1, padding=0, bias=True)

        self.fc1 = nn.Linear(MLP_IN, FC1_DIM)
        self.ln_fc1 = nn.LayerNorm(FC1_DIM)
        self.fc2 = nn.Linear(FC1_DIM, FC2_DIM)
        self.ln_fc2 = nn.LayerNorm(FC2_DIM)
        self.out = nn.Linear(FC2_DIM, 1)

        # Factored Spatial Policy Head
        self.pol_tile = nn.Conv2d(CONV_CH, POL_K, kernel_size=1, padding=0, bias=True)
        self.pol_card = nn.Linear(FC2_DIM, (POL_CARDS + 1) * POL_K)
        self.pol_spec = nn.Linear(FC2_DIM, 3)
        self.pol_draft = nn.Linear(FC2_DIM, POL_CARDS)

        self.drop = nn.Dropout(drop)

    def forward(self, x):
        b = x.size(0)
        x_grid = x[:, :GRID_FLAT].view(b, GRID_H, GRID_W, GRID_C).permute(0, 3, 1, 2)
        x_glob = x[:, GRID_FLAT:]

        h0 = self.proj(x_grid).permute(0, 2, 3, 1)
        h0 = torch.relu(self.ln_proj(h0))
        h0_nchw = h0.permute(0, 3, 1, 2)

        h1 = self.conv1(h0_nchw).permute(0, 2, 3, 1)
        h1 = torch.relu(self.ln1(h1) + h0)
        h1_nchw = h1.permute(0, 3, 1, 2)

        h2 = self.conv2(h1_nchw).permute(0, 2, 3, 1)
        h2 = torch.relu(self.ln2(h2) + h1)
        h2_nchw = h2.permute(0, 3, 1, 2)

        red = torch.relu(self.conv_red(h2_nchw)).permute(0, 2, 3, 1).contiguous().view(b, -1)
        mean_pool = h2.mean(dim=(1, 2))
        max_pool = h2.amax(dim=(1, 2))

        feat = torch.cat([red, mean_pool, max_pool, x_glob], dim=1)
        f1 = self.drop(torch.relu(self.ln_fc1(self.fc1(feat))))
        f2 = F.dropout(torch.relu(self.ln_fc2(self.fc2(f1))), p=0.10, training=self.training)
        val = torch.tanh(self.out(f2))

        tile_vec = self.pol_tile(h2_nchw)  # (B, K, 9, 13)
        card_vec = self.pol_card(f2).view(b, POL_CARDS + 1, POL_K)
        move_logits = torch.einsum("bk,bkhw->bhw", card_vec[:, POL_CARDS, :], tile_vec).reshape(b, NUM_TILES)
        play_logits = torch.einsum("bck,bkhw->bchw", card_vec[:, :POL_CARDS, :], tile_vec).reshape(b, POL_CARDS * NUM_TILES)
        spec_logits = self.pol_spec(f2)
        draft_logits = self.pol_draft(f2)

        pol_logits = torch.cat([spec_logits, move_logits, play_logits, draft_logits], dim=1)
        return val, pol_logits


BASE_LAYERS = [
    ("proj.weight", True), ("proj.bias", False), ("ln_proj.weight", False), ("ln_proj.bias", False),
    ("conv1.weight", True), ("conv1.bias", False), ("ln1.weight", False), ("ln1.bias", False),
    ("conv2.weight", True), ("conv2.bias", False), ("ln2.weight", False), ("ln2.bias", False),
    ("conv_red.weight", True), ("conv_red.bias", False),
    ("fc1.weight", False), ("fc1.bias", False), ("ln_fc1.weight", False), ("ln_fc1.bias", False),
    ("fc2.weight", False), ("fc2.bias", False), ("ln_fc2.weight", False), ("ln_fc2.bias", False),
    ("out.weight", False), ("out.bias", False),
]

POLICY_LAYERS = [
    ("pol_tile.weight", True), ("pol_tile.bias", False),
    ("pol_card.weight", False), ("pol_card.bias", False),
    ("pol_spec.weight", False), ("pol_spec.bias", False),
    ("pol_draft.weight", False), ("pol_draft.bias", False),
]


def export_weights(model, out_path):
    os.makedirs(os.path.dirname(out_path), exist_ok=True)
    with open(out_path, "wb") as f:
        f.write(struct.pack("<Iiiiiiiiiii", MFAZ_MAGIC, GRID_W, GRID_H, GRID_C, GLOBAL_DIM, CONV_CH, REDUCE_CH, FC1_DIM, FC2_DIM, POL_K, POL_CARDS))
        sd = model.state_dict()
        for name, is_conv in BASE_LAYERS + POLICY_LAYERS:
            t = sd[name].detach().cpu()
            if is_conv:
                t = t.permute(0, 2, 3, 1).contiguous()
            f.write(np.ascontiguousarray(t.numpy(), dtype=np.float32).tobytes())


def try_load_weights(model, path):
    if not os.path.exists(path):
        return False
    try:
        with open(path, "rb") as cf:
            magic_bytes = cf.read(4)
            if len(magic_bytes) < 4:
                return False
            magic = struct.unpack("<I", magic_bytes)[0]
            if magic == MFAZ_MAGIC:
                hdr = cf.read(40)
                if len(hdr) < 40:
                    return False
                dims = struct.unpack("<iiiiiiiiii", hdr)
                if dims != (GRID_W, GRID_H, GRID_C, GLOBAL_DIM, CONV_CH, REDUCE_CH, FC1_DIM, FC2_DIM, POL_K, POL_CARDS):
                    return False
                layers_to_read = BASE_LAYERS + POLICY_LAYERS
            elif magic == MFSV_MAGIC:
                hdr = cf.read(32)
                if len(hdr) < 32:
                    return False
                dims = struct.unpack("<iiiiiiii", hdr)
                if dims != (GRID_W, GRID_H, GRID_C, GLOBAL_DIM, CONV_CH, REDUCE_CH, FC1_DIM, FC2_DIM):
                    return False
                layers_to_read = BASE_LAYERS
            else:
                return False

            sd = model.state_dict()
            for name, is_conv in layers_to_read:
                t = sd[name]
                arr = np.frombuffer(cf.read(t.numel() * 4), dtype=np.float32).copy()
                if len(arr) != t.numel():
                    return False
                if is_conv:
                    c_out, c_in, kh, kw = t.shape
                    sd[name] = torch.from_numpy(arr.reshape((c_out, kh, kw, c_in))).permute(0, 3, 1, 2).contiguous()
                else:
                    sd[name] = torch.from_numpy(arr.reshape(t.shape))
            model.load_state_dict(sd)
            return True
    except Exception as e:
        print("Could not warm-start from", path, ":", e)
        return False


def compute_policy_ce(pol_logits, num_pol, pol_ids, pol_probs, sample_weights=None):
    # Filter out empty action entries to avoid -inf/NaN in softmax
    valid_any = num_pol > 0
    if not valid_any.any():
        z = torch.tensor(0.0, device=pol_logits.device)
        return z, z, z

    gathered = torch.gather(pol_logits, 1, pol_ids)
    slot_range = torch.arange(MAX_POL_STORED, device=pol_logits.device).unsqueeze(0)
    valid_mask = (slot_range < num_pol.unsqueeze(1)) & valid_any.unsqueeze(1)

    masked_logits = gathered.masked_fill(~valid_mask, -1e4)
    log_probs = F.log_softmax(masked_logits, dim=1)
    safe_log_probs = log_probs.masked_fill(~valid_mask, 0.0)
    probs = log_probs.exp() * valid_mask.float()

    ce = -(pol_probs * safe_log_probs * valid_mask.float()).sum(dim=1)
    entropy = -(probs * safe_log_probs).sum(dim=1)
    safe_targets = (pol_probs * valid_mask.float()).clamp_min(1e-8)
    target_ent = -(pol_probs * torch.log(safe_targets) * valid_mask.float()).sum(dim=1)

    if sample_weights is not None:
        w = sample_weights.squeeze(1) * valid_any.float()
        norm = w.sum().clamp_min(1e-6)
        return (ce * w).sum() / norm, (entropy * w).sum() / norm, (target_ent * w).sum() / norm
    norm = valid_any.float().sum().clamp_min(1e-6)
    return (ce * valid_any.float()).sum() / norm, (entropy * valid_any.float()).sum() / norm, (target_ent * valid_any.float()).sum() / norm


def read_aligned_tail_chunks(file_list, total_budget):
    out = []
    if not file_list or total_budget <= 0:
        return out
    cap = max(256, total_budget // len(file_list))
    for p in file_list:
        try:
            fsize = os.path.getsize(p)
            n_avail = fsize // SAMPLE_BYTES
            if n_avail <= 0:
                continue
            n_read = min(n_avail, cap)
            offset = (n_avail - n_read) * SAMPLE_BYTES
            with open(p, "rb") as f:
                f.seek(offset, os.SEEK_SET)
                arr = np.fromfile(f, dtype=np.float32, count=n_read * STRIDE_FLOATS)
            if len(arr) == n_read * STRIDE_FLOATS:
                out.append(arr.reshape(n_read, STRIDE_FLOATS))
        except OSError:
            continue
    return out


def main():
    torch.set_num_threads(8)

    files = sorted(glob.glob(DATA_GLOB))
    if not files:
        print("No training files matched:", DATA_GLOB)
        sys.exit(1)

    valid_files = [p for p in files if os.path.exists(p) and os.path.getsize(p) >= SAMPLE_BYTES]
    if not valid_files:
        print("No valid sample files found.")
        sys.exit(1)

    fresh_files = [p for p in valid_files if "selfplay_az_hist_" not in os.path.basename(p)]
    hist_files = [p for p in valid_files if "selfplay_az_hist_" in os.path.basename(p)]

    fresh_chunks = read_aligned_tail_chunks(fresh_files, MAX_SAMPLES // 2)
    fresh_count = sum(len(c) for c in fresh_chunks)
    hist_budget = min(MAX_SAMPLES - fresh_count, max(fresh_count * 6, 120_000))
    hist_chunks = read_aligned_tail_chunks(hist_files, hist_budget)
    chunks = fresh_chunks + hist_chunks

    if not chunks:
        print("No valid samples loaded.")
        sys.exit(1)

    # Precompute total sample count before splitting
    total_raw_samples = sum(len(c) for c in chunks)
    if total_raw_samples < 100:
        print(f"Too few samples ({total_raw_samples}) to train.")
        sys.exit(1)

    # Deterministic file-level holdout: hold out whole chunks for validation so games aren't fragmented
    # Uniform file-tail holdout across all buffers so validation reflects true current distribution
    # Split in shuffled 64-sample blocks so Val reflects all workers (Self-Play, BeamBot, Explore)
    # instead of dumping trailing workers exclusively into Val.
    all_raw = np.concatenate(chunks, axis=0)
    # Split at true game boundaries (whenever globalTurnCounter drops) so no game leaks into both Train & Val
    turn_col = all_raw[:, GRID_FLAT]
    split_pts = np.where(turn_col[1:] < turn_col[:-1])[0] + 1
    games = np.split(all_raw, split_pts)
    if len(games) >= 10:
        # Permanent hash by game's opening state bytes so games never migrate from Train -> Val across gens
        train_parts, val_parts = [], []
        for g in games:
            if (zlib.crc32(g[0].tobytes()) & 7) == 0:  # ~12.5% permanent unseen holdout
                val_parts.append(g)
            else:
                train_parts.append(g)
        if not val_parts:
            val_parts.append(train_parts.pop())
    else:
        n_val = max(2, int(len(all_raw) * 0.12))
        train_parts = [all_raw[:-n_val]]
        val_parts = [all_raw[-n_val:]]

    train_data = np.concatenate(train_parts, axis=0)
    val_data = np.concatenate(val_parts, axis=0)

    if len(train_data) > MAX_SAMPLES:
        train_data = train_data[-MAX_SAMPLES:]

    n_total = len(train_data) + len(val_data)

    np.random.default_rng().shuffle(train_data)
    device = torch.device("cuda" if torch.cuda.is_available() else "cpu")

    def unpack_split(arr):
        X = torch.from_numpy(np.ascontiguousarray(arr[:, :INPUT_DIM])).to(device)
        y = torch.from_numpy(np.ascontiguousarray(arr[:, INPUT_DIM : INPUT_DIM + 1])).to(device)
        legacy_draws = torch.isclose(y, torch.tensor(-0.95, device=device), atol=1e-4)
        y[legacy_draws] = 0.0
        n_pol = torch.from_numpy(np.ascontiguousarray(arr[:, INPUT_DIM + 1], dtype=np.int64)).to(device)
        p_ids = torch.from_numpy(np.ascontiguousarray(arr[:, INPUT_DIM + 2 : INPUT_DIM + 2 + MAX_POL_STORED], dtype=np.int64)).clamp(0, 8379).to(device)
        p_probs = torch.from_numpy(np.ascontiguousarray(arr[:, INPUT_DIM + 2 + MAX_POL_STORED : STRIDE_FLOATS])).to(device)
        return X, y, n_pol, p_ids, p_probs

    X_train, y_train, npol_train, pids_train, pprobs_train = unpack_split(train_data)
    X_val, y_val, npol_val, pids_val, pprobs_val = unpack_split(val_data)

    y_train_np = y_train.squeeze(1).cpu().numpy()
    print(
        f"Loaded {n_total} AlphaZero samples ({len(valid_files)} file(s), {fresh_count} fresh) on {device} | Train: {len(X_train)} | Val: {len(X_val)} "
        f"| Wins: {(y_train_np >= 0.5).mean():.1%}, Losses: {(y_train_np <= -0.5).mean():.1%}, Draws(-0.35): {((y_train_np > -0.5) & (y_train_np <= 0.0)).mean():.1%}"
    )

    model = SpatialPolicyValueNet(drop=0.25).to(device)
    resumed = False
    if try_load_weights(model, BOOTSTRAP):
        resumed = True
        print("Warm-started from rolling candidate:", BOOTSTRAP)
    elif try_load_weights(model, CHAMPION):
        resumed = True
        print("Warm-started from champion:", CHAMPION)

    def make_sample_weights(y_tensor):
        yf = y_tensor.squeeze(1)
        is_p = yf >= 0.5
        is_n = yf <= -0.5
        is_d = (yf > -0.5) & (yf <= 0.0)
        np_cnt = max(1, int(is_p.sum().item()))
        nn_cnt = max(1, int(is_n.sum().item()))
        nd_cnt = max(1, int(is_d.sum().item()))
        total = float(len(yf))

        w = torch.ones_like(yf)
        w[is_p] = min(3.0, (total * 0.45) / np_cnt)   # 45% Win gradient mass
        w[is_n] = min(3.0, (total * 0.45) / nn_cnt)   # 45% Loss gradient mass (1:1 balance)
        w[is_d] = min(1.0, (total * 0.10) / nd_cnt)   # 10% Draw gradient mass (-0.35 anti-stall penalty)

        pw = torch.ones_like(yf)
        pw[is_p] = 1.15   # Favor winning moves
        pw[is_n] = 0.85
        pw[is_d] = 0.25   # Discourage policy from imitating stalling draw paths
        return w.unsqueeze(1), pw.unsqueeze(1)

    w_train, pw_train = make_sample_weights(y_train)
    w_val, pw_val = make_sample_weights(y_val)

    base_params = [p for n, p in model.named_parameters() if not n.startswith("pol_")]
    pol_params = [p for n, p in model.named_parameters() if n.startswith("pol_")]
    opt = torch.optim.AdamW([
        {"params": base_params, "lr": 1.5e-5 if resumed else 2.5e-4},
        {"params": pol_params, "lr": 2.0e-4 if resumed else 5.0e-4},
    ], weight_decay=2e-2)

    epochs = 1 if resumed else 5
    batch_size = 512 if device.type == "cuda" else 256
    sched = torch.optim.lr_scheduler.CosineAnnealingLR(opt, T_max=max(2, epochs), eta_min=1.0e-5)

    n_train = len(X_train)
    best_val = float("inf")
    best_state = None
    no_improve = 0
    val_weight = 0.35
    pol_weight = 1.0
    ent_coef = 0.0

    for epoch in range(epochs):
        model.train()
        perm = torch.randperm(n_train, device=device)
        train_v_loss, train_p_loss, train_ent, train_tent = 0.0, 0.0, 0.0, 0.0
        for start in range(0, n_train, batch_size):
            idx = perm[start : start + batch_size]
            bx, by, bw, bpw = X_train[idx], y_train[idx], w_train[idx], pw_train[idx]
            bn, bi, bp = npol_train[idx], pids_train[idx], pprobs_train[idx]

            opt.zero_grad()
            v_pred, p_logits = model(bx)
            v_loss = (bw * (v_pred - by) ** 2).sum() / bw.sum().clamp_min(1e-6)
            p_loss, p_ent, p_tent = compute_policy_ce(p_logits, bn, bi, bp, bpw)
            # Mildly regularize ungathered action logits without suppressing confident legal priors
            logit_l2 = 1e-5 * (p_logits ** 2).mean()
            loss = val_weight * v_loss + pol_weight * (p_loss - ent_coef * p_ent) + logit_l2
            loss.backward()
            torch.nn.utils.clip_grad_norm_(model.parameters(), 1.0)
            opt.step()

            train_v_loss += v_loss.item() * len(bx)
            train_p_loss += p_loss.item() * len(bx)
            train_ent += p_ent.item() * len(bx)
            train_tent += p_tent.item() * len(bx)
        sched.step()

        model.eval()
        with torch.no_grad():
            vp_list = []
            val_p_loss_sum = 0.0
            val_tent_sum = 0.0
            val_pw_sum = 0.0
            for start in range(0, len(X_val), batch_size):
                end = min(len(X_val), start + batch_size)
                vp, pl = model(X_val[start:end])
                vp_list.append(vp)
                bpw_val = pw_val[start:end]
                p_ce, _, p_tent_val = compute_policy_ce(
                    pl,
                    npol_val[start:end],
                    pids_val[start:end],
                    pprobs_val[start:end],
                    bpw_val,
                )
                bw_total = (bpw_val.squeeze(1) * (npol_val[start:end] > 0).float()).sum().item()
                val_p_loss_sum += p_ce.item() * bw_total
                val_tent_sum += p_tent_val.item() * bw_total
                val_pw_sum += bw_total
            val_pred = torch.cat(vp_list, dim=0)
            val_v_loss = ((w_val * (val_pred - y_val) ** 2).sum() / w_val.sum().clamp_min(1e-6)).item()
            val_p_loss = val_p_loss_sum / max(1e-6, val_pw_sum)
            val_kl = (val_p_loss_sum - val_tent_sum) / max(1e-6, val_pw_sum)
            val_total = val_weight * val_v_loss + pol_weight * val_p_loss
            decisive = (y_val.abs() >= 0.5)
            sign_acc = ((val_pred[decisive] > 0) == (y_val[decisive] > 0)).float().mean().item() if decisive.any() else 0.0

        print(
            f"Epoch {epoch+1:02d}/{epochs} | Train V:{train_v_loss / n_train:.4f} P:{train_p_loss / n_train:.4f} Ent:{train_ent / n_train:.3f} TEnt:{train_tent / n_train:.3f} "
            f"| Val V:{val_v_loss:.4f} P:{val_p_loss:.4f} KL:{val_kl:.4f} Total:{val_total:.4f} | Sign Acc: {sign_acc:.1%}"
        )
        if val_total < best_val:
            best_val = val_total
            best_state = {k: v.detach().cpu().clone() for k, v in model.state_dict().items()}
            no_improve = 0
        else:
            no_improve += 1
            if no_improve >= 5:
                print("Early stopping.")
                break

    if best_state is not None:
        model.load_state_dict(best_state)
        print(f"Restored best checkpoint (Val Total: {best_val:.4f})")

    export_weights(model, WEIGHTS_OUT)
    print("Exported AlphaZero candidate weights to", WEIGHTS_OUT)


if __name__ == "__main__":
    main()