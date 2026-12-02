"""Build and validate stock and experimental Full LTO profiles on SPEC CPU 2026."""

import argparse
import json
import os
from pathlib import Path
import re
import shlex
import subprocess
import time


DEFAULT_BENCHMARKS = ("729.abc_r", "731.astcenc_r", "777.zstd_r", "782.lbm_r", "817.flac_s")
HYBRID_PASSES = {"hyfm": ("hyfm",), "hybf": ("hybf",), "hyfm-hybf": ("hyfm", "hybf")}
MERGEREG_PHASES = ("whole-functions", "branches", "any-region")
MERGEREG_SEARCHES = ("current", "reference", "hyfm")
FORTRAN_BENCHMARKS = {"722.palm_r", "749.fotonik3d_r", "765.roms_r",
                      "800.pot3d_s", "820.cloverleaf_s", "822.palm_s",
                      "849.fotonik3d_s", "865.roms_s"}


def write_config(args, profile):
    root = args.work / profile
    root.mkdir()
    config = args.work / f"mergereg-{profile}.cfg"
    clang = shlex.quote(str(args.llvm_bin / "clang"))
    clangxx = shlex.quote(str(args.llvm_bin / "clang++"))
    lld = shlex.quote(str(args.llvm_bin / "ld.lld"))
    plugin_flag = ""
    environment = ""
    if profile in HYBRID_PASSES:
        plugin = shlex.quote("--load-pass-plugin=" + str(args.hybrid_plugin))
        plugin_flag = f" -Xlinker {plugin}"
        environment = f"preENV_HYBRID_LTO_MODE = {profile}\n"
    if profile not in HYBRID_PASSES and profile != "baseline":
        plugin = shlex.quote("--load-pass-plugin=" + str(args.plugin))
        plugin_flag += f" -Xlinker {plugin}"
        mode = "rank" if profile == "rank" else "apply"
        environment += (
            f"preENV_MERGEREG_LTO_MODE = {mode}\n"
            f"preENV_MERGEREG_LTO_START_PHASE = {args.start_phase}\n"
            f"preENV_MERGEREG_LTO_END_PHASE = {args.end_phase}\n"
            f"preENV_MERGEREG_LTO_SEARCH = {args.search}\n"
            f"preENV_MERGEREG_LTO_BATCH_SIZE = {args.batch_size}\n"
            f"preENV_MERGEREG_LTO_ATTEMPTS_PER_CANDIDATE = {args.attempts_per_candidate}\n"
        )

    config.write_text(f"""output_root = {root}
tune = base
reportable = 0
iterations = 1
copies = 1
threads = 1
makeflags = -j{args.jobs}
output_format = txt,csv
backup_config = 0
preenv = 1
{environment}
default:
  label = mr_full_{profile}
  CC = {clang}
  CXX = {clangxx}
  FC = {shlex.quote(str(args.fc))}
  CC_VERSION_OPTION = --version
  CXX_VERSION_OPTION = --version
  FC_VERSION_OPTION = --version
  OPTIMIZE = -Os -flto=full
  COPTIMIZE = -std=c18 -fcommon -fno-strict-aliasing -Wno-error=implicit-function-declaration -Wno-error=int-conversion
  CXXOPTIMIZE = -std=c++17 -fno-strict-aliasing
  LDFLAGS = --ld-path={lld} -Wl,--lto-O2{plugin_flag}
  EXTRA_PORTABILITY = -DSPEC_LP64
  sw_base_ptrsize = 64-bit

800.pot3d_s:
  OPTIMIZE = -O2 -flto=full
  LDFLAGS = -fuse-ld={lld} -Wl,--lto-O2{plugin_flag}
  PORTABILITY = -DSPEC_SUPPRESS_LOCAL_AND_REDUCE

722.palm_r,749.fotonik3d_r,765.roms_r,820.cloverleaf_s,822.palm_s,849.fotonik3d_s,865.roms_s:
  OPTIMIZE = -O2 -flto=full
  LDFLAGS = -fuse-ld={lld} -Wl,--lto-O2{plugin_flag}

767.nest_r,867.nest_s:
  PORTABILITY_LIBS = -lstdc++fs

cxxthreads:
  EXTRA_OPTIMIZE = -pthread
""")
    return config, root


