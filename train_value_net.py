import copy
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
INPUT_DIM = GRID_FLAT + GLOBAL_DIM    # 6563

CONV_CH = 64
REDUCE_CH = 4
MLP_IN = (GRID_W * GRID_H * REDUCE_CH) + (CONV_CH * 2) + GLOBAL_DIM  # 1479
FC1_DIM = 256
FC2_DIM = 128

POL_K = 16
POL_CARDS = 70
NUM_TILES = GRID_W * GRID_H  # 117
MAX_POL_STORED = 64
AUX_DIM = 4

# features(6563) + label(1) + aux(4) + num_pol(1) + pol_ids(64) + pol_probs(64) = 6697
STRIDE_FLOATS = INPUT_DIM + 1 + AUX_DIM + 1 + MAX_POL_STORED + MAX_POL_STORED
SAMPLE_BYTES = STRIDE_FLOATS * 4

MFSV_MAGIC = 0x4D465356
MFAZ_MAGIC = 0x4D46415A
MFWD_MAGIC = 0x4D465744
MAX_SAMPLES = 250_000

DATA_GLOB = "bin/data/Config/selfplay_mfwd*.bin"
CHAMPION = "bin/data/Config/ai_value_net.bin"
BOOTSTRAP = "bin/data/Config/spatial_bootstrap.bin"
WEIGHTS_OUT = "bin/data/Config/ai_value_net_candidate.bin"


class SpatialWDLAuxNet(nn.Module):
    def __init__(self, drop=0.10):
        super().__init__()
        self.proj = nn.Conv2d(GRID_C, CONV_CH, kernel_size=1, bias=True)
        self.ln_proj = nn.LayerNorm(CONV_CH)
        self.conv1 = nn.Conv2d(CONV_CH, CONV_CH, kernel_size=3, padding=1, bias=True)
        self.ln1 = nn.LayerNorm(CONV_CH)
        self.conv2 = nn.Conv2d(CONV_CH, CONV_CH, kernel_size=3, padding=1, bias=True)
        self.ln2 = nn.LayerNorm(CONV_CH)
        self.conv3 = nn.Conv2d(CONV_CH, CONV_CH, kernel_size=3, padding=1, bias=True)
        self.ln3 = nn.LayerNorm(CONV_CH)
        self.conv_red = nn.Conv2d(CONV_CH, REDUCE_CH, kernel_size=1, bias=True)

        self.fc1 = nn.Linear(MLP_IN, FC1_DIM)
        self.ln_fc1 = nn.LayerNorm(FC1_DIM)
        self.fc2 = nn.Linear(FC1_DIM, FC2_DIM)
        self.ln_fc2 = nn.LayerNorm(FC2_DIM)

        # WDL 3-class head: [Win, Draw, Loss]
        self.wdl_out = nn.Linear(FC2_DIM, 3)
        # Future-outcome auxiliary heads:
        # [final_hp_diff/30, final_card_diff/30, final_minion_hp_diff/30, turns_remaining/34]
        self.aux_out = nn.Linear(FC2_DIM, AUX_DIM)

        # Factored Spatial Policy Head
        self.pol_tile = nn.Conv2d(CONV_CH, POL_K, kernel_size=1, bias=True)
        self.pol_card = nn.Linear(FC2_DIM, (POL_CARDS + 1) * POL_K)
        self.pol_spec = nn.Linear(FC2_DIM, 3)
        self.pol_draft = nn.Linear(FC2_DIM, POL_CARDS)
        self.drop = nn.Dropout(drop)

    def forward(self, x):
        b = x.size(0)
        xg = x[:, :GRID_FLAT].view(b, GRID_H, GRID_W, GRID_C).permute(0, 3, 1, 2)
        h = torch.relu(self.ln_proj(self.proj(xg).permute(0, 2, 3, 1)))
        for conv, ln in ((self.conv1, self.ln1), (self.conv2, self.ln2), (self.conv3, self.ln3)):
            hn = conv(h.permute(0, 3, 1, 2)).permute(0, 2, 3, 1)
            h = torch.relu(ln(hn) + h)
        h_nchw = h.permute(0, 3, 1, 2)

        red = torch.relu(self.conv_red(h_nchw)).permute(0, 2, 3, 1).contiguous().view(b, -1)
        feat = torch.cat([red, h.mean(dim=(1, 2)), h.amax(dim=(1, 2)), x[:, GRID_FLAT:]], dim=1)
        f1 = self.drop(torch.relu(self.ln_fc1(self.fc1(feat))))
        f2 = self.drop(torch.relu(self.ln_fc2(self.fc2(f1))))

        wdl_logits = self.wdl_out(f2)
        aux_pred = torch.tanh(self.aux_out(f2))

        tv = self.pol_tile(h_nchw)
        cv = self.pol_card(f2).view(b, POL_CARDS + 1, POL_K)
        move_l = torch.einsum("bk,bkhw->bhw", cv[:, POL_CARDS, :], tv).reshape(b, NUM_TILES)
        play_l = torch.einsum("bck,bkhw->bchw", cv[:, :POL_CARDS, :], tv).reshape(b, POL_CARDS * NUM_TILES)
        pol_logits = torch.cat([self.pol_spec(f2), move_l, play_l, self.pol_draft(f2)], dim=1)
        return wdl_logits, aux_pred, pol_logits


