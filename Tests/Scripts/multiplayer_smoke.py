"""A dedicated server and two headless clients on one machine: the multiplayer development loop without the editor.

Starts PlasmaServer hosting a session, waits until it listens, starts two headless Players that join it, waits until the
server counts both, runs a few admin commands on the server's console, then quits every process through its console and
checks what they left behind: each wrote a .plNetCapture file and its JSON summary, and the server's status file saw both
players. Exits non-zero, naming the step, if anything does not happen in time.

    python multiplayer_smoke.py --server <PlasmaServer> --player <Player> --project <project dir> --out <dir> [--port 27960]

Without --server the Player runs the dedicated server (-headless -net.dedicated).
"""

import argparse
import json
import os
import subprocess
import sys
import time

STEP_TIMEOUT = 90.0


def read_status(path):
    """The status file is rewritten whole every two seconds; a read that races a write is retried on the next poll."""
    try:
        with open(path, "r", encoding="utf-8") as f:
            return json.load(f)
    except (OSError, ValueError):
        return None


def wait_for(description, predicate, processes):
    deadline = time.monotonic() + STEP_TIMEOUT
    while time.monotonic() < deadline:
        for name, process in processes:
            if process.poll() is not None:
                raise RuntimeError(f"{name} exited with {process.returncode} while waiting until {description}")
        if predicate():
            print(f"ok: {description}", flush=True)
            return
        time.sleep(0.5)
    raise RuntimeError(f"timed out waiting until {description}")


def start(name, executable, arguments, out_dir):
    log = open(os.path.join(out_dir, f"{name}.log"), "w", encoding="utf-8", errors="replace")
    environment = dict(os.environ, PL_SILENT_ASSERTS="1")
    command = [executable] + arguments
    print(f"start {name}: {' '.join(command)}", flush=True)
    process = subprocess.Popen(command, stdin=subprocess.PIPE, stdout=log, stderr=subprocess.STDOUT, env=environment, text=True)
    return process, log


def send(process, line):
    process.stdin.write(line + "\n")
    process.stdin.flush()


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--server")
    parser.add_argument("--player", required=True)
    parser.add_argument("--project", required=True)
    parser.add_argument("--out", required=True)
    parser.add_argument("--port", type=int, default=27960)
    args = parser.parse_args()

    out_dir = os.path.abspath(args.out)
    os.makedirs(out_dir, exist_ok=True)

    def files(name):
        return {
            "status": os.path.join(out_dir, f"{name}.status.json"),
            "capture": os.path.join(out_dir, f"{name}.plNetCapture"),
        }

    common = ["-project", os.path.abspath(args.project), "-TelemetryPort", "0"]
    processes = []
    logs = []
    failed = None

    try:
        server_files = files("srv")
        server_mode = [] if args.server else ["-headless", "-net.dedicated"]
        server, log = start("srv", args.server or args.player, common + server_mode + [
            "-instance", "srv", "-net.host", str(args.port),
            "-statusfile", server_files["status"], "-net.profile", server_files["capture"]], out_dir)
        processes.append(("srv", server))
        logs.append(log)

        def server_status():
            return read_status(server_files["status"]) or {}

        wait_for("the server listens", lambda: server_status().get("net", {}).get("listening") is True, processes)

        for index in (1, 2):
            name = f"cl{index}"
            client_files = files(name)
            client, log = start(name, args.player, common + [
                "-headless", "-instance", name, "-net.connect", f"127.0.0.1:{args.port}",
                "-statusfile", client_files["status"], "-net.profile", client_files["capture"]], out_dir)
            processes.append((name, client))
            logs.append(log)

        wait_for("the server counts two players", lambda: server_status().get("players") == 2, processes)
        wait_for("both clients are connected", lambda: all(
            (read_status(files(name)["status"]) or {}).get("net", {}).get("connected") is True for name in ("cl1", "cl2")), processes)

        # the admin console works on the server (its replies go to its log)
        for command in ("net.status", "net.players", "net.profile"):
            send(server, command)
        time.sleep(3.0)

        # clients first, so the server sees them leave
        for name, process in reversed(processes):
            send(process, "quit")
            try:
                process.wait(timeout=STEP_TIMEOUT)
            except subprocess.TimeoutExpired:
                raise RuntimeError(f"{name} did not quit")
            print(f"ok: {name} quit with {process.returncode}", flush=True)

        for name in ("srv", "cl1", "cl2"):
            capture = files(name)["capture"]
            summary = os.path.splitext(capture)[0] + ".json"
            for path in (capture, summary):
                if not os.path.isfile(path) or os.path.getsize(path) == 0:
                    raise RuntimeError(f"{name} did not write {os.path.basename(path)}")
            with open(summary, "r", encoding="utf-8") as f:
                json.load(f)
            print(f"ok: {name} wrote its capture and summary", flush=True)

        with open(os.path.join(out_dir, "srv.log"), "r", encoding="utf-8", errors="replace") as f:
            server_log = f.read()
        for expected in ("Player 1 joined", "Player 2 joined", "> net.players", "rtt ms", "> net.profile"):
            if expected not in server_log:
                raise RuntimeError(f"the server log does not say '{expected}'")
        # a command that fails answers with an "Error:" line before the next command
        commands = server_log[server_log.find("> net.status"):server_log.find("> quit")]
        if any(line.strip().startswith("Error:") for line in commands.splitlines()):
            raise RuntimeError("an admin command failed on the server (see srv.log)")
        print("ok: the server log shows both players joining and the admin console's replies", flush=True)
    except Exception as error:  # noqa: BLE001 - every failure is reported the same way
        failed = str(error)
    finally:
        for name, process in processes:
            if process.poll() is None:
                process.kill()
                process.wait()
        for log in logs:
            log.close()

    if failed:
        print(f"FAILED: {failed}", flush=True)
        return 1

    print("Multiplayer smoke test passed.", flush=True)
    return 0


if __name__ == "__main__":
    sys.exit(main())
