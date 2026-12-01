import glob
import random
import os
import re
import shutil
import struct
import subprocess
import time

EXE_PATH = "bin\\MageFight.exe" if os.name == "nt" else "./bin/MageFight"
NUM_WORKERS = 14              # 14 parallel threads on 9800X3D
SELFPLAY_SECONDS = 120        # ~28k+ fresh samples/gen
ARENA_WORKERS = 14
ARENA_GAMES_PER_WORKER = 10   # 140 Paired Arena games total (70 seed pairs)
PROMOTE_MIN_LEAD = 2          # Promote if Candidate beats Baseline by >= 2 games on paired seeds
HISTORY_KEEP = 4              # Keep 4-generation sliding replay window
INPUT_DIM = 6563
STRIDE_FLOATS = INPUT_DIM + 1 + 1 + 64 + 64  # 6693 (features + value + num_pol + ids + probs)
CHAMPION = "bin/data/Config/ai_value_net.bin"
BOOTSTRAP = "bin/data/Config/spatial_bootstrap.bin"
CANDIDATE = "bin/data/Config/ai_value_net_candidate.bin"
SPATIAL_MAGIC = 0x4D465356
AZ_MAGIC = 0x4D46415A


def is_spatial_champion(path: str) -> bool:
    if not os.path.exists(path):
        return False
    try:
        with open(path, "rb") as f:
            hdr = f.read(4)
        return len(hdr) == 4 and struct.unpack("<I", hdr)[0] in (SPATIAL_MAGIC, AZ_MAGIC)
    except OSError:
        return False


def get_annealed_heuristic_weight(gen: int) -> float:
    if gen <= 3:
        return 1.0
    if gen <= 10:
        return max(0.20, 1.0 - (gen - 3) * 0.114)
    return max(0.0, 0.20 - (gen - 10) * 0.02)


def cleanup_procs(procs):
    for p in procs:
        if p.poll() is None:
            p.terminate()
    for p in procs:
        try:
            p.wait(timeout=3)
        except subprocess.TimeoutExpired:
            p.kill()


