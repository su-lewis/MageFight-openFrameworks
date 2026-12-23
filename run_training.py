import glob
import math
import os
import random
import re
import shutil
import socket
import struct
import subprocess
import threading
import time

EXE_PATH = "bin\\MageFight.exe" if os.name == "nt" else "./bin/MageFight"
PY_EXE = "python3" if os.name != "nt" else "python"
GPU_PORT = int(os.environ.get("MAGEFIGHT_GPU_PORT", "5556"))
USE_GPU_SERVER = os.environ.get("MAGEFIGHT_USE_GPU_SERVER", "1") == "1"

NUM_WORKERS = 8               # 1 worker per physical core on 9800X3D
SELFPLAY_SECONDS = int(os.environ.get("MAGEFIGHT_SELFPLAY_SECONDS", "210"))
ARENA_WORKERS = 8   # Was 4 — doubles GPU batching during Arena
ARENA_GAMES_PER_WAVE = 24     # Prevents fast workers from idling early inside 300s waves
ARENA_MAX_WAVES = 6   # Was 4 — lets ~55-58% candidates cleanly cross LLR >= 2.20
ARENA_EVERY = 3               # 18 min self-play (~9,000 fresh samples) per Arena check
BENCHMARK_EVERY = 6           # Anchor benchmark every 6 generations
HISTORY_KEEP = 16
ARENA_WAVE_SECONDS = float(os.environ.get("MAGEFIGHT_ARENA_WAVE_SECONDS", "300"))
ARENA_GAME_SECONDS = os.environ.get("MAGEFIGHT_ARENA_GAME_SECONDS", "180")

EXPECTED_MFWD_HDR = (13, 9, 48, 947, 64, 4, 256, 128, 16, 70, 4)
EXPECTED_MFAZ_HDR = (13, 9, 48, 947, 64, 4, 256, 128, 16, 70)

STDBUF_PATH = shutil.which("stdbuf") if os.name != "nt" else None
RESULT_RE = re.compile(r"Baseline\(P0\): (\d+) \| Candidate\(P1\): (\d+) \| Draws: (\d+)")


def _low_prio():
    if os.name != "nt":
        try:
            os.nice(10)
        except OSError:
            pass


def _exe_cmd():
    if STDBUF_PATH:
        return [STDBUF_PATH, "-oL", "-eL", EXE_PATH]
    return [EXE_PATH]


INPUT_DIM = 6563
AUX_DIM = 4
MAX_POL_STORED = 64
STRIDE_FLOATS = INPUT_DIM + 1 + AUX_DIM + 1 + MAX_POL_STORED + MAX_POL_STORED  # 6697
SAMPLE_BYTES = STRIDE_FLOATS * 4  # 26788

CHAMPION = "bin/data/Config/ai_value_net.bin"
BOOTSTRAP = "bin/data/Config/spatial_bootstrap.bin"
CANDIDATE = "bin/data/Config/ai_value_net_candidate.bin"

MFWD_MAGIC = 0x4D465744
MFAZ_MAGIC = 0x4D46415A

SPRT_ELO0 = 0.0
SPRT_ELO1 = 25.0
SPRT_BOUND = math.log((1.0 - 0.10) / 0.10)  # +2.197 (90% confidence)


def sprt_llr(wins: int, losses: int, draws: int, elo0: float = SPRT_ELO0, elo1: float = SPRT_ELO1) -> float:
    n = wins + losses + draws
    if n <= 0:
        return 0.0
    p0 = 1.0 / (1.0 + 10.0 ** (-elo0 / 400.0))
    p1 = 1.0 / (1.0 + 10.0 ** (-elo1 / 400.0))
    w_eff = wins + 0.5 * draws
    l_eff = losses + 0.5 * draws
    return w_eff * math.log(p1 / p0) + l_eff * math.log((1.0 - p1) / (1.0 - p0))


def is_spatial_champion(path: str) -> bool:
    if not os.path.exists(path):
        return False
    try:
        with open(path, "rb") as f:
            raw = f.read(48)
        if len(raw) < 44:
            return False
        magic = struct.unpack("<I", raw[:4])[0]
        if magic == MFWD_MAGIC and len(raw) >= 48:
            return tuple(struct.unpack("<iiiiiiiiiii", raw[4:48])) == EXPECTED_MFWD_HDR
        elif magic == MFAZ_MAGIC:
            return tuple(struct.unpack("<iiiiiiiiii", raw[4:44])) == EXPECTED_MFAZ_HDR
        return False
    except OSError:
        return False