MFWD_TRUNK_LAYERS = [
    ("proj.weight", True), ("proj.bias", False), ("ln_proj.weight", False), ("ln_proj.bias", False),
    ("conv1.weight", True), ("conv1.bias", False), ("ln1.weight", False), ("ln1.bias", False),
    ("conv2.weight", True), ("conv2.bias", False), ("ln2.weight", False), ("ln2.bias", False),
    ("conv3.weight", True), ("conv3.bias", False), ("ln3.weight", False), ("ln3.bias", False),
    ("conv_red.weight", True), ("conv_red.bias", False),
    ("fc1.weight", False), ("fc1.bias", False), ("ln_fc1.weight", False), ("ln_fc1.bias", False),
    ("fc2.weight", False), ("fc2.bias", False), ("ln_fc2.weight", False), ("ln_fc2.bias", False),
    ("wdl_out.weight", False), ("wdl_out.bias", False),
]

POLICY_LAYERS = [
    ("pol_tile.weight", True), ("pol_tile.bias", False),
    ("pol_card.weight", False), ("pol_card.bias", False),
    ("pol_spec.weight", False), ("pol_spec.bias", False),
    ("pol_draft.weight", False), ("pol_draft.bias", False),
]

AUX_LAYERS = [
    ("aux_out.weight", False), ("aux_out.bias", False),
]

LEGACY_MFAZ_BASE = [
    ("proj.weight", True), ("proj.bias", False), ("ln_proj.weight", False), ("ln_proj.bias", False),
    ("conv1.weight", True), ("conv1.bias", False), ("ln1.weight", False), ("ln1.bias", False),
    ("conv2.weight", True), ("conv2.bias", False), ("ln2.weight", False), ("ln2.bias", False),
    ("conv_red.weight", True), ("conv_red.bias", False),
    ("fc1.weight", False), ("fc1.bias", False), ("ln_fc1.weight", False), ("ln_fc1.bias", False),
    ("fc2.weight", False), ("fc2.bias", False), ("ln_fc2.weight", False), ("ln_fc2.bias", False),
]


