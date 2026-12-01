#!/usr/bin/env python3
import fcntl
import os
import pty
import select
import shutil
import signal
import subprocess
import sys
import tempfile
import termios
import time

MYSH = os.path.abspath("./mysh")
passed = 0


def run_shell(shell_bin, cmd, cwd):
    proc = subprocess.run(
        [shell_bin, "-c", cmd],
        cwd=cwd,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
        timeout=10,
    )
    return proc.returncode, proc.stdout, proc.stderr


def assert_matches_bash(cmd, cwd):
    global passed
    b_rc, b_out, _ = run_shell("bash", cmd, cwd)
    m_rc, m_out, m_err = run_shell(MYSH, cmd, cwd)
    if b_rc != m_rc or b_out != m_out:
        print(f"FAIL bash comparison for: {cmd!r}")
        print(f"  bash: rc={b_rc}, out={b_out!r}")
        print(f"  mysh: rc={m_rc}, out={m_out!r}, err={m_err!r}")
        sys.exit(1)
    passed += 1


def test_bash_parity(tmpdir):
    cases = [
        "echo hello world",
        "echo -n hello; echo ' world'",
        "echo '' \"\" a\"b c\"d",
        "echo 'a\\nb\\tc' \"a\\tb\\nc\" \"q:\\\" s:\\\\\"",
        "ec\\\nho ok # trailing comment",
        "echo foo#bar",
        "true",
        "false",
        "true && echo yes || echo no",
        "false && echo yes || echo no",
        "true && false || echo fallback",
        "false || false && echo bad || echo good",
        "echo a | tr a-z A-Z | cat",
        "printf 'c\\na\\nb\\n' | sort | uniq | wc -l | tr -d ' '",
        "false | true",
        "true | false",
        "yes x | head -n 5 | wc -l | tr -d ' '",
        f"(cd {tmpdir}; pwd); pwd",
        "( (echo 1; echo 2) ) | wc -l | tr -d ' '",
        "(exit 23)",
        f"echo first > {tmpdir}/r1; echo second >> {tmpdir}/r1; cat < {tmpdir}/r1",
        f"> {tmpdir}/r2 echo only_r3 > {tmpdir}/r3; cat {tmpdir}/r2; cat {tmpdir}/r3",
        f"cat < {tmpdir}/does_not_exist_123",
        f"cd {tmpdir} | cat; pwd",
        f"(echo a; echo b) > {tmpdir}/sub_out; cat {tmpdir}/sub_out",
        "sh -c 'exit 7' & wait %1",
        "sleep 0.05 & sleep 0.05 & wait",
        "sleep 30 & kill -TERM %1; wait %1",
        "sleep 30 & kill -9 %1; wait %1",
        "sleep 30 & kill -s KILL %1; wait %1",
        "nonexistent_cmd_987654",
        "exit 42",
        "exit 256",
        "exit -1",
        "false; exit",
    ]
    for c in cases:
        assert_matches_bash(c, tmpdir)


def test_unsupported_and_modes(tmpdir):
    global passed
    bad_cmds = [
        "cat << EOF",
        "cat <<< hi",
        "cat <> file",
        "echo hi >| file",
        "echo hi &> file",
        "echo hi >&2",
        "cmd1 |& cmd2",
        "cmd1 ;; cmd2",
        "echo hi 2> err",
        "echo hi {fd}> err",
        "echo hi > /dev/tcp/127.0.0.1/80",
        "echo 'unclosed",
        "echo \"unclosed",
        "| wc",
        "ls |",
        "()",
    ]
    for c in bad_cmds:
        rc, _, err = run_shell(MYSH, c, tmpdir)
        assert rc == 2 and len(err.strip()) > 0, f"Expected rc=2 for {c!r}, got {rc}, err={err!r}"
        passed += 1

    proc = subprocess.run(
        [MYSH, "--dump-tokens"],
        input="echo hi | wc\n",
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
        timeout=5,
    )
    assert proc.returncode == 0 and "PIPE(|)" in proc.stdout
    passed += 1

    proc = subprocess.run(
        [MYSH, "--dump-ast"],
        input="(echo hi) | wc\n",
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
        timeout=5,
    )
    assert proc.returncode == 0 and "PIPELINE" in proc.stdout and "SUBSHELL" in proc.stdout
    passed += 1

    proc = subprocess.run(
        [MYSH, "some_script.sh"],
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
        timeout=5,
    )
    assert proc.returncode == 2
    passed += 1


def read_until(master_fd, needle, timeout=4.0):
    buf = b""
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        r, _, _ = select.select([master_fd], [], [], 0.1)
        if r:
            try:
                chunk = os.read(master_fd, 4096)
            except OSError:
                break
            if not chunk:
                break
            buf += chunk
            if needle.encode() in buf:
                return buf.decode(errors="replace")
    return buf.decode(errors="replace")