def run_spec(args, config, root, benchmark, action):
    log = root / f"{benchmark}-{action}.log"
    # Keep logs outside the vendor installation under the profile output root.
    stack = "ulimit -s unlimited && " if benchmark in FORTRAN_BENCHMARKS and action == "run" else ""
    command = [
        "bash", "-c", stack + 'source ./shrc && exec runcpu "$@"', "spec2026",
        f"--config={config}", "--noreportable", f"--size={args.size}",
        "--iterations=1", f"--action={action}",
        "--rebuild" if action == "build" else "--nobuild", benchmark,
    ]
    start = time.perf_counter()
    with log.open("w") as stream:
        result = subprocess.run(command, cwd=args.spec_root, stdout=stream,
                                stderr=subprocess.STDOUT)
    elapsed = time.perf_counter() - start
    return elapsed, log, result.returncode == 0


def sections(args, binary):
    result = subprocess.run([args.llvm_bin / "llvm-size", "--format=sysv", binary],
                            check=True, text=True, capture_output=True)
    text_bytes = 0
    for line in result.stdout.splitlines():
        fields = line.split()
        if len(fields) >= 2 and (fields[0] == ".text" or fields[0].startswith(".text.")):
            text_bytes += int(fields[1])
    if not text_bytes:
        raise RuntimeError(f"no text section in {binary}")
    return dict(file=binary.name, text_bytes=text_bytes, file_bytes=binary.stat().st_size)