def run_generation(gen: int):
    h_weight = get_annealed_heuristic_weight(gen)
    print(f"\n================ [GENERATION {gen}] ================")
    print(f"Heuristic Weight: {h_weight:.2f} (Neural Net Authority: {(1.0 - h_weight)*100:.1f}%)")

    os.makedirs("bin/data/Config", exist_ok=True)
    worker_files = sorted(glob.glob("bin/data/Config/selfplay_az_[0-9]*.bin"))
    if worker_files:
        hist_name = f"bin/data/Config/selfplay_az_hist_{int(time.time())}.bin"
        with open(hist_name, "wb") as hf:
            for wf in worker_files:
                with open(wf, "rb") as f:
                    shutil.copyfileobj(f, hf)
        for wf in worker_files:
            try:
                os.remove(wf)
            except OSError:
                pass
    hist_files = sorted(glob.glob("bin/data/Config/selfplay_az_hist_*.bin"))
    for stale in hist_files[:-HISTORY_KEEP]:
        try:
            os.remove(stale)
        except OSError:
            pass

    # Sort numerically by generation number so gen 9 does not sort after gen 100+
    def _gen_num(path):
        m = re.search(r"champion_gen_(\d+)\.bin$", path)
        return int(m.group(1)) if m else -1

    past_checkpoints = sorted(glob.glob("bin/data/Config/champion_gen_*.bin"), key=_gen_num)[-6:]

    print(f"[{time.strftime('%H:%M:%S')}] Spawning {NUM_WORKERS} headless self-play workers (10 Mirror, 1 FSP, 1 Beam Anchor, 2 Explorer) for {SELFPLAY_SECONDS}s...")
    procs = []
    try:
        for wid in range(1, NUM_WORKERS + 1):
            env = os.environ.copy()
            env["MAGEFIGHT_HEADLESS"] = "1"
            env["MAGEFIGHT_SELFPLAY"] = "1"
            env["MAGEFIGHT_WORKER_ID"] = str(wid)
            env["MAGEFIGHT_HEURISTIC_WEIGHT"] = str(h_weight)

            if wid == 12 and past_checkpoints:
                # Fictitious Self-Play: Champion vs random past checkpoint
                env["MAGEFIGHT_OPPONENT_NET"] = random.choice(past_checkpoints)
            elif wid == 13:
                # Aggressive Tactical Anchor: Champion vs 4A-BEAM
                env["MAGEFIGHT_OPPONENT_BEAM"] = "1"
            elif wid in (11, 14):
                # 2 Evolutionary Explorer Workers: high cPuct + full-game temp + 5% random outliers
                env["MAGEFIGHT_EXPLORE"] = "1"

            procs.append(
                subprocess.Popen(
                    [EXE_PATH],
                    env=env,
                    stdout=subprocess.DEVNULL,
                    stderr=subprocess.DEVNULL,
                )
            )
        time.sleep(SELFPLAY_SECONDS)
    finally:
        print(f"[{time.strftime('%H:%M:%S')}] Stopping self-play workers and harvesting game logs...")
        for idx, p in enumerate(procs, 1):
            rc = p.poll()
            if rc is not None and rc != 0:
                print(f"Warning: Worker {idx} exited early with code {rc}")
        cleanup_procs(procs)

    data_files = glob.glob("bin/data/Config/selfplay_az*.bin")
    total_bytes = sum(os.path.getsize(f) for f in data_files)
    stride_bytes = STRIDE_FLOATS * 4
    total_samples = total_bytes // stride_bytes
    print(f"[{time.strftime('%H:%M:%S')}] Harvested ~{total_samples} spatial samples across {len(data_files)} buffer files.")

    if total_samples < 100:
        print("Warning: Too few samples harvested in this window. Skipping training for this cycle.")
        return

    print(f"[{time.strftime('%H:%M:%S')}] Training PyTorch spatial neural network...")
    py_exe = "python" if os.name == "nt" else "python3"
    train_res = subprocess.run([py_exe, "train_value_net.py"])
    if train_res.returncode != 0 or not os.path.exists(CANDIDATE):
        print("Training failed or produced no candidate weights.")
        return

    if not os.path.exists(CHAMPION):
        shutil.move(CANDIDATE, CHAMPION)
        shutil.copy2(CHAMPION, f"bin/data/Config/champion_gen_{gen}.bin")
        print(f"[{time.strftime('%H:%M:%S')}] Initial champion created and saved to {CHAMPION}!")
        return

    total_arena_target = ARENA_WORKERS * ARENA_GAMES_PER_WORKER
    arena_base_seed = random.randint(1, 0x7FFFFFFF)
    print(f"[{time.strftime('%H:%M:%S')}] Running {total_arena_target}-game Paired Same-Seed Arena Gauntlet (Base Seed: {arena_base_seed})...")
    arena_procs = []
    total_p0 = 0
    total_p1 = 0
    total_draws = 0
    early_aborted = False
    try:
        half_workers = max(1, ARENA_WORKERS // 2)
        for wid in range(1, ARENA_WORKERS + 1):
            pair_idx = (wid - 1) % half_workers
            arena_env = os.environ.copy()
            arena_env["MAGEFIGHT_HEADLESS"] = "1"
            arena_env["MAGEFIGHT_ARENA"] = "1"
            if wid > half_workers:
                arena_env["MAGEFIGHT_ARENA_SWAP"] = "1"
            arena_env["MAGEFIGHT_ARENA_GAMES"] = str(ARENA_GAMES_PER_WORKER)
            arena_env["MAGEFIGHT_ARENA_SEED"] = str((arena_base_seed + pair_idx * 100003) & 0xFFFFFFFF)
            arena_env["MAGEFIGHT_WORKER_ID"] = str(gen * 100 + wid)
            arena_env["MAGEFIGHT_HEURISTIC_WEIGHT"] = str(h_weight)
            arena_procs.append(
                subprocess.Popen(
                    [EXE_PATH],
                    env=arena_env,
                    stdout=subprocess.PIPE,
                    stderr=subprocess.DEVNULL,
                    text=True,
                )
            )

        # Monitor workers as they complete games; read outputs as processes finish
        active_procs = list(arena_procs)
        proc_outputs = {p: "" for p in arena_procs}

        while active_procs:
            time.sleep(1.0)
            for p in list(active_procs):
                if p.poll() is not None:
                    out, _ = p.communicate()
                    proc_outputs[p] = out
                    active_procs.remove(p)

            curr_p0, curr_p1, curr_dr = 0, 0, 0
            half_a_done, half_b_done = 0, 0
            for idx, p in enumerate(arena_procs):
                out = proc_outputs.get(p, "")
                if out:
                    matches = re.findall(r"Baseline\(P0\): (\d+) \| Candidate\(P1\): (\d+) \| Draws: (\d+)", out)
                    if matches:
                        p0, p1, dr = map(int, matches[-1])
                        curr_p0 += p0
                        curr_p1 += p1
                        curr_dr += dr
                        if idx < half_workers:
                            half_a_done += p0 + p1 + dr
                        else:
                            half_b_done += p0 + p1 + dr

            completed = curr_p0 + curr_p1 + curr_dr
            if completed >= 84 and half_a_done >= 35 and half_b_done >= 35 and curr_p0 >= curr_p1 + 16:
                print(f"[{time.strftime('%H:%M:%S')}] Early-Exit Triggered at {completed} games: Candidate losing badly ({curr_p1}W vs {curr_p0}L). Pruning arena early.")
                early_aborted = True
                total_p0 = curr_p0
                total_p1 = curr_p1
                total_draws = curr_dr
                break

        if not early_aborted:
            for p in arena_procs:
                if p not in proc_outputs or not proc_outputs[p]:
                    out, _ = p.communicate()
                    proc_outputs[p] = out
            for p, out in proc_outputs.items():
                matches = re.findall(r"Baseline\(P0\): (\d+) \| Candidate\(P1\): (\d+) \| Draws: (\d+)", out)
                if matches:
                    p0, p1, dr = map(int, matches[-1])
                    total_p0 += p0
                    total_p1 += p1
                    total_draws += dr
    finally:
        cleanup_procs(arena_procs)

    total_played = total_p0 + total_p1 + total_draws
    cand_score = (100.0 * (total_p1 + 0.5 * total_draws) / total_played) if total_played > 0 else 0.0
    decisive_played = total_p0 + total_p1
    decisive_rate = (100.0 * total_p1 / decisive_played) if decisive_played > 0 else 0.0

    print(
        f"[{time.strftime('%H:%M:%S')}] Arena Summary ({total_played} paired games): "
        f"Baseline(P0)={total_p0} | Candidate(P1)={total_p1} | Draws={total_draws} "
        f"| Overall Score: {cand_score:.2f}% | Decisive Winrate: {decisive_rate:.2f}%"
    )

    should_promote = (total_played >= 40) and (decisive_played >= 10) and (total_p1 >= total_p0 + PROMOTE_MIN_LEAD)

    if total_played > 0 and should_promote:
        shutil.move(CANDIDATE, CHAMPION)
        shutil.copy2(CHAMPION, f"bin/data/Config/champion_gen_{gen}.bin")
        if os.path.exists(BOOTSTRAP):
            try:
                os.remove(BOOTSTRAP)
            except OSError:
                pass
        print(f"[{time.strftime('%H:%M:%S')}] 🎉 SUCCESS: Candidate WON the paired gauntlet (+{total_p1 - total_p0}) and is now the NEW CHAMPION!")
    else:
        if not is_spatial_champion(CHAMPION):
            shutil.move(CANDIDATE, BOOTSTRAP)
            print(f"[{time.strftime('%H:%M:%S')}] Saved spatial progress to {BOOTSTRAP} for next generation warm-start.")
        else:
            try:
                os.remove(CANDIDATE)
            except OSError:
                pass
            print(f"[{time.strftime('%H:%M:%S')}] ❌ DEFEAT: Candidate failed to beat the Champion by +{PROMOTE_MIN_LEAD}. Discarded.")


def get_latest_generation_number():
    checkpoints = glob.glob("bin/data/Config/champion_gen_*.bin")
    max_gen = 0
    for path in checkpoints:
        m = re.search(r"champion_gen_(\d+)\.bin$", path)
        if m:
            max_gen = max(max_gen, int(m.group(1)))
    if max_gen > 0:
        return max_gen + 1
    if os.path.exists(CHAMPION):
        return 2
    return 1


if __name__ == "__main__":
    gen = get_latest_generation_number()
    print(f"Starting automated self-play training loop at Generation {gen}...")
    try:
        while True:
            run_generation(gen)
            gen += 1
    except KeyboardInterrupt:
        print("\n\nTraining loop paused by user (Ctrl+C). Your champion is safely saved in bin/data/Config/ai_value_net.bin")