def test_interactive_pty_job_control():
    global passed
    master_fd, slave_fd = pty.openpty()

    def setup_ctty():
        os.setsid()
        fcntl.ioctl(slave_fd, termios.TIOCSCTTY, 0)

    proc = subprocess.Popen(
        [MYSH],
        stdin=slave_fd,
        stdout=slave_fd,
        stderr=slave_fd,
        close_fds=True,
        preexec_fn=setup_ctty,
    )
    os.close(slave_fd)

    try:
        out = read_until(master_fd, "mysh$ ")
        assert "mysh$ " in out, f"Missing initial prompt: {out!r}"
        passed += 1

        os.write(master_fd, b"echo partial\x03")
        out = read_until(master_fd, "mysh$ ")
        assert "mysh$ " in out and proc.poll() is None, f"Ctrl-C at prompt failed: {out!r}"
        passed += 1

        os.write(master_fd, b"sleep 30\n")
        time.sleep(0.25)
        os.write(master_fd, b"\x03")
        out = read_until(master_fd, "mysh$ ")
        assert "mysh$ " in out and proc.poll() is None, f"Ctrl-C on fg job failed: {out!r}"
        passed += 1

        os.write(master_fd, b"sleep 30\n")
        time.sleep(0.25)
        os.write(master_fd, b"\x1a")
        out = read_until(master_fd, "mysh$ ")
        assert "[1]+" in out and "Stopped" in out, f"Ctrl-Z stop failed: {out!r}"
        passed += 1

        os.write(master_fd, b"jobs\n")
        out = read_until(master_fd, "mysh$ ")
        assert "[1]+" in out and "Stopped" in out and "sleep 30" in out, f"jobs failed: {out!r}"
        passed += 1

        os.write(master_fd, b"bg %1\n")
        out = read_until(master_fd, "mysh$ ")
        assert "[1]+" in out and "sleep 30 &" in out, f"bg failed: {out!r}"
        passed += 1

        os.write(master_fd, b"jobs\n")
        out = read_until(master_fd, "mysh$ ")
        assert "Running" in out and "sleep 30 &" in out, f"jobs after bg failed: {out!r}"
        passed += 1

        os.write(master_fd, b"fg %1\n")
        time.sleep(0.2)
        os.write(master_fd, b"\x1a")
        out = read_until(master_fd, "mysh$ ")
        assert "Stopped" in out, f"fg + Ctrl-Z failed: {out!r}"
        passed += 1

        os.write(master_fd, b"sleep 30\n")
        time.sleep(0.2)
        os.write(master_fd, b"\x1a")
        out = read_until(master_fd, "mysh$ ")
        assert "[2]+" in out and "Stopped" in out, f"Second stopped job failed: {out!r}"
        passed += 1

        os.write(master_fd, b"jobs\n")
        out = read_until(master_fd, "mysh$ ")
        assert "[1]-" in out and "[2]+" in out, f"+/- markers failed: {out!r}"
        passed += 1

        os.write(master_fd, b"exit\n")
        out = read_until(master_fd, "mysh$ ")
        assert "There are stopped jobs" in out and proc.poll() is None, f"First exit warning failed: {out!r}"
        passed += 1

        os.write(master_fd, b"kill -9 %1 %2\n")
        out = read_until(master_fd, "mysh$ ")
        time.sleep(0.2)
        os.write(master_fd, b"\n")
        out = read_until(master_fd, "mysh$ ")
        assert "Done" in out, f"Done notification missing: {out!r}"
        passed += 1

        os.write(master_fd, b"sleep 0.05 &\n")
        out = read_until(master_fd, "mysh$ ")
        assert "[1]" in out, f"Job ID reuse failed: {out!r}"
        time.sleep(0.2)

        os.write(master_fd, b"sleep 30\n")
        time.sleep(0.2)
        os.write(master_fd, b"\x1a")
        out = read_until(master_fd, "mysh$ ")
        assert "Stopped" in out, f"Stop before double exit failed: {out!r}"
        os.write(master_fd, b"exit 5\n")
        out = read_until(master_fd, "mysh$ ")
        assert "There are stopped jobs" in out and proc.poll() is None
        os.write(master_fd, b"exit 5\n")
        rc = proc.wait(timeout=4)
        assert rc == 5, f"Expected second exit to exit with 5, got {rc}"
        passed += 1
    finally:
        if proc.poll() is None:
            proc.kill()
            proc.wait()
        os.close(master_fd)


def test_valgrind(tmpdir):
    global passed
    script = (
        f"echo hi | tr a-z A-Z > {tmpdir}/vg1; "
        f"(cd {tmpdir}; pwd) >> {tmpdir}/vg1; "
        f"cat < {tmpdir}/vg1 > /dev/null; "
        f"true && false || echo ok > /dev/null; "
        f"sleep 0.05 & wait %1; "
        f"rm -f {tmpdir}/vg1; "
        f"exit 0"
    )
    proc = subprocess.run(
        ["valgrind", "--leak-check=full", "--track-fds=yes", "--error-exitcode=99", MYSH, "-c", script],
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
        timeout=30,
    )
    assert proc.returncode == 0, f"Valgrind failed rc={proc.returncode}:\n{proc.stderr}"
    assert "in use at exit: 0 bytes in 0 blocks" in proc.stderr, proc.stderr
    assert "FILE DESCRIPTORS: 3 open (3 std) at exit." in proc.stderr, proc.stderr
    assert "ERROR SUMMARY: 0 errors from 0 contexts" in proc.stderr, proc.stderr
    passed += 1


def main():
    tmpdir = tempfile.mkdtemp(prefix="mysh_int_")
    try:
        test_bash_parity(tmpdir)
        test_unsupported_and_modes(tmpdir)
        test_interactive_pty_job_control()
        test_valgrind(tmpdir)
        print(f"All {passed} integration, PTY job-control, and Valgrind tests passed successfully!")
    finally:
        shutil.rmtree(tmpdir, ignore_errors=True)


if __name__ == "__main__":
    main()