def get_annealed_heuristic_weight(gen: int) -> float:
    if gen <= 3:
        return 0.85
    if gen <= 12:
        return max(0.15, 0.85 - (gen - 3) * 0.08)
    return max(0.0, 0.15 - (gen - 12) * 0.015)


def cleanup_procs(procs):
    for p in procs:
        if p and p.poll() is None:
            p.terminate()
    for p in procs:
        if not p:
            continue
        try:
            p.wait(timeout=3)
        except subprocess.TimeoutExpired:
            p.kill()
            try:
                p.wait(timeout=1)
            except subprocess.TimeoutExpired:
                pass


def wait_for_gpu_server(port: int, timeout_s: float = 20.0) -> bool:
    deadline = time.time() + timeout_s
    while time.time() < deadline:
        try:
            with socket.create_connection(("127.0.0.1", port), timeout=1.0) as s:
                s.sendall(struct.pack("<BBH", 2, 0, 0))  # CMD_PING
                resp = s.recv(2)
                if len(resp) == 2 and resp[0] == 1:
                    return True
        except OSError:
            time.sleep(0.25)
    return False


def start_gpu_server(champ_path: str, cand_path: str = ""):
    if not USE_GPU_SERVER or not is_spatial_champion(champ_path):
        return None
    env = os.environ.copy()
    env.setdefault("TRITON_DEFAULT_FP_FUSION", "1")
    args = [PY_EXE, "gpu_eval_server.py", "--port", str(GPU_PORT), "--champ", champ_path]
    if cand_path and os.path.exists(cand_path):
        args.extend(["--cand", cand_path])
    proc = subprocess.Popen(args, env=env)
    if wait_for_gpu_server(GPU_PORT, timeout_s=25.0):
        print(f"[{time.strftime('%H:%M:%S')}] GPU eval server ready on 127.0.0.1:{GPU_PORT}")
        return proc
    print(f"[{time.strftime('%H:%M:%S')}] Warning: GPU eval server did not respond; falling back to CPU.")
    cleanup_procs([proc])
    return None


def _reader_thread(stream, lines_out):
    try:
        for line in iter(stream.readline, ""):
            lines_out.append(line)
    except Exception:
        pass
    finally:
        try:
            stream.close()
        except Exception:
            pass


def run_match_wave(envs_and_meta, timeout_s: float):
    procs = []
    stdout_lines = []
    stderr_lines = []
    threads = []
    timed_out = 0

    try:
        cmd = _exe_cmd()
        for env, _meta in envs_and_meta:
            p = subprocess.Popen(
                cmd,
                env=env,
                stdout=subprocess.PIPE,
                stderr=subprocess.PIPE,
                text=True,
                bufsize=1,
                preexec_fn=_low_prio if os.name != "nt" else None,
            )
            out_buf, err_buf = [], []
            t_out = threading.Thread(target=_reader_thread, args=(p.stdout, out_buf), daemon=True)
            t_err = threading.Thread(target=_reader_thread, args=(p.stderr, err_buf), daemon=True)
            t_out.start()
            t_err.start()
            procs.append(p)
            stdout_lines.append(out_buf)
            stderr_lines.append(err_buf)
            threads.extend((t_out, t_err))

        deadline = time.time() + timeout_s
        while time.time() < deadline:
            if all(p.poll() is not None for p in procs):
                break
            time.sleep(0.5)

        alive = [p for p in procs if p.poll() is None]
        timed_out = len(alive)
        if alive:
            for p in alive:
                p.terminate()
            term_deadline = time.time() + 3.0
            while time.time() < term_deadline:
                if all(p.poll() is not None for p in alive):
                    break
                time.sleep(0.2)
            for p in alive:
                if p.poll() is None:
                    p.kill()
                    try:
                        p.wait(timeout=1.0)
                    except subprocess.TimeoutExpired:
                        pass
    finally:
        cleanup_procs(procs)
        for t in threads:
            t.join(timeout=1.5)

    results = []
    for i, p in enumerate(procs):
        out_txt = "".join(stdout_lines[i])
        err_txt = "".join(stderr_lines[i]).strip()
        matches = RESULT_RE.findall(out_txt)
        parsed = tuple(map(int, matches[-1])) if matches else None
        results.append({
            "meta": envs_and_meta[i][1],
            "rc": p.returncode,
            "parsed": parsed,
            "stderr_tail": err_txt[-400:] if err_txt else "",
        })
    return results, timed_out