def export_weights(model, out_path):
    os.makedirs(os.path.dirname(out_path), exist_ok=True)
    with open(out_path, "wb") as f:
        f.write(struct.pack(
            "<Iiiiiiiiiiii",
            MFWD_MAGIC, GRID_W, GRID_H, GRID_C, GLOBAL_DIM,
            CONV_CH, REDUCE_CH, FC1_DIM, FC2_DIM, POL_K, POL_CARDS, AUX_DIM,
        ))
        sd = model.state_dict()
        for name, is_conv in MFWD_TRUNK_LAYERS + POLICY_LAYERS + AUX_LAYERS:
            t = sd[name].detach().float().cpu()
            if is_conv:
                t = t.permute(0, 2, 3, 1).contiguous()
            f.write(np.ascontiguousarray(t.numpy(), dtype=np.float32).tobytes())


def try_load_weights(model, path):
    if not os.path.exists(path):
        return False, None
    try:
        with open(path, "rb") as cf:
            magic_bytes = cf.read(4)
            if len(magic_bytes) < 4:
                return False, None
            magic = struct.unpack("<I", magic_bytes)[0]
            sd = model.state_dict()

            def read_tensor_into(name, shape, is_conv):
                numel = int(np.prod(shape))
                arr = np.frombuffer(cf.read(numel * 4), dtype=np.float32).copy()
                if len(arr) != numel:
                    return False
                if is_conv:
                    c_out, c_in, kh, kw = shape
                    sd[name] = torch.from_numpy(arr.reshape((c_out, kh, kw, c_in))).permute(0, 3, 1, 2).contiguous()
                else:
                    sd[name] = torch.from_numpy(arr.reshape(shape))
                return True

            if magic == MFWD_MAGIC:
                hdr = cf.read(44)
                if len(hdr) < 44:
                    return False, None
                dims = struct.unpack("<iiiiiiiiiii", hdr)
                if dims != (GRID_W, GRID_H, GRID_C, GLOBAL_DIM, CONV_CH, REDUCE_CH, FC1_DIM, FC2_DIM, POL_K, POL_CARDS, AUX_DIM):
                    return False, None
                for name, is_conv in MFWD_TRUNK_LAYERS + POLICY_LAYERS + AUX_LAYERS:
                    if not read_tensor_into(name, tuple(sd[name].shape), is_conv):
                        return False, None
                model.load_state_dict(sd)
                return True, "MFWD"

            elif magic == MFAZ_MAGIC:
                hdr = cf.read(40)
                if len(hdr) < 40:
                    return False, None
                dims = struct.unpack("<iiiiiiiiii", hdr)
                if dims != (GRID_W, GRID_H, GRID_C, GLOBAL_DIM, CONV_CH, REDUCE_CH, FC1_DIM, FC2_DIM, POL_K, POL_CARDS):
                    return False, None
                for name, is_conv in LEGACY_MFAZ_BASE:
                    if not read_tensor_into(name, tuple(sd[name].shape), is_conv):
                        return False, None
                out_w = np.frombuffer(cf.read(FC2_DIM * 4), dtype=np.float32).copy()
                out_b = np.frombuffer(cf.read(4), dtype=np.float32).copy()
                if len(out_w) != FC2_DIM or len(out_b) != 1:
                    return False, None
                wdl_w = np.zeros((3, FC2_DIM), dtype=np.float32)
                wdl_b = np.zeros((3,), dtype=np.float32)
                wdl_w[0] = out_w
                wdl_w[2] = -out_w
                wdl_b[0] = out_b[0]
                wdl_b[2] = -out_b[0]
                sd["wdl_out.weight"] = torch.from_numpy(wdl_w)
                sd["wdl_out.bias"] = torch.from_numpy(wdl_b)

                sd["conv3.weight"].zero_()
                sd["conv3.bias"].zero_()
                sd["ln3.weight"].fill_(1.0)
                sd["ln3.bias"].zero_()

                for name, is_conv in POLICY_LAYERS:
                    if not read_tensor_into(name, tuple(sd[name].shape), is_conv):
                        return False, None
                model.load_state_dict(sd)
                return True, "MFAZ->MFWD"

            return False, None
    except Exception as e:
        print("Could not warm-start from", path, ":", e)
        return False, None