def read_pass_records(root, benchmark):
    build = root / "benchspec" / "CPU" / benchmark / "build"
    records = []
    for log in sorted(build.rglob("make.*")):
        if not log.is_file():
            continue
        for line in log.read_text(errors="replace").splitlines():
            if line.startswith(("mergereg-lto: {", "hybrid-lto: {")):
                records.append(json.loads(line.split(": ", 1)[1]))
    return records


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--spec-root", type=Path, required=True)
    parser.add_argument("--llvm-bin", type=Path, required=True)
    parser.add_argument("--plugin", type=Path, required=True)
    parser.add_argument("--hybrid-plugin", type=Path,
                        help="Compare HyFM, HyBF and HyFM followed by HyBF")
    parser.add_argument("--work", type=Path, required=True, help="New output directory")
    parser.add_argument("--profile", action="append",
                        choices=("baseline", "rank", "apply", "mergereg", *HYBRID_PASSES))
    parser.add_argument("--size", choices=("test", "train", "ref"), default="test")
    parser.add_argument("--build-only", action="store_true")
    parser.add_argument("--keep-going", action="store_true",
                        help="Record failed SPEC builds or validations and run the remaining profiles")
    parser.add_argument("--jobs", type=int, default=4)
    parser.add_argument("--batch-size", type=int, default=32)
    parser.add_argument("--attempts-per-candidate", type=int, default=2)
    parser.add_argument("--start-phase", choices=MERGEREG_PHASES,
                        default="whole-functions")
    parser.add_argument("--end-phase", choices=MERGEREG_PHASES,
                        default=os.getenv("MERGEREG_LTO_END_PHASE", "any-region"))
    parser.add_argument("--search", choices=MERGEREG_SEARCHES,
                        default=os.getenv("MERGEREG_LTO_SEARCH", "current"))
    parser.add_argument("--fc", type=Path, help="Optional SPEC-compatible Flang driver")
    parser.add_argument("benchmarks", nargs="*")
    args = parser.parse_intermixed_args()

    for option in ("spec_root", "llvm_bin", "plugin", "work"):
        setattr(args, option, getattr(args, option).resolve())
    args.fc = args.fc.resolve() if args.fc else args.llvm_bin / "flang"
    if min(args.jobs, args.batch_size, args.attempts_per_candidate) < 1:
        parser.error("jobs, batch size and per-candidate attempts must be positive")
    if args.end_phase not in MERGEREG_PHASES or args.search not in MERGEREG_SEARCHES:
        parser.error("invalid MergeReg search or end phase")
    if MERGEREG_PHASES.index(args.start_phase) > MERGEREG_PHASES.index(args.end_phase):
        parser.error("--start-phase must be at or before --end-phase")
    for path in (args.spec_root / "shrc", args.spec_root / "bin" / "runcpu", args.plugin,
                 *(args.llvm_bin / name for name in ("clang", "clang++", "ld.lld", "llvm-size"))):
        if not path.is_file():
            parser.error(f"required file is missing: {path}")
    if args.work == args.spec_root or args.spec_root in args.work.parents:
        parser.error("--work must be outside the SPEC installation")
    benchmarks = args.benchmarks or DEFAULT_BENCHMARKS
    if len(set(benchmarks)) != len(benchmarks):
        parser.error("benchmark arguments must be unique")
    for name in benchmarks:
        if not re.fullmatch(r"\d{3}\.[A-Za-z0-9_]+", name) or not (
            args.spec_root / "benchspec" / "CPU" / name
        ).is_dir():
            parser.error(f"unknown benchmark directory: {name}")
    profiles = args.profile or ("baseline", "rank", "apply")
    if len(set(profiles)) != len(profiles):
        parser.error("profile arguments must be unique")
    if set(profiles) & HYBRID_PASSES.keys():
        if not args.hybrid_plugin or not args.hybrid_plugin.is_file():
            parser.error("hybrid profiles require a valid --hybrid-plugin")
        args.hybrid_plugin = args.hybrid_plugin.resolve()
    args.work.mkdir(parents=True, exist_ok=False)

    failed = False
    with (args.work / "results.jsonl").open("w") as results:
        def emit_result(row):
            line = json.dumps(row, separators=(",", ":"))
            print(line, file=results, flush=True)
            print(line, flush=True)

        for profile in profiles:
            config, root = write_config(args, profile)
            for benchmark in benchmarks:
                build_seconds, build_log, built = run_spec(args, config, root, benchmark, "build")
                if not built:
                    error = f"SPEC build failed for {benchmark}. See {build_log}"
                    emit_result(dict(benchmark=benchmark, profile=profile, size=args.size,
                                build_seconds=round(build_seconds, 3), run_wall_seconds=None,
                                validated=False, text_bytes=None, binaries=[], lto=[],
                                failure=error))
                    failed = True
                    if not args.keep_going:
                        raise RuntimeError(error)
                    continue
                exe = root / "benchspec" / "CPU" / benchmark / "exe"
                binaries = [sections(args, p) for p in sorted(exe.glob(f"*_base.mr_full_{profile}"))
                            if p.is_file()]
                if not binaries:
                    raise RuntimeError(f"no executable produced for {benchmark} in {exe}")
                passes = read_pass_records(root, benchmark)
                if profile != "baseline" and not passes:
                    raise RuntimeError(f"no {profile} LTO log for {benchmark} in {root}")
                if profile in HYBRID_PASSES:
                    expected = HYBRID_PASSES[profile]
                    actual = tuple(record.get("pass", "mergereg") for record in passes)
                    if actual != expected * len(binaries):
                        raise RuntimeError(f"unexpected hybrid pass order for {benchmark}: {actual}")
                if profile not in HYBRID_PASSES and profile != "baseline":
                    mode = "rank" if profile == "rank" else "apply"
                    for record in (item for item in passes if "mode" in item):
                        if (record["mode"] != mode or
                            record["attempts_per_candidate"] != args.attempts_per_candidate):
                            raise RuntimeError(f"unexpected LTO profile or trial count: {record}")

                run_seconds = None
                validation_error = None
                validated = False
                if not args.build_only:
                    run_seconds, log, ran = run_spec(args, config, root, benchmark, "run")
                    validated = bool(ran and re.search(
                        r"^\s*Success:\s+\d+x" + re.escape(benchmark) + r"\b",
                        log.read_text(errors="replace"), flags=re.M))
                    if not validated:
                        validation_error = f"SPEC did not confirm validation for {benchmark}. See {log}"
                row = dict(benchmark=benchmark, profile=profile, size=args.size,
                           build_seconds=round(build_seconds, 3),
                           run_wall_seconds=round(run_seconds, 3) if run_seconds is not None else None,
                           validated=validated,
                           text_bytes=sum(item["text_bytes"] for item in binaries),
                           binaries=binaries, lto=passes)
                if validation_error:
                    row["failure"] = validation_error
                emit_result(row)
                if validation_error:
                    failed = True
                    if not args.keep_going:
                        raise RuntimeError(validation_error)
    if failed:
        parser.exit(1, f"Some SPEC cases failed. See {args.work / 'results.jsonl'}\n")


if __name__ == "__main__":
    main()