def get_promotion_count() -> int:
    return len(glob.glob("bin/data/Config/champion_gen_*.bin"))


def run_generation(gen: int):
    promo_idx = get_promotion_count() + 1
    h_weight = get_annealed_heuristic_weight(promo_idx)
    print(f"\n================ [GENERATION {gen}] ================")
    print(f"BeamBot fallback heuristic weight: {h_weight:.2f} | 4A-MCTS uses batched GPU when active")

    os.makedirs("bin/data/Config", exist_ok=True)

    worker_files = sorted(glob.glob("bin/data/Config/selfplay_mfwd_[0-9]*.bin"))
    if worker_files:
        random.shuffle(worker_files)
        hist_name = f"bin/data/Config/selfplay_mfwd_hist_{int(time.time())}.bin"
        dropped_bytes = 0
        with open(hist_name, "wb") as hf:
            for wf in worker_files:
                try:
                    fsize = os.path.getsize(wf)
                    valid_bytes = (fsize // SAMPLE_BYTES) * SAMPLE_BYTES
                    dropped_bytes += (fsize - valid_bytes)
                    if valid_bytes > 0:
                        with open(wf, "rb") as f:
                            hf.write(f.read(valid_bytes))
                except OSError:
                    pass
        if dropped_bytes > 0:
            print(f"[{time.strftime('%H:%M:%S')}] Note: trimmed {dropped_bytes} partial trailing bytes during archival.")
        for wf in worker_files:
            try:
                os.remove(wf)
            except OSError:
                pass

    hist_files = sorted(glob.glob("bin/data/Config/selfplay_mfwd_hist_*.bin"))
    for stale in hist_files[:-HISTORY_KEEP]:
        try:
            os.remove(stale)
        except OSError:
            pass

    def _gen_num(path):
        m = re.search(r"champion_gen_(\d+)\.bin$", path)
        return int(m.group(1)) if m else -1

    if os.path.exists(CHAMPION) and not is_spatial_champion(CHAMPION):
        legacy_backup = f"bin/data/Config/ai_value_net_legacy_{int(time.time())}.bin"
        shutil.move(CHAMPION, legacy_backup)
        print(f"[{time.strftime('%H:%M:%S')}] Archived old-architecture champion to {legacy_backup}")

    past_checkpoints = [
        p for p in sorted(glob.glob("bin/data/Config/champion_gen_*.bin"), key=_gen_num)
        if is_spatial_champion(p)
    ][-8:]

    # Start batched GPU server for self-play workers.
    gpu_proc = start_gpu_server(CHAMPION)
    print(f"[{time.strftime('%H:%M:%S')}] Spawning {NUM_WORKERS} headless self-play workers for {SELFPLAY_SECONDS}s...")
    procs = []
    worker_roles = {}
    worker_logs = []
    reported_exits = set()
    t_start = time.time()
    try:
        for wid in range(1, NUM_WORKERS + 1):
            env = os.environ.copy()
            env["MAGEFIGHT_HEADLESS"] = "1"
            env["MAGEFIGHT_SELFPLAY"] = "1"
            env["MAGEFIGHT_WORKER_ID"] = str(wid)
            env["MAGEFIGHT_HEURISTIC_WEIGHT"] = str(h_weight)
            if gpu_proc is not None:
                env["MAGEFIGHT_USE_GPU_SERVER"] = "1"
                env["MAGEFIGHT_GPU_PORT"] = str(GPU_PORT)

            role = "SELF"
            if wid == 4:
                role = "BEAM"
                env["MAGEFIGHT_OPPONENT_BEAM"] = "1"
            elif wid == 5:
                role = "AGGRO"
                env["MAGEFIGHT_OPPONENT_ARCHETYPE"] = "AGGRO"
            elif wid == 6:
                role = random.choice(["FORTRESS", "SWARM", "EXHAUST"])
                env["MAGEFIGHT_OPPONENT_ARCHETYPE"] = role
            elif wid == 7 and past_checkpoints:
                role = "HOF"
                env["MAGEFIGHT_OPPONENT_NET"] = random.choice(past_checkpoints)
            elif wid == 8:
                role = "EXPLORE"
                env["MAGEFIGHT_EXPLORE"] = "1"
            worker_roles[wid] = role

            log_path = f"bin/data/Config/worker{wid}.log"
            lf = open(log_path, "w")
            worker_logs.append(lf)
            procs.append(
                subprocess.Popen(
                    [EXE_PATH],
                    env=env,
                    stdout=lf,
                    stderr=subprocess.STDOUT,
                    preexec_fn=_low_prio if os.name != "nt" else None,
                )
            )

        end_time = t_start + SELFPLAY_SECONDS
        while time.time() < end_time:
            for i, p in enumerate(procs):
                wid = i + 1
                rc = p.poll()
                if rc is not None and wid not in reported_exits:
                    reported_exits.add(wid)
                    elapsed = time.time() - t_start
                    print(
                        f"[{time.strftime('%H:%M:%S')}] Warning: worker {wid} ({worker_roles[wid]}) "
                        f"exited early at +{elapsed:.1f}s with code {rc} (see bin/data/Config/worker{wid}.log)"
                    )
            time.sleep(1.0)
    finally:
        print(f"[{time.strftime('%H:%M:%S')}] Stopping workers and syncing logs...")
        cleanup_procs(procs)
        cleanup_procs([gpu_proc])  # Free 100% of RX 9070 XT VRAM before training!
        for lf in worker_logs:
            try:
                lf.close()
            except Exception:
                pass

    data_files = glob.glob("bin/data/Config/selfplay_mfwd*.bin")
    total_bytes = sum(os.path.getsize(f) for f in data_files)
    total_samples = total_bytes // SAMPLE_BYTES
    print(f"[{time.strftime('%H:%M:%S')}] Pool has ~{total_samples} samples across {len(data_files)} buffer files.")

    if os.environ.get("MAGEFIGHT_COLLECT_ONLY") == "1":
        print(f"[{time.strftime('%H:%M:%S')}] Collection-only run complete; skipping training and Arena.")
        return

    if total_samples < 200:
        print("Warning: Insufficient samples harvested. Retrying self-play...")
        return

    print(f"[{time.strftime('%H:%M:%S')}] Training candidate neural network (MFWD)...")
    train_env = os.environ.copy()
    train_env.setdefault("TRITON_DEFAULT_FP_FUSION", "1")
    train_env.setdefault("MAGEFIGHT_HIST_RATIO", "8.0")
    train_env.setdefault("MAGEFIGHT_HIST_MIN_BUDGET", "120000")
    train_res = subprocess.run([PY_EXE, "train_value_net.py"], env=train_env)
    if train_res.returncode != 0 or not os.path.exists(CANDIDATE):
        print("Training failed or produced no candidate weights.")
        return

    if not is_spatial_champion(CHAMPION):
        shutil.move(CANDIDATE, CHAMPION)
        shutil.copy2(CHAMPION, f"bin/data/Config/champion_gen_{gen}.bin")
        print(f"[{time.strftime('%H:%M:%S')}] Initial spatial champion created and saved to {CHAMPION}!")
        return

    if gen % ARENA_EVERY != 0:
        shutil.copy2(CANDIDATE, BOOTSTRAP)
        os.remove(CANDIDATE)
        print(f"[{time.strftime('%H:%M:%S')}] Skipping Arena this gen (accumulating for gen {gen + 1}).")
        return

    arena_gpu_proc = start_gpu_server(CHAMPION, CANDIDATE)
    try:
        arena_base_seed = random.randint(1, 0x7FFFFFFF)
        print(f"[{time.strftime('%H:%M:%S')}] Running Sequential Paired SPRT Arena (up to {ARENA_MAX_WAVES * ARENA_WORKERS * ARENA_GAMES_PER_WAVE} games)...")

        total_cand_wins = 0
        total_base_wins = 0
        total_draws = 0
        norm_cand = norm_base = 0
        swap_cand = swap_base = 0
        llr = 0.0
        half_workers = max(1, ARENA_WORKERS // 2)

        for wave in range(ARENA_MAX_WAVES):
            envs_and_meta = []
            wave_seed = (arena_base_seed + wave * 10000019) & 0xFFFFFFFF
            for wid in range(1, ARENA_WORKERS + 1):
                pair_idx = (wid - 1) % half_workers
                is_swapped = (wid > half_workers)

                arena_env = os.environ.copy()
                arena_env["MAGEFIGHT_HEADLESS"] = "1"
                arena_env["MAGEFIGHT_ARENA"] = "1"
                arena_env["MAGEFIGHT_MAX_GAME_SECONDS"] = str(ARENA_GAME_SECONDS)
                if arena_gpu_proc is not None:
                    arena_env["MAGEFIGHT_USE_GPU_SERVER"] = "1"
                    arena_env["MAGEFIGHT_GPU_PORT"] = str(GPU_PORT)
                if is_swapped:
                    arena_env["MAGEFIGHT_ARENA_SWAP"] = "1"
                arena_env["MAGEFIGHT_ARENA_GAMES"] = str(ARENA_GAMES_PER_WAVE)
                arena_env["MAGEFIGHT_ARENA_SEED"] = str((wave_seed + pair_idx * 100003) & 0xFFFFFFFF)
                arena_env["MAGEFIGHT_WORKER_ID"] = str(gen * 1000 + wave * 100 + wid)
                arena_env["MAGEFIGHT_HEURISTIC_WEIGHT"] = str(h_weight)
                envs_and_meta.append((arena_env, {"wid": wid, "swapped": is_swapped}))

            wave_results, timed_out = run_match_wave(envs_and_meta, ARENA_WAVE_SECONDS)
            wave_games = 0
            for r in wave_results:
                if r["parsed"] is not None:
                    base_w, cand_w, dr = r["parsed"]
                    total_base_wins += base_w
                    total_cand_wins += cand_w
                    total_draws += dr
                    wave_games += base_w + cand_w + dr
                    if r["meta"]["swapped"]:
                        swap_base += base_w
                        swap_cand += cand_w
                    else:
                        norm_base += base_w
                        norm_cand += cand_w
                elif r["stderr_tail"]:
                    print(f"    [Arena W{r['meta']['wid']} rc={r['rc']}] stderr: {r['stderr_tail']}")

            total_played = total_cand_wins + total_base_wins + total_draws
            llr = sprt_llr(total_cand_wins, total_base_wins, total_draws)
            cand_score = (100.0 * (total_cand_wins + 0.5 * total_draws) / total_played) if total_played > 0 else 0.0
            print(
                f"[{time.strftime('%H:%M:%S')}] Wave {wave + 1}/{ARENA_MAX_WAVES} (+{wave_games}, total {total_played} games, timed_out={timed_out}): "
                f"Champion={total_base_wins} | Candidate={total_cand_wins} | Draws={total_draws} | "
                f"Norm(C/Ch)={norm_cand}/{norm_base} Swap(C/Ch)={swap_cand}/{swap_base} | "
                f"Score={cand_score:.2f}% | LLR={llr:.2f}"
            )
            if abs(llr) >= SPRT_BOUND and (total_cand_wins + total_base_wins) >= 40:
                break
    finally:
        cleanup_procs([arena_gpu_proc])

    total_played = total_cand_wins + total_base_wins + total_draws
    if total_played == 0:
        print(f"[{time.strftime('%H:%M:%S')}] ⚠️ Arena produced 0 games (check header match / looping games). Skipping decision.")
        return
    cand_score = 100.0 * (total_cand_wins + 0.5 * total_draws) / total_played
    decisive_played = total_cand_wins + total_base_wins
    decisive_rate = (100.0 * total_cand_wins / decisive_played) if decisive_played > 0 else 0.0

    print(
        f"[{time.strftime('%H:%M:%S')}] Arena Result ({total_played} paired games): "
        f"Champion={total_base_wins} | Candidate={total_cand_wins} | Draws={total_draws} "
        f"| Candidate Score: {cand_score:.2f}% | Decisive Winrate: {decisive_rate:.2f}%"
    )

    should_promote = (decisive_played >= 40) and (llr >= SPRT_BOUND)
    should_reject = (llr <= -SPRT_BOUND)

    if should_promote:
        shutil.move(CANDIDATE, CHAMPION)
        shutil.copy2(CHAMPION, f"bin/data/Config/champion_gen_{gen}.bin")
        if os.path.exists(BOOTSTRAP):
            try:
                os.remove(BOOTSTRAP)
            except OSError:
                pass
        print(f"[{time.strftime('%H:%M:%S')}] 🎉 SPRT PROMOTION: Candidate defeated Champion ({total_cand_wins} vs {total_base_wins}, LLR={llr:.2f})! New Champion saved.")
    elif should_reject:
        for stale in (CANDIDATE, BOOTSTRAP):
            if os.path.exists(stale):
                try:
                    os.remove(stale)
                except OSError:
                    pass
        print(f"[{time.strftime('%H:%M:%S')}] ❌ SPRT REJECT (LLR={llr:.2f} <= {-SPRT_BOUND:.2f}). Reverting to current champion.")
    elif llr > -1.0:
        shutil.move(CANDIDATE, BOOTSTRAP)
        print(f"[{time.strftime('%H:%M:%S')}] ⏳ SPRT Inconclusive (LLR={llr:.2f}, decisive={decisive_played}). Keeping as BOOTSTRAP only (Champion unchanged).")
    else:
        for stale in (CANDIDATE, BOOTSTRAP):
            if os.path.exists(stale):
                try:
                    os.remove(stale)
                except OSError:
                    pass
        print(f"[{time.strftime('%H:%M:%S')}] ⏳ SPRT Inconclusive- (LLR={llr:.2f}, decisive={decisive_played}). Reverting BOOTSTRAP to Champion.")

    if gen % BENCHMARK_EVERY == 0 and is_spatial_champion(CHAMPION):
        run_beam_benchmark(gen)


def run_beam_benchmark(gen: int):
    games_per_worker = 10
    base_seed = random.randint(1, 0x7FFFFFFF)
    print(f"[{time.strftime('%H:%M:%S')}] Running benchmark: Champion vs BeamBot...")
    bench_gpu = start_gpu_server(CHAMPION)
    try:
        half = max(1, ARENA_WORKERS // 2)
        envs_and_meta = []
        for wid in range(1, ARENA_WORKERS + 1):
            pair_idx = (wid - 1) % half
            env = os.environ.copy()
            env["MAGEFIGHT_HEADLESS"] = "1"
            env["MAGEFIGHT_ARENA"] = "1"
            env["MAGEFIGHT_ARENA_VS_BEAM"] = "1"
            env["MAGEFIGHT_MAX_GAME_SECONDS"] = str(ARENA_GAME_SECONDS)
            env["MAGEFIGHT_HEURISTIC_WEIGHT"] = "0.0"
            if bench_gpu is not None:
                env["MAGEFIGHT_USE_GPU_SERVER"] = "1"
                env["MAGEFIGHT_GPU_PORT"] = str(GPU_PORT)
            if wid > half:
                env["MAGEFIGHT_ARENA_SWAP"] = "1"
            env["MAGEFIGHT_ARENA_GAMES"] = str(games_per_worker)
            env["MAGEFIGHT_ARENA_SEED"] = str((base_seed + pair_idx * 100003) & 0xFFFFFFFF)
            env["MAGEFIGHT_WORKER_ID"] = str(gen * 1000 + wid)
            envs_and_meta.append((env, {"wid": wid, "swapped": wid > half}))

        results, timed_out = run_match_wave(envs_and_meta, 600.0)
    finally:
        cleanup_procs([bench_gpu])

    beam_w, champ_w, draws = 0, 0, 0
    for r in results:
        if r["parsed"] is not None:
            bw, cw, dr = r["parsed"]
            beam_w += bw
            champ_w += cw
            draws += dr
        elif r["stderr_tail"]:
            print(f"    [Bench W{r['meta']['wid']} rc={r['rc']}] stderr: {r['stderr_tail']}")

    tot = champ_w + beam_w + draws
    score = (100.0 * (champ_w + 0.5 * draws) / tot) if tot > 0 else 0.0
    print(f"[{time.strftime('%H:%M:%S')}] 📊 Benchmark Result (timed_out={timed_out}): Champion={champ_w} | BeamBot={beam_w} | Draws={draws} | Score: {score:.2f}%")


def get_latest_generation_number():
    checkpoints = glob.glob("bin/data/Config/champion_gen_*.bin")
    max_gen = 0
    for path in checkpoints:
        m = re.search(r"champion_gen_(\d+)\.bin$", path)
        if m:
            max_gen = max(max_gen, int(m.group(1)))
    if max_gen > 0:
        return max_gen + 1
    if is_spatial_champion(CHAMPION):
        return 2
    return 1


if __name__ == "__main__":
    gen = get_latest_generation_number()
    print(f"Starting AlphaZero training pipeline on Generation {gen}...")
    try:
        while True:
            run_generation(gen)
            if os.environ.get("MAGEFIGHT_COLLECT_ONLY") == "1":
                break
            gen += 1
    except KeyboardInterrupt:
        print("\nPipeline stopped by user. Active champion remains in bin/data/Config/ai_value_net.bin")