"""Execute shell commands.

Thread-safe: true
Match: command

Security Note: This tool intentionally executes arbitrary shell commands.
The security boundary is the user's decision to run scaffold and grant it
shell access - not this tool's input validation. The dangerous_patterns
list provides defense-in-depth against obvious accidents, not a security
boundary. This is by design for an agent development tool.
"""


def _shell_kill_tree(proc):
    """SIGKILL the command's whole process group so piped children die too."""
    import os
    import signal
    if os.name == "posix":
        try:
            os.killpg(os.getpgid(proc.pid), signal.SIGKILL)
        except OSError:
            try:
                proc.kill()
            except OSError:
                pass
    else:
        proc.kill()
    proc.wait()


def shell(command: str, working_dir: str = None, timeout: int = 30,
          capture_stderr: bool = True, run_in_background: bool = False) -> dict:
    """Execute a shell command and return stdout/stderr. Use for builds, tests, git operations, and system tasks. Set run_in_background for anything slower than ~30 seconds (builds, test suites, servers, waits): it returns a task_id and output_path at once, and a task_completion message with the exit code and last lines arrives when the command exits; keep working or end your turn, never poll it with sleep, and stop it with task_stop. Commands run in their own session with no controlling terminal, so prompts that open /dev/tty (ssh, sudo, git credential helpers) fail with ENXIO instead of hanging. Prefer dedicated tools (read_file, search_files, apply_patch) over shell equivalents. Avoid interactive commands (vim, less) — they will hang. Calls in the same batch run concurrently; put steps that depend on each other in separate turns.

    Args:
        command: Shell command to execute
        working_dir: Working directory for command execution (optional)
        timeout: Maximum execution time in seconds (default: 30, capped by the shell_max_timeout config, default 300)
        capture_stderr: Whether to capture stderr separately (default: True)
        run_in_background: Run detached and return a task_id at once; timeout and capture_stderr are ignored (default: False; interactive REPL only)

    Returns:
        Dictionary with stdout, stderr, exit_code, execution_time, timed_out, and cancelled; with run_in_background, task_id and output_path
    """
    import os
    import signal
    import subprocess
    import threading
    import time
    from pathlib import Path
    import _scaffold_sys

    max_timeout = _scaffold_sys.get_config_int("shell_max_timeout", 300)
    if timeout <= 0:
        timeout = 30
    elif timeout > max_timeout:
        timeout = max_timeout

    # Security checks - reject dangerous patterns
    dangerous_patterns = [
        'rm -rf /',
        'rm -rf /*',
        'mkfs',
        'dd if=',
        ':(){ :|:& };:',
        'chmod -R 777 /',
    ]

    cmd_lower = command.lower()
    for pattern in dangerous_patterns:
        if pattern.lower() in cmd_lower:
            return {
                "stdout": "",
                "stderr": "Error: Command failed security validation",
                "exit_code": -1,
                "execution_time": 0.0,
                "timed_out": False,
                "cancelled": False
            }

    # Validate working directory if specified
    if working_dir:
        wd = Path(working_dir).resolve()
        if not wd.exists():
            return {
                "stdout": "",
                "stderr": f"Error: Working directory not found: {working_dir}",
                "exit_code": -1,
                "execution_time": 0.0,
                "timed_out": False,
                "cancelled": False
            }
        if not wd.is_dir():
            return {
                "stdout": "",
                "stderr": f"Error: Not a directory: {working_dir}",
                "exit_code": -1,
                "execution_time": 0.0,
                "timed_out": False,
                "cancelled": False
            }
        working_dir = str(wd)

    if run_in_background:
        try:
            task = _scaffold_sys.background_start(command, working_dir)
        except RuntimeError as e:
            return {"error": str(e), "exit_code": -1}
        task["note"] = "Running in the background. A task_completion message arrives when it exits; do not poll."
        return task

    start = time.time()
    timed_out = False
    cancelled = False

    # Build a clean environment for child processes.
    # Scaffold's embedded Python sets PYTHONHOME=/zip which breaks any
    # system Python invoked by the agent (e.g. `python -m pytest`).
    clean_env = {k: v for k, v in os.environ.items()
                 if k not in ("PYTHONHOME", "PYTHONDONTWRITEBYTECODE")}

    # Report each output line to the spinner's live detail as it arrives.
    # Convert happens in C; guard so shell.py still works if unavailable.
    _progress = getattr(_scaffold_sys, "progress", None)
    _cancelled = getattr(_scaffold_sys, "cancelled", None)
    out_stop = threading.Event()
    err_stop = threading.Event()

    def _drain(stream, chunks, stop):
        r"""Read a text stream line by line, buffering and reporting each line.

        stdout and stderr each get their own thread so neither pipe can fill
        and deadlock the child while we read the other.

        On POSIX the readers are daemon threads that wait on their pipe with
        selectors.DefaultSelector (0.1s timeout) and check their own stop
        event each iteration; output is decoded incrementally and split on
        \r\n, \n or \r like Python's universal newlines. A reader still
        blocked on a pipe held open by a process that left the command's
        process group exits when its stop event is set, dropping later lines
        instead of reporting them to a later tool. Non-POSIX keeps a blocking
        readline reader that checks its stop event after each line.
        """
        def _emit(line):
            chunks.append(line)
            if _progress is not None:
                _progress(line.rstrip('\n').replace('\0', ''))

        def _split_lines(text, final):
            lines = []
            start = 0
            i = 0
            while i < len(text):
                ch = text[i]
                if ch == "\n":
                    lines.append(text[start:i])
                    start = i + 1
                elif ch == "\r":
                    if i + 1 >= len(text) and not final:
                        break
                    lines.append(text[start:i])
                    if i + 1 < len(text) and text[i + 1] == "\n":
                        i += 1
                    start = i + 1
                i += 1
            return lines, text[start:]

        try:
            if os.name != "posix":
                for line in iter(stream.readline, ''):
                    if stop.is_set():
                        break
                    _emit(line)
                return
            import codecs
            import selectors
            decoder = codecs.getincrementaldecoder(stream.encoding or "utf-8")(
                errors="replace")
            fd = stream.fileno()
            selector = selectors.DefaultSelector()
            try:
                selector.register(fd, selectors.EVENT_READ)
                pending = ""
                while not stop.is_set():
                    if not selector.select(0.1):
                        continue
                    data = os.read(fd, 65536)
                    if not data:
                        pending += decoder.decode(b"", final=True)
                    else:
                        pending += decoder.decode(data)
                    lines, pending = _split_lines(pending, not data)
                    for line in lines:
                        if stop.is_set():
                            return
                        _emit(line + "\n")
                    if not data:
                        break
            finally:
                selector.close()
            if pending and not stop.is_set():
                _emit(pending)
        except (OSError, ValueError):
            pass
        finally:
            try:
                stream.close()
            except (OSError, ValueError):
                pass

    def _stop_and_join_readers():
        """Join the readers, stopping any that outlive the join timeout.

        A background process that left the command's process group can hold
        its pipes open, so don't wait on its reader forever: after the join
        timeout, set that reader's stop event so it exits and drops later
        output, then give it a moment to finish. Used on the normal, cancel
        and error paths so no reader survives into the next tool call.
        Returns True if a KeyboardInterrupt arrived while joining.
        """
        interrupted = False
        readers = ((t_out, out_stop), (t_err, err_stop))
        try:
            for t, stop in readers:
                if t is None or not t.is_alive():
                    continue
                try:
                    t.join(timeout=2)
                except KeyboardInterrupt:
                    interrupted = True
                if t.is_alive():
                    stop.set()
            for t, stop in readers:
                if t is None or not t.is_alive():
                    continue
                try:
                    t.join(timeout=1)
                except KeyboardInterrupt:
                    interrupted = True
        except KeyboardInterrupt:
            interrupted = True
            out_stop.set()
            err_stop.set()
        return interrupted

    proc = None
    t_out = None
    t_err = None
    stdout_chunks = []
    stderr_chunks = []
    try:
        proc = subprocess.Popen(
            command,
            shell=True,
            cwd=working_dir,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
            errors="replace",
            env=clean_env,
            start_new_session=(os.name == "posix"),
        )

        t_out = threading.Thread(target=_drain,
                                 args=(proc.stdout, stdout_chunks, out_stop),
                                 daemon=True)
        t_err = threading.Thread(target=_drain,
                                 args=(proc.stderr, stderr_chunks, err_stop),
                                 daemon=True)
        t_out.start()
        t_err.start()

        deadline = time.monotonic() + timeout
        while True:
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                timed_out = True
                _shell_kill_tree(proc)
                break
            try:
                proc.wait(timeout=min(0.1, remaining))
                break
            except subprocess.TimeoutExpired:
                if _cancelled is not None and _cancelled():
                    cancelled = True
                    _shell_kill_tree(proc)
                    break

        # Join the readers so all buffered output is captured, including the
        # final chunk flushed when the pipes close.
        if _stop_and_join_readers():
            cancelled = True

        stdout = ''.join(stdout_chunks)
        stderr = ''.join(stderr_chunks) if capture_stderr else ""
        exit_code = -1 if timed_out or cancelled else proc.returncode

    except KeyboardInterrupt:
        # Raised when the user cancels the turn; the command must not outlive it.
        cancelled = True
        # Each further Ctrl+C raises again; the group must die regardless.
        while proc is not None:
            try:
                _shell_kill_tree(proc)
                break
            except KeyboardInterrupt:
                continue
        _stop_and_join_readers()
        stdout = ''.join(stdout_chunks)
        stderr = ''.join(stderr_chunks) if capture_stderr else ""
        exit_code = -1
    except Exception as e:
        _stop_and_join_readers()
        stdout = ""
        stderr = str(e)
        exit_code = -1

    execution_time = time.time() - start

    # Truncate very long output
    max_output = 1024 * 1024  # 1MB
    if len(stdout) > max_output:
        stdout = stdout[:max_output] + '\n[Output truncated at 1MB]'
    if len(stderr) > max_output:
        stderr = stderr[:max_output] + '\n[Output truncated at 1MB]'

    # Hint when commands fail due to missing dependencies
    if exit_code != 0:
        combined = stdout + stderr
        if 'ModuleNotFoundError' in combined or 'No module named' in combined:
            stderr += "\n[Hint: A Python module is missing. Install it (e.g. 'pip install <name>' or 'pip install -e .') then retry.]"
        elif 'Cannot find module' in combined and 'node' in command.lower():
            stderr += "\n[Hint: A Node.js module is missing. Install it (e.g. 'npm install' or 'npm install <name>') then retry.]"
        elif 'command not found' in combined:
            stderr += "\n[Hint: Command not found. Install it (e.g. 'apt-get install -y <name>', 'pip install <name>', or 'npm install -g <name>') then retry.]"

    return {
        "stdout": stdout,
        "stderr": stderr,
        "exit_code": exit_code,
        "execution_time": round(execution_time, 3),
        "timed_out": timed_out,
        "cancelled": cancelled
    }