def compute_policy_ce(pol_logits, num_pol, pol_ids, pol_probs, sample_weights=None):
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


def apply_d2_symmetry_batch(bx, bi, modes):
    b = bx.size(0)
    grid = bx[:, :GRID_FLAT].view(b, GRID_H, GRID_W, GRID_C)
    m1 = (modes == 1)
    m2 = (modes == 2)
    m3 = (modes == 3)

    grid_aug = grid.clone()
    if m1.any():
        grid_aug[m1] = torch.flip(grid[m1], dims=[2])
    if m2.any():
        grid_aug[m2] = torch.flip(grid[m2], dims=[1])
    if m3.any():
        grid_aug[m3] = torch.flip(grid[m3], dims=[1, 2])
    bx_aug = torch.cat([grid_aug.reshape(b, GRID_FLAT), bx[:, GRID_FLAT:]], dim=1)

    flip_x = (modes & 1).unsqueeze(1).bool()
    flip_y = (modes & 2).unsqueeze(1).bool()
    bi_aug = bi.clone()

    is_move = (bi >= 3) & (bi < 3 + NUM_TILES)
    if is_move.any():
        t = (bi - 3).clamp_min(0)
        tx = t % GRID_W
        ty = t // GRID_W
        tx = torch.where(flip_x, (GRID_W - 1) - tx, tx)
        ty = torch.where(flip_y, (GRID_H - 1) - ty, ty)
        bi_aug = torch.where(is_move, 3 + ty * GRID_W + tx, bi_aug)

    is_play = (bi >= 3 + NUM_TILES) & (bi < 3 + NUM_TILES + POL_CARDS * NUM_TILES)
    if is_play.any():
        rel = (bi - (3 + NUM_TILES)).clamp_min(0)
        cid = rel // NUM_TILES
        t = rel % NUM_TILES
        tx = t % GRID_W
        ty = t // GRID_W
        tx = torch.where(flip_x, (GRID_W - 1) - tx, tx)
        ty = torch.where(flip_y, (GRID_H - 1) - ty, ty)
        bi_aug = torch.where(is_play, (3 + NUM_TILES) + cid * NUM_TILES + ty * GRID_W + tx, bi_aug)

    return bx_aug, bi_aug


def update_ema(ema_model, model, decay):
    with torch.no_grad():
        for ep, p in zip(ema_model.parameters(), model.parameters()):
            ep.data.mul_(decay).add_(p.data, alpha=1.0 - decay)


