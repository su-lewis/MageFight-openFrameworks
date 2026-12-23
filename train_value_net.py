import copy
import glob
import os
import struct
import sys
import zlib

# Must be set before importing torch/triton to silence Triton 3.9 warning.
os.environ.setdefault("TRITON_DEFAULT_FP_FUSION", "1")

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
        # [final_hp_diff/30, final_card_diff/30, final_minion_hp_diff/30, turns_remaining/50]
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


def split_chunks_into_games(chunks):
    games = []
    for c in chunks:
        if len(c) == 0:
            continue
        turn_col = c[:, GRID_FLAT]
        split_pts = np.where(turn_col[1:] < turn_col[:-1])[0] + 1
        games.extend(np.split(c, split_pts))
    return games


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
    hist_ratio = float(os.environ.get("MAGEFIGHT_HIST_RATIO", "8.0"))
    hist_min_budget = int(os.environ.get("MAGEFIGHT_HIST_MIN_BUDGET", "60000"))
    hist_budget = min(MAX_SAMPLES - fresh_count, max(int(fresh_count * hist_ratio), hist_min_budget))
    hist_chunks = read_aligned_tail_chunks(hist_files, hist_budget)
    chunks = hist_chunks + fresh_chunks

    if not chunks:
        print("No valid samples loaded.")
        sys.exit(1)

    total_raw_samples = sum(len(c) for c in chunks)
    if total_raw_samples < 100:
        print(f"Too few samples ({total_raw_samples}) to train.")
        sys.exit(1)

    # Split games per file/chunk so file boundaries never merge two distinct games.
    games = split_chunks_into_games(chunks)
    game_weight_cap = float(os.environ.get("MAGEFIGHT_GAME_WEIGHT_CAP", "24.0"))

    train_parts, train_gw_parts, val_parts = [], [], []
    if len(games) >= 10:
        for g in games:
            if (zlib.crc32(g[0].tobytes()) & 7) == 0:  # ~12.5% permanent holdout
                val_parts.append(g)
            else:
                train_parts.append(g)
                # Mild per-game downweighting for WDL/Aux so capped 64-sample games don't dominate outcomes.
                gw = min(1.0, game_weight_cap / max(1, len(g)))
                train_gw_parts.append(np.full((len(g), 1), gw, dtype=np.float32))
        if not val_parts:
            last_g = train_parts.pop()
            train_gw_parts.pop()
            val_parts.append(last_g)
    else:
        all_raw = np.concatenate(chunks, axis=0)
        n_val = max(2, int(len(all_raw) * 0.12))
        train_parts = [all_raw[:-n_val]]
        train_gw_parts = [np.ones((len(all_raw) - n_val, 1), dtype=np.float32)]
        val_parts = [all_raw[-n_val:]]

    train_game_lens = [len(g) for g in train_parts]
    val_game_count = len(val_parts)

    train_data = np.concatenate(train_parts, axis=0)
    train_gw = np.concatenate(train_gw_parts, axis=0)
    val_data = np.concatenate(val_parts, axis=0)
    if len(train_data) > MAX_SAMPLES:
        train_data = train_data[-MAX_SAMPLES:]
        train_gw = train_gw[-MAX_SAMPLES:]

    # Normalize WDL/Aux train game weights to mean 1.0 for stable loss scale.
    train_gw = train_gw / max(1e-6, float(train_gw.mean()))

    n_total = len(train_data) + len(val_data)
    rng = np.random.default_rng()
    shuf = rng.permutation(len(train_data))
    train_data = train_data[shuf]
    train_gw = train_gw[shuf]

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
    yv_np = ycls_val.numpy()
    dev_name = torch.cuda.get_device_name(0) if device.type == "cuda" else "CPU"
    avg_len = float(np.mean(train_game_lens)) if train_game_lens else 0.0
    max_len = int(np.max(train_game_lens)) if train_game_lens else 0
    print(
        f"Loaded {n_total} MFWD samples ({len(valid_files)} file(s), {fresh_count} fresh) on {dev_name} | "
        f"Train: {len(X_train)} ({len(train_game_lens)} games, avg {avg_len:.1f}/game, max {max_len}) | "
        f"Val: {len(X_val)} ({val_game_count} games) | "
        f"Train W/D/L: {(yc_np == 0).mean():.1%}/{(yc_np == 1).mean():.1%}/{(yc_np == 2).mean():.1%} | "
        f"Val W/D/L: {(yv_np == 0).mean():.1%}/{(yv_np == 1).mean():.1%}/{(yv_np == 2).mean():.1%}"
    )

    model = SpatialWDLAuxNet(drop=0.10).to(device)
    resumed, warm_mode = try_load_weights(model, BOOTSTRAP)
    if not resumed:
        resumed, warm_mode = try_load_weights(model, CHAMPION)

    if resumed:
        model.drop.p = 0.15
        print(f"Warm-started model ({warm_mode}, drop=0.15)")
    else:
        print("Training fresh MFWD weights from scratch (drop=0.10)")

    ema_model = copy.deepcopy(model).eval()

    def make_policy_weights(cls_tensor):
        pw = torch.ones_like(cls_tensor, dtype=torch.float32)
        pw[cls_tensor == 0] = 1.10
        pw[cls_tensor == 2] = 0.90
        pw[cls_tensor == 1] = 0.35
        return pw.unsqueeze(1)

    w_train = torch.from_numpy(np.ascontiguousarray(train_gw, dtype=np.float32))
    pw_train = make_policy_weights(ycls_train)
    # Keep validation unweighted so metrics stay directly comparable across generations.
    w_val = torch.ones((len(X_val), 1), dtype=torch.float32)
    pw_val = make_policy_weights(ycls_val)

    def to_device_batch(tensor):
        if device.type != "cuda":
            return tensor
        return tensor.pin_memory().to(device, non_blocking=True)

    # Separate param groups: throttle value/aux heads on warm-start to prevent outcome memorization.
    trunk_decay, trunk_nodecay = [], []
    val_decay, val_nodecay = [], []
    pol_decay, pol_nodecay = [], []
    for name, param in model.named_parameters():
        if not param.requires_grad:
            continue
        is_matrix = param.dim() >= 2
        if name.startswith("pol_"):
            (pol_decay if is_matrix else pol_nodecay).append(param)
        elif name.startswith(("wdl_out", "aux_out")):
            (val_decay if is_matrix else val_nodecay).append(param)
        else:
            (trunk_decay if is_matrix else trunk_nodecay).append(param)

    if resumed:
        lr_trunk, wd_trunk = 2.5e-5, 2e-2
        lr_val, wd_val = 1.0e-5, 5e-2
        lr_pol, wd_pol = 2.0e-4, 1e-2
        epochs = int(os.environ.get("MAGEFIGHT_WARM_EPOCHS", "2"))
    else:
        lr_trunk, wd_trunk = 3.0e-4, 1e-2
        lr_val, wd_val = 3.0e-4, 1e-2
        lr_pol, wd_pol = 5.0e-4, 1e-2
        epochs = 7

    opt = torch.optim.AdamW([
        {"params": trunk_decay, "lr": lr_trunk, "weight_decay": wd_trunk},
        {"params": trunk_nodecay, "lr": lr_trunk, "weight_decay": 0.0},
        {"params": val_decay, "lr": lr_val, "weight_decay": wd_val},
        {"params": val_nodecay, "lr": lr_val, "weight_decay": 0.0},
        {"params": pol_decay, "lr": lr_pol, "weight_decay": wd_pol},
        {"params": pol_nodecay, "lr": lr_pol, "weight_decay": 0.0},
    ])

    batch_size = 512 if device.type == "cuda" else 256
    num_batches = max(1, (len(X_train) + batch_size - 1) // batch_size)
    total_steps = max(2, epochs * num_batches)
    # eta_min must be below the lowest group LR (lr_val) so cosine decay never increases LR.
    sched = torch.optim.lr_scheduler.CosineAnnealingLR(opt, T_max=total_steps, eta_min=2.0e-6)

    def evaluate_ema():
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
                v_bx = to_device_batch(X_val[start:end])
                v_by = to_device_batch(y_val[start:end])
                v_by_cls = to_device_batch(ycls_val[start:end])
                v_by_aux = to_device_batch(yaux_val[start:end])
                v_bw = to_device_batch(w_val[start:end])
                v_bpw = to_device_batch(pw_val[start:end])
                v_bn = to_device_batch(npol_val[start:end])
                v_bi = to_device_batch(pids_val[start:end])
                v_bp = to_device_batch(pprobs_val[start:end])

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
            return val_wdl, val_aux, val_p, val_kl, val_acc, val_sign, val_total

    n_train = len(X_train)
    best_val = float("inf")
    best_label = None
    best_state = None
    no_improve = 0
    ent_coef = 0.002
    global_step = 0
    allow_epoch0_best = os.environ.get("MAGEFIGHT_ALLOW_EPOCH0_BEST", "1") == "1"

    def maybe_save(label, val_total):
        nonlocal best_val, best_label, best_state, no_improve
        if val_total < best_val:
            best_val = val_total
            best_label = label
            best_state = {k: v.detach().cpu().clone() for k, v in ema_model.state_dict().items()}
            no_improve = 0
            return True
        no_improve += 1
        return False

    if resumed:
        v0 = evaluate_ema()
        print(
            f"Epoch 00/{epochs:02d} (baseline) | "
            f"Val WDL:{v0[0]:.4f} Aux:{v0[1]:.4f} P:{v0[2]:.4f} KL:{v0[3]:.4f} | "
            f"WDL Acc:{v0[4]:.1f}% Sign:{v0[5]:.1f}% Total:{v0[6]:.4f}"
        )
        if allow_epoch0_best:
            maybe_save("0.0", v0[6])

    mid_batch = (num_batches // 2) if (resumed and num_batches >= 10) else -1

    for epoch in range(epochs):
        model.train()
        perm = torch.randperm(n_train)
        train_wdl_loss = 0.0
        train_aux_loss = 0.0
        train_p_loss = 0.0
        train_ent = 0.0
        seen = 0

        for b_idx, start in enumerate(range(0, n_train, batch_size)):
            idx = perm[start : start + batch_size]
            bx = to_device_batch(X_train[idx])
            by_cls = to_device_batch(ycls_train[idx])
            by_aux = to_device_batch(yaux_train[idx])
            bw = to_device_batch(w_train[idx])
            bpw = to_device_batch(pw_train[idx])
            bn = to_device_batch(npol_train[idx])
            bi = to_device_batch(pids_train[idx])
            bp = to_device_batch(pprobs_train[idx])

            modes = torch.randint(0, 4, (len(bx),), device=device)
            bx, bi = apply_d2_symmetry_batch(bx, bi, modes)

            opt.zero_grad(set_to_none=True)
            with torch.amp.autocast("cuda", enabled=use_bf16_amp, dtype=torch.bfloat16):
                wdl_logits, aux_pred, p_logits = model(bx)

                bw_flat = bw.squeeze(1)
                bw_norm = bw_flat.sum().clamp_min(1e-6)
                wdl_loss = (F.cross_entropy(wdl_logits.float(), by_cls, reduction="none") * bw_flat).sum() / bw_norm
                aux_per_sample = F.smooth_l1_loss(aux_pred.float(), by_aux, reduction="none").mean(dim=1)
                aux_loss = (aux_per_sample * bw_flat).sum() / bw_norm

                p_loss, p_ent, _ = compute_policy_ce(p_logits.float(), bn, bi, bp, bpw)
                logit_l2 = 1e-5 * (p_logits.float() ** 2).mean()

                loss = 0.60 * wdl_loss + 0.20 * aux_loss + 1.00 * (p_loss - ent_coef * p_ent) + logit_l2

            loss.backward()
            torch.nn.utils.clip_grad_norm_(model.parameters(), 1.0)
            opt.step()
            sched.step()
            global_step += 1
            ema_decay = min(0.995, (1.0 + global_step) / (10.0 + global_step))
            update_ema(ema_model, model, ema_decay)

            bs = len(bx)
            seen += bs
            train_wdl_loss += wdl_loss.item() * bs
            train_aux_loss += aux_loss.item() * bs
            train_p_loss += p_loss.item() * bs
            train_ent += p_ent.item() * bs

            if b_idx == mid_batch:
                vm = evaluate_ema()
                model.train()
                print(
                    f"Epoch {epoch+0.5:04.1f}/{epochs:02d} | "
                    f"Train WDL:{train_wdl_loss / seen:.4f} Aux:{train_aux_loss / seen:.4f} P:{train_p_loss / seen:.4f} Ent:{train_ent / seen:.3f} | "
                    f"Val WDL:{vm[0]:.4f} Aux:{vm[1]:.4f} P:{vm[2]:.4f} KL:{vm[3]:.4f} | "
                    f"WDL Acc:{vm[4]:.1f}% Sign:{vm[5]:.1f}% Total:{vm[6]:.4f}"
                )
                maybe_save(f"{epoch+0.5:.1f}", vm[6])

        ve = evaluate_ema()
        print(
            f"Epoch {epoch+1:02d}/{epochs:02d} | "
            f"Train WDL:{train_wdl_loss / n_train:.4f} Aux:{train_aux_loss / n_train:.4f} P:{train_p_loss / n_train:.4f} Ent:{train_ent / n_train:.3f} | "
            f"Val WDL:{ve[0]:.4f} Aux:{ve[1]:.4f} P:{ve[2]:.4f} KL:{ve[3]:.4f} | "
            f"WDL Acc:{ve[4]:.1f}% Sign:{ve[5]:.1f}% Total:{ve[6]:.4f}"
        )
        maybe_save(f"{epoch+1}", ve[6])

        if no_improve >= 4:
            print("Early stopping triggered.")
            break

    if best_state is not None:
        ema_model.load_state_dict(best_state)
        print(f"Restored best checkpoint @ epoch {best_label} (Val Total: {best_val:.4f})")

    export_weights(ema_model, WEIGHTS_OUT)
    print("Exported AlphaZero candidate weights to", WEIGHTS_OUT)


if __name__ == "__main__":
    main()