def main():
    torch.set_num_threads(8)
    device = torch.device("cuda" if torch.cuda.is_available() else "cpu")
    use_bf16_amp = (device.type == "cuda") and (
        not hasattr(torch.cuda, "is_bf16_supported") or torch.cuda.is_bf16_supported()
    )

    files = sorted(glob.glob(DATA_GLOB))
    if not files:
        print("No training files matched:", DATA_GLOB)
        sys.exit(1)

    valid_files = [p for p in files if os.path.exists(p) and os.path.getsize(p) >= SAMPLE_BYTES]
    if not valid_files:
        print("No valid sample files found.")
        sys.exit(1)

    fresh_files = [p for p in valid_files if "selfplay_mfwd_hist_" not in os.path.basename(p)]
    hist_files = [p for p in valid_files if "selfplay_mfwd_hist_" in os.path.basename(p)]

    fresh_chunks = read_aligned_tail_chunks(fresh_files, MAX_SAMPLES // 2)
    fresh_count = sum(len(c) for c in fresh_chunks)
    hist_budget = min(MAX_SAMPLES - fresh_count, max(fresh_count * 6, 150_000))
    hist_chunks = read_aligned_tail_chunks(hist_files, hist_budget)
    chunks = hist_chunks + fresh_chunks

    if not chunks:
        print("No valid samples loaded.")
        sys.exit(1)

    total_raw_samples = sum(len(c) for c in chunks)
    if total_raw_samples < 100:
        print(f"Too few samples ({total_raw_samples}) to train.")
        sys.exit(1)

    all_raw = np.concatenate(chunks, axis=0)
    turn_col = all_raw[:, GRID_FLAT]
    split_pts = np.where(turn_col[1:] < turn_col[:-1])[0] + 1
    games = np.split(all_raw, split_pts)
    if len(games) >= 10:
        train_parts, val_parts = [], []
        for g in games:
            if (zlib.crc32(g[0].tobytes()) & 7) == 0:  # ~12.5% permanent holdout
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

    def unpack_split(arr):
        off_y = INPUT_DIM
        off_aux = off_y + 1
        off_npol = off_aux + AUX_DIM
        off_pids = off_npol + 1
        off_pprobs = off_pids + MAX_POL_STORED

        X = torch.from_numpy(np.ascontiguousarray(arr[:, :INPUT_DIM]))
        y = torch.from_numpy(np.ascontiguousarray(arr[:, off_y : off_aux]))
        y_aux = torch.from_numpy(np.ascontiguousarray(arr[:, off_aux : off_npol])).clamp(-1.0, 1.0)
        n_pol = torch.from_numpy(np.ascontiguousarray(arr[:, off_npol], dtype=np.int64))
        p_ids = torch.from_numpy(np.ascontiguousarray(arr[:, off_pids : off_pprobs], dtype=np.int64)).clamp(0, 8379)
        p_probs = torch.from_numpy(np.ascontiguousarray(arr[:, off_pprobs : STRIDE_FLOATS]))
        y_cls = torch.where(y.squeeze(1) >= 0.5, 0, torch.where(y.squeeze(1) <= -0.5, 2, 1)).long()
        return X, y, y_cls, y_aux, n_pol, p_ids, p_probs

    X_train, y_train, ycls_train, yaux_train, npol_train, pids_train, pprobs_train = unpack_split(train_data)
    X_val, y_val, ycls_val, yaux_val, npol_val, pids_val, pprobs_val = unpack_split(val_data)

    yc_np = ycls_train.numpy()
    dev_name = torch.cuda.get_device_name(0) if device.type == "cuda" else "CPU"
    print(
        f"Loaded {n_total} MFWD samples ({len(valid_files)} file(s), {fresh_count} fresh) on {dev_name} | "
        f"Train: {len(X_train)} | Val: {len(X_val)} | "
        f"Wins: {(yc_np == 0).mean():.1%}, Draws: {(yc_np == 1).mean():.1%}, Losses: {(yc_np == 2).mean():.1%}"
    )

    model = SpatialWDLAuxNet(drop=0.10).to(device)
    resumed, warm_mode = try_load_weights(model, BOOTSTRAP)
    if not resumed:
        resumed, warm_mode = try_load_weights(model, CHAMPION)

    if resumed:
        print(f"Warm-started model ({warm_mode})")
    else:
        print("Training fresh MFWD weights from scratch")

    ema_model = copy.deepcopy(model).eval()

    def make_sample_weights(cls_tensor):
        c = cls_tensor
        w = torch.ones_like(c, dtype=torch.float32)

        # Mildly downweight draws on policy only; keep WDL calibrated to true outcomes
        pw = torch.ones_like(w)
        pw[c == 0] = 1.10
        pw[c == 2] = 0.90
        pw[c == 1] = 0.35
        return w.unsqueeze(1), pw.unsqueeze(1)

    w_train, pw_train = make_sample_weights(ycls_train)
    w_val, pw_val = make_sample_weights(ycls_val)

    # AdamW parameter grouping: disable weight decay on biases and 1D LayerNorm weights
    decay_params = []
    nodecay_params = []
    pol_params = []
    for name, param in model.named_parameters():
        if not param.requires_grad:
            continue
        if name.startswith("pol_"):
            pol_params.append(param)
        elif param.dim() >= 2:
            decay_params.append(param)
        else:
            nodecay_params.append(param)

    lr_trunk = 4.0e-5 if resumed else 3.0e-4
    lr_pol = 2.0e-4 if resumed else 5.0e-4
    opt = torch.optim.AdamW([
        {"params": decay_params, "lr": lr_trunk, "weight_decay": 1e-2},
        {"params": nodecay_params, "lr": lr_trunk, "weight_decay": 0.0},
        {"params": pol_params, "lr": lr_pol, "weight_decay": 1e-2},
    ])

    epochs = 3 if resumed else 7
    batch_size = 512 if device.type == "cuda" else 256
    sched = torch.optim.lr_scheduler.CosineAnnealingLR(opt, T_max=max(2, epochs), eta_min=1.0e-5)

    n_train = len(X_train)
    best_val = float("inf")
    best_state = None
    no_improve = 0
    ent_coef = 0.002
    global_step = 0

    for epoch in range(epochs):
        model.train()
        perm = torch.randperm(n_train)
        train_wdl_loss = 0.0
        train_aux_loss = 0.0
        train_p_loss = 0.0
        train_ent = 0.0
        train_tent = 0.0

        for start in range(0, n_train, batch_size):
            idx = perm[start : start + batch_size]
            bx = X_train[idx].to(device, non_blocking=True)
            by_cls = ycls_train[idx].to(device, non_blocking=True)
            by_aux = yaux_train[idx].to(device, non_blocking=True)
            bw = w_train[idx].to(device, non_blocking=True)
            bpw = pw_train[idx].to(device, non_blocking=True)
            bn = npol_train[idx].to(device, non_blocking=True)
            bi = pids_train[idx].to(device, non_blocking=True)
            bp = pprobs_train[idx].to(device, non_blocking=True)

            # Vectorized D2 symmetry batch augmentation on GPU
            modes = torch.randint(0, 4, (len(bx),), device=device)
            bx, bi = apply_d2_symmetry_batch(bx, bi, modes)

            opt.zero_grad(set_to_none=True)
            with torch.amp.autocast("cuda", enabled=use_bf16_amp, dtype=torch.bfloat16):
                wdl_logits, aux_pred, p_logits = model(bx)

                # Unbiased cross-entropy keeps WDL probabilities calibrated for MCTS
                wdl_loss = (F.cross_entropy(wdl_logits.float(), by_cls, reduction="none") * bw.squeeze(1)).sum() / bw.sum().clamp_min(1e-6)
                aux_loss = F.smooth_l1_loss(aux_pred.float(), by_aux)

                p_loss, p_ent, p_tent = compute_policy_ce(p_logits.float(), bn, bi, bp, bpw)
                logit_l2 = 1e-5 * (p_logits.float() ** 2).mean()

                loss = 0.60 * wdl_loss + 0.20 * aux_loss + 1.00 * (p_loss - ent_coef * p_ent) + logit_l2

            loss.backward()
            torch.nn.utils.clip_grad_norm_(model.parameters(), 1.0)
            opt.step()
            global_step += 1
            ema_decay = min(0.995, (1.0 + global_step) / (10.0 + global_step))
            update_ema(ema_model, model, ema_decay)

            train_wdl_loss += wdl_loss.item() * len(bx)
            train_aux_loss += aux_loss.item() * len(bx)
            train_p_loss += p_loss.item() * len(bx)
            train_ent += p_ent.item() * len(bx)
            train_tent += p_tent.item() * len(bx)

        sched.step()

        # Validation on EMA model
        ema_model.eval()
        with torch.no_grad(), torch.amp.autocast("cuda", enabled=use_bf16_amp, dtype=torch.bfloat16):
            val_p_loss_sum = 0.0
            val_tent_sum = 0.0
            val_pw_sum = 0.0
            val_wdl_loss_sum = 0.0
            val_aux_loss_sum = 0.0
            val_correct_wdl = 0
            val_correct_sign = 0
            val_decisive_cnt = 0

            for start in range(0, len(X_val), batch_size):
                end = min(len(X_val), start + batch_size)
                v_bx = X_val[start:end].to(device, non_blocking=True)
                v_by = y_val[start:end].to(device, non_blocking=True)
                v_by_cls = ycls_val[start:end].to(device, non_blocking=True)
                v_by_aux = yaux_val[start:end].to(device, non_blocking=True)
                v_bw = w_val[start:end].to(device, non_blocking=True)
                v_bpw = pw_val[start:end].to(device, non_blocking=True)
                v_bn = npol_val[start:end].to(device, non_blocking=True)
                v_bi = pids_val[start:end].to(device, non_blocking=True)
                v_bp = pprobs_val[start:end].to(device, non_blocking=True)

                wdl_l, aux_p, p_l = ema_model(v_bx)
                w_l = F.cross_entropy(wdl_l.float(), v_by_cls, reduction="none") * v_bw.squeeze(1)
                val_wdl_loss_sum += w_l.sum().item()
                val_aux_loss_sum += F.smooth_l1_loss(aux_p.float(), v_by_aux, reduction="sum").item()

                pred_cls = wdl_l.argmax(dim=1)
                val_correct_wdl += (pred_cls == v_by_cls).sum().item()

                wdl_p = torch.softmax(wdl_l.float(), dim=1)
                scalar_val = wdl_p[:, 0] - wdl_p[:, 2]
                decisive = (v_by.squeeze(1).abs() >= 0.5)
                if decisive.any():
                    val_correct_sign += ((scalar_val[decisive] > 0) == (v_by.squeeze(1)[decisive] > 0)).sum().item()
                    val_decisive_cnt += int(decisive.sum().item())

                p_ce, _, p_tent_val = compute_policy_ce(p_l.float(), v_bn, v_bi, v_bp, v_bpw)
                bw_total = (v_bpw.squeeze(1) * (v_bn > 0).float()).sum().item()
                val_p_loss_sum += p_ce.item() * bw_total
                val_tent_sum += p_tent_val.item() * bw_total
                val_pw_sum += bw_total

            n_val = len(X_val)
            val_wdl = val_wdl_loss_sum / w_val.sum().clamp_min(1e-6).item()
            val_aux = val_aux_loss_sum / max(1, n_val * AUX_DIM)
            val_p = val_p_loss_sum / max(1e-6, val_pw_sum)
            val_kl = (val_p_loss_sum - val_tent_sum) / max(1e-6, val_pw_sum)
            val_acc = (val_correct_wdl / n_val) * 100.0
            val_sign = (val_correct_sign / max(1, val_decisive_cnt)) * 100.0
            val_total = 0.60 * val_wdl + 0.20 * val_aux + 1.00 * val_p

        print(
            f"Epoch {epoch+1:02d}/{epochs} | "
            f"Train WDL:{train_wdl_loss / n_train:.4f} Aux:{train_aux_loss / n_train:.4f} P:{train_p_loss / n_train:.4f} Ent:{train_ent / n_train:.3f} | "
            f"Val WDL:{val_wdl:.4f} Aux:{val_aux:.4f} P:{val_p:.4f} KL:{val_kl:.4f} | "
            f"WDL Acc:{val_acc:.1f}% Sign:{val_sign:.1f}% Total:{val_total:.4f}"
        )

        if val_total < best_val:
            best_val = val_total
            best_state = {k: v.detach().cpu().clone() for k, v in ema_model.state_dict().items()}
            no_improve = 0
        else:
            no_improve += 1
            if no_improve >= 4:
                print("Early stopping triggered.")
                break

    if best_state is not None:
        ema_model.load_state_dict(best_state)
        print(f"Restored best checkpoint (Val Total: {best_val:.4f})")

    export_weights(ema_model, WEIGHTS_OUT)
    print("Exported AlphaZero candidate weights to", WEIGHTS_OUT)


if __name__ == "__main__":
    main()